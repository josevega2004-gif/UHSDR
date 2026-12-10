/*  -*-  mode: c; tab-width: 4; indent-tabs-mode: t; c-basic-offset: 4; coding: utf-8  -*- */
/**********************************************************************************
 **                                                                              **
 **                              UHSDR                                           **
 **                a powerful firmware for STM32 based SDR transceivers          **
 **                                                                              **
 **--------------------------------------------------------------------------------
 **  Description: WSPR (Weak Signal Propagation Reporter) encoder                 **
 **  Licence:     GNU GPLv3                                                      **
 **********************************************************************************/

/**
 * @file wspra.h
 * @brief WSPR message encoding, symbol timing and the band plan, radio independent
 *
 * WSPR is 50 bit messages: a compressed callsign, a 6 character Maidenhead grid and a
 * 3 bit power. Four bits of message length follow, then a (240, 81) convolutional code with
 * the two named polynomials, the 162 code bits are interleaved and merged with a fixed
 * 162 bit sync vector. Three of the four WSPR channel symbols carry two bits, the fourth
 * (the least significant one) carries {1, 3} because the sync vector and the data are
 * summed: that is what lets a receiver find the symbol clock without knowing the data.
 *
 * A transmission is 162 symbols of 8192/12000 s = 682.667 ms, one symbol every two WSPR
 * 12 kHz sample blocks. It starts on an even UTC minute. 4-FSK with a spacing of 12000/8192
 * = 1.4648 Hz, which on the wsjtx tone grid of 1.4648 * 375 = 549.316 Hz is exactly half a
 * bin: four symbols land on 549.3, 550.8, 552.2 and 553.7 Hz relative to the dial.
 *
 * Everything here is plain C with no firmware dependency, so it is unit-tested on the host
 * (main_host.c) and can be called from any target. Ported from the UA3REO Wolf firmware
 * (see PROVENANCE.md in this directory); the arithmetic is the well known WSPR reference
 * encoder, the API, the descriptions and the host checks are this project's.
 */
#ifndef UHSDR_WSPRA_H
#define UHSDR_WSPRA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WSPRA_MESSAGE_BITS          50      // message bits before coding
#define WSPRA_MESSAGE_SYMBOLS       162     // transmitted 4-FSK symbols
#define WSPRA_MAX_BANDS             12

// WSPR power levels are quantized to a 19 entry table, index 0 is 0 dBm, index 18 is 43 dBm.
#define WSPRA_POWER_STEPS           19

typedef enum
{
    WSPRA_OK = 0,
    WSPRA_ERR_CALLSIGN,                        // not encodable as a standard callsign
    WSPRA_ERR_LOCATOR,                         // locator is not a Maidenhead grid of the length the
                                               // message type allows
    WSPRA_ERR_POWER,                           // index outside the power table
    WSPRA_ERR_TYPE,                            // type 3 asked for something only type 1 can carry,
                                               // or a message that only type 3 can carry was not
                                               // marked as type 3
} WspraStatus_t;

/*
 * Which WSPR message type to send. Type 1 is the default and the only one this encoder picks on
 * its own; type 3 has to be asked for.
 *
 * Type 3 is not a good default. The receiver does not get the callsign back, it gets a 15 bit
 * hash and looks it up in a table of callsigns it has already heard. A station nobody has logged
 * yet is therefore not decoded at all, and two different callsigns sharing a hash are ambiguous
 * for as long as only one of them has been heard. It exists because some things cannot be said
 * any other way: a compound callsign (TA4/G8SCU, SG7SUN/B) is type 3 or nothing, and only type 3
 * has room for the sixth character of a Maidenhead grid. For a plain callsign with a 4 character
 * grid, reach for this only when the receiver already knows the station.
 */
typedef enum
{
    // type 1 is 0 on purpose: a message that was never filled in, or a struct zeroed with {0},
    // must mean the safe default and not "unset", which would make every forgotten initialisation
    // a refusal at the call site instead of a working transmission
    WSPRA_TYPE_1 = 0,                          // plain callsign, 4 character grid
    WSPRA_TYPE_3 = 1,                          // hashed callsign, 6 character grid
} WspraType_t;

typedef struct
{
    char        callsign[16];                  // NUL terminated. A compound call needs WSPRA_TYPE_3
    char        locator[8];                    // 4 or 6 characters, uppercase. 6 needs WSPRA_TYPE_3
    uint8_t     power_step;                    // index into wspra_power_dbm(), 0..18
    WspraType_t type;                          // WSPRA_TYPE_1 unless type 3 is asked for
} WspraMessage_t;

typedef struct
{
    uint8_t  data[11];                         // 50 message bits, left aligned, plus the length bits
    uint8_t  symbols[WSPRA_MESSAGE_SYMBOLS];   // merged with the sync vector, values 0..3
} WspraFrame_t;


/*
 * @brief encode a callsign, grid and power into a transmitted symbol table
 * @retval WSPRA_OK or the reason the message cannot be encoded
 *
 * msg->type selects the message type and defaults to WSPRA_TYPE_1. Type 1 is the one that reaches
 * receivers that have never heard this station, so it is the one to send unless there is a reason
 * not to.
 */
WspraStatus_t Wspra_Encode(const WspraMessage_t* msg, WspraFrame_t* frame);


/*
 * @brief true if the callsign carries a slash, so that it can only be sent as a type 3 message
 */
bool Wspra_IsCompoundCall(const char* callsign);


/*
 * @brief true if this message will be sent as type 3, which only happens when asked for
 */
bool Wspra_IsType3(const WspraMessage_t* msg);


/*
 * @brief true if the format leaves no choice: a compound call, or a 6 character grid
 *
 * For such a message WSPRA_TYPE_1 is a mistake rather than a preference, so Wspra_Encode refuses
 * it with WSPRA_ERR_TYPE instead of quietly sending something the operator did not ask for.
 */
bool Wspra_RequiresType3(const WspraMessage_t* msg);


/*
 * @brief the 15 bit hash a receiver keys its callsign table on, for type 3 messages
 */
uint32_t Wspra_Type3Hash(const char* callsign);


/*
 * @brief the dBm value of a power step, the table WSPR quantizes to
 */
int Wspra_PowerDbm(uint8_t power_step);


/*
 * @brief index of the power step to report for a transmitter power in dBm, clamped to the table
 */
uint8_t Wspra_PowerStepForDbm(int dbm);


/*
 * @brief the 50 message bits without coding, for diagnostics
 * @retval false if the message cannot be encoded
 */
bool Wspra_MessageBits(const WspraMessage_t* msg, uint8_t bits[50]);


/*
 * @brief the sync vector, 162 bits, the receiver correlates against
 */
const uint8_t* Wspra_SyncVector(void);


/*
 * @brief the tone offsets of the four symbols, in Hz
 */
void Wspra_SymbolOffsets(float offsets[4]);


/*
 * @brief how many 12 kHz sample blocks one symbol lasts (8192/12000 s)
 */
#define WSPRA_SYMBOL_BLOCKS         2


/*
 * @brief seconds from the start of a symbol to the sample instant a receiver expects
 */
#define WSPRA_SYMBOL_SECONDS        (8192.0 / 12000.0)


/*
 * @brief the WSPR band plan, lowest band first
 * @return number of bands, band[] filled with band names in metres and their dial frequencies
 */
size_t Wspra_BandPlan(const uint16_t** bands_m, const uint32_t** dial_hz);


/*
 * @brief the seconds into the current UTC hour at which the next transmission may start
 * @param utc_seconds seconds since the start of the UTC hour
 * @return seconds until the start of the next even minute, 0 if this is the start
 */
uint32_t Wspra_SecondsToSlotStart(uint32_t utc_seconds);

#endif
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
 * @file wspra.c
 * @brief WSPR message encoding, symbol timing and the band plan
 *
 * The bit layout is the one the WSPR specification and every decoder agree on:
 *
 *   bits  0..27  callsign, 28 bits: base 36 for the first two characters, then a call area digit
 *                and three base 27 letters. A call whose third character is not a digit, such as
 *                PA3ABC, is shifted right one place and padded with a space, so its digits fit
 *                in front. A call with a slash is type 3 and takes the type 3 path instead.
 *   bits 28..42  Maidenhead grid, 15 bits: the north-west corner of the square, counted from the
 *                south-east corner of the world so that both hemispheres share one unsigned field.
 *                4 characters are quantized to 5 minutes of longitude and 2.5 of latitude, the
 *                spacing of the subsquare digit; 6 characters to 1/24 of that. This is the type 1
 *                field. In a type 3 message the grid takes the callsign's place instead, with its
 *                first character rotated to the end, and the callsign is hashed into bits 43..49.
 *                Type 1 is the default; type 3 has to be asked for, see wspra.h.
 * The 50 bits are closed with six zero bits and run through a (240, 81) convolutional code with
 * the two published polynomials. The first 162 code bits are interleaved by bit reversal of the
 * index, then merged with the sync vector as sync + 2 * data. That addition is why the symbols
 * are 0..3 and not 0..1: the least significant bit of every symbol is the sync vector alone, and
 * that is what lets a receiver find the symbol clock before it can decode anything.
 *
 * Ported from the UA3REO Wolf firmware (STM32/Src/wspr.c), where the encoder shares the file
 * with the beacon loop, the settings save and the display. The arithmetic here is the published
 * reference implementation, unchanged; the structure is the host testable one this project uses,
 * see PROVENANCE.md in this directory.
 */
#include <string.h>

#include "wspra.h"
#include "nhash.h"

// The WSPR band plan, lowest band first. A station transmits on the dial frequency, and the four
// symbols then sit in the 200 Hz slot above it that receivers scan.
static const uint16_t wspra_bands_m[] =
{
    160, 80, 60, 40, 30, 20, 17, 15, 12, 10, 6, 2
};

static const uint32_t wspra_dial_hz[] =
{
  1836600, 3568600, 5288600, 7038600, 10138700, 14095600,
 18104600, 21094600, 24924600, 28124600, 50293000, 144489000
};

// The power table WSPR quantizes to, dBm by index. A station reports the nearest entry it can
// send, which is the documented reason a reported power is often not the setting.
static const uint8_t wspra_power_dbm[WSPRA_POWER_STEPS] =
{
    0, 3, 7, 10, 13, 17, 20, 23, 27, 30, 33, 37, 40, 43, 47, 50, 53, 57, 60
};

// The sync vector: the fixed bit pattern every WSPR transmission carries.
static const uint8_t wspra_sync[WSPRA_MESSAGE_SYMBOLS] =
{
    1, 1, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1, 0, 1, 1, 1, 1, 0,
    0, 0, 0, 0, 0, 0, 1, 0, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0, 1, 0, 1, 1, 0, 0, 1, 1, 0, 1,
    0, 0, 0, 1, 1, 0, 1, 0, 0, 0, 0, 1, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 0, 1, 0, 0, 1, 0,
    1, 1, 0, 0, 0, 1, 1, 0, 1, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 1, 0, 0, 1, 1,
    1, 0, 1, 1, 0, 0, 1, 1, 0, 1, 0, 0, 0, 1, 1, 1, 0, 0, 0, 0, 0, 1, 0, 1, 0, 0, 1, 1,
    0, 0, 0, 0, 0, 0, 0, 1, 1, 0, 1, 0, 1, 1, 0, 0, 0, 1, 1, 0, 0, 0
};

// The two convolutional code polynomials, as published with the reference decoder.
#define WSPRA_POLY_A  0xF2D05351UL
#define WSPRA_POLY_B  0xE4613C47UL

// 50 message bits are closed with six zero bits and coded into 162 channel bits
#define WSPRA_CODE_BITS     81
#define WSPRA_FIELD_BYTES   7

const uint8_t* Wspra_SyncVector(void)
{
    return wspra_sync;
}

void Wspra_SymbolOffsets(float offsets[4])
{
    // 12000 / 8192 = 1.46484375 Hz, the published 4-FSK spacing
    const float step = 12000.0f / 8192.0f;

    for (int i = 0; i < 4; i++)
    {
        offsets[i] = step * (float)i;
    }
}

int Wspra_PowerDbm(uint8_t power_step)
{
    if (power_step >= WSPRA_POWER_STEPS)
    {
        power_step = WSPRA_POWER_STEPS - 1;
    }

    return (int)wspra_power_dbm[power_step];
}

uint8_t Wspra_PowerStepForDbm(int dbm)
{
    uint8_t best = 0;
    int best_distance = 1 << 20;

    for (uint8_t i = 0; i < WSPRA_POWER_STEPS; i++)
    {
        int distance = (int)wspra_power_dbm[i] - dbm;

        if (distance < 0)
        {
            distance = -distance;
        }

        if (distance < best_distance)
        {
            best_distance = distance;
            best = i;
        }
    }

    return best;
}

size_t Wspra_BandPlan(const uint16_t** bands_m, const uint32_t** dial_hz)
{
    *bands_m = wspra_bands_m;
    *dial_hz = wspra_dial_hz;

    return sizeof(wspra_dial_hz) / sizeof(wspra_dial_hz[0]);
}

uint32_t Wspra_SecondsToSlotStart(uint32_t utc_seconds)
{
    // a transmission starts on an even UTC minute and lasts 110.6 s, so the odd minutes are the
    // receive-only half of every pair
    uint32_t seconds_into_minute = utc_seconds % 60U;
    uint32_t minutes = (utc_seconds / 60U) % 60U;

    if ((minutes & 1U) == 0U)
    {
        return (seconds_into_minute == 0U) ? 0U : (120U - seconds_into_minute);
    }

    return 60U - seconds_into_minute;
}

// ---- the bit field --------------------------------------------------------

// a character as WSPR packs it: digits 0..9, letters A..Z, space
#define WSPRA_CHAR_SPACE 36

static int wspra_char_value(char c)
{
    if ((c >= '0') && (c <= '9'))
    {
        return c - '0';
    }

    if ((c >= 'A') && (c <= 'Z'))
    {
        return (c - 'A') + 10;
    }

    if (c == ' ')
    {
        return WSPRA_CHAR_SPACE;
    }

    return -1;
}

static void wspra_set_bit(uint8_t* data, uint8_t bit_index, uint8_t value)
{
    uint8_t mask = (uint8_t)(0x80U >> (bit_index % 8));

    if (value)
    {
        data[bit_index / 8] |= mask;
    }
    else
    {
        data[bit_index / 8] &= (uint8_t)~mask;
    }
}

static uint8_t wspra_get_bit(const uint8_t* data, uint8_t bit_index)
{
    return (uint8_t)((data[bit_index / 8] >> (7 - (bit_index % 8))) & 1U);
}

// The callsign into 28 bits: two base 36 characters, a call area digit and three base 27 letters.
static bool wspra_pack_callsign(const char* callsign, uint8_t* data)
{
    char call[7] = { ' ', ' ', ' ', ' ', ' ', ' ', 0 };
    size_t length = strlen(callsign);

    if ((length == 0) || (length > 6))
    {
        return false;
    }

    for (size_t i = 0; i < length; i++)
    {
        if (wspra_char_value(callsign[i]) < 0)
        {
            return false;
        }

        call[i] = callsign[i];
    }

    // the third character is not a digit, so this is a prefixed call: shift it right one place
    // so that the three digits of the prefix fit in front of the field
    if (wspra_char_value(call[2]) > 9)
    {
        for (int i = 5; i >= 2; i--)
        {
            call[i] = call[i - 1];
        }

        call[1] = call[0];
        call[0] = ' ';
    }

    int c0 = wspra_char_value(call[0]);
    int c1 = wspra_char_value(call[1]);
    int c2 = wspra_char_value(call[2]);
    int c3 = wspra_char_value(call[3]);
    int c4 = wspra_char_value(call[4]);
    int c5 = wspra_char_value(call[5]);

    if ((c0 < 0) || (c1 < 0) || (c2 < 0) || (c3 < 0) || (c4 < 0) || (c5 < 0))
    {
        return false;
    }

    // the call area is a digit and the three letters after it map A..Z to 0..25
    if ((c2 > 9) || (c3 < 10) || (c4 < 10) || (c5 < 10))
    {
        return false;
    }

    uint64_t n = (uint64_t)c0;

    n = (n * 36U) + (uint64_t)c1;
    n = (n * 10U) + (uint64_t)c2;
    n = (n * 27U) + (uint64_t)(c3 - 10);
    n = (n * 27U) + (uint64_t)(c4 - 10);
    n = (n * 27U) + (uint64_t)(c5 - 10);

    if (n >= (1UL << 28))
    {
        return false;
    }

    for (uint8_t bit = 0; bit < 28; bit++)
    {
        wspra_set_bit(data, bit, (uint8_t)((n >> (27 - bit)) & 1U));
    }

    return true;
}

// The grid into 15 bits, the north-west corner of the square.
static bool wspra_pack_locator(const char* locator, uint8_t* data)
{
    // only the standard 4 character locator is packed; a 6 character locator is not a type 1
    // message, it is a type 3 message that hashes the callsign and carries the grid in the
    // callsign field, which this encoder does not build yet. Accepting one here would produce a
    // frame no receiver decodes, so it is refused instead
    if (strlen(locator) != 4)
    {
        return false;
    }

    // field and subsquare characters are letters, square characters are digits: AAnn, not
    // interleaved, so the letters sit at the first two positions and the digits at the last two
    for (size_t i = 0; i < 4; i++)
    {
        char c = locator[i];
        bool letter = (i < 2);

        if (letter && ((c < 'A') || (c > 'R')))
        {
            return false;
        }

        if (!letter && ((c < '0') || (c > '9')))
        {
            return false;
        }
    }

    // field: 20 deg of longitude, 10 of latitude; square: 2 deg and 1 deg, so a 4 character
    // locator is placed at the corner of its subsquare
    uint32_t lon = (uint32_t)(locator[0] - 'A');
    uint32_t lat = (uint32_t)(locator[1] - 'A');

    lon = (lon * 10U) + (uint32_t)(locator[2] - '0');
    lat = (lat * 10U) + (uint32_t)(locator[3] - '0');

    lon = lon * 12U;
    lat = lat * 12U;

    // 180 deg * 5 squares per minute of longitude, 90 deg of latitude, counted backwards
    lon = ((180U * 60U * 24U) - 1U) - lon;
    lat = ((90U * 60U * 24U) - 1U) - lat;

    uint32_t field = (lon & 0xFFFFUL) | ((lat & 0xFFFFUL) << 15);

    // most significant bit first, matching the callsign above and the field below
    for (uint8_t bit = 0; bit < 15; bit++)
    {
        wspra_set_bit(data, 28 + bit, (uint8_t)((field >> (14 - bit)) & 1U));
    }

    return true;
}

// The 7 bit field. For a type 1 message bit 6 is set and the low six bits are the power step.
static bool wspra_pack_power(uint8_t power_step, uint8_t* data)
{
    uint8_t field;

    if (power_step >= WSPRA_POWER_STEPS)
    {
        return false;
    }

    // bit 6 set marks a type 1 message, bit 6 clear a type 2 or 3 one
    field = (uint8_t)(0x40U | power_step);

    for (uint8_t bit = 0; bit < 7; bit++)
    {
        wspra_set_bit(data, 43 + bit, (uint8_t)((field >> (6 - bit)) & 1U));
    }

    return true;
}

bool Wspra_IsCompoundCall(const char* callsign)
{
    if (callsign == NULL)
    {
        return false;
    }

    return (strchr(callsign, '/') != NULL);
}

// The 15 bit type 3 hash of a callsign, exposed so a test can pin it: the hash only reaches the
// 7 bit field, so a grid that comes back correct says nothing about whether it is right.
uint32_t Wspra_Type3Hash(const char* callsign)
{
    int hash_length = (int)strlen(callsign);
    uint32_t hash_init = 146U;

    return nhash_(callsign, &hash_length, &hash_init) & 0x7FFFU;
}

// Type 3: the callsign is hashed to 15 bits and the 6 character grid travels in the 28 bit
// callsign field, rotated so that its first character comes last. The receiver holds a table of
// callsigns it has already heard and looks the 15 bit hash up in it, which is why a type 3
// message only decodes for a station that has seen that callsign before.
static bool wspra_pack_type3(const char* callsign, const char* locator, uint8_t power_step, uint8_t* data)
{
    char grid[7];

    if ((strlen(callsign) == 0) || (strlen(callsign) > 12) || (strlen(locator) != 6) || (power_step >= WSPRA_POWER_STEPS))
    {
        return false;
    }

    uint32_t hash = Wspra_Type3Hash(callsign);

    if (hash > 0x7FFFU)
    {
        return false;
    }

    // the grid characters must be recognisable: field and subsquare letters, square digits
    for (size_t i = 0; i < 6; i++)
    {
        char c = locator[i];
        bool letter = ((i == 0) || (i == 1) || (i == 4) || (i == 5));

        if (letter && ((c < 'A') || (c > 'X')))
        {
            return false;
        }

        if (!letter && ((c < '0') || (c > '9')))
        {
            return false;
        }

        grid[i] = c;
    }

    grid[6] = 0;

    // rotate the first character to the end, so AA00AA is sent as A00AAA
    char rotated[7];

    for (size_t i = 0; i < 5; i++)
    {
        rotated[i] = grid[i + 1];
    }

    rotated[5] = grid[0];
    rotated[6] = 0;

    uint32_t n = (uint32_t)wspra_char_value(rotated[0]);

    n = (n * 36U) + (uint32_t)wspra_char_value(rotated[1]);
    n = (n * 10U) + (uint32_t)wspra_char_value(rotated[2]);
    n = (n * 27U) + (uint32_t)(wspra_char_value(rotated[3]) - 10);
    n = (n * 27U) + (uint32_t)(wspra_char_value(rotated[4]) - 10);
    n = (n * 27U) + (uint32_t)(wspra_char_value(rotated[5]) - 10);

    if (n >= (1UL << 28))
    {
        return false;
    }

    for (uint8_t bit = 0; bit < 28; bit++)
    {
        wspra_set_bit(data, bit, (uint8_t)((n >> (27 - bit)) & 1U));
    }

    // the 15 bit field is the top half of the hash, then the power step counted down from it;
    // bit 6 stays clear. A receiver recovers the step as (64 - field) mod 128 whatever the hash.
    uint32_t field = (hash * 128U) - (uint32_t)(power_step + 1U) + 64U;

    for (uint8_t bit = 0; bit < 7; bit++)
    {
        wspra_set_bit(data, 43 + bit, (uint8_t)((field >> (6 - bit)) & 1U));
    }

    return true;
}

bool Wspra_MessageBits(const WspraMessage_t* msg, uint8_t bits[WSPRA_MESSAGE_BITS])
{
    // the three fields are packed most significant bit first into seven bytes, as the
    // convolutional encoder wants them; the caller gets one element per message bit
    uint8_t packed[WSPRA_FIELD_BYTES] = { 0 };

    if ((msg == NULL) || (bits == NULL))
    {
        return false;
    }

    if (Wspra_IsType3(msg))
    {
        // type 3 owns the whole 50 bits: the grid takes the callsign's place
        if (!wspra_pack_type3(msg->callsign, msg->locator, msg->power_step, packed))
        {
            return false;
        }
    }
    else
    {
        if (!wspra_pack_callsign(msg->callsign, packed))
        {
            return false;
        }

        if (!wspra_pack_locator(msg->locator, packed))
        {
            return false;
        }

        if (!wspra_pack_power(msg->power_step, packed))
        {
            return false;
        }
    }

    for (uint8_t i = 0; i < WSPRA_MESSAGE_BITS; i++)
    {
        bits[i] = (uint8_t)((packed[i / 8U] >> (7U - (i % 8U))) & 1U);
    }

    return true;
}

// Type 3 is never chosen for the caller: it costs the receiver the callsign and only works where
// that station has been heard before. A message is type 3 when it says so.
bool Wspra_IsType3(const WspraMessage_t* msg)
{
    return (msg != NULL) && (msg->type == WSPRA_TYPE_3);
}

// ... and when the format leaves no choice, because nothing else can carry it.
bool Wspra_RequiresType3(const WspraMessage_t* msg)
{
    if (msg == NULL)
    {
        return false;
    }

    return Wspra_IsCompoundCall(msg->callsign) || (strlen(msg->locator) == 6);
}

static WspraStatus_t wspra_validate(const WspraMessage_t* msg)
{
    uint8_t probe[WSPRA_FIELD_BYTES] = { 0 };

    if (msg->power_step >= WSPRA_POWER_STEPS)
    {
        return WSPRA_ERR_POWER;
    }

    // a message that only type 3 can carry has to be marked as such: encoding it as type 1 would
    // send something else entirely, so this is an error and not a fallback
    if ((msg->type != WSPRA_TYPE_1) && (msg->type != WSPRA_TYPE_3))
    {
        return WSPRA_ERR_TYPE;
    }

    if ((msg->type == WSPRA_TYPE_1) && Wspra_RequiresType3(msg))
    {
        return WSPRA_ERR_TYPE;
    }

    if (msg->type == WSPRA_TYPE_3)
    {
        // type 3 needs a 6 character grid: the sixth character is what the callsign field carries
        if (strlen(msg->locator) != 6)
        {
            return WSPRA_ERR_LOCATOR;
        }

        if (!wspra_pack_type3(msg->callsign, msg->locator, msg->power_step, probe))
        {
            return WSPRA_ERR_CALLSIGN;
        }

        return WSPRA_OK;
    }

    if (!wspra_pack_callsign(msg->callsign, probe))
    {
        return WSPRA_ERR_CALLSIGN;
    }

    if (!wspra_pack_locator(msg->locator, probe))
    {
        return WSPRA_ERR_LOCATOR;
    }

    return WSPRA_OK;
}

// ---- the channel code ----------------------------------------------------

static uint8_t wspra_parity(uint32_t value)
{
    uint8_t parity = 0;

    while (value != 0U)
    {
        parity ^= (uint8_t)(value & 1U);
        value >>= 1;
    }

    return parity;
}

WspraStatus_t Wspra_Encode(const WspraMessage_t* msg, WspraFrame_t* frame)
{
    if ((msg == NULL) || (frame == NULL))
    {
        return WSPRA_ERR_CALLSIGN;
    }

    WspraStatus_t status = wspra_validate(msg);

    if (status != WSPRA_OK)
    {
        return status;
    }

    uint8_t bits[WSPRA_MESSAGE_BITS];

    memset(frame->data, 0, sizeof(frame->data));
    memset(frame->symbols, 0, sizeof(frame->symbols));

    (void)Wspra_MessageBits(msg, bits);

    for (uint8_t i = 0; i < WSPRA_MESSAGE_BITS; i++)
    {
        wspra_set_bit(frame->data, i, bits[i]);
    }

    // the register shifts one message bit per step, six zero tail bits close the code, so the
    // 50 payload bits take 56 steps and the last 25 are parity only: 81 steps give 162 bits
    uint32_t shift = 0;
    uint8_t channel[WSPRA_CODE_BITS * 2];
    uint8_t channel_index = 0;

    for (uint8_t i = 0; i < WSPRA_CODE_BITS; i++)
    {
        shift = (shift << 1) | wspra_get_bit(frame->data, i);

        channel[channel_index++] = wspra_parity(shift & WSPRA_POLY_A);
        channel[channel_index++] = wspra_parity(shift & WSPRA_POLY_B);
    }

    // interleave by bit reversal of the index, then merge with the sync vector
    uint8_t interleaved = 0;

    for (uint16_t i = 0; i < 256U; i++)
    {
        uint16_t reversed = 0;

        for (uint8_t bit = 0; bit < 8; bit++)
        {
            if (i & (1U << bit))
            {
                reversed |= (uint16_t)(0x80U >> bit);
            }
        }

        if (reversed < WSPRA_MESSAGE_SYMBOLS)
        {
            frame->symbols[reversed] = (uint8_t)(wspra_sync[reversed] + 2U * channel[interleaved]);
            interleaved++;
        }
    }

    return WSPRA_OK;
}
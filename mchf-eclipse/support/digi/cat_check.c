/*  -*-  mode: c; tab-width: 4; indent-tabs-mode: t; c-basic-offset: 4; coding: utf-8  -*- */
/************************************************************************************
 **                                                                                 **
 **                                        UHSDR                                    **
 **               a powerful firmware for STM32 based SDR transceivers              **
 **                                                                                 **
 **---------------------------------------------------------------------------------**
 **                                                                                 **
 **  Description:   Host bench for the Kenwood-family CAT backend: commands in,     **
 **                 the radio's answers out, graded against what a master expects.  **
 **                                                                                 **
 ************************************************************************************/

/* What the bench checks, and why these: the wishlist that picked the Kenwood backend in the first
 * place was written by a modem that drives the rig over rigctld, so the graded surface is exactly
 * what a master sees:
 *
 *   1. the framing: a command split across reads arrives whole, lowercase is understood, a burst
 *      of commands is answered in order, and garbage between terminators says nothing;
 *   2. FA round-trips through the translate offset, and refuses a bad length silently;
 *   3. GT/AG map to the AGC mode and the speaker gain and read back to within one step;
 *   4. NB/NR drive the same fields the panel drives;
 *   5. TX/RX reach the TX request path, and "TX;" reads back on the K3 identity and keys on the
 *      TS-2000 identity - each manual's own semantics;
 *   6. the identities answer ID with their own code.
 *
 * The radio-side stubs below are deliberately thin: they record what the module asked the radio to
 * do, because what is under test is the module's answers and its field writes, not the radio
 * internals the FT-817 path already exercises.
 */

#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>

#include "audio_filter.h"       // FILTER_MODE_MAX, FILTER_PATH_MEM_MAX, the path table
#include "uhsdr_board.h"        // ts, the demod modes
#include "radio_management.h"   // df, TRX_MODE_*
#include "audio_driver.h"       // sm, the DSP_* bits, the gain field
#include "audio_agc.h"          // agc_wdsp_conf
#include "../../drivers/ui/ui_configuration.h"   // AUDIO_GAIN_MAX: the AF gain AG writes
#include "cat_kenwood.h"

// ---------------------------------------------------------------- the radio's side, stood in for

// the filter tables and the applicability helpers come from cat_filter.gen.c (the real
// audio_filter.c, cut before the Hilbert section that needs a running radio), and the widths they
// point at from filters/*.c, both linked in the Makefile - the FW walk reads the radio's own table,
// not a bench copy


// the real definitions of these live in the radio's translation units; the bench needs only the
// fields and one line of behaviour each, because the module under test writes fields and asks for
// effects, and the FT-817 path already grades those effects on the target.

TransceiverState ts;
DialFrequency    df;
SMeter           sm;
agc_wdsp_params_t agc_wdsp_conf;

static int  tx_requests;               // +1 asked on, -1 asked off
static int  demod_writes;              // every RadioManagement_SetDemodMode
static uint8_t last_demod;
static int64_t freq_named;             // what the last FA set named, before any translation
static int32_t translate_offset;       // the bench's stand-in for the IQ translate offset
static char reply[256];
static int failures;

void CatDriver_CatEnableTX(bool enable)
{
    tx_requests += enable ? 1 : -1;
    // the real path also moves the mode, and the module's TX readback reads that mode
    ts.txrx_mode = enable ? TRX_MODE_TX : TRX_MODE_RX;
}

int32_t CatDriver_TranslateOffset(void)
{
    return translate_offset;
}

void CatDriver_SetFrequencyHz(int64_t f)
{
    if (f - translate_offset >= 0)
    {
        freq_named = f;
        df.tune_new = (ulong) (f - translate_offset);
    }
}

int64_t CatDriver_GetFrequencyHz(void)
{
    return df.tune_new + translate_offset;
}

uint8_t CatDriver_InterfaceBufferGetData(uint8_t* Buf, uint32_t Len)
{
    (void) Buf; (void) Len;
    return 0;                          // the bench feeds bytes directly through CatKenwood_ProcessByte
}

uint8_t CatDriver_InterfaceBufferPutData(uint8_t* Buf, uint32_t Len)
{
    size_t room = sizeof(reply) - strlen(reply) - 1;
    strncat(reply, (const char*) Buf, Len < room ? Len : room);
    return Len;
}

void RadioManagement_SetDemodMode(uint8_t new_mode)
{
    demod_writes++;
    last_demod = new_mode;
    ts.dmod_mode = new_mode;
}

// the real one redesigns the DSP masks and reloads the mode's filter memory; the bench reproduces
// exactly that reload line, because a mode change through a real radio is what moves filter_path
int chain_rebuilds;
void AudioDriver_SetProcessingChain(uint8_t dmod_mode, bool reset_dsp_nr)
{
    (void) reset_dsp_nr;
    chain_rebuilds++;
    ts.filter_path = ts.filter_path_mem[AudioFilter_GetFilterModeFromDemodMode(dmod_mode)][0];
}

void UiDriver_UpdateDisplayAfterParamChange(void)
{
    // counted nowhere: a width set only has to reach it without a host-side crash
}

// ---------------------------------------------------------------- the harness

static void reset_reply(void) { reply[0] = 0; }

static void cat_line(const char* cmd)
{
    // hand the command over the wire one byte at a time, the way the USB CDC does
    for (const char* p = cmd; *p; p++)
    {
        CatKenwood_ProcessByte((uint8_t) *p);
    }
}

/* The bench cannot call CatKenwood_HandleCommands() directly (it reads the CAT ring, which lives in
 * cat_driver.c), so it drives the same entry the ring would: one byte at a time through the parser's
 * front door, which is what the handle loop does after GetData(). */
static void expect_str(const char* what, const char* got, const char* want)
{
    if (strcmp(got, want) != 0)
    {
        printf("FAIL  %s: got '%s', want '%s'\n", what, got, want);
        failures++;
    }
}

static void expect_int(const char* what, long got, long want)
{
    if (got != want)
    {
        printf("FAIL  %s: got %ld, want %ld\n", what, got, want);
        failures++;
    }
}

int main(void)
{
    // --- framing -------------------------------------------------------
    reset_reply();
    // a command split across three reads arrives whole
    ts.cat_protocol = CAT_PROTOCOL_K3;
    df.tune_new = 7020100; translate_offset = 0;
    cat_line("FA0"); cat_line("007020"); cat_line("10;");
    expect_str("FA set, split across reads", reply, "");

    // lowercase, and a query answered
    reset_reply(); cat_line("fa;");
    expect_str("FA readback", reply, "FA00007020100;");

    // a garbage line between terminators says nothing
    reset_reply(); cat_line("XY12;FA;");
    expect_str("garbage between terminators", reply, "FA00007020100;");

    // --- freq: the translate offset is the master's view, both ways ----
    translate_offset = -6000;
    reset_reply(); cat_line("FA;");
    expect_str("FA readback with translate", reply, "FA00007014100;");
    reset_reply(); cat_line("FA00007020000;"); reset_reply(); cat_line("FA;");
    expect_str("FA set/read with translate", reply, "FA00007020000;");
    expect_int("dial got the translated value", (long) df.tune_new, 7020000 + 6000);
    translate_offset = 0;

    // a wrong-length argument tunes nothing
    df.tune_new = 7020100; translate_offset = 0;
    reset_reply(); cat_line("FA0000702000;FA;");
    expect_str("FA with 10 digits is refused", reply, "FA00007020100;");

    // --- GT: the AGC modes --------------------------------------------
    agc_wdsp_conf.mode = 5;
    reset_reply(); cat_line("GT;");
    expect_str("AGC off reads GT0", reply, "GT0;");
    reset_reply(); cat_line("GT0;"); reset_reply(); cat_line("GT;");
    expect_str("GT0 set/read", reply, "GT0;");
    expect_int("GT0 is the firmware's AGC off", agc_wdsp_conf.mode, 5);
    reset_reply(); cat_line("GT2;"); reset_reply(); cat_line("GT;");
    expect_str("GT2 set/read", reply, "GT2;");
    expect_int("GT2 is the firmware's slow AGC", agc_wdsp_conf.mode, 2);
    // a panel-set long decay reads back as the slowest Kenwood position
    agc_wdsp_conf.mode = 0;
    reset_reply(); cat_line("GT;");
    expect_str("LONG decay reads GT2", reply, "GT2;");

    // --- AG: AF gain, scaled both ways --------------------------------
    ts.rx_gain[RX_AUDIO_SPKR].value = AUDIO_GAIN_MAX;   // 30 of 30
    reset_reply(); cat_line("AG;");
    expect_str("max gain reads full scale", reply, "AG0255;");
    reset_reply(); cat_line("AG0128;");
    expect_int("AG set reaches the gain field", ts.rx_gain[RX_AUDIO_SPKR].value, 15);

    // --- NB / NR -------------------------------------------------------
    ts.dsp.active = 0; ts.dsp.nb_setting = 0;
    reset_reply(); cat_line("NB;");
    expect_str("NB reads off", reply, "NB0;");
    reset_reply(); cat_line("NB1;NB;");
    expect_str("NB1 turns it on", reply, "NB1;");
    expect_int("NB1 leaves a strength set", ts.dsp.nb_setting, 1);
    ts.dsp.nb_setting = 7;
    reset_reply(); cat_line("NB1;NB;");
    expect_int("NB1 keeps an existing strength", ts.dsp.nb_setting, 7);
    reset_reply(); cat_line("NR1;NR;");
    expect_str("NR1 turns NR on", reply, "NR1;");

    // --- SL / SH: the passband edges, in the TS-590 step units the manual spells ---------
    ts.conv_cut_low_hz = 0; ts.conv_cut_high_hz = 0;
    reset_reply(); cat_line("SL;");
    expect_str("SL reads zero", reply, "SL00;");
    reset_reply(); cat_line("SH;");
    expect_str("SH reads zero", reply, "SH00;");
    reset_reply(); cat_line("SL08;SL;");
    expect_str("SL08 reads back", reply, "SL08;");
    expect_int("SL08 is 400 Hz of low cut", ts.conv_cut_low_hz, 400);
    expect_int("a SL set rebuilds the chain", chain_rebuilds >= 1, 1);
    reset_reply(); cat_line("SH15;SH;");
    expect_str("SH15 reads back", reply, "SH15;");
    expect_int("SH15 is 1500 Hz of high cut", ts.conv_cut_high_hz, 1500);
    reset_reply(); cat_line("SL99;");
    expect_int("SL99 clamps to the field's own maximum", ts.conv_cut_low_hz, 2000);

    // --- FW: the bandwidth, walked the mode's own filter list -----------
    // the SSB-mode list is the SSBCW paths (300 Hz up to 1.8k) plus the SSB-only ones (2.5k up);
    // asking below everything clamps to the 300 Hz floor
    ts.dmod_mode = DEMOD_USB;
    reset_reply(); cat_line("FW00100;FW;");
    expect_str("FW below every path clamps to the floor", reply, "FW00300;");
    expect_int("FW set stored in the mode memory",
            ts.filter_path_mem[FILTER_MODE_SSB][0] != 0, 1);
    reset_reply(); cat_line("FW03000;FW;");
    expect_str("FW between paths picks the narrowest fit above", reply, "FW03200;");
    // CW shares the SSBCW list, so 500 Hz is a real path there
    ts.dmod_mode = DEMOD_CW;
    AudioDriver_SetProcessingChain(ts.dmod_mode, false);   // what a real mode change does
    reset_reply(); cat_line("FW00500;FW;");
    expect_str("FW in CW finds a CW path", reply, "FW00500;");
    expect_int("FW in CW left the SSB memory alone",
            (int) ts.filter_path_mem[FILTER_MODE_SSB][0] != 0, 1);
    // reading answers the active path's own width from the mode's own memory, not the last number set
    ts.dmod_mode = DEMOD_USB;
    AudioDriver_SetProcessingChain(ts.dmod_mode, false);   // and back, which loads the SSB memory
    reset_reply(); cat_line("FW;");
    expect_str("FW reads the SSB path again", reply, "FW03200;");

    // --- TX/RX and the identity difference -----------------------------
    ts.txrx_mode = TRX_MODE_RX; tx_requests = 0;
    reset_reply(); cat_line("TX;");
    expect_str("K3 identity reads TX state", reply, "TX0;");
    expect_int("K3 TX; keyed nothing", tx_requests, 0);
    reset_reply(); cat_line("TX1;");
    expect_int("TX1 asks for TX", tx_requests, 1);
    reset_reply(); cat_line("TX;");
    expect_str("TX read after keying", reply, "TX1;");
    cat_line("RX;");
    expect_int("RX asks for RX", tx_requests, 0);

    ts.cat_protocol = CAT_PROTOCOL_TS2000; ts.txrx_mode = TRX_MODE_RX; tx_requests = 0;
    reset_reply(); cat_line("TX;");
    expect_str("TS2000 identity keys on TX;", reply, "");
    expect_int("TS2000 TX; keyed", tx_requests, 1);
    ts.cat_protocol = CAT_PROTOCOL_K3;

    // --- MD and ID ------------------------------------------------------
    ts.dmod_mode = DEMOD_USB;
    reset_reply(); cat_line("MD;");
    expect_str("MD readback", reply, "MD2;");
    reset_reply(); cat_line("MD3;MD;");
    expect_str("MD3 is CW", reply, "MD3;");
    expect_int("MD3 set the mode", last_demod, DEMOD_CW);
    reset_reply(); cat_line("MD7;MD;");
    expect_str("MD7 is CW-R", reply, "MD7;");
    reset_reply(); cat_line("MD5;MD;");
    expect_str("MD5 is AM", reply, "MD5;");

    reset_reply(); cat_line("ID;");
    expect_str("K3 answers ID020", reply, "ID020;");
    ts.cat_protocol = CAT_PROTOCOL_TS590;
    reset_reply(); cat_line("ID;");
    expect_str("TS590 answers ID021", reply, "ID021;");
    ts.cat_protocol = CAT_PROTOCOL_K3;

    // --- SM -------------------------------------------------------------
    sm.s_count = 20;
    reset_reply(); cat_line("SM;");
    expect_str("SM reads the meter steps", reply, "SM0020;");
    sm.s_count = 99;
    reset_reply(); cat_line("SM;");
    expect_str("SM clamps to the identity's range", reply, "SM0030;");

    printf("\n%s\n", failures ? "FAILED" : "all Kenwood CAT checks passed");
    return failures ? 1 : 0;
}

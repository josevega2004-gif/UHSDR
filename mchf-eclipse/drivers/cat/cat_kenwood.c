/*  -*-  mode: c; tab-width: 4; indent-tabs-mode: t; c-basic-offset: 4; coding: utf-8  -*- */
/************************************************************************************
 **                                                                                 **
 **                                        UHSDR                                    **
 **               a powerful firmware for STM32 based SDR transceivers              **
 **                                                                                 **
 **---------------------------------------------------------------------------------**
 **                                                                                 **
 **  Description:   Kenwood-family ASCII CAT backend (TS-2000 / TS-590 / K3 command **
 **                 subsets over one framing parser).                               **
 **  Licence:       GNU GPLv3                                                       **
 **                                                                                 **
 ************************************************************************************/

/*  The GT mapping, honestly: the WDSP AGC has six decay time constants and Kenwood has three
 *  positions, so the map cannot be an isomorphism.  OFF (mode 5) answers GT0, FAST (mode 4, 50 ms)
 *  answers GT1, and every slower decay - including the two LONG modes and MED - answers GT2, the
 *  slowest position a Kenwood has.  Setting walks the same three points: GT0 takes the radio to the
 *  AGC-off mode the modern firmware has had all along, GT1 to FAST, GT2 to SLOW.  A long-decay mode
 *  set from the panel reads back as GT2 and comes back as SLOW if the master writes it through -
 *  one step of aliasing, chosen over inventing a fourth position no master knows how to ask for.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "uhsdr_board.h"
#include "radio_management.h"
#include "audio_driver.h"
#include "audio_agc.h"
#include "ui_configuration.h"      // AUDIO_GAIN_MAX: the AF gain AG writes lives in the config's gran
#include "audio_filter.h"          // the filter path table FW walks and reads
#include "ui_driver.h"            // UiDriver_UpdateDisplayAfterParamChange: a width set redraws the
                                   // filter box the same way the knob's turn does
#include "cat_driver.h"
#include "cat_kenwood.h"

// longest command this parser accepts: the longest here is FA plus 11 digits, and half of that is
// headroom for a master that pads
#define KENWOOD_MAX_CMD     24

// the S-meter ranges the identities report: the TS-2000 exposes eight steps, the TS-590 and the K3
// thirty.  sm.s_count runs 0..S_Meter_Cal_Size-1 (32) in ui_driver.c, so the wider range fits.
#define KENWOOD_SM_MAX_TS2000   8
#define KENWOOD_SM_MAX_WIDE     30

typedef struct
{
    char    buf[KENWOOD_MAX_CMD];
    uint8_t len;                        // bytes buffered, 0 when idle
} KenwoodParser_t;

static KenwoodParser_t kenwood;

bool CatKenwood_IsActive(void)
{
    return ts.cat_protocol != CAT_PROTOCOL_FT817;
}

// ------------------------------------------------------------------ the wire

static void kenwood_reply(const char* resp)
{
    CatDriver_InterfaceBufferPutData((uint8_t*) resp, strlen(resp));
}

// ------------------------------------------------------------------ the shared radio state

// Kenwood FA carries 11 digits of Hz; the radio's dial is what the FT-817 backend already translates
// through CatDriver_TranslateOffset(), so both backends answer with the frequency they were given.
static void kenwood_set_frequency(const char* arg)
{
    if (strlen(arg) != 11)
    {
        return;                         // not a frequency this protocol defines: no tune, no reply
    }
    int64_t f = 0;
    for (int i = 0; i < 11; i++)
    {
        if (arg[i] < '0' || arg[i] > '9')
        {
            return;                     // same rule as the FT-817 path: never tune on bad digits
        }
        f = f * 10 + (arg[i] - '0');
    }
    CatDriver_SetFrequencyHz(f);
}

static void kenwood_read_frequency(void)
{
    char resp[16];
    const int64_t f = CatDriver_GetFrequencyHz();
    snprintf(resp, sizeof(resp), "FA%011lld;", (long long) f);
    kenwood_reply(resp);
}

// K3 numbering: 1 LSB, 2 USB, 3 CW, 4 FM, 5 AM, 6 DATA, 7 CW-rev, 9 FSK-rev.  The TS-590 and the
// TS-2000 differ from it only in naming 6 (DATA there, FSK here), which this maps the same way: the
// radio's digital mode receiver, reached through the same DEMOD_DIGI the panel selects.
static void kenwood_set_mode(const char* arg)
{
    if (strlen(arg) != 1)
    {
        return;
    }
    uint8_t new_mode = DEMOD_USB;
    bool known = true;
    switch (arg[0])
    {
    case '1': new_mode = DEMOD_LSB; break;
    case '2': new_mode = DEMOD_USB; break;
    case '3': ts.cw_lsb = false; new_mode = DEMOD_CW; break;
    case '4': new_mode = DEMOD_FM; break;
    case '5': new_mode = DEMOD_AM; break;
    case '6': new_mode = DEMOD_DIGI; break;
    case '7': ts.cw_lsb = true; new_mode = DEMOD_CW; break;
    default:  known = false; break;     // FSK-R and anything else: keep the mode, send nothing
    }
    if (known && new_mode != ts.dmod_mode)
    {
        if (ts.flags1 & FLAGS1_CAT_IN_SANDBOX)
        {
            ts.cat_band_index = ts.band->band_mode;
        }
        RadioManagement_SetDemodMode(new_mode);
    }
}

static void kenwood_read_mode(void)
{
    char resp[8];
    uint8_t md;
    switch (ts.dmod_mode)
    {
    case DEMOD_LSB:  md = 1; break;
    case DEMOD_USB:  md = 2; break;
    case DEMOD_CW:   md = ts.cw_lsb ? 7 : 3; break;
    case DEMOD_FM:   md = 4; break;
    case DEMOD_AM:   md = 5; break;
    case DEMOD_DIGI: md = 6; break;
    default:         md = 2; break;
    }
    snprintf(resp, sizeof(resp), "MD%01u;", md);
    kenwood_reply(resp);
}

static const char* kenwood_gt_from_agc_mode(void)
{
    switch (agc_wdsp_conf.mode)
    {
    case 5:  return "GT0;";             // AGC OFF
    case 4:  return "GT1;";             // FAST, 50 ms
    default: return "GT2;";             // everything slower is the slowest Kenwood position
    }
}

static void kenwood_set_gt(const char* arg)
{
    if (strlen(arg) != 1)
    {
        return;
    }
    switch (arg[0])
    {
    case '0': agc_wdsp_conf.mode = 5; break;
    case '1': agc_wdsp_conf.mode = 4; break;
    case '2': agc_wdsp_conf.mode = 2; break;
    default: break;                     // a digit Kenwood does not define: no change, no reply
    }
}

// the panel's noise blanker needs a strength as well as the enable bit; a master that has only ON
// gets the lowest strength, and one that has OFF gets silence from the blanker either way.
static void kenwood_set_nb(const char* arg)
{
    if (strlen(arg) != 1)
    {
        return;
    }
    if (arg[0] == '0')
    {
        ts.dsp.nb_setting = 0;
    }
    else
    {
        ts.dsp.active |= DSP_NB_ENABLE;
        if (ts.dsp.nb_setting == 0)
        {
            ts.dsp.nb_setting = 1;
        }
    }
}

static void kenwood_read_nb(void)
{
    // the same field test is_dsp_nb_active() in ui_driver.c makes, read here at the source: the CAT
    // driver has no call into the UI driver just to know what its own wire answered
    kenwood_reply(((ts.dsp.active & DSP_NB_ENABLE) && ts.dsp.nb_setting > 0) ? "NB1;" : "NB0;");
}

static void kenwood_set_nr(const char* arg)
{
    if (strlen(arg) != 1)
    {
        return;
    }
    if (arg[0] == '0')
    {
        ts.dsp.active &= ~DSP_NR_ENABLE;
    }
    else
    {
        ts.dsp.active |= DSP_NR_ENABLE;
    }
}

// SL/SH, the DSP filter's passband edges, as the TS-590 family spells them: a two digit value in
// fixed steps - SL is low cut in 50 Hz steps (0 to 2000 Hz), SH high cut in 100 Hz steps (0 to
// 3000 Hz) - written straight into the same stored values the menu trims from.  The chain picks
// them up on the next pass through AudioDriver_SetProcessingChain().  In AM and SAM the low cut
// is stored but not applied: the carrier at DC is the envelope's information.
static void kenwood_set_cut(const char* arg, bool high)
{
    long v = atoi(arg);
    if (high)
    {
        v = (v * 100 > 3000) ? 30 : v;      // the field clamps on a config load, not on a CAT write
        ts.conv_cut_high_hz = (uint16_t) (v * 100);
    }
    else
    {
        v = (v * 50 > 2000) ? 40 : v;
        ts.conv_cut_low_hz = (uint16_t) (v * 50);
    }
    // the band is rebuilt now, the same pass a filter change gets, so the cut is heard immediately
    AudioDriver_SetProcessingChain(ts.dmod_mode, false);
    UiDriver_UpdateDisplayAfterParamChange();
}

static void kenwood_read_cut(bool high)
{
    char resp[10];
    if (high)
    {
        snprintf(resp, sizeof(resp), "SH%02ld;", (long)(ts.conv_cut_high_hz / 100));
    }
    else
    {
        snprintf(resp, sizeof(resp), "SL%02ld;", (long)(ts.conv_cut_low_hz / 50));
    }
    kenwood_reply(resp);
}

static void kenwood_read_nr(void)
{
    kenwood_reply((ts.dsp.active & DSP_NR_ENABLE) ? "NR1;" : "NR0;");
}

// The receiver bandwidth, in Hz.  Kenwood masters treat FW as a number they can set and read back,
// not a position in a list, so the honest mapping keeps the number: the filter paths the current
// mode actually offers (the same list the panel's filter knob walks) are searched for the narrowest
// path at or above the asked width, then the widest one below it - a width the radio has no path
// for clamps to the nearest one it has rather than silently choosing something unrelated.  Reading
// answers the active path's own width from the filter table, not a rounded copy of what was set.
static void kenwood_set_fw(const char* arg)
{
    if (strlen(arg) < 2)
    {
        return;                          // one digit is not a bandwidth this protocol defines
    }
    const uint32_t want = (uint32_t) atoi(arg);
    const uint16_t filter_mode = AudioFilter_GetFilterModeFromDemodMode(ts.dmod_mode);

    // the applicable paths of this mode, narrowest to widest, exactly as the filter table orders them
    int best = -1;
    int best_up = -1;
    for (uint8_t p = 0; p < AUDIO_FILTER_PATH_NUM; p++)
    {
        if (!AudioFilter_IsApplicableFilterPath(PATH_ALL_APPLICABLE, filter_mode, p))
        {
            continue;
        }
        const uint16_t w = FilterInfo[FilterPathInfo[p].id].width;
        if (w >= want && (best_up < 0 || w < FilterInfo[FilterPathInfo[best_up].id].width))
        {
            best_up = p;                 // narrowest path at or above the ask
        }
        if (w < want && (best < 0 || w > FilterInfo[FilterPathInfo[best].id].width))
        {
            best = p;                    // widest path below the ask
        }
    }
    int pick = (best_up >= 0) ? best_up : best;
    if (pick < 0)
    {
        return;                          // mode offers no path at all: say nothing, keep the current one
    }

    // store in the mode's memory and rebuild the chain, the two things the panel's knob does around
    // its own NextApplicableFilterPath call; skipping the memory write would make the panel's
    // "last used" disagree with what CAT just picked
    ts.filter_path_mem[filter_mode][0] = (uint8_t) pick;
    ts.filter_path = (uint8_t) pick;
    AudioDriver_SetProcessingChain(ts.dmod_mode, false);
    UiDriver_UpdateDisplayAfterParamChange();   // the filter box, the same redraw the knob's turn gets
}

static void kenwood_read_fw(void)
{
    char resp[12];
    snprintf(resp, sizeof(resp), "FW%05u;",
            (unsigned) FilterInfo[FilterPathInfo[ts.filter_path].id].width);
    kenwood_reply(resp);
}

static void kenwood_read_sm(void)
{
    char resp[12];
    const uint32_t smax = (ts.cat_protocol == CAT_PROTOCOL_TS2000)
                        ? KENWOOD_SM_MAX_TS2000 : KENWOOD_SM_MAX_WIDE;
    uint32_t val = sm.s_count;
    if (val > smax)
    {
        val = smax;
    }
    snprintf(resp, sizeof(resp), "SM%04lu;", (unsigned long) val);
    kenwood_reply(resp);
}

// AF gain: the firmware's speaker gain is 0..AUDIO_GAIN_MAX (30), Kenwood's AG is four digits of
// 0..255.  Both directions scale, so a master that sets a level and reads it back is within one
// step of what it wrote - the property the ±90 Hz dial rule needs from FA, applied to gain.
static void kenwood_set_ag(const char* arg)
{
    if (strlen(arg) != 4)
    {
        return;
    }
    uint32_t ag = 0;
    for (int i = 0; i < 4; i++)
    {
        if (arg[i] < '0' || arg[i] > '9')
        {
            return;
        }
        ag = ag * 10 + (arg[i] - '0');
    }
    uint32_t gain = ((ag * AUDIO_GAIN_MAX) + 127u) / 255u;
    if (gain > AUDIO_GAIN_MAX)
    {
        gain = AUDIO_GAIN_MAX;
    }
    ts.rx_gain[RX_AUDIO_SPKR].value = gain;
}

static void kenwood_read_ag(void)
{
    char resp[12];
    const uint32_t ag = ((uint32_t) ts.rx_gain[RX_AUDIO_SPKR].value * 255u + AUDIO_GAIN_MAX / 2u)
                      / AUDIO_GAIN_MAX;
    snprintf(resp, sizeof(resp), "AG%04lu;", (unsigned long) ag);
    kenwood_reply(resp);
}

// TX status.  The K3 and the TS-590 answer "TX;" with TX0/TX1, and that is the readback the modem
// wishlist calls item 5.  The TS-2000 manual instead says "TX;" with no argument keys the rig, and
// a master built for a TS-2000 is expecting exactly that - so the no-argument form follows the
// selected identity's manual rather than one behaviour for all.
static void kenwood_tx_command(const char* arg)
{
    if (strlen(arg) == 0)
    {
        if (ts.cat_protocol == CAT_PROTOCOL_TS2000)
        {
            CatDriver_CatEnableTX(true);
        }
        else
        {
            kenwood_reply(ts.txrx_mode == TRX_MODE_TX ? "TX1;" : "TX0;");
        }
        return;
    }
    if (strcmp(arg, "1") == 0)
    {
        CatDriver_CatEnableTX(true);
    }
    else if (strcmp(arg, "0") == 0)
    {
        CatDriver_CatEnableTX(false);
    }
}

// ------------------------------------------------------------------ dispatch

static void kenwood_dispatch(const char* cmd)
{
    // commands are up to three letters, then digits, then the terminator the framing already removed
    uint8_t nlen = 0;
    while (cmd[nlen] >= 'A' && cmd[nlen] <= 'Z')
    {
        nlen++;
    }
    if (nlen == 0 || nlen > 2)          // this subset has no three-letter commands
    {
        return;
    }
    const char* arg = cmd + nlen;
    for (const char* p = arg; *p; p++)
    {
        if (*p < '0' || *p > '9')
        {
            return;                     // letters or noise after the digits: not a command, say nothing
        }
    }

    if (strncmp(cmd, "FA", nlen) == 0)
    {
        if (*arg) { kenwood_set_frequency(arg); } else { kenwood_read_frequency(); }
    }
    else if (strncmp(cmd, "FB", nlen) == 0)
    {
        if (*arg) { kenwood_set_frequency(arg); } else { kenwood_read_frequency(); }
        // no split in this radio: VFO B is VFO A, and saying so is the honest answer
    }
    else if (strncmp(cmd, "MD", nlen) == 0)
    {
        if (*arg) { kenwood_set_mode(arg); } else { kenwood_read_mode(); }
    }
    else if (strncmp(cmd, "GT", nlen) == 0)
    {
        if (*arg) { kenwood_set_gt(arg); } else { kenwood_reply(kenwood_gt_from_agc_mode()); }
    }
    else if (strncmp(cmd, "NB", nlen) == 0)
    {
        if (*arg) { kenwood_set_nb(arg); } else { kenwood_read_nb(); }
    }
    else if (strncmp(cmd, "NR", nlen) == 0)
    {
        if (*arg) { kenwood_set_nr(arg); } else { kenwood_read_nr(); }
    }
    else if (strncmp(cmd, "FW", nlen) == 0)
    {
        if (*arg) { kenwood_set_fw(arg); } else { kenwood_read_fw(); }
    }
    else if (strncmp(cmd, "SL", nlen) == 0)
    {
        if (*arg) { kenwood_set_cut(arg, false); } else { kenwood_read_cut(false); }
    }
    else if (strncmp(cmd, "SH", nlen) == 0)
    {
        if (*arg) { kenwood_set_cut(arg, true); } else { kenwood_read_cut(true); }
    }
    else if (strncmp(cmd, "SM", nlen) == 0)
    {
        kenwood_read_sm();              // read-only; a set is ignored, as on the real rigs
    }
    else if (strncmp(cmd, "AG", nlen) == 0)
    {
        if (*arg) { kenwood_set_ag(arg); } else { kenwood_read_ag(); }
    }
    else if (strncmp(cmd, "TX", nlen) == 0)
    {
        kenwood_tx_command(arg);
    }
    else if (strncmp(cmd, "RX", nlen) == 0)
    {
        if (*arg == 0) { CatDriver_CatEnableTX(false); }
    }
    else if (strncmp(cmd, "PS", nlen) == 0)
    {
        if (*arg == 0) { kenwood_reply("PS1;"); }
        // a power-off command from a master is refused by doing nothing, as the manual implies
    }
    else if (strncmp(cmd, "ID", nlen) == 0)
    {
        kenwood_reply(ts.cat_protocol == CAT_PROTOCOL_TS590 ? "ID021;" : "ID020;");
    }
    else if (strncmp(cmd, "FR", nlen) == 0)
    {
        if (*arg == 0) { kenwood_reply("FR0;"); }
    }
    else if (strncmp(cmd, "FT", nlen) == 0)
    {
        if (*arg == 0) { kenwood_reply("FT0;"); }
    }
    // anything else: no reply, which is what a real Kenwood answers an unknown command with
}

static void kenwood_line(const char* line)
{
    if (line[0])
    {
        kenwood_dispatch(line);
    }
    // an empty line between terminators is noise, and noise says nothing
}

// ------------------------------------------------------------------ the parser

void CatKenwood_ProcessByte(uint8_t c)
{
    if (c == ';')
    {
        kenwood.buf[kenwood.len] = 0;
        kenwood_line(kenwood.buf);
        kenwood.len = 0;
    }
    else if (c == '\r' || c == '\n')
    {
        // line ends without a terminator: the framing is broken mid-command, drop the pieces
        kenwood.len = 0;
    }
    else if (kenwood.len + 1 < KENWOOD_MAX_CMD)
    {
        // the protocol is uppercase; a master that sends lowercase is still understood
        kenwood.buf[kenwood.len++] = (c >= 'a' && c <= 'z') ? (c - 'a' + 'A') : (char) c;
    }
    else
    {
        // over length and no terminator in sight: this was never a command, so the buffer
        // discards it whole and waits for the ';' that starts the next one
        kenwood.len = 0;
    }
}

void CatKenwood_HandleCommands(void)
{
    uint8_t c;
    while (CatDriver_InterfaceBufferGetData(&c, 1))
    {
        CatKenwood_ProcessByte(c);
    }
}

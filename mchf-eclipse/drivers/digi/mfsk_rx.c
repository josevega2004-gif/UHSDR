#include <stdio.h>
/*  -*-  mode: c; tab-width: 4; indent-tabs-mode: t; coding: utf-8  -*-  */
/**********************************************************************************
 **                                                                              **
 **                               UHSDR                                          **
 **                a powerful SDR transceiver firmware for STM32                 **
 **                                                                              **
 **--------------------------------------------------------------------------------
 **  Description: MFSK family receiver, streaming: one sample in, characters out **
 **  Licence:     GNU GPLv3                                                      **
 **********************************************************************************/

#include <stdbool.h>          // the plateau walk below is written with true/false
#include "mfsk_rx.h"

#include <math.h>
#include <string.h>

/* The IZ8BLY MFSK Varicode, as published by Murray Greenman ZL1BPU ("The IZ8BLY MFSK Varicode", 10 July
 * 2000, cut from Nino IZ8BLY's source), with the framing "00" stripped: the published table lists "100"
 * for the space, which is "1" here. Every character starts with 1 and ends at the 1 after a run of at
 * least two zeros, so the stream frames itself and needs no header. This code can hold runs of more than
 * two zeros inside a character, which is why the framer does not stop at the first "00" it sees. Codes
 * 30, 31 and 127 end in a zero, which the framing cannot represent; they are control codes that are
 * never sent, and the encoder in support/digi/mfsk_common.c falls back to '?' for anything without an
 * entry. That file reads this table rather than keeping its own, so the receiver and the measurement
 * cannot disagree about what a code point means - the arrangement sitor_rx.c and navtex.c use for the
 * CCIR 476 alphabet. */
const char* const MfskVaricode[128] =
{
    [0] = "111010111",      [1] = "1110110000",     [2] = "1110110100",
    [3] = "111011011",      [4] = "1110111000",     [5] = "111011101",
    [6] = "1110111100",     [7] = "111011111",      [8] = "101010",
    [9] = "1111000000",     [10] = "1111010000",    [11] = "1111010100",
    [12] = "111101011",     [13] = "101011",        [14] = "1111011000",
    [15] = "111101101",     [16] = "1111011100",    [17] = "111101111",
    [18] = "1111100000",    [19] = "1111101000",    [20] = "111110101",
    [21] = "1111101100",    [22] = "111110111",     [23] = "1111110000",
    [24] = "1111110100",    [25] = "111111011",     [26] = "1111111000",
    [27] = "111111101",     [28] = "1111111100",    [29] = "111111111",
    [30] = "1000000000",    [31] = "1010000000",
    [32] = "1",             [33] = "1110000",       [34] = "1111111",
    [35] = "101101100",     [36] = "101010100",     [37] = "101010000",
    [38] = "10000000",      [39] = "1101111",       [40] = "1111101",
    [41] = "1111100",       [42] = "10101101",      [43] = "1111000",
    [44] = "101000",        [45] = "1110110",       [46] = "1110101",
    [47] = "1111010",       [48] = "111000",        [49] = "111100",
    [50] = "1010000",       [51] = "1010101",       [52] = "1011101",
    [53] = "1011000",       [54] = "1011011",       [55] = "1101000",
    [56] = "1100000",       [57] = "1101011",       [58] = "1111011",
    [59] = "1111110",       [60] = "101100000",     [61] = "1110111",
    [62] = "10101111",      [63] = "1110100",       [64] = "101000000",
    [65] = "101111",        [66] = "1000000",       [67] = "110101",
    [68] = "110111",        [69] = "101110",        [70] = "111110",
    [71] = "1010100",       [72] = "1010110",       [73] = "110000",
    [74] = "1101101",       [75] = "1011111",       [76] = "111101",
    [77] = "111010",        [78] = "111111",        [79] = "110100",
    [80] = "111011",        [81] = "1101100",       [82] = "110110",
    [83] = "101101",        [84] = "101100",        [85] = "1010111",
    [86] = "1101010",       [87] = "1011010",       [88] = "1011100",
    [89] = "1011110",       [90] = "1101110",       [91] = "101110100",
    [92] = "101101000",     [93] = "10111011",      [94] = "10110101",
    [95] = "101011000",     [96] = "10101011",      [97] = "101",
    [98] = "11000",         [99] = "1110",          [100] = "1101",
    [101] = "10",           [102] = "10100",        [103] = "10110",
    [104] = "1100",         [105] = "110",          [106] = "100000",
    [107] = "11100",        [108] = "1011",         [109] = "10000",
    [110] = "111",          [111] = "100",          [112] = "10101",
    [113] = "11110",        [114] = "1000",         [115] = "1010",
    [116] = "11",           [117] = "1111",         [118] = "11011",
    [119] = "11010",        [120] = "11101",        [121] = "10111",
    [122] = "11111",        [123] = "10110111",     [124] = "101011100",
    [125] = "101110000",    [126] = "101111000",    [127] = "1010100000",
};

int MfskRx_VaricodeChar(unsigned code, int len)
{
    for (int c = 0; c < 128; c++)
    {
        const char* p = MfskVaricode[c];
        if (!p || (int)strlen(p) != len) continue;
        unsigned v = 0;
        for (; *p; p++) v = (v << 1) | (unsigned)(*p - '0');
        if (v == code) return c;
    }
    return -1;
}

// Both members are keyed at 12 kHz by the bench and by the radio's decimated audio path.
const MfskRx_Geometry MfskRx_Mfsk16 = { "MFSK16", 15.625f, 1000.0f, 16, 4 };
const MfskRx_Geometry MfskRx_Mfsk8  = { "MFSK8",   7.8125f, 1000.0f, 32, 5 };

/* rate 1/2, K = 7, generators octal 171 and 133: the code the mode uses and the code the reference
 * modem encodes with. Derived once rather than typed, for the same reason the alphabet is shared - a
 * table that disagreed with the generator would look like a receiver that never locks. */
static uint8_t mv_out[64][2];        // (state, input bit) -> the two coded bits, as (o1 << 1) | o2
static int mv_ready;

static int mv_parity(unsigned v)
{
    v ^= v >> 4;
    v ^= v >> 2;
    v ^= v >> 1;
    return (int)(v & 1u);
}

static void mv_tables(void)
{
    if (mv_ready) return;
    for (int st = 0; st < 64; st++)
        for (int b = 0; b < 2; b++)
        {
            const unsigned full = ((unsigned)st << 1) | (unsigned)b;
            mv_out[st][b] = (uint8_t)((mv_parity(full & 0x79u) << 1) | mv_parity(full & 0x5Bu));
        }
    mv_ready = 1;
}

// the branch metric of a hard decision is a Hamming distance, and there are only four of them
static const uint8_t mv_ham[4] = { 0u, 1u, 1u, 2u };

static void mfsk_rho(MfskRx* s);
static void mfsk_acquire(MfskRx* s);

/* The decision instants are the anchor plus whole symbols, so the receiver decides once per symbol and
 * never twice in a row or not at all however the anchor moves underneath it. */
static void mfsk_arm(MfskRx* s)
{
    int32_t m = ((int32_t)s->n - s->anchor) / s->period;
    if (s->anchor + (m + 1) * s->period <= (int32_t)s->n) m = (int32_t)((s->n - s->anchor) / s->period);
    s->next_dec = s->anchor + (m + 1) * s->period;
}
static int32_t mfsk_phase(MfskRx* s);
static void mfsk_frame_bit(MfskRx* s, int bit);
static void mfsk_step(MfskRx* s, int rc);
static void mfsk_block(MfskRx* s);
static void mfsk_decide(MfskRx* s, int tone);
static void mfsk_reset(MfskRx* s);
static void mfsk_hunt(MfskRx* s);

void MfskRx_Init(MfskRx* s, const MfskRx_Geometry* g, float32_t sample_rate_hz, float32_t base_hz)
{
    mv_tables();
    memset(s, 0, sizeof(*s));
    s->g = g;

    // the symbol in samples, from the mode's own relation that the tone spacing equals the symbol rate:
    // 768 at MFSK16 and 1536 at MFSK8 when the audio is at 12 kHz. Clamped to what the ring and the
    // histogram are sized for rather than writing past them.
    int32_t sym = (int32_t)lrintf(sample_rate_hz / g->spacing_hz);
    if (sym > MFSK_MAX_SYM) sym = MFSK_MAX_SYM;
    if (sym < 64) sym = 64;
    s->sym = sym;
    s->period = sym;
    s->period_nom = sym;
    s->nbins = sym / MFSK_RHO_STEP;
    if (s->nbins < 8) s->nbins = 8;
    s->acq_symbols = MFSK_ACQ_SYMBOLS;                        // audio the clock histogram wants
    s->emit_bit = -1;
    for (int st = 0; st < 64; st++) s->metric[0][st] = (uint16_t)(st == 0 ? 0 : 60000);

    /* Snap the aim onto the bank's own grid, which is the difference between a receiver that works and one
     * that never finds a clock, and it has nothing to do with where the station is.
     *
     * The update in MfskRx_Sample is an exact one-symbol DFT: it adds the newest sample and subtracts the
     * sample one symbol ago, and that is what makes the sum slide instead of being rebuilt. The subtraction
     * is only a cancellation if every tone in the bank completes a whole number of cycles inside the window.
     * At fs/sym hertz - 15.625 on MFSK16, 7.8125 on MFSK8, the mode's own tone spacing - it does, and the sum
     * is exact. One hertz away it does not: the endpoints leave a residue, the residue is what the
     * concentration gets measured against, the straddles the clock is built from flatten out, and the
     * receiver reports no clock at all on audio that the reference modem copies character for character.
     *
     * So the aim is rounded to the nearest multiple of the grid before anything else uses it. The cost is
     * that the bank cannot be aimed at an arbitrary frequency, which turns out not to matter: what the mode
     * cares about is the station's offset from the bank, not either one's offset from the transmitter's
     * nominal audio, and a station a hertz off the centre of a 15.6 Hz filter is a station heard perfectly.
     * Both halves of that are in the table: a station moved a hertz off an aimed bank decodes exactly as
     * well as an aligned one, and a bank and station moved a hertz off the grid together decode nothing. */
    const float32_t grid = sample_rate_hz / (float32_t)sym;
    base_hz = lrintf(base_hz / grid) * grid;

    // c_k = e^(-j 2 pi f_k / fs), one complex multiply per tone per sample. The rotation is what makes
    // the sum slide instead of being recomputed: 16 or 32 tones, once a sample, at 12 kHz.
    for (int k = 0; k < g->tones; k++)
    {
        const float32_t w = 6.28318531f * (base_hz + g->spacing_hz * (float32_t)k) / sample_rate_hz;
        s->rot_i[k] = cosf(w);
        s->rot_q[k] = sinf(w);
    }
}

/* One evaluation of the bank: the concentration, the tone that owns it, and the straddle that drives the
 * clock. Run every MFSK_RHO_STEP samples, a twentieth of the narrowest symbol this family uses. */
static void mfsk_rho(MfskRx* s)
{
    float32_t max = 0.0f, sum = 0.0f;
    int win = 0;
    for (int k = 0; k < s->g->tones; k++)
    {
        const float32_t e = s->acc_i[k] * s->acc_i[k] + s->acc_q[k] * s->acc_q[k];
        sum += e;
        if (e > max) { max = e; win = k; }
    }
    const float32_t r = sum > 1e-20f ? max / sum : 0.0f;
    s->rho = r;
    s->win_tone = win;      // at a decision the concentration is near one, so the winner needs no filter

    // The timing mark is the *straddle*, not the change of winner: the samples where the concentration
    // fell through MFSK_DIP and came back above MFSK_RECOVER, averaged. Not the lowest reading, which
    // lands wherever the noise put it - the bottom of this dip is flat, and which of the two tones the
    // bank prefers across it varies by as much as a tenth of a symbol. Judging the boundary by the
    // winner's handover instead, which is what this file did first, measured crossovers at +-95 samples
    // around the truth on clean audio and dragged the period to its +-3 % clamp on a take that has no
    // rate error in it: between the two tones being equal and one of them being decided again, the bank
    // changes its mind two or three times across a zone a quarter symbol wide.
    if (r < MFSK_DIP) { if (!s->dip_pending) { s->dip_pending = 1; s->dip_below_at = (int32_t)s->n; } }
    else if (r > MFSK_RECOVER && s->dip_pending)
    {
        s->dip_pending = 0;
        s->dip_centre = (s->dip_below_at + (int32_t)s->n) / 2;
    }
    if (!s->dip_centre || s->dip_centre == s->dip_last) return;

    const int32_t at = s->dip_centre;
    s->dip_last = at;
    s->changes++;

    if (!s->locked)
    {
        const int32_t slot = (int32_t)((at / MFSK_RHO_STEP) % (uint32_t)s->nbins);
        uint32_t v = (uint32_t)s->hist[slot] + (uint32_t)(s->rho * 256.0f) + 16u;
        s->hist[slot] = (uint16_t)(v > 65535u ? 65535u : v);
        if (s->changes >= s->acq_symbols) mfsk_acquire(s);
        return;
    }

    /* Track. Straddles are one symbol apart, so the one that has just arrived says how far the grid has
     * drifted since the last. `phase_off` is where in the symbol this station's straddles have been
     * falling - the histogram's centre of mass - so taking it off the straddle's sample lands on a
     * boundary, and k is how many whole symbols that boundary has moved since the last time it was
     * asked, which is more than one when a straddle was missed under a fade and the grid must not fall
     * behind by a symbol for the rest of the message.
     *
     * A single straddle may not move the grid by more than a sixteenth of a symbol. The dips agree to a
     * few samples on clean audio, but the centre of mass of the histogram does not, and an unclamped
     * grid slipped a whole symbol between two decisions: losing a symbol costs four coded bits, which
     * the interleaver and the code carry easily, and what it also does is move every block boundary
     * after it - which the hunt cannot undo, because the hunt shifts by one symbol at a time and the
     * message keeps being read from the wrong branches until it ends. */
    const int32_t here = at - s->phase_off;
    const int32_t k = (here - s->anchor + s->period / 2) / s->period;
    int32_t e = here - (s->anchor + k * s->period);

    for (int32_t bq = 0; bq < s->nbins; bq++) if (s->hist[bq]) s->hist[bq]--;
    const int32_t slot = (int32_t)((at / MFSK_RHO_STEP) % (uint32_t)s->nbins);
    uint32_t v = (uint32_t)s->hist[slot] + (uint32_t)(s->rho * 256.0f) + 16u;
    s->hist[slot] = (uint16_t)(v > 65535u ? 65535u : v);
    s->phase_off = mfsk_phase(s);

    s->edge_err = e;
    s->edge_k = k;
    const int32_t ae = e < 0 ? -e : e;
    if (ae > s->edge_err_max) s->edge_err_max = ae;
    if (k > s->edge_skips) s->edge_skips = k;

    s->anchor += k * s->period + e * MFSK_PGAIN_NUM / MFSK_PGAIN_DEN;
    s->period += e * MFSK_IGAIN_NUM / MFSK_IGAIN_DEN;
    if (s->period < s->period_nom * 97 / 100) s->period = s->period_nom * 97 / 100;
    if (s->period > s->period_nom * 103 / 100) s->period = s->period_nom * 103 / 100;
    mfsk_arm(s);
    s->pulls++;
}

/* Where in the symbol the straddles are seen: the centre of mass of the run of bins around the tallest,
 * walked cyclically because the position wraps. Weighted by the histogram, so a decisive straddle counts
 * for more than one that was argued over. */
static int32_t mfsk_phase(MfskRx* s)
{
    int32_t best = 0;
    uint32_t bv = 0;
    for (int32_t b = 0; b < s->nbins; b++) if (s->hist[b] > bv) { bv = s->hist[b]; best = b; }
    if (!bv) return 0;
    int32_t lo = best, hi = best;
    while (true) { const int32_t x = (lo - 1 + s->nbins) % s->nbins; if (x == hi || s->hist[x] < bv / 2u) break; lo = x; }
    while (true) { const int32_t x = (hi + 1) % s->nbins; if (x == lo || s->hist[x] < bv / 2u) break; hi = x; }
    uint32_t wsum = 0, vsum = 0;
    for (int32_t k = lo; ; k++)
    {
        const int32_t b = ((k % s->nbins) + s->nbins) % s->nbins;
        wsum += (uint32_t)k * s->hist[b];
        vsum += s->hist[b];
        if (k == hi) break;
    }
    if (!vsum) return best * MFSK_RHO_STEP;
    const int32_t centre = (int32_t)(wsum / vsum);
    return (((centre % s->nbins) + s->nbins) % s->nbins) * MFSK_RHO_STEP;
}

static void mfsk_acquire(MfskRx* s)
{
    uint32_t bv = 0, lv = 0xFFFFFFFFu;
    for (int32_t b = 0; b < s->nbins; b++)
    {
        if (s->hist[b] > bv) bv = s->hist[b];
        if (s->hist[b] < lv) lv = s->hist[b];
    }
    s->acq_peak = (int32_t)bv;
    s->acq_second = (int32_t)lv;

    // A station with something to say changes tone most symbols - fifteen times in sixteen on MFSK16 -
    // and noise changes tone constantly with no position in common, so the same counts spread over the
    // whole range. The test is therefore contrast against the quietest bin and enough straddles to have
    // a shape at all, rather than a level: the reference modem decodes to -22 dB, and a threshold that
    // passed that would let the receiver lock onto the loudest accident of its own band.
    if (s->changes < s->acq_symbols) return;
    if (bv < lv * 2u) return;

    s->acq_phase = mfsk_phase(s);
    s->phase_off = s->acq_phase;
    s->locked = 1;
    s->anchor = s->dip_last - s->phase_off;
    while (s->anchor + s->period <= (int32_t)s->n) s->anchor += s->period;
    mfsk_arm(s);

    // The keyup, if the caller gave one, is applied at the first decision rather than here: what has to
    // be known is which symbol the receiver is about to read, and that is only measurable once the grid
    // has been armed and the anchor has had a straddle to sit on. Computed off the anchor at this point,
    // the arithmetic was out by one, and a phase one symbol off is not a small error - it is a different
    // interleaver, and the text comes out as a word here and a word there with the rest wrong.
    if (s->keyup_set) mfsk_reset(s);
}

/* One trellis step: two received coded bits in, and the survivor walked one step further. Written per
 * next state rather than per current state, because for a shift register the input bit that reached a
 * state *is* that state's low bit: ns = ((st << 1) | b) & 63, which is how the reference's encoder builds
 * its states. So one bit per state per step says which of the two predecessors the survivor came from,
 * and the information bit comes out of the state itself. */
static void mfsk_step(MfskRx* s, int rc)
{
    const uint32_t t = s->steps;
    uint16_t* cur = s->metric[(t + 1) & 1];
    const uint16_t* prev = s->metric[t & 1];
    const int slot = (int)(t % MFSK_MEM_SLOTS);
    memset(s->vmem[slot], 0, sizeof(s->vmem[slot]));

    uint16_t least = 0xFFFFu;
    int least_state = 0;
    for (int ns = 0; ns < 64; ns++)
    {
        const int b = ns & 1;
        const int s0 = ns >> 1;
        const int s1 = (ns >> 1) | 32;
        const unsigned c0 = prev[s0] + mv_ham[mv_out[s0][b] ^ rc];
        const unsigned c1 = prev[s1] + mv_ham[mv_out[s1][b] ^ rc];
        if (c1 < c0 && prev[s1] < 60000u)
        {
            cur[ns] = (uint16_t)(c1 > 60000u ? 60000u : c1);
            s->vmem[slot][ns >> 3] |= (uint8_t)(1u << (ns & 7));
        }
        else
        {
            cur[ns] = (uint16_t)(c0 > 60000u ? 60000u : c0);
        }
        if (cur[ns] < least) { least = cur[ns]; least_state = ns; }
    }
    // lift the floor every step: the metrics are 16 bit, the take is not, and a survivor whose distance
    // ran away from the best path's is a survivor that stops being comparable
    for (int ns = 0; ns < 64; ns++)
    {
        cur[ns] = (uint16_t)(cur[ns] - least);
        s->metric[t & 1][ns] = (uint16_t)60000u;              // the row just consumed is dead
    }
    s->blk_metric += (int32_t)least;
    s->blk_steps++;
    s->steps = t + 1u;

    // >= not >: the path memory holds one more slot than the walk uses, so there is room to go the full
    // depth, and one bit less is the first information bit of the run. Dropping it is not cosmetic -
    // the varicode frames from a 1, so a stream that starts a bit late is framed a bit late for the rest
    // of the message, and the text comes out with every character doubled.
    if (s->steps < (uint32_t)MFSK_TRACE_STEPS) return;

    int st = least_state;
    const uint32_t due = s->steps - (uint32_t)MFSK_TRACE_STEPS;
    for (uint32_t j = s->steps; j > due; j--)
    {
        const int pb = (s->vmem[(int)((j - 1u) % MFSK_MEM_SLOTS)][st >> 3] >> (st & 7)) & 1;
        if (j == due + 1u) s->emit_bit = st & 1;              // the bit of the step coming due
        st = (st >> 1) | (pb << 5);
    }
    s->emitted++;
    mfsk_frame_bit(s, s->emit_bit);
}

/* A block of eight symbol decisions is the interleaver's unit: bit r of the tone index of symbol c is
 * coded bit r*8+c, which is Mf_Deinterleave from the reference without the intermediate array. */
static void mfsk_block(MfskRx* s)
{
    const int bits = s->g->bits;
    s->have = 0;                                              // consumed, whatever comes of it
    uint8_t coded[MFSK_SYM_PER_BLOCK * MFSK_MAX_BITS];
    for (int c = 0; c < MFSK_SYM_PER_BLOCK; c++)
        for (int r = 0; r < bits; r++)
            coded[r * MFSK_SYM_PER_BLOCK + c] = (uint8_t)((s->block[c] >> r) & 1);

    const int steps = MFSK_SYM_PER_BLOCK * bits / 2;
    for (int i = 0; i < steps; i++)
        mfsk_step(s, (coded[2 * i] << 1) | coded[2 * i + 1]);
    mfsk_hunt(s);
}

/* Restart the trellis: the path memory and the metrics belong to the phase being abandoned, and leaving
 * them behind would have the new phase decode the old one's history for the first traceback depth. A
 * fresh run needs about K-1 = 6 steps to get its metrics into order and MFSK_TRACE_STEPS before the
 * first bit it can trust arrives, which is 24 information bits: the characters a re-hunt costs are part
 * of what the table measures. */
static void mfsk_reset(MfskRx* s)
{
    for (int st = 0; st < 64; st++)
    {
        s->metric[0][st] = (uint16_t)(st == 0 ? 0 : 60000);
        s->metric[1][st] = (uint16_t)60000u;
    }
    memset(s->vmem, 0, sizeof(s->vmem));
    s->steps = 0;
    s->emitted = 0;
    s->have = 0;
    s->acc = 0u;
    s->len = 0;
    s->emit_bit = -1;
    s->blk_metric = 0;
    s->blk_steps = 0;
    s->blk_valid = 0;
    s->blk_codes = 0;
    s->win_valid = 0;
    s->win_total = 0;
}
/* Which block phase the transmitter counted its symbols in.
 *
 * The Viterbi's own distance cannot answer this, and the first version of the hunt assumed it could: it
 * watched the survivor's metric grow and it never grew, for any of the eight phases, on a take with no
 * noise in it. The reason is that a convolutional encoder accepts every bit sequence - a permuted stream
 * is not an impossible codeword, it is simply a different message, and the decoder has nothing to
 * compare it against. Measured on clean audio with correct tone decisions, the per-step distance was 0
 * for all eight phases.
 *
 * The alphabet does know, because it is not a code: of the codes the framer cuts out, 98.6 % land in the
 * Varicode table at the right phase and 66 to 84 % at each of the seven wrong ones. That is a narrow
 * margin per block, so the test is made over a window of framed codes rather than per block, and 90 %
 * sits between the two populations with room on both sides. A receiver that guessed here would print
 * plausible-looking text with the wrong letters in it, which is worse than printing nothing. */
static void mfsk_hunt(MfskRx* s)
{
    s->blocks_run++;
    if (s->blk_steps)
    {
        s->metric_per_step = (int32_t)((s->blk_metric * 100L + s->blk_steps / 2) / s->blk_steps);
        s->blk_metric = 0;
        s->blk_steps = 0;
    }
    if (s->blk_valid > s->win_total + 99999) return;         // unreachable, keeps the sums honest
    s->win_valid += s->blk_valid;
    s->win_total += s->blk_codes;
    s->blk_valid = 0;
    s->blk_codes = 0;

    if (s->win_total < MFSK_HUNT_CODES) return;
    const int good = s->win_valid * 10 >= s->win_total * 9;
#ifdef MFSK_HUNT_DEBUG
    printf("   hunt: window %d codes, %d valid -> %s (symbol %d, tries %d, metric %d)\n",
           s->win_total, s->win_valid, good ? "ACCEPT" : "rotate", s->symbol_index, s->tries, s->metric_per_step);
#endif
    s->win_valid = 0;
    s->win_total = 0;

    if (good)
    {
        if (!s->aligned) s->aligned_symbol = s->symbol_index - MFSK_SYM_PER_BLOCK;
        s->aligned = 1;
        s->bad_blocks = 0;
        return;
    }
    if (s->tries >= 8) return;          // every phase has had its turn: keep reading, and say so
    s->tries++;
    s->bad_blocks++;
    s->aligned = 0;
    mfsk_reset(s);
    s->pending = 1;                     // the next phase is one symbol along
}

/* The Varicode framer, one information bit at a time: the same state machine the reference runs over a
 * whole take, with the same resync on an over-long run. The idle NUL is counted rather than printed - a
 * station keys idle characters between messages to hold sync, and the bench cuts its text at the first
 * one, which is how a streaming decode and a whole-take decode can be scored on the same rule. */
static void mfsk_frame_bit(MfskRx* s, int bit)
{
    if (s->len == 0)
    {
        if (!bit) return;
        s->acc = 1u;
        s->len = 1;
        return;
    }
    s->acc = (s->acc << 1) | (unsigned)bit;
    s->len++;
    if (bit == 1 && s->len >= 4 && (s->acc & 6u) == 0u)
    {
        const int c = MfskRx_VaricodeChar(s->acc >> 3, s->len - 3);
        s->acc = 1u;
        s->len = 1;
        s->characters++;
        s->codes_total++;
        s->blk_codes++;
        if (c >= 0) { s->codes_valid++; s->blk_valid++; }  // the code is in the table: this phase speaks
        if (c == 0) s->idle++;                          // the NUL: the message ended
        if (c > 0)
        {
            const int32_t next = (s->fifo_in + 1) % MFSK_FIFO;
            if (next != s->fifo_out)                      // full: the oldest goes, the newest is what
            {                                             // a screen still has room for
                s->fifo[s->fifo_in] = (char)c;
                s->fifo_in = next;
                s->char_ready = 1;
            }
        }
        return;
    }
    if (s->len > 30) { s->acc = 0u; s->len = 0; }
}

/* One symbol's tone index into the coding. Kept separate from the audio path so the bench can feed the
 * trellis the decisions it knows are right and see whether a bad text is a clock fault or a coding
 * fault, which is the same division the SITOR table makes with its ideal column. */
/* The station's offset from the bank, read off the leakage either side of the tone that just won.
 *
 * Three numbers, two divides, once a symbol, from filters that are already computed: this is not a loop and
 * it moves nothing, which is the whole point of leaving it here rather than closing it. A correction would
 * have to move the bank off the grid the bank only works on (see MfskRx_Init), so the correction belongs one
 * level out, on the dial, which is continuous and has no such restriction. What the receiver can do is say
 * which way to turn.
 *
 * The shape of the reading is worth knowing before it is used. It is a fraction of a spacing, not of a hertz:
 * (c - a) / (c + a), where c and a are the energies of the next tone up and the next tone down, so it runs
 * towards plus or minus one as a station walks from one filter's centre to the next one's, and it means
 * something only while the clock is holding, because a mistimed window leaks for that reason instead. The
 * two tones at the ends of the bank have no neighbour on one side and contribute nothing: one symbol in
 * eight on MFSK16, one in sixteen on MFSK8. */
static void mfsk_tune_read(MfskRx* s, int32_t tone)
{
    if (tone <= 0 || tone + 1 >= s->g->tones) return;
    const float32_t a = s->acc_i[tone - 1] * s->acc_i[tone - 1] + s->acc_q[tone - 1] * s->acc_q[tone - 1];
    const float32_t c = s->acc_i[tone + 1] * s->acc_i[tone + 1] + s->acc_q[tone + 1] * s->acc_q[tone + 1];
    const float32_t tot = a + c;
    if (tot < 1e-18f) return;
    const float32_t hz = (c - a) / tot * 0.5f * s->g->spacing_hz;
    s->f_reads++;
    const float32_t n = s->f_reads < 8u ? 8.0f : (float32_t)s->f_reads;
    s->f_err += (hz - s->f_err) / n;
}

float32_t MfskRx_TuneHz(const MfskRx* s)
{
    return s->f_err;
}

static void mfsk_decide(MfskRx* s, int tone)
{
    s->symbol_index++;
    if (s->pending > 0) { s->pending--; s->have = 0; return; }
    s->block[s->have++] = (uint8_t)tone;
    if (s->have >= MFSK_SYM_PER_BLOCK) mfsk_block(s);
}

#ifdef HOST_BENCH
int MfskRx_Force(MfskRx* s, int tone)
{
    s->symbols++;
    s->char_ready = 0;
    mfsk_decide(s, tone);
    return s->char_ready;
}
#endif

void MfskRx_Keyup(MfskRx* s)
{
    s->signal_at = (int32_t)s->n;
    s->keyup_set = 1;
    s->sym_ref_set = 0;                                       // applied at the first decision, not here
    // whatever phase was in use was chosen for the transmission before this one, and its trellis state
    // is describing the previous station's bits
    mfsk_reset(s);
    s->aligned = 0;
    s->tries = 0;
    s->bad_blocks = 0;
    if (s->locked)
    {
        const int32_t since = (s->anchor - s->signal_at + s->period / 2) / s->period;
        s->pending = (MFSK_SYM_PER_BLOCK - ((since + 1) % MFSK_SYM_PER_BLOCK)) % MFSK_SYM_PER_BLOCK;
        mfsk_arm(s);
    }
}

int MfskRx_GetChar(MfskRx* s)
{
    if (s->fifo_out == s->fifo_in) return -1;
    const char c = s->fifo[s->fifo_out];
    s->fifo_out = (s->fifo_out + 1) % MFSK_FIFO;
    s->out_char = c;
    return (unsigned char)c;
}

int MfskRx_Sample(MfskRx* s, float32_t x)
{
    s->n++;
    s->sumsq += x * x;

    const int32_t ridx = (int32_t)(s->n % (uint32_t)s->sym);
    const float32_t old = s->ring[ridx];
    s->ring[ridx] = x;

    for (int k = 0; k < s->g->tones; k++)
    {
        const float32_t ti = s->acc_i[k] + x - old;
        const float32_t tq = s->acc_q[k];
        s->acc_i[k] = ti * s->rot_i[k] + tq * s->rot_q[k];
        s->acc_q[k] = tq * s->rot_i[k] - ti * s->rot_q[k];
    }
    if ((s->n % MFSK_RHO_STEP) == 0) mfsk_rho(s);
    s->char_ready = 0;               // the contract is "1 means out_char is new", as it is for the other
    if (!s->locked) return 0;        // two streaming receivers in this directory

    while (s->locked && (int32_t)s->n >= s->next_dec)
    {
        // the concentration at the decision is the same number the reference table prints as `heard`,
        // and it means the same thing: this symbol's tone held more than half the window
        s->symbols++;
        if (s->rho > 0.5f) s->heard++;
        s->conf += (s->rho - s->conf) / (float32_t)s->symbols;
        if (!(s->tone_seen[s->win_tone >> 3] & (1u << (s->win_tone & 7))))
        {
            s->tone_seen[s->win_tone >> 3] |= (uint8_t)(1u << (s->win_tone & 7));
            s->tones_distinct++;
        }

        // A symbol the window cannot resolve is still a symbol, and the reference does the same thing to
        // it: it hard-decodes whatever tone won and lets the code sort out whether that was the right
        // one. Skipping it instead would put the trellis out of step with the transmitter's own
        // interleaver blocks, which is a worse failure than a wrong bit or two.
#ifdef HOST_BENCH
        if (s->dbg_n < sizeof(s->dbg_tone)) { s->dbg_tone[s->dbg_n] = (uint8_t)s->win_tone; s->dbg_at[s->dbg_n] = (int32_t)s->n; s->dbg_n++; }
#endif
        s->decisions_taken++;
        // Which of the take's symbols this decision is, counted from where the caller says the
        // transmission began: the receiver's own decision count starts wherever it locked, so it has to
        // be tied to the audio once, and after that the parity of the count is the block phase.
        if (s->keyup_set && !s->sym_ref_set)
        {
            const int32_t js = (int32_t)(((int32_t)s->n + s->period / 2) / s->period) - 1 - (int32_t)((s->signal_at + s->period / 2) / s->period);
            s->pending = (MFSK_SYM_PER_BLOCK - ((js % MFSK_SYM_PER_BLOCK) + MFSK_SYM_PER_BLOCK) % MFSK_SYM_PER_BLOCK) % MFSK_SYM_PER_BLOCK;
            s->sym_ref_set = 1;
            s->block_phase = s->pending;
        }
        mfsk_tune_read(s, s->win_tone);          // before the decision is used: same window, same tone
        mfsk_decide(s, s->win_tone);

        // and the next one is the next whole symbol off the anchor. mfsk_arm is the only place the grid
        // is scheduled, from the tracking loop as well as here, so a correction to the anchor cannot
        // schedule two decisions in one symbol or none - which it did, and the receiver looped forever.
        mfsk_arm(s);
    }
    // the sample contract the other two streaming receivers keep: 1 means out_char holds a character
    // that has not been handed over yet. Returning "a decision was taken" instead made the bench print
    // the same character once per symbol and look like a receiver that decoded nothing but NULs.
    return s->char_ready;
}

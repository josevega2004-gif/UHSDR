/*  -*-  mode: c; tab-width: 4; indent-tabs-mode: t; coding: utf-8  -*-  */
/**********************************************************************************
 **                                                                              **
 **                               UHSDR                                          **
 **                a powerful SDR transceiver firmware for STM32                 **
 **                                                                              **
 **--------------------------------------------------------------------------------
 **  Description: MFSK family receiver, written to run one sample at a time      **
 **  Licence:     GNU GPLv3                                                      **
 **********************************************************************************/

/**
 * @file mfsk_rx.h
 * @brief streaming MFSK16/MFSK8 receiver: one sample in, one Varicode character out
 *
 * Why this file exists separately from support/digi/mfsk_common.c: that one is the reference modem. It
 * sees the whole take, tries up to a symbol's worth of candidate phases against twelve symbols of
 * audio, keeps a predecessor per state per step for the whole transmission, and traces the trellis
 * backwards from the end. None of that belongs in an audio interrupt. This file makes the same decisions
 * with a fixed amount of state and one sample at a time, and the bench grades it on identical takes, so
 * the question the table answers is "what does streaming cost", not "does it decode".
 *
 * Three things carry the design, and all three follow from the mode rather than from taste:
 *
 * 1. **The tone bank is a bank of sliding one-symbol DFTs.** With X_k(n) the sum over the last N samples
 *    of x·c_k^i, the update is X_k(n) = c_k·(X_k(n-1) + x(n) - x(n-N)): one complex multiply a sample a
 *    tone. The leaving term x(n-N) is subtracted with the *same* factor for every tone, because the mode
 *    sets the tone spacing equal to the symbol rate: c_k^N = e^(-j2π f_k N/fs) =
 *    e^(-j2π(base·N/fs + k)), and base·N/fs is a whole number (128 at a 1 kHz base and either member's
 *    symbol length), so every tone completes an integer number of cycles per symbol. That is the same
 *    fact that makes the correlators orthogonal, which is the reason the mode works at all. One ring of
 *    N samples is shared by the whole bank, held as int16: the quantisation noise is 90 dB below a
 *    full-scale tone, and the ring costs 3 kbytes instead of 6.
 *
 * 2. **The clock is found by concentration and then held by tracking it.** A window that covers exactly
 *    one symbol puts all its energy in one tone; one that straddles two splits it. So
 *
 *         rho(n) = max_k |X_k(n)|^2 / sum_k |X_k(n)|^2
 *
 *    peaks at a symbol boundary whatever is being transmitted. It is a property of the modulation, not
 *    of the data, and the receiver cannot raise it by agreeing with its own decisions - which is the
 *    trap the Hellschreiber receiver's note describes for statistics built on top of a decoder.
 *    Acquisition accumulates rho into a histogram of position within the nominal symbol, where every bin
 *    is visited once per symbol so the bins are directly comparable, and aims the grid at the mode of
 *    that histogram. Tracking then re-centres each symbol on the rho peak within a window and lets the
 *    offset pull the period. The second half is the component the Hellschreiber and SITOR-B sections
 *    both name as missing: a period picked once from a list cannot follow a transmitter that is off
 *    nominal, and 1 % of MFSK8's symbol is 15 samples, which a fixed grid would have had to carry as
 *    fifteen times the candidates to do the same job.
 *
 * 3. **The trellis runs continuously with a fixed traceback depth.** The reference keeps 4096 states'
 *    worth of predecessors per step for a whole take; this keeps eight bytes per step for
 *    MFSK_TRACE_STEPS of them. One bit per state per step is the entire path memory, and not because of
 *    anything clever: the state of a K=7 shift register *is* its last six input bits, so the bit that
 *    arrived is the low bit of the state, and the only thing a survivor has to say is which of the two
 *    predecessors it came from.
 *
 * Costs of streaming, each of them measured in the `mfsk-stream` table rather than assumed:
 * - rho is evaluated every MFSK_RHO_STEP samples, so decision instants sit on a quarter-symbol grid.
 * - The window stays at the nominal symbol length while the clock is tracked. A few per cent of window
 *   error costs a little matched-filter depth; a window that tracked every candidate period would need a
 *   ring per period, which is the same thing the SITOR-B receiver's note refuses to pay.
 * - Characters arrive MFSK_TRACE_STEPS trellis steps and up to a block late: about 3.5 s on MFSK8. A
 *   take that stops the moment its last symbol does therefore has its last block undecoded, which is
 *   what the bench's drain is for and what a radio never notices because a radio has no end.
 * - Nothing here says a signal is an MFSK signal rather than another comb. That is the capture gate's
 *   job in support/digi, and the gate cannot tell the two members apart: see the MFSK8 section there.
 */
#ifndef DIGI_MFSK_RX_H
#define DIGI_MFSK_RX_H

#include <stdint.h>
#include "arm_math.h"

/* Where the first tone of the bank sits in the receiver's audio, for both members.  The mode is written
 * for a 1 kHz carrier-side centre and the bench generates it there, and a tuning error of half a tone
 * spacing is fatal - the reference table measures it at 93 % character errors on MFSK16 and 97 % on
 * MFSK8 - so this is the number the operator's tuning is judged against, and the marker the spectrum
 * display draws. */
#define MFSK_RX_BASE_HZ    1000.0f

#define MFSK_MAX_TONES     32
#define MFSK_FIFO          16       // characters in the hand-over queue: a block is worth four, and a
                                    // burst of catch-up decisions is worth no more than that          // MFSK8; MFSK16 is 16
#define MFSK_MAX_BITS      5           // log2 of the above
#define MFSK_MAX_SYM       1536        // samples in the longest symbol supported (7.8125 Bd at 12 kHz)
#define MFSK_SYM_PER_BLOCK 8           // symbols per interleaver block, both members
#define MFSK_TRACE_STEPS   48          // trellis steps of traceback: 2.4 blocks, 2.4 s at MFSK8
#define MFSK_MEM_SLOTS     (MFSK_TRACE_STEPS + 1)   // one more than the walk needs: the oldest slot the
                                                     // traceback reads is the one this step would write
/* The clock loop's two gains. The straddle says how far the grid is from where the station's symbols
 * actually divide, and that error is shared: part of it moves the grid (proportional, which is what keeps
 * the decisions inside the plateau) and part of it moves the period (integral, which is the only part that
 * makes a station's rate error stop recurring). With the whole error on the grid the loop is proportional
 * alone, and a proportional-only loop has a steady-state rate error by construction - measured at 0.35 %
 * of a symbol left over on a station deliberately made 1 % fast, which cost half the decisions their
 * plateau. See the clk rows of the mfsk-stream table. */
#ifndef MFSK_PGAIN_NUM
#define MFSK_PGAIN_NUM     1           // grid gets e * NUM / DEN
#define MFSK_PGAIN_DEN     2
#define MFSK_IGAIN_NUM     1           // period gets e * NUM / DEN
#define MFSK_IGAIN_DEN     4
#endif
#ifndef MFSK_ACQ_SYMBOLS
/* How much audio the clock histogram wants before it is believed. Measured on the 26-character takes: at
 * 12 symbols the receiver loses the first four characters of a message (15 % of it), at 8 it loses two,
 * and at 6 it starts losing the lock at low SNR and once locked onto noise across the band where the 8
 * and 12 symbol settings refused. Two characters of a 15.6 baud MFSK16 message is about 0.5 s, which is
 * what it costs to have not been listening when the station keyed up. */
#define MFSK_ACQ_SYMBOLS   8
#endif
#define MFSK_RHO_STEP      4           // samples between rho evaluations
/* A crossover is believed between these two readings of the concentration: it has to fall far enough to
 * be a straddle rather than a wobble (a clean window between two equal tones is a third, and 1/tones is
 * what a window holding one tone in a wide bank leaves the others), and come back high enough that the
 * dip is over. Measured off the rho trace of a clean take; the table's SNR rows show what they cost at
 * the bottom, where the peak itself drops towards the recovery level and marks stop arriving. */
/* The block phase is accepted when a block's survivor path grew its distance by less than this per
 * trellis step, out of a maximum of two. Measured, not chosen: see the mfsk-stream table. */
#define MFSK_ALIGN_MAX     100         // metric per step, scaled by 100: reported, not used to align
#define MFSK_HUNT_CODES    10          // framed codes a block phase is judged on: about two blocks
#ifndef MFSK_DIP
#define MFSK_DIP           0.50f       // how deep the fall has to be
#endif
#ifndef MFSK_RECOVER
#define MFSK_RECOVER       0.65f       // how far back up before the dip is recorded
#endif

/* One member of the family. Everything under the geometry is the same code, so MFSK16 and MFSK8 are two
 * constant tables rather than two receivers, and the bench grades both out of one binary. The symbol
 * length in samples is derived from the spacing at MfskRx_Init, not stored, so a call at another sample
 * rate rebuilds the rotations and the grid instead of running on numbers that were measured at 12 kHz. */
typedef struct
{
    const char* name;
    float32_t spacing_hz;      // tone spacing, which the mode sets equal to the symbol rate
    float32_t base_hz;         // the lowest tone, which the caller aims
    int16_t   tones;           // 16 or 32
    int16_t   bits;            // log2(tones)
} MfskRx_Geometry;

extern const MfskRx_Geometry MfskRx_Mfsk16;
extern const MfskRx_Geometry MfskRx_Mfsk8;

typedef struct
{
    const MfskRx_Geometry* g;

    /* ---- the tone bank -------------------------------------------------------------------- */
    float32_t acc_i[MFSK_MAX_TONES], acc_q[MFSK_MAX_TONES];
    float32_t rot_i[MFSK_MAX_TONES], rot_q[MFSK_MAX_TONES];   // c_k
    // One symbol of samples, kept so the bank can subtract the sample that just fell out of its window.
    // float and not int16: rho is a ratio, so nothing here depends on the absolute scale, and the float
    // audio the SITOR and Hell ports are fed (unit amplitude in the bench, the driver's own scale in the
    // radio) has to survive the round trip through this array. An int16 ring quantised a 0.4 amplitude
    // take to zero and the bank ran on dust.
    float32_t ring[MFSK_MAX_SYM];
    int32_t   ridx;
    int32_t   sym, period, period_nom;                        // samples: nominal, tracked, and its clamp
    uint32_t  n;                                              // samples since init

    /* ---- concentration -------------------------------------------------------------------- */
    float32_t rho;                                            // at the last evaluation
    int32_t   win_tone;                                       // and which tone won it

    /* ---- the clock, found from where one tone hands over to the next --------------------------
     * Concentration is a poor phase estimator and the first run of the table showed why: rho sits at
     * 1.000 over a plateau a tenth of a symbol wide each side of the aligned window and only falls to a
     * half half a symbol away, so its argmax lands wherever the noise put it. The *crossover* is the
     * sharp feature. A window of one symbol straddling two symbols by the fractions f and 1-f holds the
     * two tones' energies in that ratio, and with equal amplitude tones the two are equal at f = 1/2,
     * which is a point a few samples wide rather than a plateau. So the histogram counts where the
     * winning tone changed, modulo the nominal symbol, and a decision goes half a symbol before such a
     * change: the window ending there holds one whole symbol. Same family of estimator as the SITOR-B
     * receiver's folded transitions, and for the same reason - the data says nothing, the timing says
     * everything, and neither depends on the receiver agreeing with itself. */
    uint16_t  hist[MFSK_MAX_SYM / MFSK_RHO_STEP];             // crossovers, by position in the symbol
    int32_t   nbins, acq_symbols;
    int32_t   changes;                                        // confirmed crossovers since init
    int32_t   acq_peak, acq_second, acq_phase;                // the histogram's reading, for the table
    float32_t rho_min;                                        // the dip being watched for
    int32_t   dip_below_at;                                   // sample the fall through MFSK_DIP started at
    int32_t   dip_centre;                                     // middle of the straddle, the timing mark
    int32_t   dip_last;                                       // the mark the lock was anchored on
    int32_t   dip_pending;                                    // a straddle is in progress
    int32_t   anchor;                                         // absolute sample a symbol boundary sat at
    int32_t   edge_k, edge_skips;                             // whole symbols a correction moved the grid
    int32_t   phase_off;                                      // where in the symbol crossovers are seen
    int32_t   next_dec;                                       // sample the next decision is due at
    int32_t   edge_err, edge_err_max;                         // crossover error against the grid
    int32_t   pulls;                                          // corrections applied since lock

    /* ---- the block, the trellis and the alphabet ------------------------------------------ */
    uint8_t   block[MFSK_SYM_PER_BLOCK];                      // winning tone per symbol
    int32_t   have;                                           // symbols so far in this block
    /* The interleaver is a transpose over a block of eight symbols, so knowing where the symbols fall is
     * not enough: the receiver has to know which group of eight the transmitter counted them in. There
     * are eight answers and nothing in the audio says which - the tones look the same in every one of
     * them - so the receiver tries them. The test is the code's own: feed the block to the trellis and
     * look at what the survivor's distance grew by, which is the number of disagreements between the
     * received bits and the closest path that fits the generator polynomials. Right phase and clean
     * audio, that is near zero. Wrong phase and the bits are permuted between branches, which the code
     * cannot follow, and it sits near one - half of the two bits per step. Two bad blocks in a row and
     * the run restarts one symbol later, which walks the whole set in eight goes. */
    int32_t   pending;                                        // decisions to discard before the run
    int32_t   signal_at;                                      // sample the caller says the carrier came up
    int32_t   keyup_set;                                      // at: sample 0 is a legitimate answer
    int32_t   sym_ref_set;                                    // the keyup phase has been applied
    int32_t   block_phase;                                    // decisions the keyup asked the run to wait                                    // the keyup phase has been applied
    int32_t   bad_blocks;                                     // consecutive blocks that failed the test
    int32_t   tries;                                          // phases tried since the clock locked
    int32_t   blocks_run;                                     // blocks fed to the trellis since the run
    int32_t   aligned;                                        // a phase has passed
    int32_t   blk_metric, blk_steps;                          // the test itself, per block
    int32_t   blk_valid, blk_codes;                           // varicode validity, per block
    int32_t   win_valid, win_total;                           // and over the window the hunt judges on
    int32_t   char_ready;                                       // set by the framer, returned by Sample
    int32_t   codes_valid;                                    // framed codes that are in the table
    int32_t   codes_total;                                    // and all framed codes
    int32_t   metric_per_step;                                // and its reading, scaled by 100
    int32_t   symbol_index;                                   // decisions since the clock locked
    int32_t   decisions_taken;                                // and ever, for the grid arithmetic
    int32_t   aligned_symbol;                                 // decision the accepted phase started at
    uint16_t  metric[2][64];
    uint8_t   vmem[MFSK_MEM_SLOTS][8];                      // one bit per state per step
    uint32_t  steps;                                          // trellis steps taken
    int32_t   emit_bit;                                       // bit the traceback is about to hand over
    uint32_t  emitted;                                        // bits handed over
    uint32_t  characters;                                     // and characters among them
    int32_t   idle;                                           // NULs decoded: message boundaries
    unsigned  acc;                                            // varicode accumulator
    int       len;                                            // and its length

#ifdef HOST_BENCH
    /* Only in the bench build: the decided tone indices, so a table can line the receiver's symbols up
     * against the generator's and see whether a decode that is wrong is wrong in the clock, in the
     * trellis, or in the framing. Nothing in the radio reads this and it is not in its image. */
    uint8_t   dbg_tone[512];
    uint32_t  dbg_n;
    int32_t   dbg_at[512];
    uint8_t   dbg_bits[2048];
    uint32_t  dbg_bits_n;
#endif

    /* ---- what the radio prints, and the gate reads ----------------------------------------- */
    /* A block of eight symbols is 16 information bits, which is three or four characters, and they all
     * arrive on the sample that completes the block: the interleaver cannot be read before its last
     * symbol is in. So the receiver hands characters over through a small queue rather than one slot,
     * and MfskRx_Sample's return value means "come and look", not "there is exactly one". Out_char is
     * the last character popped, kept so a caller that only ever wants the newest one can read it. */
    char      fifo[MFSK_FIFO];
    int32_t   fifo_in, fifo_out;
    char      out_char;                                       // the last character MfskRx_GetChar gave
    int32_t   locked;                                         // a symbol clock has been found
    float32_t sumsq;                                          // audio energy, for the gate's SNR
    uint32_t  symbols, heard;                                 // decided, and with the tone over half of it
    float32_t conf;                                           // running mean of rho at the decisions
    float32_t f_err;                                          // last leakage-asymmetry reading, Hz
    uint32_t  f_reads;                                        // decisions it was read at
    uint8_t   tone_seen[MFSK_MAX_TONES / 8];                  // which tones have ever won
    int32_t   tones_distinct;
} MfskRx;

/* Characters the receiver prints are the mode's own: the IZ8BLY MFSK Varicode. The table lives here, in
 * the file the radio compiles, and support/digi/mfsk_common.c reads it from here, so the measurement and
 * the receiver cannot disagree about what a code point means. Each entry is the code with the framing
 * "00" stripped. */
extern const char* const MfskVaricode[128];

/* the character a code stands for, -1 when the bits are not in the table (0 is the NUL, the idle) */
int MfskRx_VaricodeChar(unsigned code, int len);

/**
 * Initialise for one member of the family. `base_hz` aims the whole tone grid, which is where a tuning
 * error enters this mode: the caller is responsible for it, because spacing and symbol length together
 * decide how far off the grid may be before a symbol lands between two tones, and the reference modem's
 * table measures exactly where that is (half a spacing is fatal: 93.1 % of the message wrong on MFSK16,
 * 96.8 % on MFSK8).
 */
void MfskRx_Init(MfskRx* s, const MfskRx_Geometry* g, float32_t sample_rate_hz, float32_t base_hz);

/**
 * One audio sample. Returns 1 and sets s->out_char when a character has been decoded. Characters come
 * out MFSK_TRACE_STEPS trellis steps and up to one interleaver block behind the audio that carried
 * them, so the caller keeps feeding samples after the transmitter stops: about 3.5 s on MFSK8.
 */
int MfskRx_Sample(MfskRx* s, float32_t x);

/** Tell the receiver that a transmitter keyed up at the sample it has counted to now. The interleaver
 * counts its blocks from the start of the message, and nothing in the audio says where that start was -
 * all eight phases sound identical - so a receiver that is told saves itself the hunt, which costs about
 * five blocks of text per attempt. Call it again on the next carrier, or not at all and the receiver
 * falls back to hunting. Setting it before any samples have arrived means "this audio starts with the
 * transmission", which is what a bench take and a squelch-gated caller both mean. */
void MfskRx_Keyup(MfskRx* s);

/** One decoded character, or -1 when the queue is empty. Call it in a loop after MfskRx_Sample returns
 * 1: a single sample can complete a whole interleaver block and so deliver several characters. */
int MfskRx_GetChar(MfskRx* s);

/* 1 once the histogram has found a symbol clock worth following. */
static inline int MfskRx_Locked(const MfskRx* s) { return s->locked; }

/* The tracked period, and how far it has had to move from nominal in parts per million of the symbol
 * rate: the station's rate error, which is what "MFSK8 ... suffers more from Doppler" is about. */
static inline int MfskRx_Period(const MfskRx* s) { return s->period; }
static inline int MfskRx_RatePpm(const MfskRx* s)
{
    return s->period_nom
         ? (int)(1000000.0f * (float32_t)(s->period - s->period_nom) / (float32_t)s->period_nom) : 0;
}

/* Aged share of decisions whose winning tone held more than half the energy. 1.0 is every symbol heard;
 * it is the number to watch for a lock that has quietly walked off the signal. */
static inline float32_t MfskRx_Confidence(const MfskRx* s) { return s->conf; }

/* Which way and how far the station sits from where the bank is aimed, Hz, measured from the leakage into
 * the two tone filters either side of whatever tone just won. Reported, never corrected: the bank is rounded
 * onto the receiver's own grid at init and must stay there, and the thing this number is for is the dial,
 * which has no grid to be on. Positive means the station is above the bank, which means the operator (or a
 * snap loop) has to move the receiver's frequency up by about that much for the comb to centre itself.
 *
 * The estimate is free at the decision instants, because a window exactly one symbol long is orthogonal to
 * every other tone of the comb - spacing equals symbol rate, the mode's own arithmetic - so a station that
 * sits dead centre leaks into neither neighbour, and a station a fraction of a spacing off leaks unequally.
 * It is only trustworthy once the clock is locked, since a mistimed window leaks for that reason instead. */
float32_t MfskRx_TuneHz(const MfskRx* s);

/* Every tone in the bank has won at least once since init. MFSK16 gets there in a dozen characters;
 * MFSK8's bank is 32 wide, so it wants a couple of hundred symbols, which makes this a report and not a
 * gate. */
static inline int MfskRx_TonesOK(const MfskRx* s) { return s->tones_distinct >= s->g->tones; }

/* 1 when the block-phase hunt has settled on a phase the trellis agrees with. */
static inline int MfskRx_Aligned(const MfskRx* s) { return s->aligned; }

#ifdef HOST_BENCH
/** Push one symbol's tone index straight into the coding, bypassing the audio and the clock. Lets the
 * bench tell a receiver that cannot keep time from one that cannot read its own trellis. */
int MfskRx_Force(MfskRx* s, int tone);
#endif

#endif

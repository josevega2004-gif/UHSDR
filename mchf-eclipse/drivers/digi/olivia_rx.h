/* Olivia, received one sample at a time.
 *
 * Olivia is the other half of the same family as the two MFSK members in mfsk_rx.c: a harmonic comb of
 * tones spaced by exactly the symbol rate, so a window one symbol long is orthogonal to every tone of the
 * bank except the one being transmitted.  What Olivia spends its comb on is different - thirty-two tones
 * carry five bits a symbol, and instead of a convolutional code across time it spreads each character
 * across a whole block of sixty-four symbols along the rows of a Hadamard matrix - but everything in this
 * file below the decision instant is that same arithmetic, and the clock, the bank and the grid it is
 * pinned to work exactly the way the MFSK ones do.
 *
 * Like mfsk_rx.c and unlike the reference modem in support/digi/olivia.c, this takes samples, not a buffer:
 * support/digi grades the coding, this file is what the radio runs.  The bench verb `olivia-stream` is the
 * seam between them.
 *
 * A block is sixty-four symbols, which at 31.25 baud is two seconds, and it holds five characters.  That
 * is the mode's error-correcting structure and also its latency: nothing is printed until a whole block has
 * gone by.  The cost is worth stating plainly, because it is the reason this receiver is slower to say
 * anything than the FSK modems beside it: the first characters arrive two seconds after the clock locks,
 * and every five characters after that take another two.
 */

#ifndef OLIVIA_RX_H
#define OLIVIA_RX_H

#include <stdint.h>
#include "arm_math.h"

/* The mode's own numbers.  Thirty-two tones a baud apart, so 1 kHz of bank, 31.25 Bd, and a symbol of
 * exactly 384 samples at the 12 kHz the digi seam runs at - 12000 / 31.25, no rounding involved, which is
 * what makes the sliding DFT below exact. */
#define OL_RX_TONES      32
#define OL_RX_BITS       5
#define OL_RX_BLOCK      64           // symbols in a Walsh block
#define OL_RX_CHARS      5            // characters in a block
#define OL_RX_SPACING_HZ 31.25f

/* Where the first tone sits in the receiver's audio, and the number the reference modem uses.  The aim is
 * forced onto the bank's own grid by OlRx_Init - a whole number of cycles per window is not a stylistic
 * choice, see mfsk_rx.c and the README - and 937.5 Hz is thirty cycles of a 384 sample window.  The
 * generator starts its comb 2.5 Hz lower, which the receiver reads as a station a twelfth of a spacing
 * high, inside the range in which the table says the copy is exact; the needle is expected to report
 * something close to that 2.5 Hz on an otherwise centred take, and the stream table checks it does. */
#define OL_RX_BASE_HZ    937.5f

#define OL_RX_MAX_SYM    512          // samples in a symbol, with room for a tracked rate error
#define OL_RX_TAPS       OL_RX_TONES   // one coefficient per tone per direction, the same shape as MFSK
#define OL_RX_FIFO       16           // a block is worth five characters at once   
// Once a symbol, not once every few samples. The marks this receiver times on - the fall in concentration
// as a window slides from one tone into the next - arrive exactly once per symbol, and a detector that
// looks more often than that sees the same straddle several times and, worse, can lose one to a fade and
// never notice. Measured at a quarter symbol: the first decisions were 313, 345, 363, 373 samples apart on
// clean audio with the grid converging all the way, which is a clock that has to chase its own tail.
#define OL_RX_RHO_STEP   4            // samples between looks at the bank: a quarter symbol at 12 kHz,
                                      // which is what the straddle interpolation below is measured in,
                                      // and what the timing histogram is binned by
#define OL_RX_ACQ_SYMBOLS 4           // straddles the clock histogram wants (a block is 64, so this is
                                      // cheap: four symbols is a tenth of a block)
#define OL_RX_MIN_SEED    24u         // a bin must be seen this often before it can win the histogram:
                                      // with a look every quarter symbol, eight straddles put eight
                                      // counts in the right bin and nowhere else, which noise does not
// A bank of thirty-two orthogonal filters spreads a straddle over a wide part of the symbol, because each
// filter is only sixteen of those tones wide and the two tones being covered are neighbours in a dense
// comb: measured, rho goes 0.99 on a settled window, 0.82 at the quarter symbol point either side, 0.70
// a twelfth either side, and its minimum at the middle is somewhere around two thirds - lower than MFSK16's
// half a symbol of the same measurement, because a mistuned window here leaks into more of the bank. The
// thresholds have to sit inside that, and the centre of the fall is what matters, not how deep it goes.
/* The straddle detector is relative, not absolute.  Concentration is the loudest tone's share of the
 * window, and with thirty-two tones that share is around 0.85 on a clean take and around 0.1 in noise as
 * loud as the signal - so a threshold fixed in absolute terms sees a fall through 0.88 on the clean take
 * and never sees one at all below about 10 dB, which is exactly where the mode is worth having. Measured
 * at zero dB with the old pair: no straddles recorded in the whole of a fifteen second take. What carries
 * the boundary is that the concentration *falls*, relative to what this station is doing now, so the pair
 * below is a fraction of a tracked peak. */
#define OL_RX_DIP        0.88f        // kept as the floor a peak must clear, below which there is nothing
#define OL_RX_RECOVER    0.93f
#define OL_RX_DIP_REL    0.60f        // opening a straddle: concentration under this times the peak
#define OL_RX_RECOVER_REL 0.80f       // closing it
#define OL_RX_REF_MIN    0.10f        // a station this weak is not a station, it is the noise floor

typedef struct
{
    /* ---- the bank -------------------------------------------------------------------------- */
    float32_t acc_i[OL_RX_TONES], acc_q[OL_RX_TONES];
    float32_t rot_i[OL_RX_TONES], rot_q[OL_RX_TONES];     // c_k = e^(-j 2 pi f_k / fs)
    float32_t ring[OL_RX_MAX_SYM];                        // the window, newest at n % sym
    float32_t base_hz;
    float32_t fs;

    /* ---- the symbol clock, acquired and then followed -------------------------------------- */
    uint32_t  n;                                          // samples since init
    int32_t   sym, period, period_nom;                    // nominal symbol length, and the tracked one
    int32_t   anchor, next_dec;                           // last boundary, and when the next is due
    uint16_t hist[OL_RX_MAX_SYM / OL_RX_RHO_STEP];        // where in the symbol the straddles fall
    int32_t   nbins;                                      // histogram bins, one per RHO_STEP samples
    int32_t   acq_symbols;                                // straddles before a clock is believed
    uint32_t  changes;                                    // straddles seen
    int32_t   phase_off;                                  // histogram centre, in samples
    uint8_t   dip_pending;                                // the fall is in progress
    int32_t   dip_below_at;
    int32_t   dip_centre, dip_last;                       // its middle, and the last one used
    float32_t rho, rho_prev;                              // concentration now, and at the previous look
    int32_t   win_tone;                                   // and which tone owns it
    int32_t   locked;

    /* ---- what the block is built from ------------------------------------------------------ */
    float     soft[OL_RX_BLOCK][OL_RX_BITS];              // the five bits of each symbol in the block
    int32_t   have;                                       // symbols written into soft
    int32_t   blk;                                        // blocks completed

    /* ---- block phase: where in the sixty-four the transmitter's blocks start ---------------- */
    int32_t   keyup_set;                                  // the caller said where the transmission began
    uint32_t  signal_at;                                  // and when, in samples
    int32_t   anchor_sym;                               // the symbol index, counted from the keyup, of the
                                                        // first decision the recovered grid will make                                 // symbols of the message since the keyup, counted
    int32_t   block_phase;                                // symbols to drop before the first whole block
    int32_t   phase_set;
    int32_t   header_seen;                              // the length header has been asked about, once                                  // decided, by keyup or by the hunt
    int32_t   hunt_off;                                   // the offset the hunt is currently judging

    /* ---- hand-over -------------------------------------------------------------------------- */
    char      fifo[OL_RX_FIFO];
    int32_t   fifo_in, fifo_out;
    char      out_char;                                   // last character given out
    int32_t   char_ready;                                 // 1 from Sample when characters are waiting
    int32_t   idle;                                       // consecutive empty blocks, for the caller's drain
    uint32_t  characters;                                 // ever

    /* ---- reports ---------------------------------------------------------------------------- */
    uint32_t  symbols, heard;                             // decided, and with the tone over half the energy
    float32_t conf;
    float32_t rho_ref;                                // tracked peak of concentration, the straddle ruler                                       // running mean of rho at the decisions
    float32_t f_err;                                      // tuning needle, Hz
    uint32_t  f_reads;
    int32_t   acq_peak, acq_second;                       // what the histogram looked like at lock
    int32_t   edge_err_max, edge_skips, pulls;

#ifdef HOST_BENCH
    uint8_t   dbg_tone[512];
    uint8_t   dbg_dec[64];                              // idea two: the tone the bank chose, per decision
    uint32_t  dbg_n;
#endif
} OlRx;

/* Initialise the bank for the 12 kHz stream the digi seam runs, aiming the comb at `base_hz` (the receiver
 * rounds it onto its own grid, so any reasonable value works). */
void OlRx_Init(OlRx* s, float32_t sample_rate_hz, float32_t base_hz);

/* One sample.  Returns 1 when characters are waiting in the queue, which happens five at a time at the end
 * of each sixty-four symbol block, so callers must drain with OlRx_GetChar rather than assume one. */
int OlRx_Sample(OlRx* s, float32_t x);

/* The next received character, or -1 when the queue is empty. */
int OlRx_GetChar(OlRx* s);

/* Tell the receiver that a transmission is starting here.  A block of sixty-four symbols has sixty-four
 * possible alignments and nothing in the audio prefers one over another, so a receiver that is told reads
 * the first block cleanly; one that is not has to try them, which costs two seconds per attempt. */
void OlRx_Keyup(OlRx* s);

static inline int OlRx_Locked(const OlRx* s) { return s->locked; }
static inline int OlRx_Period(const OlRx* s) { return s->period; }
static inline int OlRx_RatePpm(const OlRx* s)
{
    return s->period_nom
         ? (int)(1000000.0f * (float32_t)(s->period - s->period_nom) / (float32_t)s->period_nom) : 0;
}
static inline float32_t OlRx_Confidence(const OlRx* s) { return s->conf; }

/* Which way and how far the station sits from the bank, in hertz: the asymmetry of the leakage into the two
 * tone filters either side of the winner.  Reported, never corrected - see mfsk_rx.c, which has the whole
 * argument.  Positive means the station is above where the receiver is aimed. */
static inline float32_t OlRx_TuneHz(const OlRx* s) { return s->f_err; }

/* How many whole blocks the receiver has read, and how many of its symbols had a tone over half the energy
 * - the same "heard" figure the reference table prints. */
static inline int OlRx_Blocks(const OlRx* s) { return s->blk; }
static inline int OlRx_Aligned(const OlRx* s) { return s->phase_set; }

#endif /* OLIVIA_RX_H */

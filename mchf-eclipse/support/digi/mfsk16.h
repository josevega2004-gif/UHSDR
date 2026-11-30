// MFSK16 as a reference modem for the bench, in the same spirit as wefax.c and navtex.c: it exists
// to be measured, not to run on the radio. See the README section for what is the mode and what is
// this bench's stand-in for it.

#ifndef MFSK16_H
#define MFSK16_H

#include <stddef.h>
#include <stdint.h>
#include "arm_math.h"
#include "mfsk_common.h"

// The measurements one take through a MFSK member produces. It is the family's struct, not this
// member's - see mfsk_common.h - and the name is kept because every row of the MFSK16 table, the
// recording path and the README are written in terms of it.
typedef mfsk_result_t mfsk16_result_t;

// Text to audio at 12 kHz: 16 tones 15.625 Hz apart from 1 kHz up, 15.625 Bd, one tone per symbol.
// `tune_hz` moves the tone grid, which is where a tuning error enters this mode.
size_t Bench_Mfsk16Generate(float32_t* out, size_t cap, const char* text, float tune_hz);

// The same take with the symbol length scaled by clk_pct and the tone frequencies left where they are:
// a pure bit-clock error, which is the thing a whole-take receiver cannot follow and a tracked one can.
size_t Bench_Mfsk16GenerateClk(float32_t* out, size_t cap, const char* text, float tune_hz,
                               float clk_pct);

// The receiver fits the symbol phase, decides each symbol by which tone holds the energy, undoes the
// interleaver, runs the Viterbi decoder and frames the result with the Varicode table.
int Bench_Mfsk16Decode(const float32_t* x, size_t n, char* out, size_t out_sz, mfsk16_result_t* res);

// How many samples that decode can take: the trellis keeps a predecessor per state per step, and a
// longer take is refused rather than read short, so a recording bigger than this has to be cropped
// and the crop reported.
size_t Bench_Mfsk16MaxSamples(void);

#endif

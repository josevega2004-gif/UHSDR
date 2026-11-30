// MFSK8 as a reference modem for the bench, in the same spirit as mfsk16.c: it exists to be measured,
// not to run on the radio. See the README section for what is the mode and what is this bench's
// stand-in for it.

#ifndef MCHK_DIGI_MFSK8_H
#define MCHK_DIGI_MFSK8_H

#include <stddef.h>
#include <stdint.h>

#include "arm_math.h"
#include "mfsk16.h"          // mfsk16_result_t, which is the family's measurement set

// Text to audio at 12 kHz: 32 tones 7.8125 Hz apart from 1 kHz up, 7.8125 Bd, one tone per symbol.
// `tune_hz` moves the tone grid, which is where a tuning error enters this mode.
size_t Bench_Mfsk8Generate(float32_t* out, size_t cap, const char* text, float tune_hz);

// See Bench_Mfsk16GenerateClk: the transmitter's symbols longer or shorter than a nominal 1536.
size_t Bench_Mfsk8GenerateClk(float32_t* out, size_t cap, const char* text, float tune_hz,
                              float clk_pct);

// The receiver is MfskDecode from mfsk_common.c: symbol phase, hard tone decisions, deinterleave,
// Viterbi, Varicode framing.
int Bench_Mfsk8Decode(const float32_t* x, size_t n, char* out, size_t out_sz, mfsk16_result_t* res);

// How many samples that decode can take. See Bench_Mfsk16MaxSamples.
size_t Bench_Mfsk8MaxSamples(void);

#endif

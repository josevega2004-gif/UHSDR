// MFSK16 reference modem for the digi bench.
//
// The mode: sixteen tones 15.625 Hz apart, keyed one tone per symbol at 15.625 baud, so a symbol is
// 64 ms and four bits, and the whole signal is 234 Hz wide plus the tone itself. What makes MFSK16
// work at all is the forward error correction and the interleaver: a symbol that survives is worth
// four bits, and a symbol lost to a burst is worth nothing unless the bits it carried were spread over
// its neighbours. The bench keeps that structure: a rate 1/2 constraint length 7 convolutional code, a
// block interleaver over eight symbols, and hard decisions from the tone energies.
//
// All of that lives in mfsk_common.c, shared with MFSK8 so that the two members of the family are
// measured on one code and one alphabet and differ only in tone geometry: the IZ8BLY MFSK Varicode as
// published by Murray Greenman ZL1BPU ("The IZ8BLY MFSK Varicode", 10 July 2000, cut from Nino IZ8BLY's
// source), the encoder, the interleaver, the Viterbi decoder, and the framer that reads characters out
// of a 1 following a run of at least two zeros.
//
// Two things here are still the bench's and the README says so: the interleaver is a block of eight
// symbols rather than the mode's ten concatenated 4x4 diagonal interleavers, and the take ends with a
// NUL, the idle character fldigi sends when it has nothing to transmit, followed by one start bit. A
// NUL is needed because codes may end in zeros (every digit does): zero padding after the text is
// indistinguishable from the tail of the last code, and no amount of it can mark the end.

#include "mfsk16.h"

#include "mfsk_common.h"

static const mfsk_geom_t mf_geom =
{
    .tones = 16, .bits = 4, .spacing_hz = 15.625, .base_hz = 1000.0, .symbol_samples = 768,
};

size_t Bench_Mfsk16MaxSamples(void) { return MfskMaxSamples(&mf_geom); }

size_t Bench_Mfsk16Generate(float32_t* out, size_t cap, const char* text, float tune_hz)
{
    return MfskGenerate(&mf_geom, out, cap, text, tune_hz);
}

size_t Bench_Mfsk16GenerateClk(float32_t* out, size_t cap, const char* text, float tune_hz,
                           float clk_pct)
{
    return MfskGenerateClk(&mf_geom, out, cap, text, tune_hz, clk_pct);
}

int Bench_Mfsk16Decode(const float32_t* x, size_t n, char* out, size_t out_sz, mfsk16_result_t* res)
{
    return MfskDecode(&mf_geom, x, n, out, out_sz, res);
}

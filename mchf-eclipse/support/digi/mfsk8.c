// MFSK8 reference modem for the digi bench. See the README section for what is the mode and what is
// this bench's stand-in for it.
//
// MFSK8 is the slower, more sensitive half of the MFSK16 family, and the name is about the symbol
// rate rather than the tone count: thirty two tones 7.8125 Hz apart, one tone per symbol at 7.8125
// baud, so a symbol is 128 ms and five bits (Murray Greenman ZL1BPU's mode page at w1hkj.org: "MFSK
// tone spacing is in both cases equal to the symbol rate (15.625 Hz and 7.8125 Hz)", "MFSK8 has five
// bits per symbol"). Five bits over 128 ms is 39 b/s of modulation, half of it code, which is why
// fldigi's mode table rates the mode at 36 wpm against MFSK16's 58. The rest of that page's claim -
// "MFSK8 has improved sensitivity, but is very difficult to tune" - is what the table is for: the
// spacing being one cycle per symbol means the grid it has to be found on is 7.8125 Hz wide, where
// MFSK16 is allowed to be 15.625 Hz wrong.
//
// Everything that is not tone geometry is shared with MFSK16 through mfsk_common.c - the IZ8BLY
// Varicode, the rate 1/2 constraint length 7 code, the block interleaver over eight symbols, the
// Viterbi decoder, the framer - so a difference between the two tables is a difference between the
// modulations, not between two implementations.

#include "mfsk8.h"

#include "mfsk_common.h"

static const mfsk_geom_t m8_geom =
{
    .tones = 32, .bits = 5, .spacing_hz = 7.8125, .base_hz = 1000.0, .symbol_samples = 1536,
};

size_t Bench_Mfsk8MaxSamples(void) { return MfskMaxSamples(&m8_geom); }

size_t Bench_Mfsk8Generate(float32_t* out, size_t cap, const char* text, float tune_hz)
{
    return MfskGenerate(&m8_geom, out, cap, text, tune_hz);
}

size_t Bench_Mfsk8GenerateClk(float32_t* out, size_t cap, const char* text, float tune_hz,
                           float clk_pct)
{
    return MfskGenerateClk(&m8_geom, out, cap, text, tune_hz, clk_pct);
}

int Bench_Mfsk8Decode(const float32_t* x, size_t n, char* out, size_t out_sz, mfsk16_result_t* res)
{
    return MfskDecode(&m8_geom, x, n, out, out_sz, res);
}

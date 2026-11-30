// The part of the MFSK family that every member shares, so that MFSK16 and MFSK8 are measured on the
// same coding and the same alphabet, and differ only in their tone geometry. See mfsk16.c, mfsk8.c.
//
//   - the IZ8BLY MFSK Varicode, self-framing on a 1 after a run of at least two 0 bits;
//   - a rate 1/2, constraint length 7 convolutional code (octal 171 / 133);
//   - a block interleaver over eight symbols, written bits/symbol rows by eight columns and read down
//     the columns, so one lost symbol costs one coded bit in each of bits-per-symbol symbols;
//   - a hard-decision Viterbi over that stream;
//   - the Varicode framer that turns the decoded bit stream back into characters.
//
// Host only. None of this is the firmware's receiver; drivers/digi/<mode>_rx.c is, when there is one.
#ifndef MCHK_DIGI_MFSK_COMMON_H
#define MCHK_DIGI_MFSK_COMMON_H

#include <stddef.h>
#include <stdint.h>

#include "bench.h"

#define MF_SYM_PER_BLOCK 8        // symbols per interleaver block, both members
#define MF_MAX_STEPS     4096     // trellis steps: the longest take the bench's arrays are sized for

// the IZ8BLY MFSK Varicode indexed by 7 bit ASCII, with the framing "00" stripped. Codes 30, 31 and
// 127 end in a zero in the published table, which the framing cannot represent; they are control
// codes the bench never sends.
extern const char* const Mf_Varicode[128];

// the character a code stands for, -1 when the bits are not in the table (0 is the NUL, the idle)
int Mf_VaricodeChar(unsigned code, int len);

// Varicode-encode text, framing every character with "00" and ending the take with the idle NUL plus
// one start bit, then the padding zeros the interleaver needs to fill the last block. Returns the
// number of information bits, which is a multiple of bits * MF_SYM_PER_BLOCK / 2, or 0 when the text
// does not fit in cap bytes of bits_out.
size_t Mf_EncodeText(const char* text, int max_chars, int bits_per_symbol, uint8_t* bits, size_t cap);

// rate 1/2, K = 7: state is the last six bits, outputs the two generator parities of the seven
void Mf_Conv(const uint8_t* in, size_t nbits, uint8_t* out);

// Blocks of MF_SYM_PER_BLOCK symbols, `bits` coded bits a symbol. Written as `bits` rows of eight and
// read down the columns, so the `bits` bits one symbol carries come from `bits` places eight apart in
// the code stream: a burst that wipes out a run of symbols scatters its damage over the whole block
// instead of concentrating it, and a rate 1/2 code can repair scattered bits but not a hole.
void Mf_Interleave(const uint8_t* in, uint8_t* out, size_t blocks, int bits);
void Mf_Deinterleave(const uint8_t* in, uint8_t* out, size_t blocks, int bits);

// hard-decision Viterbi: two coded bits a step, one information bit out per step. Returns the number
// of steps decoded, 0 when the stream is longer than the path memory.
size_t Mf_Viterbi(const uint8_t* coded, size_t nbits, uint8_t* out);

// Walk `nbits` decoded information bits and print the characters they frame out of, stopping at the
// idle NUL. Returns the characters written and counts the characters framed, including that NUL.
size_t Mf_Framing(const uint8_t* info, size_t nbits, char* out, size_t out_sz, unsigned* characters);

/* ---- the tone geometry, and the engine that is the same for every member ---- */

typedef struct
{
    int    tones;             // 16, 32
    int    bits;              // bits per symbol = log2(tones)
    double spacing_hz;        // tone spacing, which the mode sets equal to the symbol rate
    double base_hz;           // the lowest tone
    int    symbol_samples;    // one symbol at 12 kHz: 1 / spacing_hz
} mfsk_geom_t;

typedef struct
{
    unsigned symbols;         // symbols read
    unsigned tones_ok;        // symbols whose winning tone held more than half the energy
    unsigned bits;            // coded bits read
    unsigned viterbi_bits;    // decoded information bits
    unsigned characters;      // Varicode characters framed out of them
    int      phase;           // the symbol alignment it chose, samples
} mfsk_result_t;

// Text to audio at 12 kHz. `tune_hz` moves the tone grid, which is where a tuning error enters this
// mode. Returns the samples written, 0 when the take will not fit in `cap`.
size_t MfskGenerate(const mfsk_geom_t* g, float32_t* out, size_t cap, const char* text, float tune_hz);

// The same take with the *symbol length* scaled by clk_pct and the tone frequencies left alone: a pure
// bit-clock error, which is what a streaming receiver has to follow and what the reference modem, which
// fits one phase for a whole take, cannot. A frequency scale (a real Doppler or a common clock between
// carrier and symbol rate) moves the grid as well, and the tuning rows are where that is measured.
size_t MfskGenerateClk(const mfsk_geom_t* g, float32_t* out, size_t cap, const char* text,
                       float tune_hz, float clk_pct);

// The receiver fits the symbol phase, decides each symbol by which tone holds the energy, undoes the
// interleaver, runs the Viterbi decoder and frames the result with the Varicode table.
int MfskDecode(const mfsk_geom_t* g, const float32_t* x, size_t n, char* out, size_t out_sz,
               mfsk_result_t* res);

// How many samples MfskDecode can take for this geometry: the trellis keeps a predecessor per state
// per step, and a longer take is refused rather than read short.
size_t MfskMaxSamples(const mfsk_geom_t* g);

#endif

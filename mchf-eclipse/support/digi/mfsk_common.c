// See mfsk_common.h. This is mfsk16.c's coding moved verbatim, with the number of bits a symbol
// carries turned into a parameter, so that MFSK8 and MFSK16 are measured on one code and one alphabet.
#include "mfsk_common.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MF_G1 0x79u        // octal 171
#define MF_G2 0x5Bu        // octal 133

const char* const Mf_Varicode[128] =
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

int Mf_VaricodeChar(unsigned code, int len)
{
    for (int c = 0; c < 128; c++)
    {
        const char* p = Mf_Varicode[c];
        if (!p || (int)strlen(p) != len) continue;
        unsigned v = 0;
        for (; *p; p++) v = (v << 1) | (unsigned)(*p - '0');
        if (v == code) return c;
    }
    return -1;
}

static int mf_parity(unsigned v)
{
    v ^= v >> 4;
    v ^= v >> 2;
    v ^= v >> 1;
    return (int)(v & 1u);
}

void Mf_Conv(const uint8_t* in, size_t nbits, uint8_t* out)
{
    unsigned state = 0;
    for (size_t i = 0; i < nbits; i++)
    {
        const unsigned full = (state << 1) | (unsigned)in[i];
        out[2 * i]     = (uint8_t)mf_parity(full & MF_G1);
        out[2 * i + 1] = (uint8_t)mf_parity(full & MF_G2);
        state = full & 0x3Fu;
    }
}

size_t Mf_EncodeText(const char* text, int max_chars, int bits, uint8_t* bits_out, size_t cap)
{
    const size_t len = strlen(text);
    const int nchars = (int)len > max_chars ? max_chars : (int)len;
    const size_t block_info = (size_t)(MF_SYM_PER_BLOCK * bits / 2);
    // The longest code in the table is ten bits plus its delimiter, the tail is the NUL with its
    // delimiter and one start bit, and the padding fills a block: refuse a text that cannot fit
    // rather than write past the caller's buffer and return a length that means nothing.
    if (cap < (size_t)nchars * 12u + 14u + block_info) return 0;
    size_t nb = 0;

    for (int i = 0; i < nchars; i++)
    {
        int c = (unsigned char)text[i];
        const char* p = c < 128 ? Mf_Varicode[c] : NULL;
        if (!p) p = Mf_Varicode['?'];
        for (; *p; p++) bits_out[nb++] = (uint8_t)(*p - '0');
        bits_out[nb++] = 0;
        bits_out[nb++] = 0;
    }
    // the idle NUL, then one start bit for the character after it: without a following 1 the NUL is
    // not framed, and without the NUL the padding zeros cannot say where the text ended
    for (const char* p = Mf_Varicode[0]; *p; p++) bits_out[nb++] = (uint8_t)(*p - '0');
    bits_out[nb++] = 0;
    bits_out[nb++] = 0;
    bits_out[nb++] = 1;
    while (nb % block_info) bits_out[nb++] = 0;
    return nb;
}

void Mf_Interleave(const uint8_t* in, uint8_t* out, size_t blocks, int bits)
{
    const size_t wide = (size_t)MF_SYM_PER_BLOCK * (size_t)bits;
    for (size_t b = 0; b < blocks; b++)
    {
        const uint8_t* src = in + b * wide;
        uint8_t* dst = out + b * wide;
        for (int r = 0; r < bits; r++)
            for (int c = 0; c < MF_SYM_PER_BLOCK; c++)
                dst[c * bits + r] = src[r * MF_SYM_PER_BLOCK + c];
    }
}

void Mf_Deinterleave(const uint8_t* in, uint8_t* out, size_t blocks, int bits)
{
    const size_t wide = (size_t)MF_SYM_PER_BLOCK * (size_t)bits;
    for (size_t b = 0; b < blocks; b++)
    {
        const uint8_t* src = in + b * wide;
        uint8_t* dst = out + b * wide;
        for (int r = 0; r < bits; r++)
            for (int c = 0; c < MF_SYM_PER_BLOCK; c++)
                dst[r * MF_SYM_PER_BLOCK + c] = src[c * bits + r];
    }
}

size_t Mf_Viterbi(const uint8_t* coded, size_t nbits, uint8_t* out)
{
    enum { S = 64 };
    const size_t steps = nbits / 2;
    static unsigned metric[2][S];
    static uint8_t pred[MF_MAX_STEPS * S];
    static uint8_t pick[MF_MAX_STEPS * S];
    if (steps > MF_MAX_STEPS) return 0;
    for (int s = 0; s < S; s++) metric[0][s] = 0xFFFFu;
    metric[0][0] = 0u;              // the encoder starts in the all zero state, and nothing else does

    for (size_t t = 0; t < steps; t++)
    {
        unsigned* cur = metric[(t + 1) & 1];
        const unsigned* prev = metric[t & 1];
        const int r1 = coded[2 * t], r2 = coded[2 * t + 1];
        for (int s = 0; s < S; s++) cur[s] = 0xFFFFu;
        for (int st = 0; st < S; st++)
        {
            if (prev[st] >= 0xFFFFu) continue;
            for (int b = 0; b < 2; b++)
            {
                const unsigned full = ((unsigned)st << 1) | (unsigned)b;
                const int o1 = mf_parity(full & MF_G1), o2 = mf_parity(full & MF_G2);
                const unsigned m = prev[st] + (unsigned)(o1 != r1) + (unsigned)(o2 != r2);
                const int ns = (int)(full & 0x3Fu);
                if (m < cur[ns])
                {
                    cur[ns] = m;
                    pred[t * S + ns] = (uint8_t)st;
                    pick[t * S + ns] = (uint8_t)b;
                }
            }
        }
    }

    const unsigned* last = metric[steps & 1];
    int best = 0;
    for (int s = 1; s < S; s++) if (last[s] < last[best]) best = s;
    for (size_t t = steps; t > 0; t--)
    {
        out[t - 1] = pick[(t - 1) * S + best];
        best = pred[(t - 1) * S + best];
    }
    return steps;
}

size_t Mf_Framing(const uint8_t* info, size_t nbits, char* out, size_t out_sz, unsigned* characters)
{
    // A character starts at a 1 and ends two bits before the next 1 that follows a run of at least
    // two zeros; the zeros before that 1 are the delimiter, and a code that itself ends in zeros keeps
    // them, because only the last two are removed. The NUL closes the message.
    size_t at = 0;
    unsigned acc = 0;
    int len = 0;
    for (size_t i = 0; i < nbits; i++)
    {
        const int bit = info[i];
        if (len == 0)
        {
            if (!bit) continue;
            acc = 1;
            len = 1;
            continue;
        }
        acc = (acc << 1) | (unsigned)bit;
        len++;
        if (bit == 1 && len >= 4 && (acc & 6u) == 0u)
        {
            const int c = Mf_VaricodeChar(acc >> 3, len - 3);
            acc = 1;
            len = 1;
            (*characters)++;
            if (c == 0) break;                  // the idle NUL: the message ended
            if (c > 0 && at + 1 < out_sz) out[at++] = (char)c;
            continue;
        }
        // the longest code is ten bits, plus the two of the delimiter and up to fifteen of the
        // padding the interleaver needs: anything longer is not a character, so resync on it
        if (len > 30) { acc = 0; len = 0; }
    }
    out[at] = 0;
    return at;
}

/* ---- the tone geometry, and the engine that is the same for every member ---- */

#define MF_RATE 12000.0

typedef struct
{
    const mfsk_geom_t* geom;
    double* tab_cos;          // [tones][symbol_samples]
    double* tab_sin;
} mf_ctx_t;

static mf_ctx_t mf_ctx[4];
static size_t mf_ctx_count;

// The correlation tables, built once per geometry. A member's tone count and symbol length are fixed
// for the run, so this is a small cache rather than an allocator.
static const mf_ctx_t* mf_tables(const mfsk_geom_t* g)
{
    for (size_t i = 0; i < mf_ctx_count; i++)
        if (mf_ctx[i].geom == g) return &mf_ctx[i];

    if (mf_ctx_count >= sizeof(mf_ctx) / sizeof(mf_ctx[0])) return NULL;
    mf_ctx_t* c = &mf_ctx[mf_ctx_count++];
    const size_t cells = (size_t)g->tones * (size_t)g->symbol_samples;
    c->tab_cos = malloc(cells * sizeof(double));
    c->tab_sin = malloc(cells * sizeof(double));
    for (int t = 0; t < g->tones; t++)
    {
        const double w = 2.0 * M_PI * (g->base_hz + g->spacing_hz * (double)t) / MF_RATE;
        for (int i = 0; i < g->symbol_samples; i++)
        {
            c->tab_cos[(size_t)t * g->symbol_samples + i] = cos(w * (double)i);
            c->tab_sin[(size_t)t * g->symbol_samples + i] = sin(w * (double)i);
        }
    }
    c->geom = g;
    return c;
}

static void mf_energies(const mf_ctx_t* c, const mfsk_geom_t* g, const float32_t* x, size_t at,
                        double* e)
{
    for (int t = 0; t < g->tones; t++)
    {
        const double* tc = c->tab_cos + (size_t)t * g->symbol_samples;
        const double* ts = c->tab_sin + (size_t)t * g->symbol_samples;
        double re = 0.0, im = 0.0;
        for (int i = 0; i < g->symbol_samples; i++)
        {
            const double v = (double)x[at + (size_t)i];
            re += v * tc[i];
            im -= v * ts[i];
        }
        e[t] = re * re + im * im;
    }
}

size_t MfskMaxSamples(const mfsk_geom_t* g)
{
    // MF_MAX_STEPS trellis steps, two coded bits a step and g->bits coded bits a symbol
    return (size_t)(MF_MAX_STEPS * 2 / g->bits) * (size_t)g->symbol_samples;
}

size_t MfskGenerate(const mfsk_geom_t* g, float32_t* out, size_t cap, const char* text, float tune_hz)
{
    return MfskGenerateClk(g, out, cap, text, tune_hz, 0.0f);
}

size_t MfskGenerateClk(const mfsk_geom_t* g, float32_t* out, size_t cap, const char* text,
                       float tune_hz, float clk_pct)
{
    static uint8_t bits[8192], coded[8192], tx[8192];
    const size_t nb = Mf_EncodeText(text, 300, g->bits, bits, sizeof(bits));
    const size_t nblocks = nb / (size_t)(MF_SYM_PER_BLOCK * g->bits / 2);
    Mf_Conv(bits, nb, coded);
    Mf_Interleave(coded, tx, nblocks, g->bits);

    const size_t nsym = nblocks * (size_t)MF_SYM_PER_BLOCK;
    // clk_pct scales the samples per symbol; the accumulated remainder carries a fraction from one
    // symbol to the next so the take does not gain or lose a sample every so often and smear the grid
    const double sym_len = (double)g->symbol_samples * (1.0 + (double)clk_pct / 100.0);
    const size_t total = (size_t)(sym_len * (double)nsym);
    if (total > cap) return 0;

    size_t k = 0;
    double pos = 0.0;
    double phase = 0.0;
    for (size_t s = 0; s < nsym; s++)
    {
        int tone = 0;
        for (int b = 0; b < g->bits; b++) tone |= (int)tx[s * g->bits + b] << b;
        const double f = g->base_hz + (double)tune_hz + g->spacing_hz * (double)tone;
        const double step = 2.0 * M_PI * f / MF_RATE;
        pos += sym_len;
        const int this_sym = (int)pos;
        pos -= (double)this_sym;
        for (int i = 0; i < this_sym; i++, k++)
        {
            out[k] = (float32_t)(0.4 * sin(phase));
            phase += step;
            if (phase > 2.0 * M_PI) phase -= 2.0 * M_PI;
        }
    }
    return total;
}

int MfskDecode(const mfsk_geom_t* g, const float32_t* x, size_t n, char* out, size_t out_sz,
               mfsk_result_t* res)
{
    memset(res, 0, sizeof(*res));
    if (n < (size_t)(2 * g->symbol_samples)) return 0;
    const mf_ctx_t* c = mf_tables(g);
    if (!c) return 0;

    // The symbol phase: the alignment that puts the most energy in one tone per symbol. A phase half a
    // symbol out straddles two symbols and splits the energy between two tones, so the ratio of the
    // winning tone to the mean over the tone count is the thing to maximise over the first symbols.
    // Only the first half symbol is searched: a phase past half a symbol puts the first window mostly
    // inside the next symbol, which reads the whole interleaver one symbol late. The generators start
    // the take on a symbol boundary, so there is no earlier phase to find.
    int best_phase = 0;
    double best_ratio = -1.0;
    const size_t probe = n / (size_t)g->symbol_samples < 12 ? n / (size_t)g->symbol_samples : 12;
    double e[32];
    for (int ph = 0; ph < g->symbol_samples / 2; ph += 4)
    {
        double ratio = 0.0;
        for (size_t s = 0; s < probe; s++)
        {
            const size_t at = (size_t)ph + s * (size_t)g->symbol_samples;
            if (at + (size_t)g->symbol_samples > n) break;
            mf_energies(c, g, x, at, e);
            double max = 0.0, sum = 0.0;
            for (int t = 0; t < g->tones; t++)
            {
                sum += e[t];
                if (e[t] > max) max = e[t];
            }
            ratio += max / (sum / g->tones + 1e-12);
        }
        if (ratio > best_ratio) { best_ratio = ratio; best_phase = ph; }
    }
    res->phase = best_phase;

    const size_t nsym = (n - (size_t)best_phase) / (size_t)g->symbol_samples;
    if (nsym < (size_t)MF_SYM_PER_BLOCK) return 0;
    // A phase that is not zero leaves the last block short by up to one symbol. Rounding down would
    // throw the whole block away - with it the idle NUL that ends the message - so the block is
    // completed with zero bits, which is what an erasure looks like to the decoder.
    const size_t block_bits = (size_t)MF_SYM_PER_BLOCK * (size_t)g->bits;
    const size_t nblocks = (nsym + MF_SYM_PER_BLOCK - 1) / (size_t)MF_SYM_PER_BLOCK;
    static uint8_t rx[8192], coded[8192], info[4096];
    if (nblocks * block_bits > sizeof(rx)) return 0;
    memset(rx, 0, nblocks * block_bits);

    for (size_t s = 0; s < nsym; s++)
    {
        const size_t at = (size_t)best_phase + s * (size_t)g->symbol_samples;
        mf_energies(c, g, x, at, e);
        int winner = 0;
        double max = -1.0, sum = 0.0;
        for (int t = 0; t < g->tones; t++)
        {
            sum += e[t];
            if (e[t] > max) { max = e[t]; winner = t; }
        }
        // the winning tone holding more than half of the energy is a symbol that was heard, and it is
        // the number the table reports as a rate: a symbol whose tones are all equal was not heard
        res->symbols++;
        if (max > 0.5 * sum) res->tones_ok++;
        for (int b = 0; b < g->bits; b++) rx[s * g->bits + b] = (uint8_t)((winner >> b) & 1);
    }
    res->bits = (unsigned)(nblocks * block_bits);
    Mf_Deinterleave(rx, coded, nblocks, g->bits);
    const size_t nb = Mf_Viterbi(coded, res->bits, info);
    res->viterbi_bits = (unsigned)nb;
    if (nb < 4) return 0;

    Mf_Framing(info, nb, out, out_sz, &res->characters);
    return 1;
}

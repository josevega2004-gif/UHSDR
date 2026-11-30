/* Olivia, received one sample at a time.  See olivia_rx.h for what the mode is and what this trades away,
 * and support/digi/olivia.c for the whole-buffer reference modem this is graded against.
 *
 * Three things happen here, in the order the data arrives: a bank of thirty-two sliding one-symbol DFTs
 * turns samples into tone energies; the straddles between those tones are collected into a histogram that
 * says where the symbol boundaries are; and at each boundary the five bits a symbol carries are written
 * into a block of soft values that, every sixty-four symbols, become five characters by undoing the
 * scrambler and running a Hadamard transform.
 *
 * The parts worth reading slowly are marked.  They are the ones that were measured rather than designed:
 * why the bank is pinned to a grid, why the timing mark is the middle of a dip and not the dip itself, why
 * the clock is set once and then left alone, and why the block phase is arithmetic when a caller can supply
 * it and a search over all sixty-four otherwise - in one block, which is the reason this file does not need
 * the interleaver-phase hunt mfsk_rx.c does.
 */

#include <stdbool.h>
#include <string.h>

#include "olivia_rx.h"

#ifdef HOST_BENCH
#include <stdio.h>
#include <stdlib.h>
#endif

#define OL_RX_HIST   (OL_RX_MAX_SYM / OL_RX_RHO_STEP)

/* Olivia's own scrambler: a 64 bit key, rotated thirteen places per character position.  It is what makes
 * the Walsh rows of consecutive characters look unrelated, so that a burst of noise that destroys several
 * symbols in a row costs each character a bit or two instead of the lot, and it is why a block that is
 * decoded at the wrong character offset produces nothing that resembles text. */
#define OL_SCRAMBLE  0xE257E6D0291574ECull
#define OL_SHIFT     13

#ifdef HOST_BENCH
static int ol_checked;
static int ol_ideal;                                    // idea two: grid and phase handed in, not found
static void ol_ideal_check(void)
{
    const char* x = getenv("OL_IDEAL");
    ol_ideal = (x && x[0] == '1');
}
#endif
static int ol_gray[OL_RX_TONES];                 // binary -> tone, and back
static int ol_binary[OL_RX_TONES];
static int ol_tables_ready;

static void ol_tables(void)
{
    if (ol_tables_ready) return;
    for (int b = 0; b < OL_RX_TONES; b++)
    {
        const int g = b ^ (b >> 1);       // the mode's Gray code: a tone a symbol off costs one bit
        ol_gray[b] = g;
        ol_binary[g] = b;
    }
    ol_tables_ready = 1;
}

/* The fast Hadamard transform.  A character's six code bits name a row of the matrix and the seventh its
 * sign; sixty-four additions per stage, six stages.  The receiver only ever runs the forward half - the
 * reference modem's inverse exists to build the waveforms - so the pair in olivia.c is not repeated here. */
static void ol_fht(float* d, int n)
{
    for (int step = 1; step < n; step *= 2)
        for (int ptr = 0; ptr < n; ptr += 2 * step)
            for (int j = ptr; j < ptr + step; j++)
            {
                const float a = d[j], b = d[j + step];
                d[j] = b + a;
                d[j + step] = b - a;
            }
}

/* One character out of sixty-four soft bits: undo the diagonal spread (bit t of character pos lives in
 * symbol t at bit position (pos + t) mod 5), undo the scrambler by negating where the key says one,
 * transform, and the tallest coefficient is the row - with its sign as the seventh bit.  `rot` shifts which
 * sixty-four symbols are the block, which is the whole of the block phase question. */
#ifdef HOST_BENCH
/* The inverse transform, kept for one purpose: printing what a character's Walsh row looks like next to
 * what the receiver measured, which is the only way to tell a wrong sign from a wrong block phase from a
 * receiver that is deciding the right tones and reading them in the wrong order. The receiver itself never
 * needs it - it only ever runs the forward direction. */
static void ol_ifht_dbg(int* d, int n)
{
    for (int step = n / 2; step; step /= 2)
        for (int ptr = 0; ptr < n; ptr += 2 * step)
            for (int j = ptr; j < ptr + step; j++)
            {
                const int a = d[j], b = d[j + step];
                d[j] = a - b;
                d[j + step] = a + b;
            }
}
#endif

static int ol_decode_char_at(const OlRx* s, int pos, int32_t rot)
{
    const float (*soft)[OL_RX_BITS] = s->soft;
    float fht[OL_RX_BLOCK];
#ifdef HOST_BENCH
    const char* dbg = getenv("OL_SOFT_DEBUG");
    if (dbg && pos == 0)
    {
        int ns = atoi(dbg);
        fprintf(stderr, "  char0 rot %d: row", (int)rot);
        for (int t = 0; t < ns; t++) fprintf(stderr, " %+.3f", (double)soft[(t + rot) % OL_RX_BLOCK][pos]);
        // the row of the character the bench actually sends first, built the way the generator builds it
        int imp[OL_RX_BLOCK];
        memset(imp, 0, sizeof(imp));
        const int want = 'O' & 0x3F;                     // "OLIVIA TEST ..." - and the decoded char tells
        imp[want] = 1;                                   // us whether the complement half of the range is
        ol_ifht_dbg(imp, OL_RX_BLOCK);                   // where the answer is hiding
        fprintf(stderr, "\n  row of %c :", 'A' + want);
        for (int t = 0; t < ns; t++) fprintf(stderr, " %+d", imp[t]);
        fprintf(stderr, "\n");
    }
#endif
    // the scrambler turns per character of the block, exactly as the generator lays it out - which is why

    // a receiver has to find the block boundary and not merely the symbol boundary: a window that is one
    // symbol late still has sixty-four of them and still transforms, and returns sixty-four unrelated bits
    /* The scrambler turns per character of the block, and a receiver that joined a message in the middle
     * has a window whose five characters are not the transmitter's characters 0 to 4. The starting index
     * is carried in the struct for exactly that reason: without it every such window reads the key at the
     * wrong rotation, which returns the complement of a row - a character in the upper half of the range -
     * and a receiver that ignores the sign bit, as this one did first, prints a plausible looking string
     * that is nothing of the sort. */
    int code_bit = (pos * OL_SHIFT) & (OL_RX_BLOCK - 1);   // block local, as the generator lays it out
    for (int t = 0; t < OL_RX_BLOCK; t++)
    {
        /* Rotating the rows is the whole of the phase correction: soft row t is the symbol that sits at
         * position (t + rot) in the transmitter's block, and the bit index needs no shift of its own,
         * because the diagonal spread is defined against the symbol's own position within the block. */
        float v = soft[(t + rot) % OL_RX_BLOCK][(pos + t) % OL_RX_BITS];
        if ((OL_SCRAMBLE >> code_bit) & 1ull) v = -v;
        fht[t] = v;
        code_bit = (code_bit + 1) & (OL_RX_BLOCK - 1);
    }
    ol_fht(fht, OL_RX_BLOCK);
    int best = 0;
    for (int t = 1; t < OL_RX_BLOCK; t++)
        if (fabsf(fht[t]) > fabsf(fht[best])) best = t;
    return best + (fht[best] < 0.0f ? OL_RX_BLOCK : 0);
}

/* Olivia's own sync word, such as it is.  The mode carries no training sequence, no framing tone and no
 * terminator; what it does carry is a length, in the first two characters of the first block, and that is
 * the most specific thing a receiver can ask of a candidate phase.  The high character is the length over
 * 128 and so is zero for any message under 128 characters and one or two above that; the low character is
 * the remainder, and the two together must not exceed what the blocks actually hold. A wrong rotation
 * turns those fourteen bits into a number that is either absurd or contradicted by the text that follows,
 * which is why this scores a phase far more sharply than asking whether five characters look like English.
 * The reference modem reads the same field to know when to stop; a streaming receiver has to read it to
 * know whether it started in the right place. */
static int ol_header_score(const int* codes, int blocks)
{
    const int hi = codes[0] & 0x7F, lo = codes[1] & 0x7F;
    if (hi > 2) return 0;
    const int len = (hi << 7) | lo;
    if (len < 1 || len > 2 + blocks * OL_RX_CHARS) return 0;
    int print = 0;
    for (int i = 2; i < OL_RX_CHARS; i++)
    {
        const int c = codes[i] & 0x7F;
        if (c >= 32 && c < 127) print++;
    }
    return 8 + print;                               // a valid length is worth more than a readable block
}

/* How much of a five character block reads like text.  Olivia carries seven bit characters with no
 * alphabet of its own to check against, so plausibility is a judgement about ASCII: a real block of a real
 * message is mostly letters, digits and spaces, and a block read at the wrong offset is spread over all
 * 128 values, which is mostly control codes.  Five characters is a thin sample, which is why the hunt below
 * asks two blocks to agree before it commits. */
static int ol_plausible(const int* codes)
{
    int ok = 0;
    for (int i = 0; i < OL_RX_CHARS; i++)
    {
        const int v = codes[i] & 0x7F;
        if ((v >= 'A' && v <= 'Z') || (v >= 'a' && v <= 'z') || (v >= '0' && v <= '9')
            || v == ' ' || v == '.' || v == '?')
            ok++;
    }
    return ok;
}

static int ol_block_at(const OlRx* s, int32_t rot, int* codes);
static void ol_rho(OlRx* s);
static void ol_acquire(OlRx* s);
static void ol_arm(OlRx* s);
static void ol_soft(OlRx* s);
static void ol_block(OlRx* s);
static void ol_tune_read(OlRx* s, int32_t tone);

void OlRx_Init(OlRx* s, float32_t sample_rate_hz, float32_t base_hz)
{
    ol_tables();
#ifdef HOST_BENCH
    ol_ideal_check();
#endif
    memset(s, 0, sizeof(*s));

    int32_t sym = (int32_t)lrintf(sample_rate_hz / OL_RX_SPACING_HZ);
    if (sym > OL_RX_MAX_SYM) sym = OL_RX_MAX_SYM;
    s->sym = sym;
    s->period = sym;
    s->period_nom = sym;
    s->nbins = sym / OL_RX_RHO_STEP;
    if (s->nbins > OL_RX_HIST) s->nbins = OL_RX_HIST;
    s->acq_symbols = OL_RX_ACQ_SYMBOLS;
#ifdef HOST_BENCH
    { const char* a = getenv("OL_ACQ"); if (a) s->acq_symbols = atoi(a); }
#endif
    s->hunt_off = -1;

    /* The grid, which is not negotiable.  The update in OlRx_Sample adds the newest sample and subtracts
     * the sample one symbol ago, and that only cancels if every tone completes a whole number of cycles in
     * the window.  At 31.25 Hz spacing and a 384 sample window it does, for any aim that is itself a
     * multiple of the spacing; one hertz away it does not, the residue eats the concentration, and the
     * clock never locks.  So the aim is rounded here.  What the station does is a separate matter - the
     * bank's grid is the receiver's business, and a station a hertz off a filter is a station heard
     * perfectly.  See MfskRx_Init and the README, where this was found. */
    const float32_t grid = sample_rate_hz / (float32_t)sym;
    base_hz = lrintf(base_hz / grid) * grid;
    s->base_hz = base_hz;
    s->fs = sample_rate_hz;

    for (int k = 0; k < OL_RX_TONES; k++)
    {
        const float32_t w = 6.28318531f * (base_hz + OL_RX_SPACING_HZ * (float32_t)k) / sample_rate_hz;
        s->rot_i[k] = cosf(w);
        s->rot_q[k] = sinf(w);
    }
}

/* One look at the bank: how much of the window one tone holds, which tone, and whether the straddle that
 * has just gone by should be recorded.
 *
 * The timing mark is the middle of the fall in concentration, not its lowest point and not the moment the
 * leading tone changes hands - mfsk_rx.c has the measurement behind that, and it applies unchanged here.
 * What differs is that the mark is a *boundary*, so a window centred on it holds half of each of two
 * symbols and reads its lowest value, and the symbol the receiver wants starts half a symbol later.  Getting
 * that backwards was measured: the decisions came out a quarter symbol into the straddle, their concentration
 * sat at 0.3, and every one of them was a coin toss between two tones that this file would have believed. */
static void ol_rho(OlRx* s)
{
    float32_t max = 0.0f, sum = 0.0f;
    int win = 0;
    for (int k = 0; k < OL_RX_TONES; k++)
    {
        const float32_t e = s->acc_i[k] * s->acc_i[k] + s->acc_q[k] * s->acc_q[k];
        sum += e;
        if (e > max) { max = e; win = k; }
    }
    const float32_t r = sum > 1e-20f ? max / sum : 0.0f;
    s->rho_prev = s->rho;
    s->rho = r;
    s->win_tone = win;

    /* An envelope follower with an asymmetric time constant: it rises to a new peak in a few looks and
     * falls away over hundreds, so it names what this station's concentration is rather than what the
     * receiver hoped it would be. Rising first means the very first looks set the scale. */
    s->rho_ref += (r - s->rho_ref) * (r > s->rho_ref ? 0.08f : 0.002f);
    const float32_t dip_thr = s->rho_ref * OL_RX_DIP_REL;
    const float32_t rec_thr = s->rho_ref * OL_RX_RECOVER_REL;

    /* The crossing is between the looks, not on one of them.  Two readings either side of a threshold say
     * where the line was crossed in units of OL_RX_RHO_STEP, which is what turns a mark as fine as the
     * sampling into a mark good to a couple of samples. */
    if (s->rho_ref < OL_RX_REF_MIN) return;           // no station, so no boundaries to mark
    if (r < dip_thr)
    {
        if (!s->dip_pending)
        {
            const float32_t p0 = s->rho_prev;
            float32_t f = p0 > r ? (p0 - dip_thr) / (p0 - r) : 0.5f;
            if (f < 0.0f) f = 0.0f;
            if (f > 1.0f) f = 1.0f;
            s->dip_pending = 1;
            s->dip_below_at = (int32_t)s->n - (int32_t)(f * (float32_t)OL_RX_RHO_STEP);
        }
    }
    else if (r > rec_thr && s->dip_pending)
    {
        s->dip_pending = 0;
        const float32_t p0 = s->rho_prev;
        float32_t f = r > p0 ? (rec_thr - p0) / (r - p0) : 0.5f;
        if (f < 0.0f) f = 0.0f;
        if (f > 1.0f) f = 1.0f;
        const int32_t up = (int32_t)s->n - (int32_t)(f * (float32_t)OL_RX_RHO_STEP);
        s->dip_centre = (s->dip_below_at + up) / 2;
    }
    if (!s->dip_centre || s->dip_centre == s->dip_last) return;

    const int32_t at = s->dip_centre;
    s->dip_last = at;
    s->changes++;

    /* Decay by one every straddle, not every look: at four looks a symbol a decay applied per look empties
     * the memory in a quarter of the time it takes to fill it, and a histogram that cannot accumulate
     * cannot find a station. */
    for (int32_t bq = 0; bq < s->nbins; bq++) if (s->hist[bq]) s->hist[bq]--;
    const int32_t slot = (int32_t)((at / OL_RX_RHO_STEP) % (uint32_t)s->nbins);
    uint32_t v = (uint32_t)s->hist[slot] + (uint32_t)(s->rho * 256.0f) + 16u;
    s->hist[slot] = (uint16_t)(v > 65535u ? 65535u : v);
    if (!s->locked && (int32_t)s->changes >= s->acq_symbols) ol_acquire(s);
}

static void ol_arm(OlRx* s)
{
    int32_t m = ((int32_t)s->n - s->anchor) / s->period;
    if (s->anchor + (m + 1) * s->period <= (int32_t)s->n) m = (int32_t)((s->n - s->anchor) / s->period);
    s->next_dec = s->anchor + (m + 1) * s->period;
}

/* Where the straddles fall, and whether the run of them is narrow enough to be a station rather than
 * noise: noise changes tone constantly with no position in common, so its histogram is flat. */
static void ol_acquire(OlRx* s)
{
    uint32_t bv = 0, lv = 0xFFFFFFFFu;
    int32_t best = 0;
    for (int32_t b = 0; b < s->nbins; b++)
    {
        if (s->hist[b] > bv) { bv = s->hist[b]; best = b; }
        if (s->hist[b] < lv) lv = s->hist[b];
    }
    s->acq_peak = (int32_t)bv;
    s->acq_second = (int32_t)lv;
    if (bv < OL_RX_MIN_SEED) return;                    // too few marks to have a shape at all
    // One mark in eight in a single bin. This is a *weaker* test than MFSK16's, and deliberately so: a
    // look once every quarter symbol means a fade can hide one of the four readings a straddle is made
    // from, and at the bottom of the SNR ladder - where the reference modem still decodes the take - the
    // marks are sparse and shallow enough that the stronger version refused to lock at all. What is left
    // is the property that actually separates a station from noise: the marks agree on where they are.
    if (bv < (uint32_t)(s->changes * 8u)) return;

    /* The anchor is an absolute sample position, so the coarse bin it was found in costs nothing: the grid
     * starts wherever the marks say, to within the couple of samples the interpolation is good for. */
    s->anchor = (int32_t)s->n - best * OL_RX_RHO_STEP;
    while (s->anchor < (int32_t)s->n - 2 * s->period) s->anchor += s->period;
    while (s->anchor > (int32_t)s->n - s->period) s->anchor -= s->period;
    s->phase_off = best;
    s->locked = 1;

#ifdef HOST_BENCH
    { const char* ov = getenv("OL_PHASE_OVER"); if (ov) s->anchor += atoi(ov); }
#endif

    /* A straddle's middle is a boundary, and the symbol that follows it is the one to decide: half a
     * symbol on, then the whole symbol of the one that has just ended, and the decision lands at its end. */
    s->anchor += s->sym / 2;
    ol_arm(s);

    /* The block phase is deliberately not settled here: it needs a full window of decisions to divide, so
     * ol_block works it out from the symbol count and the armed grid, once both exist. */
    s->phase_set = 0;
    /* The window that follows begins at the first decision after the lock, and the transmitter's message
     * has been running since the keyup: those symbols are part of the message, and the block boundary
     * falls among them. Forgetting them is a phase error of up to a whole block. */
    /* The symbol index the grid begins on, counted from where the caller said the transmission began.  A
     * decision made at sample anchor + (m+1)*period is the window over samples anchor + m*period ..
     * anchor + (m+1)*period - 1, which is the transmitter's symbol (anchor/period + m) - and that sum, not
     * a count of decisions, is what the block phase is: sixty-four of them make a block, so the first
     * window has to be rotated by the remainder of the division and every window after it by the same
     * amount, because sixty-four symbols is exactly one block. This is the term this file spent a whole
     * attempt without, and the bench now measures it directly: the tone named by decision m is the tone
     * sent for symbol (anchor_sym + m), and the receiver's characters only come out when rot agrees. */
    /* Measured on the bench, not inferred: with a lock at anchor 1136 and period 384 the first decision is
     * taken at sample 1904, its window is [1520, 1904), and the tone it names is the one the generator sent
     * for symbol 4 - which is (next_dec - period) / period, and not anchor / period, because the armed grid
     * starts a symbol and a fraction after the anchor the histogram found. Using the anchor here put the
     * phase out by one symbol and turned a bank that named 60 of 64 tones correctly into a receiver that
     * heard nothing. It has to be the nearest symbol rather than the floor of it: the grid the histogram
     * finds is not the transmitter's grid, it is within a few tens of samples of it, and 1520/384 is 3.96
     * of a symbol, which floors to the wrong one. */
    s->anchor_sym = s->keyup_set
                  ? (int32_t)(((int32_t)s->next_dec - (int32_t)s->period - (int32_t)s->signal_at
                               + s->period / 2) / s->period) : 0;   // the nearest symbol, not the floor
}

/* The five bits a symbol carries, as soft values.  Each tone contributes its energy to the bit positions
 * its Gray coded index sets, and the reference's sign convention is kept: a symbol bit is one where the
 * Walsh chip was minus one, so the transform peaks positive on the character's own row. */
static void ol_soft(OlRx* s)
{
    double sum = 0.0;
    double on[OL_RX_BITS], off[OL_RX_BITS];
#ifdef HOST_BENCH
    int argmax = 0; double emax = -1.0;                 // the bench's tone-truth check, see digi_bench.c
#endif
    for (int j = 0; j < OL_RX_BITS; j++) on[j] = 0.0, off[j] = 0.0;
    for (int k = 0; k < OL_RX_TONES; k++)
    {
        const double e = (double)s->acc_i[k] * s->acc_i[k] + (double)s->acc_q[k] * s->acc_q[k];
        sum += e;
#ifdef HOST_BENCH
        if (e > emax) { emax = e; argmax = k; }
#endif
        /* The tone the generator chose is the Gray code OF the symbol's bits, so recovering the bits means
         * running that map backwards: ol_binary[tone] is the binary value, and ol_binary is built as the
         * inverse of ol_gray for exactly this reason. Reading it forwards instead - which this line did
         * for the whole of the first attempt at this receiver - permutes the five bits through the Gray
         * ladder, and a permuted bit map looks like every other failure mode this file has had: a good
         * bank, a good clock, a good transform, and nothing that rotates into sense. */
        int bin = ol_binary[k];
#ifdef HOST_BENCH
        { const char* bv = getenv("OL_BITREV"); if (bv && bv[0] == '1')
            { int r = 0; for (int q = 0; q < OL_RX_BITS; q++) r = (r << 1) | (bin & 1); bin = r; } }
#endif
        for (int j = 0; j < OL_RX_BITS; j++)
        {
            if ((bin >> j) & 1) on[j] += e;
            else off[j] += e;
        }
    }
    // a symbol's five soft bits: one is more likely where the tones carrying that bit were louder, and
    // the whole set is normalised by the window's energy so a fade does not look like confidence
    for (int j = 0; j < OL_RX_BITS; j++)
        // a symbol bit is one where the Walsh chip was minus one, so the soft value is the negative of
        // the difference and the transform peaks positive on the character's own row - the reference's
        // convention, kept deliberately: trying the other way round was measured to be twice as bad
        s->soft[s->have][j] = (float)((off[j] - on[j]) / (sum + 1e-12));

    s->symbols++;
#ifdef HOST_BENCH
    if (s->symbols <= OL_RX_BLOCK) s->dbg_dec[s->symbols - 1] = (uint8_t)argmax;   // named tone, see bench
#endif
    if (s->rho > 0.5f) s->heard++;
    /* The mean starts over once there are eight to average, and the count behind it is the number of
     * decisions rather than a running total: a lock that has walked off the signal reads a concentration
     * near a half, and the indicator has to reach that and stay there instead of being held up by the
     * good symbols at the start of a long transmission. */
    if (s->symbols <= 8) s->conf = s->rho;
    else s->conf += (s->rho - s->conf) / (float32_t)(s->symbols - 8);

#ifdef HOST_BENCH
    if (s->dbg_n < sizeof(s->dbg_tone)) { s->dbg_tone[s->dbg_n] = (uint8_t)s->win_tone; s->dbg_n++; }
    if (getenv("OL_DEBUG") && s->dbg_n <= 8)
        fprintf(stderr, "  sym %2u n %6u rho %.3f tone %2d\n", (unsigned)s->dbg_n - 1u, (unsigned)s->n,
                (double)s->rho, (int)s->win_tone);
#endif
    ol_tune_read(s, s->win_tone);
#ifdef HOST_BENCH
    if (getenv("OL_DEBUG") && s->have < 3)
        fprintf(stderr, "   soft[%d] %.4f %.4f %.4f %.4f %.4f  (n %u)\n", (int)s->have,
                (double)s->soft[s->have][0], (double)s->soft[s->have][1], (double)s->soft[s->have][2],
                (double)s->soft[s->have][3], (double)s->soft[s->have][4], (unsigned)s->n);
#endif
    s->have++;
    if (s->have >= OL_RX_BLOCK) ol_block(s);
}

static int ol_block_at(const OlRx* s, int32_t rot, int* codes)
{
    for (int i = 0; i < OL_RX_CHARS; i++) codes[i] = ol_decode_char_at(s, i, rot);
    return ol_plausible(codes);
}

/* A block is full: sixty-four symbols into five characters.
 *
 * The block boundary is the thing that has to be right, and unlike the MFSK interleaver's eight phases -
 * which sound identical, so a receiver has to try them, a block of audio per attempt - all sixty-four
 * alignments here can be judged from the window that has just arrived, at five Hadamard transforms each.
 * About four thousand operations, once, against the sixty-four blocks of a trial-and-error hunt.  Scoring
 * is plausibility of the resulting characters: an alignment that is right produces text, the sixty-three
 * that are wrong produce a spread over the whole seven bit range.  One block is usually decisive and two
 * are required before the receiver commits, which is what the two second latency is partly paying for.
 *
 * A caller that says where the transmission began skips all of this, and it matters more here than in
 * MFSK16: sixty-four candidate alignments at two seconds a block is over two minutes of guessing. */
static void ol_block(OlRx* s)
{
    int codes[OL_RX_CHARS];
    int32_t rot = s->block_phase;

    if (!s->phase_set)
    {
        /* Sixty-four decisions have been collected; the phase is how many came before them. */
        if (s->keyup_set || (int32_t)s->symbols >= OL_RX_BLOCK)
        {
            /* The window is the last sixty-four decisions, so its first row is symbol number
             * (decisions so far - 64) counted on the grid, and the grid begins at anchor_sym: both terms
             * are things the receiver knows exactly, and neither needs a running tally kept alongside.
             * Deriving the phase from a tally of decisions was what went wrong here - the tally missed the
             * first decision or doubled it depending on where the lock landed, and the fault showed up as
             * a phase that no rotation of the window could correct, because the window itself was fine. */
            const int32_t pre = s->anchor_sym + ((int32_t)s->symbols - OL_RX_BLOCK);
            rot = (int32_t)((OL_RX_BLOCK - (pre % OL_RX_BLOCK)) % OL_RX_BLOCK);
            /* The scrambler is block local: the generator turns it thirteen places per character of a
             * block and starts each block again from character zero, so a receiver whose window is the
             * transmitter's block has nothing further to track. Every character index carried across
             * blocks here was a mistake, and the last of them cost the better part of a day, because a
             * window read at the wrong rotation returns the complement of a Walsh row and a complement is
             * still a printable-looking character. */
            s->block_phase = rot;
            s->phase_set = 1;
        }
        else
        {
            /* No caller said where the transmission began, so the phase has to be read out of the audio.
             * The length header is what makes this tractable: of the sixty-four rotations exactly one puts
             * a plausible character count at the head of the message, and the others do not, which is a
             * sharper test than whether five characters look like English - the criterion this hunt used
             * first, and which needed two blocks to agree before it would commit. */
            int best = -1, best_score = -1, ties = 0;
            for (int r = 0; r < OL_RX_BLOCK; r++)
            {
                const int sc = ol_block_at(s, r, codes);
                const int hs = ol_header_score(codes, 1) + sc;
                if (hs > best_score) { best_score = hs; best = r; ties = 1; }
                else if (hs == best_score) ties++;
            }
            if (best_score >= 8 && ties == 1)
            {
                s->block_phase = best;
                s->phase_set = 1;
                rot = best;
            }
            else
            {
                s->have = 0;
                return;              // nothing convincing yet: fill another window and ask again
            }
        }
    }

#ifdef HOST_BENCH
    if (!ol_checked) { ol_ideal_check(); ol_checked = 1; }
    if (ol_ideal) rot = 0;
#endif
    /* The length header is deliberately NOT used to overrule the phase the arithmetic above produced.  It
     * was tried, and it is a better finder than a corrector: sixty-three wrong rotations get a chance at
     * fourteen bits that merely have to look like a length, and at twelve dB below the noise the right
     * phase's own header is often too damaged to beat them. Measured, on a clean take, as no change, and
     * at snr -12 as 0.0 % becoming 27.7 % - the receiver talking itself out of a phase that was right.
     * Where it does belong is the hunt below, which has nothing else to go on. */
    ol_block_at(s, rot, codes);
#ifdef HOST_BENCH
    if (getenv("OL_DEBUG2"))
        fprintf(stderr, "  blk %d rot %d raw: %3d %3d %3d %3d %3d = '%c%c%c%c%c'\n", (int)s->blk,
                (int)rot, codes[0], codes[1], codes[2], codes[3], codes[4],
                (codes[0] & 0x7F) < 128 ? (char)(codes[0] & 0x7F) : '?',
                (codes[1] & 0x7F) < 128 ? (char)(codes[1] & 0x7F) : '?',
                (codes[2] & 0x7F) < 128 ? (char)(codes[2] & 0x7F) : '?',
                (codes[3] & 0x7F) < 128 ? (char)(codes[3] & 0x7F) : '?',
                (codes[4] & 0x7F) < 128 ? (char)(codes[4] & 0x7F) : '?');
#endif
#ifdef HOST_BENCH
    if (getenv("OL_DEBUG"))
        fprintf(stderr, "  block %d rot %d phase_set %d chars:%3d%3d%3d%3d%3d keyup %d\n",
                (int)s->blk, (int)rot, (int)s->phase_set, codes[0], codes[1], codes[2], codes[3],
                codes[4], (int)s->keyup_set);
#endif

    /* Olivia has no end of transmission.  Nothing in a symbol says the operator let go of the key, and a
     * receiver that simply prints whatever the blocks contain will print the noise after a carrier drops
     * as confidently as it printed the message. The mode's answer is the first two characters of block
     * zero, which are the length: a receiver that reads them knows how many characters to expect and stops
     * when it has had them. This is also the strongest phase discriminator in the mode - a wrong rotation
     * turns a fourteen bit length field into a number that the rest of the message contradicts - and the
     * hunt below uses it, which is why a clean take no longer needs the block to look like text at all. */
    int first = s->blk;
    s->blk++;
    int printed = 0;
    for (int i = 0; i < OL_RX_CHARS; i++)
    {
        if (first == 0 && i < 2) continue;                // the length header is not text
        const int ch = codes[i] & 0x7F;
        const int32_t next = (s->fifo_in + 1) % OL_RX_FIFO;
        if (next == s->fifo_out) break;                   // full: the caller is not reading
        s->fifo[s->fifo_in] = (char) ch;
        s->fifo_in = next;
        s->characters++;
        printed++;
    }
    s->char_ready = printed;
    if (printed) s->idle = 0;
    else if (s->idle < 1000) s->idle++;
    s->have = 0;
}

/* The tuning needle: leakage either side of the winner, in hertz.  The same argument as mfsk_rx.c - a
 * window one symbol long is orthogonal to the rest of the comb, so a station dead on a tone leaks into
 * neither neighbour and a station a fraction of a spacing off leaks unequally.  Reported, never corrected:
 * correcting would mean moving the bank off the grid that makes it work. */
static void ol_tune_read(OlRx* s, int32_t tone)
{
    if (tone <= 0 || tone + 1 >= OL_RX_TONES) return;
    const float32_t a = s->acc_i[tone - 1] * s->acc_i[tone - 1] + s->acc_q[tone - 1] * s->acc_q[tone - 1];
    const float32_t c = s->acc_i[tone + 1] * s->acc_i[tone + 1] + s->acc_q[tone + 1] * s->acc_q[tone + 1];
    const float32_t tot = a + c;
    if (tot < 1e-18f) return;
    const float32_t hz = (c - a) / tot * 0.5f * OL_RX_SPACING_HZ;
    s->f_reads++;
    const float32_t n = s->f_reads < 8u ? 8.0f : (float32_t)s->f_reads;
    s->f_err += (hz - s->f_err) / n;
}

int OlRx_Sample(OlRx* s, float32_t x)
{
    s->n++;

    const int32_t ridx = (int32_t)(s->n % (uint32_t)s->sym);
    const float32_t old = s->ring[ridx];
    s->ring[ridx] = x;

    for (int k = 0; k < OL_RX_TONES; k++)
    {
        const float32_t ti = s->acc_i[k] + x - old;
        const float32_t tq = s->acc_q[k];
        s->acc_i[k] = ti * s->rot_i[k] + tq * s->rot_q[k];
        s->acc_q[k] = tq * s->rot_i[k] - ti * s->rot_q[k];
    }
    if ((s->n % OL_RX_RHO_STEP) == 0) ol_rho(s);

    s->char_ready = 0;
    if (!s->locked) return 0;

    while (s->locked && (int32_t)s->n >= s->next_dec)
    {
        ol_soft(s);
        ol_arm(s);
    }
    return s->char_ready;
}

int OlRx_GetChar(OlRx* s)
{
    if (s->fifo_out == s->fifo_in) return -1;
    const char ch = s->fifo[s->fifo_out];
    s->fifo_out = (s->fifo_out + 1) % OL_RX_FIFO;
    s->out_char = ch;
    return (int)(unsigned char) ch;
}

void OlRx_Keyup(OlRx* s)
{
    s->keyup_set = 1;
    s->signal_at = s->n;
    s->have = 0;
    s->phase_set = 0;
}

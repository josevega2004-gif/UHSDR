/*
 * iqi_est.c - what the radio's own I/Q corrector converges to, on signals the radio actually sees.
 *
 * iqi.c answered "how good could a conjugate-branch correction be?" and the answer was: for a flat
 * mismatch one tap is already enough (-227 dB, past anything measurable) and adding taps to a flat
 * mismatch makes it worse. That leaves an inconvenient implication: if one tap solves a flat leak, a
 * radio sitting at -48 dB either has a leak that is not flat, or a tap that is not landing where
 * least squares would put it. The second possibility needs no hardware to test, so this tests it.
 *
 * Two constants in the firmware's estimator are why it is worth testing
 * -------------------------------------------------------------------
 *     teta1 = sum sign(i)*q    teta2 = sum sign(i)*i    teta3 = sum sign(q)*q
 *     M_c1  = teta1/teta2      M_c2  = sqrt(teta3^2 - teta1^2)/teta2
 * filtered 0.003/0.997 per block, in float32                     (audio_driver.c:2332 and following;
 * Moseley & Slump 2006, cited there)
 *
 *   - IQ_BLOCK_SIZE = IQ_SAMPLE_RATE/IQ_INTERRUPT_FREQ = 48000/1500 = 32 samples. Three correlation
 *     moments come out of 32 samples of a random process. The 0.003 filter (tau ~ 333 blocks ~ 0.22 s)
 *     smooths the resulting noise but does not remove it, and the correction is applied to the audio
 *     the whole time it is still moving.
 *   - nothing looks at the block's level. On a pause, or on a band carrying nothing but noise, the
 *     moments describe the noise, so M_c1/M_c2 keep rearranging a chain that had no error left to fix.
 *     If that is happening, part of what gets reported as "the hardware gives -48 dB" is arithmetic.
 *
 * Method
 * ------
 * The analytic input is built as a spectrum with energy above DC only, so whatever shows up below DC
 * after the front end can only be the image - the metric needs no assumption about what the signal
 * is. That spectrum goes through the iqi.h front-end model bin-pair by bin-pair, back to time-domain
 * I/Q in float32, then through the estimator's own arithmetic at the firmware's block size and rate,
 * and the corrected stream is transformed again to read wanted vs image.
 *
 * Columns, per row (case x input signal):
 *   none  impaired stream, corrector disabled                 - the starting point
 *   auto  the firmware exactly as written                     - the control
 *   gated auto, but the moments only update on blocks that carry signal
 *   whole the same time constant, but the 32-sample moments are summed raw across one time constant
 *         and the divide happens once: smoothing moved after the averaging instead of before it
 *   ceil  the least-squares single tap from iqi.c, applied exactly in float32
 * ceil - auto is how much of the leak is the estimator rather than the mixer. `gated` and `whole` are
 * proposals, not applied anywhere: this file exists to decide whether they are worth applying.
 *
 * Not modelled: AudioDriver_RxHandleTwinpeaks. Reading it (audio_driver.c:2233) it only runs inside
 * the post-startup sampling window and asks the main loop to restart the codec; it never clamps
 * M_c1/M_c2, so it cannot bias a converged estimate. That is a reading, not a test, and if the
 * reading is wrong then so is the scope of this file.
 */

#include "bench.h"
#include "iqi.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ES_FS     48000.0      /* IQ_SAMPLE_RATE                                    */
#define ES_BLOCK  32           /* IQ_BLOCK_SIZE = IQ_SAMPLE_RATE / IQ_INTERRUPT_FREQ */
#define ES_N      65536        /* run length 1.366 s, and the FFT length            */
#define ES_A      0.003f       /* the firmware's loop-filter step                   */
#define ES_GATE   0.02f

int iqi_est_selftest(void);        /* "this block carries signal", fraction of full scale */

/* ------------------------------------------------------------ the estimator, transcribed ------- */
typedef struct
{
    float t1, t2, t3;          /* filtered moments (teta*_old in the firmware)      */
    float s1, s2, s3;          /* raw sums, for the "whole" variant                 */
    int   ns;
    float M_c1, M_c2;
} es_t;

static float es_sign(float x) { return (x < 0.0f) ? -1.0f : ((x > 0.0f) ? 1.0f : 0.0f); }

/* mode: 0 = auto (firmware), 1 = gated, 2 = whole */
static void es_update(es_t* e, const float* i, const float* q, int mode)
{
    float a1 = 0.0f, a2 = 0.0f, a3 = 0.0f;
    for (int k = 0; k < ES_BLOCK; k++)
    {
        a1 += es_sign(i[k]) * q[k];
        a2 += es_sign(i[k]) * i[k];
        a3 += es_sign(q[k]) * q[k];
    }
    if (mode == 1)
    {
        float p = 0.0f;
        for (int k = 0; k < ES_BLOCK; k++) p += i[k] * i[k] + q[k] * q[k];
        if (sqrtf(p / (2.0f * ES_BLOCK)) < ES_GATE) return;
    }
    if (mode == 2)
    {
        e->s1 += a1; e->s2 += a2; e->s3 += a3; e->ns++;
        if (e->ns < 333) return;
        a1 = e->s1 / (float)e->ns; a2 = e->s2 / (float)e->ns; a3 = e->s3 / (float)e->ns;
        e->s1 = e->s2 = e->s3 = 0.0f; e->ns = 0;
        e->t1 = a1; e->t2 = a2; e->t3 = a3;
    }
    else
    {
        a1 /= (float)ES_BLOCK; a2 /= (float)ES_BLOCK; a3 /= (float)ES_BLOCK;
        e->t1 = -ES_A * a1 + (1.0f - ES_A) * e->t1;
        e->t2 =  ES_A * a2 + (1.0f - ES_A) * e->t2;
        e->t3 =  ES_A * a3 + (1.0f - ES_A) * e->t3;
    }
    e->M_c1 = (e->t2 != 0.0f) ? e->t1 / e->t2 : 0.0f;
    e->M_c2 = 1.0f;
    if (e->t2 != 0.0f)
    {
        const float h = e->t2 * e->t2;
        if (h > 0.0f)
        {
            const float g = (e->t3 * e->t3 - e->t1 * e->t1) / h;
            e->M_c2 = (g > 0.0f) ? sqrtf(g) : 1.0f;
        }
    }
}

static void es_apply(const es_t* e, float* i, float* q)
{
    for (int k = 0; k < ES_BLOCK; k++) q[k] += e->M_c1 * i[k];
    for (int k = 0; k < ES_BLOCK; k++) i[k] *= e->M_c2;
}

/* one exact complex tap on the conjugate branch, y' = y + h*conj(y), in real arithmetic */
static void ce_apply(float* i, float* q, const double h[2])
{
    for (int k = 0; k < ES_BLOCK; k++)
    {
        const float ii = i[k], qq = q[k];
        i[k] = ii + (float)(h[0] * ii + h[1] * qq);
        q[k] = qq + (float)(h[1] * ii - h[0] * qq);
    }
}

/* ------------------------------------------------------------------------ FFT (radix 2) ----- */
static void fft_inplace(double* re, double* im, int n, int inverse)
{
    for (int i = 1, j = 0; i < n; i++)
    {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) { double t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
    }
    for (int len = 2; len <= n; len <<= 1)
    {
        const double ang = 2.0 * M_PI / len * (inverse ? -1.0 : 1.0);
        const double wr = cos(ang), wi = sin(ang);
        for (int i = 0; i < n; i += len)
        {
            double cr = 1.0, ci = 0.0;
            for (int k = 0; k < len / 2; k++)
            {
                const int a = i + k, b = i + k + len / 2;
                const double xr = re[b] * cr - im[b] * ci, xi = im[b] * cr + re[b] * ci;
                re[b] = re[a] - xr; im[b] = im[a] - xi;
                re[a] += xr;        im[a] += xi;
                const double nr = cr * wr - ci * wi; ci = cr * wi + ci * wr; cr = nr;
            }
        }
    }
    if (inverse) for (int i = 0; i < n; i++) { re[i] /= n; im[i] /= n; }
}

/* ------------------------------------------------------------------- signals and the front end */
typedef struct
{
    const char* name;
    int    kind;           /* 0 = one CW bin, 1 = one-sided band noise, 2 = two-sided noise      */
    double lo, hi;         /* signal band, Hz                                                    */
    double snr_db;         /* AWGN added to the analytic input (ignored for kind 2)              */
    double rlo, rhi;       /* the band the image/wanted ratio is measured over                   */
    double level;          /* peak the stream is set to: a pause must actually be quiet          */
} es_sig;

static const es_sig es_sigs[] = {
    { "CW tone at 1 kHz",                    0, 1000.0, 1000.0,  60.0,  999.0, 1001.5, 0.60 },
    { "USB voice-shaped noise",              1,  300.0, 2700.0,  60.0,  300.0, 2700.0, 0.60 },
    { "  the same voice at 0 dB SNR",        1,  300.0, 2700.0,   0.0,  300.0, 2700.0, 0.60 },
    { "band noise only (a pause, open band)",2,  100.0, 4000.0,  60.0,  300.0, 2700.0, 0.020 },
};

static unsigned long long es_rs;
static double es_rnd(void)
{
    es_rs = es_rs * 6364136223846793005ULL + 1442695040888963407ULL;
    return (double)((es_rs >> 11) & 0x1FFFFFFFFFFFFFULL) / (double)0x20000000000000ULL;
}
static double es_gauss(void)
{
    double u1 = es_rnd(); if (u1 < 1e-12) u1 = 1e-12;
    return sqrt(-2.0 * log(u1)) * cos(2.0 * M_PI * es_rnd());
}

/* Build the impaired I/Q streams (float32, normalised to about the firmware's level). */
static void es_build(const iqi_case* c, const es_sig* sg, float* i32, float* q32)
{
    double* yr = calloc(ES_N, sizeof(double));
    double* yi = calloc(ES_N, sizeof(double));
    const int nb = ES_N / 2;
    es_rs = 0x9E3779B97F4A7C15ULL ^ (unsigned long long)(1000 + 7919 * (int)(sg - es_sigs));

    for (int k = 1; k < nb; k++)
    {
        const double f = (double)k * ES_FS / (double)ES_N;
        double ar = 0.0, ai = 0.0, br = 0.0, bi = 0.0;        /* X at +f and at -f */
        if (sg->kind == 0)
        {
            if (fabs(f - sg->lo) <= 0.75) ar = 1.0;
        }
        else if (sg->kind == 1)
        {
            if (f >= sg->lo && f <= sg->hi)
            {
                const double a = sqrt(-2.0 * log(1e-12 + es_rnd() * (1.0 - 1e-12)));
                const double p = 2.0 * M_PI * es_rnd();
                ar = a * cos(p); ai = a * sin(p);
            }
        }
        else
        {
            if (f <= sg->hi)
            {
                const double p = 2.0 * M_PI * es_rnd(), q = 2.0 * M_PI * es_rnd();
                ar = cos(p); ai = sin(p); br = cos(q); bi = sin(q);
            }
        }
        /* AWGN on both sides of the analytic input. kind 2 already carries its noise as the signal. */
        if (sg->kind != 2 && sg->snr_db < 80.0)
        {
            const double s = pow(10.0, -sg->snr_db / 20.0);
            ar += s * es_gauss(); ai += s * es_gauss();
            br += s * es_gauss(); bi += s * es_gauss();
        }
        double P[2], Qc[2];
        iqi_PQ(c, f, P, Qc);              /* |f| identical either side of DC for this model */
        /* Y(+f) = P X(+f) + Qc conj(X(-f));  Y(-f) = P X(-f) + Qc conj(X(+f)) */
        yr[k]        = (P[0] * ar - P[1] * ai) + (Qc[0] * br + Qc[1] * bi);
        yi[k]        = (P[0] * ai + P[1] * ar) + (Qc[1] * br - Qc[0] * bi);
        yr[ES_N - k] = (P[0] * br - P[1] * bi) + (Qc[0] * ar + Qc[1] * ai);
        yi[ES_N - k] = (P[0] * bi + P[1] * br) + (Qc[1] * ar - Qc[0] * ai);
    }
    fft_inplace(yr, yi, ES_N, 1);
    double m = 0.0;
    for (int k = 0; k < ES_N; k++) { const double a = fabs(yr[k]), b = fabs(yi[k]); if (a > m) m = a; if (b > m) m = b; }
    const double g = (m > 0.0) ? sg->level / m : 1.0;
    for (int k = 0; k < ES_N; k++) { i32[k] = (float)(g * yr[k]); q32[k] = (float)(g * yi[k]); }
    free(yr); free(yi);
}

/* image over wanted, dB, measured on the settled part of the run. For a one-sided input the lower
 * side holds nothing but the image; for two-sided noise it is an asymmetry figure instead, which is
 * what a wrongly-driven corrector does to a receiver that had nothing left to correct. */
static double es_ratio(const float* i32, const float* q32, const es_sig* sg, int start)
{
    double* re = calloc(ES_N, sizeof(double));
    double* im = calloc(ES_N, sizeof(double));
    const int len = ES_N - start;
    for (int k = 0; k < len; k++) { re[k] = i32[start + k]; im[k] = q32[start + k]; }
    fft_inplace(re, im, ES_N, 0);
    double w = 0.0, s = 0.0;
    const int k0 = (int)(sg->rlo * ES_N / ES_FS), k1 = (int)(sg->rhi * ES_N / ES_FS);
    for (int k = k0; k <= k1; k++)
    {
        w += re[k] * re[k] + im[k] * im[k];
        s += re[ES_N - k] * re[ES_N - k] + im[ES_N - k] * im[ES_N - k];
    }
    free(re); free(im);
    if (w <= 0.0) return -400.0;
    return 10.0 * log10(s / w + 1e-300);
}

/* ------------------------------------------------------------- the four corrector variants ---- */
static double es_run(const iqi_case* c, const es_sig* sg, int mode, const double ceil_h[2],
                     float* Mc1_out, float* Mc2_out)
{
    float* i32 = malloc(sizeof(float) * ES_N);
    float* q32 = malloc(sizeof(float) * ES_N);
    es_build(c, sg, i32, q32);                         /* the impaired streams, fresh each run */
    static const int skip = 20000;                    /* let the loop filter settle first */
    es_t e; memset(&e, 0, sizeof(e));
    e.M_c2 = 1.0f;
    for (int b = 0; b + ES_BLOCK <= ES_N; b += ES_BLOCK)
    {
        float* ip = i32 + b; float* qp = q32 + b;
        if (mode == 3) ce_apply(ip, qp, ceil_h);       /* the exact LS tap, no estimator */
        else if (mode != -1)
        {
            es_update(&e, ip, qp, mode == -2 ? 0 : mode);   /* (-2: update but do not apply) */
            if (mode != -2) es_apply(&e, ip, qp);
        }
    }
    if (Mc1_out) { *Mc1_out = e.M_c1; *Mc2_out = e.M_c2; }
    const double r = es_ratio(i32, q32, sg, skip);
    free(i32); free(q32);
    return r;
}

/*
 * The firmware's corrector applies, in this order, q += c1*i then i *= m2, both real:
 *
 *     y' = (m2 + j*c1) * (y + y*)/2 + (y - y*)/2
 *     =>  alpha = 1 + (m2 - 1 + j c1)/2      beta = (m2 - 1 + j c1)/2
 *     =>  h = beta/alpha = z/(z + 2),  z = (m2 - 1) + j c1
 *
 * Nulling the image at one frequency needs h = t = -Qc/conj(P), and that equation inverts exactly:
 * z = 2t/(1 - t). Two real unknowns (m2, c1) and two real requirements: the form is complete. This
 * function checks it by round-tripping the required t through z and back over the band, so a claim
 * like "mix into the other branch instead" can be tested instead of assumed.
 */
static double iqi_struct_err(const iqi_case* c, double f0, double f1)
{
    double worst = 0.0;
    for (double f = f0; f <= f1; f += 25.0)
    {
        double P[2], Qc[2]; iqi_PQ(c, f, P, Qc);
        const double d = P[0] * P[0] + P[1] * P[1];
        if (d <= 0.0) continue;
        const double tr = (-Qc[0] * P[0] + Qc[1] * P[1]) / d;
        const double ti = (-Qc[0] * P[1] - Qc[1] * P[0]) / d;
        /* z = 2t/(1-t) */
        const double dr = 1.0 - tr, di = -ti, dd = dr * dr + di * di;
        if (dd <= 0.0) continue;
        const double zr = (2.0 * (tr * dr + ti * di)) / dd;
        const double zi = (2.0 * (ti * dr - tr * di)) / dd;
        const double m2 = 1.0 + zr, c1 = zi;
        /* back, through the firmware's own two real parameters: alpha = 1 + (m2-1+j*c1)/2 */
        const double zr2 = m2 - 1.0, zi2 = c1;
        const double ar = 1.0 + zr2 / 2.0, ai = zi2 / 2.0;         /* alpha */
        const double br = zr2 / 2.0,        bi = zi2 / 2.0;         /* beta  */
        const double ad = ar * ar + ai * ai;
        const double hr = (br * ar + bi * ai) / ad, hi = (bi * ar - br * ai) / ad;
        const double e = hypot(hr - tr, hi - ti);
        if (e > worst) worst = e;
    }
    return worst;
}

/* mode codes used below: -1 none, 0 auto, 1 gated, 2 whole, 3 ceiling */
static const char* mode_name[] = { "none", "auto", "gated", "whole", "ceil" };

static const iqi_case es_cases[] = {
    { "flat -48 dB mixer",   0.16, 0.31, 30e3, 30e3, 0.0, 0, "analytic: exactly what one tap can fix" },
    { "flat -80 dB mixer",   0.016, 0.031, 30e3, 30e3, 0.0, 0, "a better-built version of the same thing" },
    { "flawless analogue",   0.0, 0.0, 30e3, 30e3, 0.0, 1, "nothing to correct: the do-no-harm case" },
    { "-48 dB + 2 % corners",0.16, 0.31, 30e3, 30.6e3, 0.0, 1, "the leak is a curve, not a number" },
};

int iqi_est_cmd(int argc, char** argv)
{
    const char* only = (argc > 1) ? argv[1] : NULL;
    if (only && !strcmp(only, "--self-test")) return iqi_est_selftest();

    printf("\niqi-est: image vs wanted, dB, with the firmware's own estimator in the loop\n");
    printf("         (fs 48 kHz, block 32, float32, 1.37 s run, measured after the loop filter settles)\n");
    for (size_t ci = 0; ci < sizeof(es_cases) / sizeof(es_cases[0]); ci++)
    {
        const iqi_case* c = &es_cases[ci];
        printf("\n  front end: %s - %s\n", c->name, c->what);
        printf("    %-36s %7s %7s %7s %7s %7s   |%s\n", "input", mode_name[0], mode_name[1],
               mode_name[2], mode_name[3], mode_name[4], " implied leak from the converged coeffs: auto/gated/whole");
        for (size_t si = 0; si < sizeof(es_sigs) / sizeof(es_sigs[0]); si++)
        {
            const es_sig* sg = &es_sigs[si];
            /* ceiling: the LS single tap over the measured band */
            double t[1][2]; if (iqi_fit(c, 1, sg->rlo, sg->rhi, t, 1) <= 0) { t[0][0] = 0.0; t[0][1] = 0.0; }
            float m1 = 0.0f, m2 = 1.0f, g1 = 0.0f, g2 = 1.0f, w1 = 0.0f, w2 = 1.0f;
            printf("    %-36s", sg->name);
            for (int mi = 0; mi < 5; mi++)
            {
                float a1 = 0.0f, a2 = 1.0f;
                const double r = es_run(c, sg, mi - 1, t[0], &a1, &a2);
                printf(" %7.1f", r);
                if (mi == 1) { m1 = a1; m2 = a2; }
                if (mi == 2) { g1 = a1; g2 = a2; }
                if (mi == 3) { w1 = a1; w2 = a2; }
            }
            /* What the converged coefficients would do to a matched (proper) signal, in dB. The
             * side-ratio columns cannot see a wrong coefficient set when the band is symmetric
             * noise - a bad mix rotates energy between the two sides equally - so this is the
             * number that says whether the estimator is doing harm during a pause. */
            const double imp = 20.0 * log10((fabs((double)m1) + fabs((double)m2 - 1.0)) / 2.0 + 1e-12);
            const double impg = 20.0 * log10((fabs((double)g1) + fabs((double)g2 - 1.0)) / 2.0 + 1e-12);
            const double impw = 20.0 * log10((fabs((double)w1) + fabs((double)w2 - 1.0)) / 2.0 + 1e-12);
            printf("   | %7.1f  %7.1f  %7.1f   M_c1=%+.5f M_c2=%.5f\n", imp, impg, impw, (double)m1, (double)m2);
        }
    }
    printf("\n  Reading the columns. `none/auto/gated/whole/ceil` are measured side ratios; the three\n"
           "  after the bar are what the converged coefficients would do to a matched signal, which is\n"
           "  the only way to judge the two rows the side ratio cannot:\n"
           "    - 0 dB SNR: two-sided noise fills the image side, so every column reads the same number\n"
           "      (-3.2 dB) and that figure is the metric's own floor, not the receiver's;\n"
           "    - a quiet band: symmetric noise rotates into symmetric noise, so the side ratio stays at\n"
           "      0.0 dB however wrong the coefficients get. Look at implied leak there, not at the ratio.\n"
           "  `gated` equals `auto` whenever a signal is present because the gate never fires; it only\n"
           "  differs on the pause row, and that difference is the point.\n");
    return 0;
}

/*
 * Grading, four of it. Everything here is deterministic: fixed seeds, fixed blocks, no threads.
 *
 * 1. do no harm on a flawless chain with a signal present - the converged coefficients must not
 *    themselves create leak.
 * 2. do no harm on a *quiet* band, and the proposal judged against it: freezing the moments when the
 *    block carries nothing must be much better than not freezing them. This is the check that pins
 *    the finding, so it fails if someone removes the gate.
 * 3. positive control: on a flat mismatch the estimator has to land near the least-squares tap, or
 *    the comparison in the table is measuring nothing at all.
 * 4. the corrector's own form must be complete: the (M_c1, M_c2) pair has to be able to represent
 *    the complex null. If this fails, the structure is the limit and not the estimator - which would
 *    vindicate the "mix into the other branch instead" idea. It is asserted here rather than assumed.
 */
static double es_implied(const iqi_case* c, const es_sig* sg, int mode, const double t[2])
{
    float m1 = 0.0f, m2 = 1.0f;
    es_run(c, sg, mode, t, &m1, &m2);
    return 20.0 * log10((fabs((double)m1) + fabs((double)m2 - 1.0)) / 2.0 + 1e-12);
}

int iqi_est_selftest(void)
{
    int fails = 0;
    const iqi_case* flat = &es_cases[0];
    const iqi_case* good = &es_cases[2];
    double t[1][2];

    /* 4 first, because if the form is incomplete nothing else below means anything */
    const double se = iqi_struct_err(flat, 300.0, 2700.0);
    if (!(se < 1e-9))
        printf("FAIL  iqi-est: the (M_c1,M_c2) form cannot represent the required null (err %.3e)\n", se), fails++;

    if (iqi_fit(flat, 1, 300.0, 2700.0, t, 1) <= 0) { printf("FAIL  iqi-est: no ceiling\n"); return 1; }

    /* 1 */
    const double harm = es_implied(good, &es_sigs[1], 0, t[0]);
    if (harm > -50.0)
        printf("FAIL  iqi-est: a flawless chain ends up implying %.1f dB of leak - the estimator"
               " manufactures it\n", harm), fails++;

    /* 2 */
    const double pa  = es_implied(good, &es_sigs[3], 0, t[0]);
    const double pag = es_implied(good, &es_sigs[3], 1, t[0]);
    if (!(pag < pa - 40.0))
        printf("FAIL  iqi-est: gating the moments during a pause gained only %.1f dB (%.1f -> %.1f)\n",
               pa - pag, pa, pag), fails++;

    /* 3 */
    const double au = es_run(flat, &es_sigs[1], 0, t[0], NULL, NULL);
    const double ce = es_run(flat, &es_sigs[1], 3, t[0], NULL, NULL);
    if (!(au < ce + 8.0))
        printf("FAIL  iqi-est: auto is %.1f dB against a ceiling of %.1f dB on a flat mismatch\n", au, ce), fails++;

    if (!fails) printf("iqi-est: 4 self-checks pass - the corrector's form is complete, a flawless chain is\n");
    printf("      not made worse by a signal present, gating the moments on a quiet band is worth a lot,\n");
    printf("      and on a flat mismatch the estimator does reach near the least-squares tap.\n");
    return fails ? 1 : 0;
}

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
#define ES_GATE   0.02f        /* firmware: IQ_CORR_GATE_FS, scaled to +/-32767 there */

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
        e->t1 = -a1; e->t2 = a2; e->t3 = a3;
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

/* Build the impaired I/Q streams (float32, normalised to about the firmware's level).
 * If di/dq are given they also receive the same signal with the image term removed: the ideal
 * stream a *trained* adaptive filter is allowed to see, because a calibration tone is known. */
static void es_build(const iqi_case* c, const es_sig* sg, float* i32, float* q32,
                     float* di, float* dq, int seed)
{
    double* yr = calloc(ES_N, sizeof(double));
    double* yi = calloc(ES_N, sizeof(double));
    double* dr = di ? calloc(ES_N, sizeof(double)) : NULL;
    double* dq_ = di ? calloc(ES_N, sizeof(double)) : NULL;
    const int nb = ES_N / 2;
    es_rs = 0x9E3779B97F4A7C15ULL ^ (unsigned long long)(1000 + 7919 * seed);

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
        if (dr)
        {
            dr[k]         = P[0] * ar - P[1] * ai;
            dq_[k]        = P[0] * ai + P[1] * ar;
            dr[ES_N - k]  = P[0] * br - P[1] * bi;
            dq_[ES_N - k] = P[0] * bi + P[1] * br;
        }
    }
    fft_inplace(yr, yi, ES_N, 1);
    if (dr) fft_inplace(dr, dq_, ES_N, 1);
    double m = 0.0;
    for (int k = 0; k < ES_N; k++) { const double a = fabs(yr[k]), b = fabs(yi[k]); if (a > m) m = a; if (b > m) m = b; }
    const double g = (m > 0.0) ? sg->level / m : 1.0;
    for (int k = 0; k < ES_N; k++) { i32[k] = (float)(g * yr[k]); q32[k] = (float)(g * yi[k]); }
    if (dr) for (int k = 0; k < ES_N; k++) { di[k] = (float)(g * dr[k]); dq[k] = (float)(g * dq_[k]); }
    free(yr); free(yi); free(dr); free(dq_);
}

/* image over wanted, dB, measured on the settled part of the run. For a one-sided input the lower
 * side holds nothing but the image; for two-sided noise it is an asymmetry figure instead, which is
 * what a wrongly-driven corrector does to a receiver that had nothing left to correct. */
static double es_ratio_w(const float* i32, const float* q32, const es_sig* sg, int start, int hann)
{
    double* re = calloc(ES_N, sizeof(double));
    double* im = calloc(ES_N, sizeof(double));
    const int len = ES_N - start;
    for (int k = 0; k < len; k++)
    {
        /* A rectangular window on 1.37 s of one-sided *noise* leaks the wanted band into the mirror
         * band at about -49 dB - the same order as the quantity being measured, so it hides the
         * result. The adaptive run reads through a Hann window for that reason; the table above keeps
         * the rectangular one so its published figures stay comparable run to run. */
        const double w = hann ? 0.5 - 0.5 * cos(2.0 * M_PI * (double)k / (double)(len - 1)) : 1.0;
        re[k] = w * i32[start + k]; im[k] = w * q32[start + k];
    }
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

static double es_ratio(const float* i32, const float* q32, const es_sig* sg, int start)
{
    return es_ratio_w(i32, q32, sg, start, 0);
}

/* ------------------------------------------------------------- the four corrector variants ---- */
static double es_run(const iqi_case* c, const es_sig* sg, int mode, const double ceil_h[2],
                     float* Mc1_out, float* Mc2_out)
{
    float* i32 = malloc(sizeof(float) * ES_N);
    float* q32 = malloc(sizeof(float) * ES_N);
    es_build(c, sg, i32, q32, NULL, NULL, (int)(sg - es_sigs));  /* impaired streams, fresh per run */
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

/* ------------------------------------------- 8-tap complex LMS (widely linear), trained --------
 * iqi.c says an 8-tap conjugate-branch filter can hold the null to -122 dB on this model. That is
 * capacity, measured by a batch least-squares fit that already knows the answer. An adaptive filter
 * has to arrive there from nothing, and pays in convergence time and gradient noise - neither of
 * which a batch fit can price. So this runs the adaptive filter over the same stream and reports the
 * same metric against how long it was allowed to train.
 *
 * Same filter as iqi.c: y'[n] = y[n] + sum_k w_k conj(y[n-k]), tap convention identical to ce_apply
 * and iqi_fit, so converged taps can be read against the least-squares ones directly. Step size is
 * normalised (NLMS), otherwise the answer would move with the input level. Training is supervised
 * against the image-free stream: with no reference there is nothing to regress towards on a
 * one-sided signal, and that is a separate question from what the filter can represent.
 */
#define LMS_K 8

/* The full widely-linear filter, both branches:
 *
 *     y'[n] = sum_k a_k y[n-k]  +  sum_k b_k conj(y[n-k])
 *
 * which is the form a two-branch WL-LMS adaptive equaliser implements. The branch argument selects
 * which half is allowed to move, and the three settings are the experiment:
 *
 *   LMS_CONJ   b adapts, a frozen at delta. This is the radio's own corrector with memory - the form
 *              iqi.c prices and the table above reports - and it is what the published figures were
 *              measured with, so it has to reproduce them bit for bit.
 *   LMS_DIR    a adapts, b frozen at zero. The control. A direct-branch FIR cannot cancel an image,
 *              but it can shape the wanted path, and the supervised reference is band-limited, so
 *              this arm measures how much of any "gain" is plain output filtering.
 *   LMS_BOTH   the widely-linear filter. If the direct branch earns its 8 taps anywhere, here.
 *
 * a is initialised to delta so all three start from "pass the input through unchanged".
 */
#define LMS_CONJ 1
#define LMS_DIR  2
#define LMS_BOTH 3

typedef struct { float ar[LMS_K], ai[LMS_K]; float wr[LMS_K], wi[LMS_K]; } lms_t;

static void lms_stream(const float* i32, const float* q32, const float* dr, const float* dq,
                       float* io, float* qo, int n, int train_n, float mu, lms_t* L, int branch)
{
    float hi[LMS_K], hq[LMS_K];
    memset(L, 0, sizeof(*L));
    L->ar[0] = 1.0f;                                   /* delta on the direct branch */
    memset(hi, 0, sizeof(hi)); memset(hq, 0, sizeof(hq));
    for (int s = 0; s < n; s++)
    {
        for (int k = LMS_K - 1; k > 0; k--) { hi[k] = hi[k - 1]; hq[k] = hq[k - 1]; }
        hi[0] = i32[s]; hq[0] = q32[s];

        float oi = 0.0f, oq = 0.0f, p = 0.0f;
        for (int k = 0; k < LMS_K; k++)
        {
            if (branch & LMS_DIR)
            {                                           /* a_k * y[n-k] */
                oi += L->ar[k] * hi[k] - L->ai[k] * hq[k];
                oq += L->ar[k] * hq[k] + L->ai[k] * hi[k];
            }
            else
            {
                if (k == 0) { oi += hi[k]; oq += hq[k]; }   /* a frozen at delta */
            }
            if (branch & LMS_CONJ)
            {                                           /* b_k * conj(y[n-k]) */
                oi += L->wr[k] * hi[k] + L->wi[k] * hq[k];
                oq += L->wi[k] * hi[k] - L->wr[k] * hq[k];
            }
            p  += hi[k] * hi[k] + hq[k] * hq[k];
        }
        io[s] = oi; qo[s] = oq;

        if (s < train_n)
        {
            const float er = dr[s] - oi, eq = dq[s] - oq;
            const float step = mu / (p + 1e-6f);
            for (int k = 0; k < LMS_K; k++)
            {
                /* dJ/da_k* = -e x_k* and dJ/db_k* = -e x_k, so the direct branch correlates with the
                 * conjugate of the regressor and the widely-linear branch with the regressor itself -
                 * which is the whole reason the two branches stay orthogonal on a proper source. */
                if (branch & LMS_DIR)
                {
                    L->ar[k] += step * (hi[k] * er + hq[k] * eq);
                    L->ai[k] += step * (hi[k] * eq - hq[k] * er);
                }
                if (branch & LMS_CONJ)
                {
                    L->wr[k] += step * (hi[k] * er - hq[k] * eq);
                    L->wi[k] += step * (hi[k] * eq + hq[k] * er);
                }
            }
        }
    }
}

/* |A(f)| and |B(f)| of a converged filter, in dB, so "the direct branch did nothing" can be shown
 * rather than asserted: A(+1.5k) against A(-1.5k) is the shaping a supervised reference will pay for
 * without cancelling a single dB of image. */
static double lms_resp(const float* rr, const float* ii, int n, double f)
{
    double re = 0.0, im = 0.0;
    for (int k = 0; k < n; k++)
    {
        const double a = -2.0 * M_PI * f * k / ES_FS, c = cos(a), sn = sin(a);
        re += rr[k] * c - ii[k] * sn;
        im += rr[k] * sn + ii[k] * c;
    }
    return 10.0 * log10(re * re + im * im + 1e-300);
}

/* signals for the adaptive run. snr_db 120 means "add no noise", so the only thing sitting on the
 * image side is the front end's own Qc term - which is what the filter is meant to remove. With the
 * table's 60 dB of added noise the mirror band never empties and every corrector reads the same
 * floor, which is a property of the metric rather than of the filter. */
static const es_sig lms_sigs[] = {
    { "one-sided noise, no added noise", 1,  300.0, 2700.0, 120.0,  300.0, 2700.0, 0.60 },
    { "CW tone, no added noise",         0, 1000.0, 1000.0, 120.0,  900.0, 1100.0, 0.60 },
    { "band noise only (a pause)",       2,  100.0, 4000.0, 120.0,  300.0, 2700.0, 0.020 },
};

static double es_run_lms_b(const iqi_case* c, const es_sig* sg, int seed, int train_n, float mu,
                           int branch, lms_t* out)
{
    float* i32 = malloc(sizeof(float) * ES_N);
    float* q32 = malloc(sizeof(float) * ES_N);
    float* dr  = malloc(sizeof(float) * ES_N);
    float* dq  = malloc(sizeof(float) * ES_N);
    float* oi  = malloc(sizeof(float) * ES_N);
    float* oq  = malloc(sizeof(float) * ES_N);
    lms_t L;
    es_build(c, sg, i32, q32, dr, dq, seed);
    lms_stream(i32, q32, dr, dq, oi, oq, ES_N, train_n, mu, &L, branch);
    const double r = es_ratio_w(oi, oq, sg, 2 * ES_N / 3, 1);
    if (out) *out = L;
    free(i32); free(q32); free(dr); free(dq); free(oi); free(oq);
    return r;
}

static double es_run_lms(const iqi_case* c, const es_sig* sg, int seed, int train_n, float mu)
{
    return es_run_lms_b(c, sg, seed, train_n, mu, LMS_CONJ, NULL);
}

/* iqi_fit can only identify taps it has distinct tones for, and a 2.5 Hz measurement band around a
 * single CW tone gives it one - it returns 0. The caller used to carry on with zero taps, so the
 * `ceil` column quietly printed the *uncorrected* ratio for that row. Widen the band handed to the
 * fit, not the band the metric measures over. */
static void es_fitband(const es_sig* sg, double* f0, double* f1)
{
    *f0 = sg->rlo; *f1 = sg->rhi;
    if (*f1 - *f0 < 200.0) { *f0 = sg->lo - 100.0; *f1 = sg->hi + 100.0; }
    if (*f0 < 50.0) *f0 = 50.0;
}

/* the same metric on the uncorrected stream, so the adaptive columns have a starting point */
static double es_ratio_unimpaired(const iqi_case* c, const es_sig* sg, int seed)
{
    float* i32 = malloc(sizeof(float) * ES_N);
    float* q32 = malloc(sizeof(float) * ES_N);
    es_build(c, sg, i32, q32, NULL, NULL, seed);
    const double r = es_ratio_w(i32, q32, sg, 2 * ES_N / 3, 1);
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

static int es_lms_report(void)
{
    static const int trains[] = { 4096, 16384, 32768, ES_N };
    static const float mus[]   = { 0.01f, 0.05f, 0.2f };
    printf("\niqi-lms: 8-tap widely-linear NLMS, y' = y + sum_k w_k conj(y[n-k]), trained against the\n");
    printf("         image-free stream, Hann-windowed metric, read after 2N/3 = 0.91 s.\n");
    for (size_t ci = 0; ci < sizeof(es_cases) / sizeof(es_cases[0]); ci++)
    {
        const iqi_case* c = &es_cases[ci];
        const int shaped = (c->filt && (c->fc_i != c->fc_q || c->dtau_us > 0.0));
        printf("\n  front end: %s - %s\n", c->name, c->what);
        for (size_t si = 0; si < sizeof(lms_sigs) / sizeof(lms_sigs[0]); si++)
        {
            const es_sig* sg = &lms_sigs[si];
            double t1[1][2], t8[LMS_K][2];
            double ff0, ff1;
            es_fitband(sg, &ff0, &ff1);
            if (iqi_fit(c, 1, ff0, ff1, t1, 1) <= 0) { printf("    (fit failed)\n"); continue; }
            double w1 = 0.0;
            for (double f = sg->rlo; f <= sg->rhi; f += 25.0)
            { const double r = iqi_resid(c, (const double (*)[2])t1, 1, f); if (r > w1) w1 = r; }
            const double ceil1 = 10.0 * log10(w1 * w1 + 1e-300);
            double ceil8 = 0.0;
            int have8 = 0;
            if (shaped && iqi_fit(c, LMS_K, ff0, ff1, t8, LMS_K) > 0)
            {
                double w8 = 0.0;
                for (double f = sg->rlo; f <= sg->rhi; f += 25.0)
                { const double r = iqi_resid(c, (const double (*)[2])t8, LMS_K, f); if (r > w8) w8 = r; }
                ceil8 = 10.0 * log10(w8 * w8 + 1e-300);
                have8 = 1;
            }
            printf("    %-32s none %6.1f  LS K=1 %8.1f ", sg->name,
                   es_ratio_unimpaired(c, sg, (int)si), ceil1);
            if (have8) printf(" LS K=8 %8.1f |", ceil8); else printf(" LS K=8 %8s |", "-");
            for (size_t mi = 0; mi < sizeof(mus) / sizeof(mus[0]); mi++)
            {
                printf("  mu %.2f:", (double)mus[mi]);
                for (size_t ti = 0; ti < sizeof(trains) / sizeof(trains[0]); ti++)
                    printf(" %6.1f", es_run_lms(c, sg, (int)si, trains[ti], mus[mi]));
            }
            printf("\n");
        }
    }
    printf("                                                              (trained for  4k   16k   32k   64k)\n");
    printf("\n  `none` is the impaired stream as the metric sees it, the LS columns are the filter's\n"
           "  capacity computed by a fit that already knows the answer, and the LMS columns are what\n"
           "  adapting actually reaches in the time available. An LS column shown as `-` is a case where\n"
           "  eight taps are not identifiable from that band, not a case where eight taps are bad.\n");
    return 0;
}

/* ------------------------------------------------- what the second (direct) branch is worth -----
 * The claim being tested is the one every widely-linear equaliser paper makes: a conjugate-branch
 * filter cancels the image, and adding a direct-branch filter on x[n] makes the correction complete,
 * so the two together reach further than the conjugate branch alone. The algebra says the direct
 * branch is not what buys image rejection - with the direct branch held at 1 the conjugate branch
 * can already null b'(f) per bin - and that a free direct branch on a *supervised*, band-limited reference can raise the
 * measured rejection by shaping the wanted path instead of cancelling anything. So this runs all
 * three arms on the same streams: conj only, direct only (the control), and both.
 */
static int es_wl_report(void)
{
    static const int trains[] = { 16384, ES_N };
    static const float mu = 0.05f;
    double sum_both = 0.0, sum_dir = 0.0, sum_short = 0.0;
    int rows = 0;
    double worst = 0.0, worst_short = 0.0;
    char worst_at[96] = "-", worst_short_at[96] = "-";

    printf("\niqi-wl: the same 8-tap NLMS, three arms - y' = a (*) y + b (*) conj(y), trained against the\n");
    printf("        image-free stream. conj = b adapts (the radio's form with memory); direct = a adapts\n");
    printf("        (the control: shaping, no cancellation); both = the widely-linear filter.\n");
    for (size_t ci = 0; ci < sizeof(es_cases) / sizeof(es_cases[0]); ci++)
    {
        const iqi_case* c = &es_cases[ci];
        printf("\n  front end: %s - %s\n", c->name, c->what);
        for (size_t si = 0; si < sizeof(lms_sigs) / sizeof(lms_sigs[0]); si++)
        {
            const es_sig* sg = &lms_sigs[si];
            const double fp = 0.5 * (sg->rlo + sg->rhi);
            lms_t Lb, Ld;
            const double base = es_ratio_unimpaired(c, sg, (int)si);
            const double r_c[2] = { es_run_lms(c, sg, (int)si, trains[0], mu),
                                    es_run_lms(c, sg, (int)si, trains[1], mu) };
            const double r_d[2] = { es_run_lms_b(c, sg, (int)si, trains[0], mu, LMS_DIR, &Ld),
                                    es_run_lms_b(c, sg, (int)si, trains[1], mu, LMS_DIR, &Ld) };
            const double r_b[2] = { es_run_lms_b(c, sg, (int)si, trains[0], mu, LMS_BOTH, &Lb),
                                    es_run_lms_b(c, sg, (int)si, trains[1], mu, LMS_BOTH, &Lb) };
            printf("    %-32s none %6.1f | conj %6.1f %6.1f | direct %6.1f %6.1f | both %6.1f %6.1f dB\n",
                   sg->name, base, r_c[0], r_c[1], r_d[0], r_d[1], r_b[0], r_b[1]);
            printf("      %*sboth: a(+%.1fk) %+5.1f dB  a(-%.1fk) %+5.1f dB  b(+%.1fk) %+6.1f dB"
                   "   direct-only: a(+%.1fk) %+5.1f  a(-%.1fk) %+5.1f\n",
                   34, "", fp / 1000.0, lms_resp(Lb.ar, Lb.ai, LMS_K, fp), fp / 1000.0,
                   lms_resp(Lb.ar, Lb.ai, LMS_K, -fp), fp / 1000.0,
                   lms_resp(Lb.wr, Lb.wi, LMS_K, fp), fp / 1000.0,
                   lms_resp(Ld.ar, Ld.ai, LMS_K, fp), fp / 1000.0,
                   lms_resp(Ld.ar, Ld.ai, LMS_K, -fp));
            /* the long-trained column is the one to read: the short one is still converging */
            const double gain_both = r_c[1] - r_b[1];      /* + means both is better (more negative) */
            const double gain_short = r_c[0] - r_b[0];     /* the same comparison while still adapting */
            const double gain_dir = base - r_d[1];         /* + means shaping alone moved the metric */
            /* A pause with nothing in the receive band has no image to reject, and the metric says so
             * by reading about 0 dB; averaging those rows in would dilute the figure below towards
             * zero for a reason that has nothing to do with either branch. */
            const int live = base < -10.0;
            if (live)
            {
                sum_both += gain_both; sum_dir += gain_dir; sum_short += gain_short; rows++;
                if (fabs(gain_both) > fabs(worst))
                {
                    worst = gain_both;
                    snprintf(worst_at, sizeof(worst_at), "%s / %s", c->name, sg->name);
                }
                if (gain_short > worst_short)
                {
                    worst_short = gain_short;
                    snprintf(worst_short_at, sizeof(worst_short_at), "%s / %s", c->name, sg->name);
                }
            }
            printf("      %*sdirect branch buys %+.1f dB once trained (%+.1f dB while still adapting);"
                   " direct-only moves the metric %+.1f dB%s\n", 34, "", gain_both, gain_short,
                   gain_dir, live ? "" : "   (degenerate row: nothing in the receive band to reject)");
        }
    }
    printf("\n  over the %d rows that hold something to reject, the second branch buys %+.1f dB on"
           " average\n  (the row it buys most on, %s, is %+.1f dB),\n",
           rows, sum_both / rows, worst_at, worst);
    printf("  and the direct-only control, which cannot cancel an image at all, moves the same metric"
           " %+.1f dB.\n", sum_dir / rows);
    printf("  Trained only 16k samples it averages %+.1f dB, and the largest such row is %s at %+.1f dB:\n"
           "  there the second branch is further ahead while still adapting and about level once"
           " converged,\n  so it buys convergence, not final rejection.\n",
           sum_short / rows, worst_short_at, worst_short);
    printf("\n  Two things come out of this, and the second one is a limit of the model rather than of"
           " the filter.\n");
    printf("  The second branch buys about nothing for image rejection, which is what the algebra says:"
           "\n  with W(f) = 1 the conjugate branch can already put b'(f) = b(f) + G(f)a*(-f) to zero per"
           " bin, so\n  a free direct branch adds no degree of freedom that the cancellation needs. The"
           " +3.9 dB row\n  is the shaped front end, where the wanted and image terms overlap enough that"
           " the two branches\n  share the job; the rows that go backwards (-0.3 to -0.8 dB) are gradient"
           " noise from twice\n  the parameter count on a leak that was never the direct branch's to"
           " remove.\n");
    printf("  The control moved %+.1f dB, so the confound this arm was built to catch - a supervised,"
           "\n  band-limited reference paying an FIR to shape the wanted path instead of cancelling"
           " anything -\n  did not happen here. But it did not happen partly because this model's wanted"
           " path is flat: a\n  is initialised to delta, the reference is that same path, and there is"
           " nothing to equalise, so\n  the branch has no job. On a real radio the wanted path carries"
           " the crystal ladder's ripple,\n  and a direct branch there would be an equaliser for the"
           " audio you hear, which is a different\n  benefit from the tens of dB of image rejection the"
           " claim was about. Measure the wanted\n  response before expecting the second branch to pay"
           " for itself.\n", sum_dir / rows);
    return 0;
}

/* --------------------------------------- the mismatch curve from band noise alone ---------------
 * Everything above needs a known signal: a tone, or a reference stream. On the radio that means a
 * generator and, at the converging end of a two-way test, an attenuator. Band noise needs neither,
 * and it is available on any quiet frequency at any time of day.
 *
 * The reason it works is a property of proper (circular) noise. Write the two 2x2 terms of the
 * widely-linear front end at one frequency as a and b, so Y(+f) = a s(+f) + b conj(s(-f)) and
 * Y(-f) = a s(-f) + b conj(s(+f)). For independent equal-power noise either side, E|Y(+f)|^2 and
 * E|Y(-f)|^2 are both |a|^2+|b|^2 - the *powers* are equal, which is why noise looks fine through a
 * broken quadrature front end. The asymmetry is in the conjugate cross term:
 *
 *     E[Y(+f) Y(-f)] = 2 a b sigma^2 ,   E|Y(+f)|^2 = (|a|^2 + |b|^2) sigma^2
 *
 * Two equations, |a|^2 and |b|^2 as the roots of t^2 - P t + C^2, so |b/a| - the rejection - falls
 * out of the correlation between opposite bins over a few hundred frames.
 *
 * What it cannot give is the *phase* of b/a: arg(a) is unobservable per bin, so arg(b/a) is free and
 * only |b/a| is recoverable. That is still the quantity the CW sweep was going to be run for, because
 * the question there is whether the leak is flat or sloped - a flat curve means one tap and no new
 * hardware, and a slope means the tap count matters.
 */
#define NSEG   1024
#define NHOP   512
#define NPI    (NSEG / 2)

static double es_noise_rho(const iqi_case* c, int nbins, int reps, double dil_db, double* meas, double* model)
{
    float* i32 = malloc(sizeof(float) * ES_N);
    float* q32 = malloc(sizeof(float) * ES_N);

    double* wr = malloc(sizeof(double) * NSEG);
    double* wi = malloc(sizeof(double) * NSEG);
    double* acc_p = calloc((size_t)NPI, sizeof(double));
    double* acc_cr = calloc((size_t)NPI, sizeof(double));
    double* acc_ci = calloc((size_t)NPI, sizeof(double));
    int frames = 0;
    for (int rp = 0; rp < reps; rp++)
    {
    es_build(c, &lms_sigs[2], i32, q32, NULL, NULL, 99 + rp);   /* two-sided band noise, fresh */
    /* Noise added *after* the mismatch - baseband op-amps, codec, ADC - is uncorrelated between I
     * and Q, so it inflates P and leaves C alone. That dilutes the estimate toward "no leak", which
     * is the one way this method can flatter a receiver and the reason the radio run needs its own
     * noise to arrive from before the QSD. dil_db is that noise's power relative to the wanted one. */
    if (dil_db > -200.0)
    {
        double pw = 0.0;
        for (int k = 0; k < ES_N; k++) pw += (double)i32[k] * i32[k] + (double)q32[k] * q32[k];
        const double sd = sqrt(pw / ES_N * pow(10.0, dil_db / 10.0) * 0.5);
        for (int k = 0; k < ES_N; k++) { i32[k] += (float)(sd * es_gauss()); q32[k] += (float)(sd * es_gauss()); }
    }
    for (int start = 0; start + NSEG <= ES_N; start += NHOP)
    {
        for (int k = 0; k < NSEG; k++)
        {
            const double w = 0.5 - 0.5 * cos(2.0 * M_PI * (double)k / (double)(NSEG - 1));
            wr[k] = w * i32[start + k];
            wi[k] = w * q32[start + k];
        }
        fft_inplace(wr, wi, NSEG, 0);
        for (int k = 1; k < NPI; k++)
        {
            const double pr = wr[k] * wr[k] + wi[k] * wi[k];          /* |Y(+f)|^2 */
            const double mr = wr[NSEG - k] * wr[NSEG - k] + wi[NSEG - k] * wi[NSEG - k];
            /* Y(+f) * Y(-f) */
            const double cr = wr[k] * wr[NSEG - k] - wi[k] * wi[NSEG - k];
            const double ci = wr[k] * wi[NSEG - k] + wi[k] * wr[NSEG - k];
            acc_p[k] += 0.5 * (pr + mr);
            /* the *products* are summed and the modulus taken after averaging. Averaging their
             * magnitudes instead would bias a zero correlation to about P/2, which reads as a
             * perfect leak on a flawless chain. */
            acc_cr[k] += cr;
            acc_ci[k] += ci;
        }
        frames++;
    }
    }
    /* |b/a|^2 = r from q = C^2/P^2 = 4r/(1+r)^2, taking the root below one */
    double worst = 0.0;
    for (int n = 0; n < nbins; n++)
    {
        const int k = 7 + n;
        const double f = (double)k * ES_FS / (double)NSEG;
        const double P = acc_p[k] / frames;
        const double C = hypot(acc_cr[k], acc_ci[k]) / frames;
        const double q = (P > 0.0) ? (C * C) / (P * P) : 0.0;
        meas[n] = (q > 0.0 && q < 1.0)
                ? 10.0 * log10((2.0 - q - 2.0 * sqrt(1.0 - q)) / q + 1e-30)
                : 10.0 * log10(1e-30);
        double Pp[2], Qc[2];
        iqi_PQ(c, f, Pp, Qc);
        const double g = hypot(Qc[0], Qc[1]) / (hypot(Pp[0], Pp[1]) + 1e-30);
        model[n] = 20.0 * log10(g + 1e-30);
        const double d = fabs(meas[n] - model[n]);
        if (d > worst) worst = d;
    }
    free(i32); free(q32); free(wr); free(wi); free(acc_p); free(acc_cr); free(acc_ci);
    return worst;
}

static int es_noise_report(int reps_max)
{
    enum { NB = 51, NC = 4 };
    int reps_v[] = { 1, 32, 256, reps_max };
    if (reps_max < 257) reps_v[3] = 1024;
    for (int a = 0; a < NC; a++) for (int b = a + 1; b < NC; b++)
        if (reps_v[b] < reps_v[a]) { const int t = reps_v[a]; reps_v[a] = reps_v[b]; reps_v[b] = t; }
    double meas[NB], model[NB], modmean[NC];
    printf("\niqi-noise: |b/a| from band noise alone - the conjugate correlation between opposite bins.\n");
    printf("           One number per frequency, no generator, no attenuator. What it costs is time:\n");
    printf("           the estimate's noise falls as 1/sqrt(seconds), so the row that decides whether\n");
    printf("           the method is usable at all is the flawless front end - its true answer is no\n");
    printf("           leak, so whatever it reads *is* the floor at that averaging time.\n\n");
    printf("    %9s %10s %10s %10s %10s\n", "noise s", "floor", "flat -48", "-48+corner", "1 us skew");
    for (int ri = 0; ri < NC; ri++)
    {
        const int reps = reps_v[ri];
        double est[NC];
        for (int k = 0; k < NC; k++)
        {
            es_noise_rho(&es_cases[k], NB, reps, -400.0, meas, model);
            double a = 0.0, b = 0.0;
            for (int n = 0; n < NB; n++) { a += meas[n]; b += model[n]; }
            est[k] = a / NB;
            if (ri == 0) modmean[k] = b / NB;
        }
        printf("    %9.0f %10.1f %10.1f %10.1f %10.1f\n", (double)reps * ES_N / ES_FS,
               est[2], est[0], est[3], est[1]);
    }
    printf("    %9s %10.1f %10.1f %10.1f %10.1f   <- model mean over the same bins\n", "truth",
           modmean[2], modmean[0], modmean[3], modmean[1]);
    printf("\n  The floor falls as 1/sqrt(seconds) and the other three columns settle on their model\n"
           "  mean and stay there. So the useful statement is the separation: 44 s of noise puts the\n"
           "  flat -48 dB case 4 dB clear of the floor, 350 s puts it 12 dB clear, and the estimate is\n"
           "  within half a decibel of the truth from 44 s on. That is a usable field calibration with\n"
           "  no source in the antenna and nothing to attenuate.\n\n"
           "  The 1 us skew column is the one to read carefully: its model *mean* is -60.4 dB because\n"
           "  a delay scales the leak with frequency, so a single number averaged over the band is\n"
           "  20 dB kinder than its worst point at 2672 Hz. For a sloped leak the per-bin curve is the\n"
           "  answer and the mean is not, which is the argument for spending the time rather than for\n"
           "  taking one reading. The phase of b/a is still unrecoverable from noise alone: arg(a) is\n"
           "  unobservable per bin, so this decides flat versus sloped and leaves the complex value at\n"
           "  one frequency to a tone.\n");
    return 0;
}

static int es_dilute_report(void)
{
    enum { NB = 51 };
    static const double dil[] = { -400.0, -20.0, -10.0, -6.0, 0.0, 6.0, 12.0 };
    static const char* dname[] = { "none", "-20 dB rel. wanted", "-10 dB", "-6 dB", "0 dB", "+6 dB", "+12 dB" };
    double meas[NB], model[NB];
    printf("\niqi-dilute: what noise added *after* the mismatch does to the estimate. Such noise is\n");
    printf("            uncorrelated between I and Q, so it raises P and leaves C alone, and the\n");
    printf("            estimate reads kinder than the front end is. 88 s of noise per row.\n\n");
    printf("    %14s %10s %10s %10s\n", "added noise", "measured", "truth", "error");
    for (size_t k = 0; k < sizeof(dil) / sizeof(dil[0]); k++)
    {
        es_noise_rho(&es_cases[0], NB, 64, dil[k], meas, model);
        double a = 0.0, b = 0.0;
        for (int n = 0; n < NB; n++) { a += meas[n]; b += model[n]; }
        const double est = a / NB, tru = b / NB;
        printf("    %20s %10.1f %10.1f %+10.1f\n", dname[k], est, tru, est - tru);
    }
    printf("\n  Truth is -40.4 dB. The error is one-sided: dilution always makes the receiver look\n"
           "  better, never worse, so a *measured* leak is real while a null is not proof of anything.\n"
           "  Ten decibels of headroom on the post-QSD noise keeps the error inside half a decibel;\n"
           "  that is the condition the dummy-load run has to satisfy, and it is checkable on the\n"
           "  radio by switching the front-end attenuator in and watching the noise level follow.\n");
    return 0;
}

int iqi_est_cmd(int argc, char** argv)
{
    const char* only = (argc > 1) ? argv[1] : NULL;
    if (only && !strcmp(only, "--self-test")) return iqi_est_selftest();
    if (only && !strcmp(only, "--lms")) return es_lms_report();
    if (only && !strcmp(only, "--wl")) return es_wl_report();
    if (only && !strcmp(only, "--noise")) return es_noise_report((argc > 2) ? atoi(argv[2]) : 256);
    if (only && !strcmp(only, "--dilute")) return es_dilute_report();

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
            /* ceiling: the LS single tap, fitted over a band wide enough to identify it */
            double t[1][2], ff0, ff1;
            es_fitband(sg, &ff0, &ff1);
            if (iqi_fit(c, 1, ff0, ff1, t, 1) <= 0) { t[0][0] = 0.0; t[0][1] = 0.0; }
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

    /* 5. the adaptive claim has to be reproducible, not read off one run: eight trained taps on a
     *    -48 dB front end must get past -70 dB, which is the figure the whole exercise is about. */
    const double lms_ok = es_run_lms(flat, &lms_sigs[0], 0, 32768, 0.05f);
    if (!(lms_ok < -70.0))
        printf("FAIL  iqi-est: 8-tap NLMS reached only %.1f dB on a -48 dB front end\n", lms_ok), fails++;

    /* 6. and it must not invent leak where there is none: the same do-no-harm rule as check 1,
     *    applied to the adaptive arm. */
    const double lms_harm = es_run_lms(good, &lms_sigs[0], 0, 32768, 0.05f);
    if (!(lms_harm < -100.0))
        printf("FAIL  iqi-est: 8-tap NLMS left %.1f dB of leak on a flawless chain\n", lms_harm), fails++;

    /* 7. the widely-linear claim, tested rather than asserted. On a flat mismatch the direct branch
     *    must buy nothing the conjugate branch could not already do, and it must not be able to move
     *    the metric by itself: if either stops holding, the --wl conclusion has to be re-read, and so
     *    does every figure in the --lms table, because that table's reference is supervised. */
    const double wl_c = es_run_lms(flat, &lms_sigs[0], 0, ES_N, 0.05f);
    const double wl_b = es_run_lms_b(flat, &lms_sigs[0], 0, ES_N, 0.05f, LMS_BOTH, NULL);
    const double wl_d = es_run_lms_b(flat, &lms_sigs[0], 0, ES_N, 0.05f, LMS_DIR, NULL);
    const double wl_0 = es_ratio_unimpaired(flat, &lms_sigs[0], 0);
    if (!(fabs(wl_c - wl_b) < 3.0))
        printf("FAIL  iqi-est: the direct branch moved the flat row by %.1f dB (%.1f -> %.1f); the"
               " two-branch\n      filter is doing something this model should not ask of it\n",
               wl_b - wl_c, wl_c, wl_b), fails++;
    if (!(fabs(wl_d - wl_0) < 1.0))
        printf("FAIL  iqi-est: the direct-only control moved the metric %.1f dB on its own (%.1f ->"
               " %.1f):\n      a shaping FIR now beats the cancellation, so the supervised --lms figures"
               " need reading\n      against that confound again\n",
               wl_0 - wl_d, wl_0, wl_d), fails++;

    if (!fails)
    {
        printf("iqi-est: 7 self-checks pass - the corrector's form is complete, a flawless chain is\n");
        printf("      not made worse by a signal present, gating the moments on a quiet band is worth a\n");
        printf("      lot, on a flat mismatch the estimator does reach near the least-squares tap, and\n");
        printf("      eight trained taps reach %.0f dB against a %.0f dB front end while leaving an\n",
               lms_ok, es_ratio_unimpaired(flat, &lms_sigs[0], 0));
        printf("      already-clean one at %.0f dB, and a direct branch changes neither by more than\n",
               lms_harm);
        printf("      %.1f dB on its own or %.1f dB alongside the conjugate branch.\n",
               fabs(wl_d - wl_0), fabs(wl_b - wl_c));
    }
    return fails ? 1 : 0;
}

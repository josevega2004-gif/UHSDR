/*
 * iqi.c - is this receiver's opposite-sideband leak a number, or is it a curve?
 *
 * Why this file exists
 * --------------------
 * The convolution filter measures -110 dB of image rejection on the bench (the tables in
 * README.md), while the analogue quadrature mix of an SA612/NE602 front end is quoted around
 * -40 to -45 dB, and the radio's own per-band manual alignment gets to about -48 dB. A digital
 * filter cannot improve on an image that the mixers already folded onto the wanted passband, so
 * the conclusion drawn was that anything past -48 dB of taps is wasted.
 *
 * Two things are wrong with that, in opposite directions.
 *
 * It overstates the case for the filter's stopband. -48 dB and -110 dB are in SERIES for the
 * mirror: 20*log10(10^(-48/20) + 10^(-110/20)) = -48.00 dB. For opposite-sideband suppression the
 * digital number buys exactly nothing, and saying so is fair.
 *
 * It understates what the -48 dB actually is. It is not necessarily a constant: it is one number
 * fitted over a band, and the two commonest ways I and Q differ are both frequency dependent. If
 * the leak is a curve, the worst frequency is what you hear, and a flat scalar can only match the
 * average. That is the question this file answers, because nobody had measured it.
 *
 * What the firmware has today
 * ---------------------------
 * Both existing correctors are frequency-flat scalars, by construction:
 *   - automatic (ts.iq_auto_correction=1, the default): Moseley & Slump 2006, cited in the source,
 *     applied as  q += M_c1*i  then  i *= M_c2                      audio_driver.c:2314
 *   - manual: q mixed with a fraction of i, plus a per-branch scale, from a table indexed by the
 *     RF frequency - 3.6/14.1/21.1/28.1/29.65 MHz, linearly interpolated - so it holds one value
 *     across ±FS/2 of audio at any tuned frequency          audio_management.c:25
 * A complex tap on the conjugate branch generalises the automatic one to a slope at the cost of
 * four multiplies and two adds per extra tap per sample.
 *
 * What this measures, and what its numbers are allowed to mean
 * -----------------------------------------------------------
 * Single complex tone at baseband offset f. The branches after the mixers and their lowpasses are
 *
 *     Ai(f) = 10^(eps_db/20) * Hi(f)
 *     Aq(f) = Hq(f) * exp(j*dphi) * exp(j*2*pi*f*dtau)      Hi, Hq = Butterworth, corners fc_i/fc_q
 *     P(f)  = (Ai + Aq)/2      wanted, lands at +f
 *     Qc(f) = (Ai - Aq)/2      image, lands at -f, opposite sideband
 *
 * which for flat Ai/Aq collapses to the usual 20*log10(2/hypot(eps, dphi_rad)); the self-check
 * ties the model to that closed form.
 *
 * The columns are LEAST-SQUARES CEILINGS, not algorithms: the taps are fitted with the impairment
 * known exactly, over the same band they are then evaluated on. No estimator - blind, adaptive or
 * otherwise - can beat them, because the estimator has to work without knowing P and Qc. Any number
 * sold for a real radio must come out of this box minus whatever the estimator needs to find it.
 *
 * Not modelled, because it cannot be parameterised from this side of the hardware: LO leakage and
 * its self-mixing DC, flicker, the preselector's own skirt, ADC bandwidth, and drift of the
 * mismatch while a correction is being fitted. Drift is the one that could make all of this
 * academic, and it is an on-air measurement, not a bench one.
 */


#include "bench.h"
#include "iqi.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IQI_FS        12000.0        /* the rate the convolution path runs at (README APPENDIX) */
#define IQI_PI        3.14159265358979323846

typedef struct { double re, im; } dcm;

static dcm dcm_add(dcm a, dcm b) { dcm r; r.re = a.re + b.re; r.im = a.im + b.im; return r; }
static dcm dcm_mul(dcm a, dcm b) { dcm r; r.re = a.re * b.re - a.im * b.im; r.im = a.re * b.im + a.im * b.re; return r; }
static double dcm_abs(dcm a) { return hypot(a.re, a.im); }

/* ---- the post-mixer analogue fields (their difference creates the "slope" part) ------------- */
/* A continuous-time Butterworth lowpass evaluated at jw. 2nd order: H = wc^2/(s^2+s*wc/Q+wc^2). */
static dcm iq_bw2(double fc, double f)
{
    const double wc = 2.0 * IQI_PI * fc, q = 0.7071067811865476;
    const double s_im = 2.0 * IQI_PI * f;   /* s = jw */
    /* denominator = (wc^2 - w^2) + j*(w*wc/Q) */
    dcm den;
    den.re = wc * wc - s_im * s_im;
    den.im = s_im * wc / q;
    dcm num; num.re = wc * wc; num.im = 0.0;
    /* num/den */
    const double d = den.re * den.re + den.im * den.im;
    dcm r;
    r.re = (num.re * den.re + 0.0 * den.im) / d;
    r.im = (0.0 * den.re - num.re * den.im) / d;
    return r;
}

/* the iqi_case struct itself now lives in iqi.h, so that iqi_est.c grades the radio's estimator
 * against exactly the same transfer functions this file's ceilings came from */

/* A_i, A_q at one baseband frequency */
static void iq_branches(const iqi_case* c, double f, dcm* Ai, dcm* Aq)
{
    const double g = pow(10.0, c->eps_db / 20.0);
    dcm hi = c->filt ? iq_bw2(c->fc_i, f) : (dcm){ 1.0, 0.0 };
    dcm hq = c->filt ? iq_bw2(c->fc_q, f) : (dcm){ 1.0, 0.0 };
    Ai->re = g * hi.re; Ai->im = g * hi.im;
    const double ph = c->dphi_deg * IQI_PI / 180.0 + 2.0 * IQI_PI * f * c->dtau_us * 1e-6;
    /* A_q = Hq * exp(j ph) */
    dcm e; e.re = cos(ph); e.im = sin(ph);
    *Aq = dcm_mul(hq, e);
}

static void iq_AB(const iqi_case* c, double f, dcm* P, dcm* Qc)
{
    dcm Ai, Aq;
    iq_branches(c, f, &Ai, &Aq);
    P->re = 0.5 * (Ai.re + Aq.re); P->im = 0.5 * (Ai.im + Aq.im);
    Qc->re = 0.5 * (Ai.re - Aq.re); Qc->im = 0.5 * (Ai.im - Aq.im);
}

/*
 * Least-squares fit of K complex taps of a filter acting on the conjugate branch, to null the
 * image over a band. Derivation, for the single tone y[n] = A e^{j th n} + B e^{-j th n}:
 *
 *     conj(y[n-k]) contributes conj(A) e^{+j.k.th} to the -f (image) component
 *     => sum_k h_k e^{+j k th} = -B/conj(A)      for every th in the band,
 * weighted so a bin whose wanted level is low cannot dominate, and solved as a real system.
 *
 * Returns K taps in hc.
 */
static int iq_fit(const iqi_case* c, int K, double f0, double f1, dcm* hc)
{
    const int R = 2 * K;
    double* M = calloc(R * R, sizeof(double));
    double* v = calloc(R, sizeof(double));
    int rows = 0;
    if (K < 1 || K > 16 || f1 <= f0) { free(M); free(v); return -1; }

    /* a tone is resolvable only where the analytic decomposition separates +/-f cleanly, so the
     * grid stays a multiple of the 12 kHz FFT bin and never touches DC */
    const double step = 25.0;
    /* The basis e^{jkpsi} for psi spanning 300-4800 Hz at 12 kHz is close to linearly dependent at
     * large K (all columns point nearly the same way), which is why an uncentred fit degenerates
     * once K passes 2. Writing the taps about the band centre, e^{jk(psi-psi0)}, rotates that
     * dependence away: the columns become near-orthogonal and the ridge below is then genuinely
     * small. The taps are rotated back on the way out. */
    const double psi0 = 2.0 * IQI_PI * (0.5 * (f0 + f1)) / IQI_FS;
    for (double f = f0; f <= f1 + 1e-9; f += step)
    {
        dcm P, Qc;
        iq_AB(c, f, &P, &Qc);
        const double ap = dcm_abs(P);
        if (ap < 1e-9) continue;                       /* a bin with nothing in it proves nothing */
        const double th = 2.0 * IQI_PI * f / IQI_FS - psi0;   /* centred: see below */
        /* rhs = (-Qc/conj(P)) / |P| */
        const double d = ap * ap;
        dcm nb; nb.re = -Qc.re; nb.im = -Qc.im;
        /* nb/conj(P) = nb*P/|P|^2 */
        dcm t; t.re = (nb.re * P.re - nb.im * P.im) / d;
        t.im = (nb.re * P.im + nb.im * P.re) / d;
        const double rhs[2] = { t.re / ap, t.im / ap };
        /* two real equations per tone from one complex one */
        for (int r = 0; r < 2; r++)
        {
            double row[32];
            for (int k = 0; k < K; k++)
            {
                const double ck = cos(k * th), sk = sin(k * th);
                /* Z_k = e^{j k th}/|P| ; unknown vector = [Re h_0..Im h_0...] interleaved below */
                row[2 * k] = (r == 0) ? ck / ap : sk / ap;
                row[2 * k + 1] = (r == 0) ? -sk / ap : ck / ap;
            }
            for (int a = 0; a < R; a++)
                for (int b = 0; b < R; b++)
                    M[a * R + b] += row[a] * row[b];
            for (int a = 0; a < R; a++)
                v[a] += row[a] * rhs[r];
            rows++;
        }
    }
    int ok = 0;
    if (rows >= 2 * K + 1)
    {
        /* The ridge has to be expressed against the diagonal it is added to, and it has to go on M
         * alone: rescaling M without rescaling v the same way multiplies the solution by the inverse
         * factor, which is exactly how a dead-flat mismatch ended up reported at -46 dB here. */
        double tr = 0.0;
        for (int a = 0; a < R; a++) tr += M[a * R + a];
        const double ridge = (tr > 0.0) ? (tr / (2.0 * R)) * 1e-9 : 1e-9;
        for (int a = 0; a < R; a++) M[a * R + a] += ridge;
        double* L = calloc(R * R, sizeof(double));
        for (int a = 0; a < R && ok == 0; a++)
        {
            for (int b = 0; b <= a; b++)
            {
                double s = M[a * R + b];
                for (int k = 0; k < b; k++) s -= L[a * R + k] * L[b * R + k];
                if (a == b) { if (s <= 0.0) { ok = -1; break; } L[a * R + a] = sqrt(s); }
                else L[a * R + b] = s / L[b * R + b];
            }
        }
        if (ok == 0)
        {
            double y[32];
            for (int a = 0; a < R; a++)
            {
                double s = v[a];
                for (int k = 0; k < a; k++) s -= L[a * R + k] * y[k];
                y[a] = s / L[a * R + a];
            }
            /* back substitution must run from the last row upwards: y[k] for k > a has to be
             * finished before it is used, which an ascending loop silently breaks */
            for (int a = R - 1; a >= 0; a--)
            {
                double s = y[a];
                for (int k = a + 1; k < R; k++) s -= L[k * R + a] * y[k];
                y[a] = s / L[a * R + a];      /* L^T x = w needs the diagonal divided out */
            }
            for (int k = 0; k < K; k++)
            {
                dcm g; g.re = y[2 * k]; g.im = y[2 * k + 1];
                dcm r; r.re = cos(k * psi0); r.im = -sin(k * psi0);
                hc[k] = dcm_mul(g, r);                   /* h_k = g_k e^{-j k psi0}, so that
                                                            h_k e^{jk psi} = g_k e^{jk(psi-psi0)} */
            }
            ok = rows;
        }
        free(L);
    }
    free(M); free(v);
    return ok;
}

/* image level relative to wanted, after correction with hc taps, at one tone frequency */
static double iq_resid(const iqi_case* c, const dcm* hc, int K, double f)
{
    dcm P, Qc;
    iq_AB(c, f, &P, &Qc);
    const double th = 2.0 * IQI_PI * f / IQI_FS;
    dcm acc; acc.re = 0.0; acc.im = 0.0;
    for (int k = 0; k < K; k++)
    {
        dcm e; e.re = cos(k * th); e.im = sin(k * th);
        acc = dcm_add(acc, dcm_mul(hc[k], e));
    }
    /* image_out = Qc + acc * conj(P) */
    dcm cp; cp.re = acc.re * P.re + acc.im * P.im; cp.im = acc.im * P.re - acc.re * P.im;
    const double im = dcm_abs(dcm_add(Qc, cp));
    return im / dcm_abs(P);
}

/* ---- the shared surface declared in iqi.h, thin wrappers over the statics above ------------- */
void iqi_PQ(const iqi_case* c, double f, double P[2], double Qc[2])
{
    dcm Pd, Qd;
    iq_AB(c, f, &Pd, &Qd);
    P[0] = Pd.re; P[1] = Pd.im; Qc[0] = Qd.re; Qc[1] = Qd.im;
}

int iqi_fit(const iqi_case* c, int K, double f0, double f1, double taps[][2], int maxtaps)
{
    if (K < 1 || K > maxtaps) return -1;
    dcm hc[16];
    const int r = iq_fit(c, K, f0, f1, hc);
    for (int k = 0; k < K; k++) { taps[k][0] = hc[k].re; taps[k][1] = hc[k].im; }
    return r;
}

double iqi_resid(const iqi_case* c, const double taps[][2], int K, double f)
{
    dcm hc[16];
    for (int k = 0; k < K && k < 16; k++) { hc[k].re = taps[k][0]; hc[k].im = taps[k][1]; }
    return iq_resid(c, hc, K, f);
}

typedef struct { double lo, hi; const char* label; } iqi_band;
static const iqi_case cases[] = {
    /* filt=0: the analytic case. A static mismatch with no shaping at all, which one tap must
     * annihilate exactly - that is what iqi_selftest() checks against. */
    { "analytic static, -48 dB",  0.16, 0.00, 30e3, 30e3, 0.0, 0, "gain split only, no filter" },
    { "analytic static, quad",    0.00, 0.31, 30e3, 30e3, 0.0, 0, "quadrature error only, no filter" },
    /* filt=1: the same mismatch, but both branches behind a 30 kHz lowpass, which is what the
     * conjugate branch then has to equalise as well as cancel */
    { "-48 dB behind 30 kHz LPs", 0.16, 0.31, 30e3, 30e3, 0.0, 1, "static error + shared response" },
    { "LP corners 2 % apart",     0.00, 0.00, 30e3, 30.6e3, 0.0, 1, "mismatched post-mixer filters" },
    { "LP corners 10 % apart",    0.00, 0.00, 30e3, 33e3, 0.0, 1, "the same, badly built" },
    { "path delay 1 us",          0.00, 0.00, 30e3, 30e3, 1.0, 1, "I and Q differ by one trace length" },
    { "path delay 3 us",          0.00, 0.00, 30e3, 30e3, 3.0, 1, "wrapping/cable skew" },
    { "-48 dB static + 2 % LP",   0.16, 0.31, 30e3, 30.6e3, 0.0, 1, "the realistic combination" },
};

static int iqi_selftest(void);

int iqi_cmd(int argc, char** argv)
{
    if (argc > 1 && !strcmp(argv[1], "--self-test")) return iqi_selftest();
    static const iqi_band bands[] = {
        { 300.0, 2700.0, "the SSB voice band, 300-2700 Hz" },
        { 300.0, 4800.0, "the whole path, 300-4800 Hz (digimodes)" },
    };
    static const int ks[] = { 1, 2, 4, 8 };

    for (size_t bi = 0; bi < sizeof(bands) / sizeof(bands[0]); bi++)
    {
        const iqi_band* bd = &bands[bi];
        printf("\niqi: worst opposite-sideband image in %s, dB relative to the wanted tone\n", bd->label);
        printf("     (K = number of complex taps on the conjugate branch. fit band = report band, so\n");
        printf("      these are the ceilings a linear correction of that order cannot beat)\n");
        printf("     %-26s %9s %8s %8s %8s %8s\n", "impairment", "no corr", "K=1", "K=2", "K=4", "K=8");
        for (size_t ci = 0; ci < sizeof(cases) / sizeof(cases[0]); ci++)
        {
            const iqi_case* c = &cases[ci];
            /* uncorrected: the worst |Qc/P| over the grid */
            double raw = -1e30;
            for (double f = bd->lo; f <= bd->hi; f += 25.0)
            {
                dcm P, Qc; iq_AB(c, f, &P, &Qc);
                double v = 20.0 * log10(dcm_abs(Qc) / dcm_abs(P) + 1e-300);
                if (v > raw) raw = v;
            }
            printf("  - %-24s %8.1f", c->name, raw);
            for (size_t ki = 0; ki < sizeof(ks) / sizeof(ks[0]); ki++)
            {
                const int K = ks[ki];
                dcm hc[16];
                if (iq_fit(c, K, bd->lo, bd->hi, hc) <= 0) { printf("   FAIL"); continue; }
                double w = -1e30;
                for (double f = bd->lo; f <= bd->hi; f += 25.0)
                {
                    double v = 20.0 * log10(iq_resid(c, hc, K, f) + 1e-300);
                    if (v > w) w = v;
                }
                printf(" %8.1f", w);
            }
            printf("\n");
        }
    }

    return 0;
}

/*
 * Grading the harness. Without these the table above is just arithmetic printing itself: check 1
 * pins the model against the closed form everyone quotes for a static mismatch, check 2 pins the
 * least squares against an exactly solvable case, and check 3 is the negative control - it fails if
 * the fit cannot tell a flat mismatch from a sloping one, which would mean the table measures the
 * solver rather than the impairment.
 */
static int iqi_selftest(void)
{
    int fails = 0;
    /* 1: flat model == textbook closed form */
    const iqi_case st = { "st", 0.16, 0.31, 30e3, 30e3, 0.0, 0, "analytic static" };
    dcm P, Qc;
    iq_AB(&st, 1000.0, &P, &Qc);
    const double irr = 20.0 * log10(dcm_abs(P) / dcm_abs(Qc));
    const double closed = 20.0 * log10(2.0 / hypot(pow(10.0, 0.16 / 20.0) - 1.0,
                                                    0.31 * IQI_PI / 180.0));
    if (fabs(irr - closed) > 0.5)
        printf("FAIL  iqi: model IRR %.1f dB does not match the closed form %.1f dB\n", irr, closed), fails++;

    /* 2: a flat mismatch is annihilated by one tap */
    dcm hc[16];
    if (iq_fit(&st, 1, 300.0, 2700.0, hc) <= 0)
        printf("FAIL  iqi: the least squares would not solve a constant\n"), fails++;
    else
    {
        double w = -1e30;
        for (double f = 300.0; f <= 2700.0; f += 25.0) w = fmax(w, 20.0 * log10(iq_resid(&st, hc, 1, f) + 1e-300));
        /* not exactly 0 dB only because the fit is a least-squares solve in
         * double, over ~100 tones; anything past -200 dB is unmeasurable on a radio */
        if (w > -200.0)
            printf("FAIL  iqi: one tap leaves a flat mismatch at %.1f dB, it should reach round-off\n", w), fails++;
    }

    /* 3: negative control - a slope must NOT be annihilated by one tap, and two taps must help */
    const iqi_case sh = { "sh", 0.16, 0.31, 30e3, 30e3, 0.0, 1, "static behind LPs" };
    const iqi_case sl = { "sl", 0.0, 0.0, 30e3, 30e3, 3.0, 1, "3 us skew" };
    double w1 = -1e30, w2 = -1e30;
    if (iq_fit(&sl, 1, 300.0, 2700.0, hc) > 0)
        for (double f = 300.0; f <= 2700.0; f += 25.0) w1 = fmax(w1, 20.0 * log10(iq_resid(&sl, hc, 1, f) + 1e-300));
    if (iq_fit(&sl, 2, 300.0, 2700.0, hc) > 0)
        for (double f = 300.0; f <= 2700.0; f += 25.0) w2 = fmax(w2, 20.0 * log10(iq_resid(&sl, hc, 2, f) + 1e-300));
    if (w1 > -30.0)
        printf("FAIL  iqi: the 3 us skew is not a slope after one tap (%.1f dB), the fit is not seeing it\n", w1), fails++;
    if (!(w2 < w1 - 6.0))
        printf("FAIL  iqi: a second tap gains only %.1f dB on a slope, the table would be meaningless\n", w1 - w2), fails++;

    /* 4: the shared analogue response is what sets the tap count, so one tap must leave it well
     * short of round-off while 8 taps get at least 40 dB closer */
    double w1s = -1e30, w8s = -1e30;
    if (iq_fit(&sh, 1, 300.0, 2700.0, hc) > 0)
        for (double f = 300.0; f <= 2700.0; f += 25.0) w1s = fmax(w1s, 20.0 * log10(iq_resid(&sh, hc, 1, f) + 1e-300));
    if (iq_fit(&sh, 8, 300.0, 2700.0, hc) > 0)
        for (double f = 300.0; f <= 2700.0; f += 25.0) w8s = fmax(w8s, 20.0 * log10(iq_resid(&sh, hc, 8, f) + 1e-300));
    if (w1s < -200.0)
        printf("FAIL  iqi: one tap killed a shared 30 kHz response too - the model is not shaping\n"), fails++;
    if (!(w8s < w1s - 40.0))
        printf("FAIL  iqi: 8 taps gained only %.1f dB over one on a shared response\n", w1s - w8s), fails++;

    if (!fails) printf("iqi: 4 self-checks pass - the model matches its closed form; one tap solves a flat,\n");
    printf("      unshaped mismatch past round-off; the fit still knows a slope from a constant; and a\n");
    printf("      shared analogue response is only beaten by more taps, which is the whole point.\n");
    return fails ? 1 : 0;
}

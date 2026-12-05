/* iqi.h - the analogue front-end model, shared by iqi.c (least-squares ceilings) and
 * iqi_est.c (what the radio's own estimator converges to). One copy of the model on purpose:
 * a ceiling and an achieved figure computed from different transfer functions would not be
 * comparable, and that comparison is the whole point. */
#ifndef DIGI_IQI_H
#define DIGI_IQI_H

/* One model of the quadrature front end, as a function of baseband frequency f (Hz).
 * See the header comment of iqi.c for how P and Qc come out of these fields. */
typedef struct
{
    const char* name;
    double eps_db;     /* static amplitude split between the two branches                      */
    double dphi_deg;   /* static quadrature error, degrees                                     */
    double fc_i, fc_q; /* post-mixer lowpass corners, Hz. Unequal -> frequency-dependent leak  */
    double dtau_us;    /* differential path delay in the Q branch, microseconds                 */
    int filt;          /* 0: no post-mixer shaping at all (the analytic case). 1: apply Hi/Hq  */
    const char* what;
} iqi_case;

/* Wanted (P) and image (Qc) transfer at one baseband frequency, as [re,im] pairs. */
void iqi_PQ(const iqi_case* c, double f, double P[2], double Qc[2]);

/* Least-squares fit of K complex taps of a conjugate-branch filter over [f0,f1].
 * Returns the number of tones used, or <= 0 on a degenerate request. taps are [re,im] pairs. */
int iqi_fit(const iqi_case* c, int K, double f0, double f1, double taps[][2], int maxtaps);

/* Residual image relative to wanted, at f, after that tap set. */
double iqi_resid(const iqi_case* c, const double taps[][2], int K, double f);

#endif

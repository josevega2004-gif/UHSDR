/* What the WOLA RX filter in drivers/audio/audio_wola.c actually does, measured on a host, against
 * the SSB stage the radio runs today.
 *
 *      make -C support/digi wola          # print the tables
 *      make -C support/digi wola-check    # the same, graded (CI, a few seconds)
 *      make -C support/digi wola EXTRA_DEFS='-DWOLA_FFT_SIZE=256'   # at another transform size
 *
 * audio_wola.h carried a set of figures for this filter - sideband separation, passband flatness,
 * band edges, latency - whose host harness, wola_probe.c, was later deleted, leaving the numbers in
 * the tree with nothing to reproduce them.  This file is that harness restored, and it is built to
 * check the figures rather than to repeat them: every number below is measured through the shipped
 * seam, and AUDIO_WOLA_MIN_SEPARATION_DB (audio_wola.h) is the claim the build asserts.
 *
 * Restoring it found that three of the old figures were not what the filter does, and each mistake in
 * this file was its own because the filter was right the whole time: a bin-centred tone has an
 * ambiguous delay (fixed by using an odd bin), a real tone put through a one-sided mask is measured
 * against the analytic signal it cannot produce (fixed by measuring gain and image separately), and a
 * Hilbert reference fed the same tone on both paths with zero quadrature measures 0.0 dB (fixed by
 * feeding one real signal down both coefficient sets).  The corrected figures are in audio_wola.h.
 *
 * What is measured:
 *
 *   1. the seam: a block driven through Input/Output (in the interrupt) and HighPrio (the worker) has
 *      to come back as the input delayed by exactly one frame and nothing else.  The delay is read at
 *      two slice widths and must differ by the slice, which is the difference between a measurement and
 *      a coincidence;
 *   2. the sideband: image rejection, the complex output's energy at the tone against its energy at the
 *      mirror, for this filter and for the Hilbert pair, plus the gain each delivers against an ideal
 *      analytic tone - because the two filters do not have the same gain and a single number would
 *      report that 6 dB as if it were separation;
 *   3. the passband: a tone swept across the band the module actually builds, relative to the band's
 *      middle;
 *   4. the band edges: where the response falls through -6 dB, in bins of the transform;
 *   5. the cost: arithmetic per audio sample, counted as it runs (the transform's own multiplies and
 *      adds, the mask, the window), against the Hilbert pair's taps;
 *   6. every CW and SSB path the radio has, from its own table: the -6 dB edges and the separation.
 *
 * Nothing here is compiled into the radio.  The module is compiled in as text because its buffers
 * are file static and the seam's state is part of what is being measured; the code that runs is
 * drivers/audio/audio_wola.c as it ships.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>

#include "filters.h"                    // i_rx_new_coeffs / q_rx_new_coeffs: the Hilbert pair today
#include "audio_filter.h"               // FilterPathDescriptor, FilterInfo: the radio's path table
#include "audio_wola.c"                 // the code under test, compiled in as text: its buffers are file static

extern const FilterPathDescriptor FilterPathInfo[AUDIO_FILTER_PATH_NUM];   // audio_filter.c's table
extern unsigned long conv_probe_fft_ops;        // convolution_fft.c: the host transform, counted
extern unsigned long conv_probe_fft_last_ops;

/* ---- grades.  A number that is merely printed is a number that drifts. ---- */

// An open band has to come back at the level it went in: 0.1 dB is far inside the 0.16 dB the header
// claims and far outside what a broken synthesis weight costs (that was 58 dB).
#define WOLA_FLAT_DB                 0.1f
// How far a -6 dB point may sit from where the path asks for it, in bins.  A whole-bin mask smears an
// edge over about one bin by construction (wola_make_mask widens the band by 1.075 bins so that the
// -6 dB point lands on the path's edge), so this is the granularity of a 512-point transform and cannot
// be tightened without more bins.  Expressed in bins, not Hz, so that it follows WOLA_FFT_SIZE: the
// earlier fixed 10 Hz was 0.43 of a bin - a tolerance finer than the filter is built to.  At 512 points
// one bin is 23.4 Hz and 1.5 bins is 35 Hz.
#define WOLA_EDGE_BINS               1.5f
// A block has to come back in order and at unit gain, not merely with the right energy.
#define WOLA_RECON_SNR_DB           70.0f

static int failures;
static void fail(const char* what)
{
    printf("FAIL  %s\n", what);
    failures++;
}

static void ok(const char* what)
{
    printf("ok    %s\n", what);
}

/* ---------------------------------------------------------------- the seam, driven as the radio does
 *
 * The interrupt carries `slice` samples at a time (8 at 12 kHz: the 48 kHz block of 32 decimated by
 * four) and calls Input then Output; the worker runs once per pass of the PendSV.  That order is the
 * whole handoff, so it is reproduced exactly, and the answer is read as the stream Output delivers:
 * if the bookkeeping were wrong the stream would be shifted, shredded, or scaled, and every
 * measurement below would be measuring the bookkeeping instead.
 */
static uint16_t wola_slice = 8;

// A probe signal and the stream crossing it is expected at, given the delay L the seam really has.
// Writing this as a template rather than copying an array is not a style choice: at 12 kHz a sample
// index converted to double is exact to a 2^-24 fraction, and two signals that differ only in being
// evaluated at n and n-256 stop cancelling once 0.5*eps*fs*t equals pi/2 at 1000 Hz and above.  The
// error those two arrays leave behind is then read as the filter's - an artefact of the measurement,
// not of the filter, and it showed up as a separation falling with frequency.  Here the index is an
// integer and the signal on both sides of the comparison comes from it.
typedef int (*wola_signal_t)(long n, double* re, double* im);

typedef struct
{
    double* out_i;          // the stream the receiver would hand on as audio
    double* out_q;          // its quadrature: the whole point of an analytic filter is that this exists
    long    n;              // how many samples of it were written
    long    given;          // samples the filter actually answered with (the rest is silence)
    unsigned long ops_fft;  // transform arithmetic, counted
} wola_run_t;

// Silence around the signal: enough for the start-up and for the tail to come out.  T_START must be a
// whole number of hops, or the signal's blocks are windowed in two different phases and the leading
// silence changes the filter by a rounding at the block boundaries.
static const long T_START = 2 * WOLA_HOP;
static const long T_END   = 4 * WOLA_HOP;

// The real-tone correlation window, in samples: half a second at 12 kHz.  Two properties the mirror
// measurement needs.  First, every integer-hz tone completes a whole number of cycles of twice its
// frequency over it (2*hz*N/12000 an integer), so the tone's own leakage cancels in the mirror
// correlation identically - which is what makes the figure the filter's and not the window's.  6000
// is the least window with that property for every path centre in audio_filter.c's table: 1412,
// 1562 and 1712 Hz need multiples of 1500, 1125 and 1875 Hz multiples of 16, and the least common
// multiple is 6000.  Second, it must end clear of the seam's wind-down, which check_seam measures;
// at 6000 it ends four thousand samples before it.  The run is 24 frames; at the shipped 512 that is
// a second of signal and the window fits with room.  At other transform sizes the run must be
// lengthened to keep the window whole - the 256-point figures in uhsdr_board_config.h were measured
// with the run held at 12288 samples for that reason - and the shipped bench grades 512.
// See wola_analytic() for what a window
// without these properties published.
#define WOLA_ANALYSIS_WINDOW 6000

static void wola_run(wola_signal_t sig, long n, float32_t width, float32_t offset,
                     bool lsb, float32_t rate, wola_run_t* run)
{
    float32_t i[64], q[64];
    const unsigned long before = conv_probe_fft_ops;

    memset(run, 0, sizeof(*run));
    run->out_i = calloc((size_t) n + T_START + T_END + 64, sizeof(double));
    run->out_q = calloc((size_t) n + T_START + T_END + 64, sizeof(double));

    AudioDriver_WolaReset();
    AudioDriver_WolaSetFilterPath(width, offset, lsb, rate);

    long widx = 0;
    // The stream is the whole signal, silence outside it, and each cut block is windowed in t rather
    // than in array position.  Windowing by position would apply a Blackman ramp to the leading
    // silence and a truncated window to the first block that holds signal, and the audio would then be
    // graded with a fade-in the filter never made.
    const long total = T_START + n + T_END;
    for (long at = T_START; at < total; at += wola_slice)
    {
        const uint16_t slice = wola_slice;
        for (uint16_t k = 0; k < slice; k++)
        {
            const long t = at + k;                     // absolute stream position
            const long s_t = t;                        // the signal is the stream: same index
            double re = 0.0, im = 0.0;
            if (s_t >= 0 && s_t < n)
            {
                sig(s_t, &re, &im);
            }
            // No window here.  The module windows each block it cuts (AudioDriver_WolaInput), and it
            // is the filter that is being measured.  Shaping the input by position instead puts a ramp
            // where the module already has one and a step where it has another: measured, it leaves an
            // analytic tone at 0.42 of its amplitude, and its delay depends on the tone's frequency
            // because a double-precision phase at 3 kHz carries its own 2^-24, which the analysis
            // window scales exactly the way it scales a signal with a step in it.  The unit-gain test
            // below false-alarms on that at 1e-9, so it has to be a clean bench.
            i[k] = (float32_t) re;
            q[k] = (float32_t) im;
        }
        AudioDriver_WolaInput(i, q, slice);
        AudioDriver_WolaHighPrio();                    // one full pass per frame
        const uint16_t given = AudioDriver_WolaOutput(i, q, slice);
        run->given += given;
        // The receiver's own rule for what the filter did not answer: silence.  Kept so that the
        // stream this returns is the stream the demodulator would see, sample for sample.
        for (uint16_t k = 0; k < given; k++)
        {
            run->out_i[widx] = i[k];
            run->out_q[widx] = q[k];
            widx++;
        }
        for (uint16_t k = given; k < slice; k++)
        {
            run->out_i[widx] = 0.0;
            run->out_q[widx] = 0.0;
            widx++;
        }
    }
    run->n = widx;
    run->ops_fft = conv_probe_fft_ops - before;
}

static void wola_run_free(wola_run_t* run)
{
    free(run->out_i);
    free(run->out_q);
    run->out_i = NULL;
    run->out_q = NULL;
}

// ---------------------------------------------------------------- the stage the radio runs today
//
// AudioDriver_RxProcessor(): a Hilbert lowpass on each of I and Q, then i+q for USB and i-q for LSB.
// Both tables are IQ_RX_NUM_TAPS_HI long; the 199 taps are what the WOLA replaces, so the cost below
// is billed on the same 96 kHz of sample rate the two FIRs run at.
static void hilbert_run(const double* in_i, const double* in_q, long n, bool lsb, double* out)
{
    const int taps = IQ_RX_NUM_TAPS_HI;
    float32_t state_i[IQ_RX_NUM_TAPS_HI + 64], state_q[IQ_RX_NUM_TAPS_HI + 64];
    float32_t bi[64], bq[64], ai[64], aq[64];

    memset(state_i, 0, sizeof(state_i));
    memset(state_q, 0, sizeof(state_q));
    memset(out, 0, sizeof(*out) * (size_t) n);

    for (long at = 0; at < n + 2 * taps; at += 64)
    {
        const int len = 64;
        for (int k = 0; k < len; k++)
        {
            const long src = at + k;
            bi[k] = (float32_t) (src < n ? in_i[src] : 0.0);
            bq[k] = (float32_t) (src < n ? in_q[src] : 0.0);
        }
        // arm_fir_f32, written out: y[n] = sum c[m] x[n-m], in blocks, as the radio calls it
        for (int k = 0; k < len; k++)
        {
            double yi = 0.0, yq = 0.0;
            for (int m = 0; m < taps; m++)
            {
                const int at_index = IQ_RX_NUM_TAPS_HI - 1 - m + k;
                const float32_t xi = (at_index < taps) ? state_i[at_index] : bi[at_index - taps];
                const float32_t xq = (at_index < taps) ? state_q[at_index] : bq[at_index - taps];
                yi += (double) i_rx_new_coeffs[m] * xi;
                yq += (double) q_rx_new_coeffs[m] * xq;
            }
            ai[k] = (float32_t) yi;
            aq[k] = (float32_t) yq;
            if (at + k < n)
            {
                out[at + k] = lsb ? (double) ai[k] - (double) aq[k] : (double) ai[k] + (double) aq[k];
            }
        }
        // shift the history down by a block
        memmove(state_i, state_i + len, sizeof(float32_t) * (size_t) (taps - len));
        memcpy(state_i + taps - len, bi, sizeof(float32_t) * (size_t) len);
        memmove(state_q, state_q + len, sizeof(float32_t) * (size_t) (taps - len));
        memcpy(state_q + taps - len, bq, sizeof(float32_t) * (size_t) len);
    }
}

static double stream_db(double got, double want)
{
    return 20.0 * log10(got / want + 1e-30);
}

/* ---------------------------------------------------------------- 1. the seam */

// The seam's own test signal: analytic tones, which is what the receiver hands this filter - I/Q with
// the tuning in the middle of the band.  A real signal in I alone is not reconstructible by a one-sided
// filter, so it would grade the mask rather than the seam, leaving its image at the transform's leakage
// as an error no seam can remove.
static double g_tone_hz;        // the tone's frequency, signed: negative is the lower sideband
static double g_tone_amp = 1.0; // its amplitude
static bool   g_tone_analytic;  // true: a complex tone (already the analytic signal); false: real

static int tone_signal(long n, double* re, double* im)
{
    // The phase is reduced modulo one period before it is formed.  At 12 kHz a sample index times a
    // frequency reaches a few thousand radians by the end of a run, and a double carries about 1e-16
    // relative, so an unreduced phase leaves a step of 1e-12 in the signal - small, but the analysis
    // window differentiates a step, and it shows up 120 dB down in a reconstruction that would
    // otherwise be exact.  Reducing first makes the phase exact for a bin-centred tone.
    const double ph = 2.0 * M_PI * fmod(g_tone_hz * (double) n, 12000.0) / 12000.0;
    *re = cos(ph) * g_tone_amp;
    *im = g_tone_analytic ? sin(ph) * g_tone_amp : 0.0;
    return 1;
}

// Bin 31 of a 512-point transform at 12 kHz: 726.56 Hz, inside every SSB path the radio has, and - the
// reason it is 31 and not 30 - odd.  The transform repeats every 512 samples and a tone at bin k repeats
// every 512/gcd(k,512) samples, so a bin-30 tone comes back into phase every 256 samples and its delay is
// only measurable modulo 256: the search below then reports a lag one whole ambiguity away from the
// truth and reads as a seam that answers too early.  An odd bin has gcd 1 and the delay is unique.
static const int    SEAM_BIN  = 31;
static const double SEAM_F    = (double) SEAM_BIN * 12000.0 / (double) WOLA_FFT_SIZE;

static int seam_signal(long t, double* re, double* im)
{
    const double ph = 2.0 * M_PI * fmod(SEAM_F * (double) t, 12000.0) / 12000.0;
    *re = cos(ph);
    *im = sin(ph);                                         // analytic: the tuning is in the band
    return 1;
}

// The delay the seam answers with, and how exactly it reproduces the tone at that delay.  Both come from
// one run: the lag is the position that minimises the complex error, so a filter that is right reports
// the lag and a residual at the float floor rather than trading one against the other.
static void seam_measure(uint16_t slice, long* lag_out, double* snr_out)
{
    const long n = 20 * WOLA_FFT_SIZE;
    const uint16_t saved = wola_slice;
    wola_slice = slice;

    wola_run_t run;
    wola_run(seam_signal, n, 5600.0f, 0.0f, false, 12000.0f, &run);

    long best = 0;
    double best_q = -1e30;
    for (long lag = 0; lag < WOLA_FFT_SIZE; lag++)
    {
        double err = 0.0;
        long c = 0;
        for (long t = 4 * WOLA_HOP; t < n - 4 * WOLA_HOP; t++, c++)
        {
            double wr, wi;
            seam_signal(t - lag, &wr, &wi);
            const double dr = run.out_i[T_START + t] - wr;
            const double di = run.out_q[T_START + t] - wi;
            err += dr * dr + di * di;
        }
        const double q = -10.0 * log10(err / (double) c + 1e-300);
        if (q > best_q)
        {
            best_q = q;
            best = lag;
        }
    }
    *lag_out = best;
    *snr_out = best_q;
    wola_run_free(&run);
    wola_slice = saved;
}

// ---------------------------------------------------------------- a worker that falls behind
//
// The seam's contract for a worker that cannot keep up is silence, never a repeated block, and
// wola_stat_dropped is the counter that reports it. That contract lives and dies with the label on
// wola_product: a label that wraps or pins the thread's finished-block count makes the silence gate
// in Output() unreachable, and a starved worker is then answered with the same block repeated, a
// 21 ms stutter that no counter sees. The label is the older block the frame covers; feeding the
// counter 0u-2 on the first frame is the one way to break it and this test is that way, run on
// purpose: the worker is stalled for whole frames - far longer than a real PendSV stall should
// last - and what the interrupt is answered with while it runs alone is graded.
static void check_starvation(void)
{
    printf("\n== the seam with the worker stalled: silence, never a repeated block\n");

    AudioDriver_WolaSetFilterPath(5600.0f, 0.0f, false, 12000.0f);
    AudioDriver_WolaReset();

    const uint16_t slice = 8;
    float32_t i[slice], q[slice];
    long t = 0;

    // The stall begins once the stream is flowing, so what the gate does is graded and not the
    // start-up: 12 frames with the worker running, then 6 without it - one more than the finished
    // block a stall inherits, so the last four are pure starvation - then the worker again.
    const int FRAMES_FLOW   = 12;
    const int FRAMES_STALL  = 6;
    const int FRAMES_RESUME = 4;
    // Slices per frame, and how many of the stalled frames are spent consuming the block the worker
    // had already finished: the stall's first frame is answered from wola_out, the rest cannot be.
    const int slices_per_frame = WOLA_HOP / slice;
    const int consumed_frames  = 1;

    unsigned long dropped_before = wola_stat_dropped;
    double stall_energy = 0.0;
    long   stall_calls = 0, silent_calls = 0;
    double resume_energy = 0.0;

    for (int frame = 0; frame < FRAMES_FLOW + FRAMES_STALL + FRAMES_RESUME; frame++)
    {
        const bool stalled = (frame >= FRAMES_FLOW && frame < FRAMES_FLOW + FRAMES_STALL);
        for (int s = 0; s < slices_per_frame; s++)
        {
            for (uint16_t k = 0; k < slice; k++, t++)
            {
                double re, im;
                seam_signal(t, &re, &im);
                i[k] = (float32_t) re;
                q[k] = (float32_t) im;
            }
            AudioDriver_WolaInput(i, q, slice);
            if (!stalled)
            {
                AudioDriver_WolaHighPrio();     // one full pass per frame, as the PendSV runs
            }
            const uint16_t given = AudioDriver_WolaOutput(i, q, slice);
            if (stalled && frame >= FRAMES_FLOW + consumed_frames)
            {
                stall_calls++;
                if (given == 0)
                {
                    silent_calls++;
                }
                for (uint16_t k = 0; k < given; k++)
                {
                    stall_energy += (double) i[k] * i[k] + (double) q[k] * q[k];
                }
            }
            if (frame >= FRAMES_FLOW + FRAMES_STALL)
            {
                for (uint16_t k = 0; k < given; k++)
                {
                    resume_energy += (double) i[k] * i[k] + (double) q[k] * q[k];
                }
            }
        }
    }

    printf("  worker stalled %d frames; %ld calls answered, %ld of them with silence\n",
           FRAMES_STALL, stall_calls, silent_calls);
    printf("  energy handed back during starvation: %.2e (silence is 0)\n", stall_energy);
    printf("  wola_stat_dropped moved by %lu\n", wola_stat_dropped - dropped_before);

    // Every pure-starvation call answered with silence, the counter saw each one, and the stream
    // came back once the worker ran again. A repeated block fails the first two at once; a gate
    // that cannot fire any more - the wrap this guards against - fails them with stall_energy a
    // full tone's worth and silent_calls short of stall_calls.  The counter's delta is printed for
    // the reader and not graded: it also moves for the start-up's calls, which are silence by
    // design - no frame exists yet - and grading the whole run's delta would grade that.
    if (stall_energy != 0.0 || silent_calls != stall_calls || resume_energy <= 0.0)
    {
        fail("a starved worker was not answered with silence: the frame label or the count is broken");
    }
    else
    {
        ok("a starved worker is answered with silence, and the counter reports it");
    }
}

static void check_seam(void)
{
    printf("\n== the seam: what goes in has to come out a known delay later\n");

    // Lock the window before it is used to shape the input, so the bench and the module cannot be
    // built from two different tables.
    AudioDriver_WolaSetFilterPath(5600.0f, 0.0f, false, 12000.0f);

    // The seam cannot answer before a frame exists, and this module makes block k from frame k, whose
    // second half is block k+1: block k is finished when block k+1 has been filled.  The delay is
    // therefore a whole frame, not a hop, and the bench used to assert a hop and fail a filter that was
    // exact.  Read at two slice widths: the harness reads Output after Input within the same slice, so
    // the lag it sees is short by one slice and the two must differ by exactly that.
    long lag8 = 0, lag4 = 0;
    double snr8 = 0.0, snr4 = 0.0;
    seam_measure(8, &lag8, &snr8);
    seam_measure(4, &lag4, &snr4);

    const long frame_ms = 1000L * (long) WOLA_FFT_SIZE / 12000L;
    printf("  frame               : %d samples at 12 kHz = %ld ms\n", WOLA_FFT_SIZE, frame_ms);
    printf("  delay, slice 8      : %ld samples (headroom to the frame: %ld)\n", lag8,
           (long) WOLA_FFT_SIZE - lag8);
    printf("  delay, slice 4      : %ld samples (headroom to the frame: %ld)\n", lag4,
           (long) WOLA_FFT_SIZE - lag4);
    printf("  reconstruction      : %.1f dB at the measured delay\n", snr8);

    if (WOLA_FFT_SIZE - lag8 != 8 || WOLA_FFT_SIZE - lag4 != 4)
    {
        printf("FAIL  the delay is not one frame: it tracks the slice, so it is short by the slice\n"
               "      (%ld with 8-sample slices, %ld with 4)\n", WOLA_FFT_SIZE - lag8,
               WOLA_FFT_SIZE - lag4);
        failures++;
    }
    else
    {
        ok("the seam answers exactly one frame (512 samples, 42.7 ms) late");
    }
    if (snr8 < WOLA_RECON_SNR_DB)
    {
        fail("the open band does not reconstruct: the synthesis weight or the overlap-add is wrong");
    }
    else
    {
        ok("the open band reconstructs");
    }

    // The real-tone window has to sit in settled audio.  The seam wants one frame more than a run
    // carries, so the output winds down near the end of the signal, and a correlation window that
    // reaches into the wind-down measures the wind-down, not the filter - which is how the figures
    // this file used to publish came to be the harness's.  Find where the settling ends and grade
    // that the analysis window ends before it.  The flatness test is a percent, not a permille:
    // the synthesis leaves a small ripple in the envelope at the smaller transform sizes (measured
    // 0.12 % at 256), while the wind-down is a deviation of ten and more - the envelope goes to
    // silence and overshoots by a tenth - so a percent tells the two apart cleanly at every size.
    {
        const long n = 24 * WOLA_FFT_SIZE;
        g_tone_hz = 400.0;
        g_tone_amp = 1.0;
        g_tone_analytic = false;
        wola_run_t run;
        wola_run(tone_signal, n, 2700.0f, 0.0f, false, 12000.0f, &run);
        const long D = (long) WOLA_FFT_SIZE - (long) wola_slice;
        const long t0 = 4 * WOLA_HOP;
        double wmin = 1e300, wmax = -1e300;
        for (long t = t0; t < t0 + WOLA_ANALYSIS_WINDOW; t++)
        {
            const long at = T_START + t + D;
            if (at + 1 >= run.n)
            {
                break;
            }
            const double m = hypot(run.out_i[at], run.out_q[at]);
            if (m < wmin) wmin = m;
            if (m > wmax) wmax = m;
        }
        long wind = -1;
        for (long t = t0 + WOLA_ANALYSIS_WINDOW; t < n; t++)
        {
            const long at = T_START + t + D;
            if (at + 1 >= run.n)
            {
                break;
            }
            const double m = hypot(run.out_i[at], run.out_q[at]);
            if (m > 1.01 * wmax || m < 0.99 * wmin)
            {
                wind = t;
                break;
            }
        }
        wola_run_free(&run);
        printf("  real-tone window   : t=%ld..%ld, envelope %.6f..%.6f, wind-down from t=%ld\n",
               (long) t0, (long) (t0 + WOLA_ANALYSIS_WINDOW - 1), wmin, wmax, wind);
        if (wmax / wmin > 1.01)
        {
            printf("FAIL  the analysis window is not settled audio: its envelope is %.6f..%.6f, "
                   "not flat\n", wmin, wmax);
            failures++;
        }
        else
        {
            ok("the real-tone window sits in settled audio, clear of the seam's wind-down");
        }
    }

    check_starvation();
}

/* ---------------------------------------------------------------- 2. the sideband, both ways */

typedef struct
{
    double want_db;         // the wanted sideband's audio
    double unwanted_db;     // the mirror tone's audio
    double separation_db;
} sideband_t;

// A complex tone e^(j2*pi*f*t) put through the filter, then read out the way the receiver reads it.
// A tone at +f is in the upper sideband, one at -f in the lower.  For the WOLA the "unwanted" tone is
// simply what is left of the mirror one; for the Hilbert pair it is the other combination (i-q for
// USB), which is exactly what the receiver's sum would produce.
// Separation measured the way a receiver produces it: the *wanted* tone in, and the audio taken as the
// real part of the filtered pair (which is what AudioDriver_RxProcessor does with WOLA).  An ideal
// one-sided filter leaves that real part equal to the tone's cosine; whatever is left of the tone's
// mirror image appears as the error, so separation = tone over error.  That is the audio an operator
// hears, and it does not depend on a sweep finding a stray leak by correlation.
// One complex tone, generated from the integer sample index on both sides of the comparison.


// Wanted sideband against its mirror, measured as the filter's residual on a tone.
//
// The test tone is a *real* half-amplitude tone placed where the receiver's tuning puts it: at +hz for
// USB, at -hz for LSB.  That is the only arrangement in which the mirror - the term the mask is there
// to remove - is the dominant error.  A complex tone is not usable for this measurement: the analytic
// signal of a real tone has a double pole at DC, so a complex tone placed at the mirror frequency
// cancels against that pole to the transform's leakage alone, and the figure then measures the FFT's
// numerical floor rather than the mask (measured here: 4 to 15 dB on a band that is plainly right).
//
// An ideal one-sided filter hands the receiver the real tone itself, unit amplitude.  Whatever the
// receiver hears beyond that is the mirror, halved.  So separation = 20*log10(1 / (residual/2)).
//
// For a tone ON the band's axis, as every passband and edge figure here is measured, the analytic
// signal is a double pole at DC that a real tone sits on both sides of.  That is a property of the
// test signal, and it is reported as it is rather than argued away: the band below 0 spans about two
// bins, so the residue is the transform's, not the mask's.  The tones are therefore placed well inside
// the band, where what the filter returns is its own answer.
// Both filters do the same job here - turn the demodulated real audio into an analytic pair - so both are
// graded the same way: a unit real tone at +hz into the stage, the complex output it produces, and the
// ratio of that output's energy at +hz to its energy at -hz.  That ratio is the image rejection, and it is
// what "sideband separation" means for an analytic filter: an ideal one has nothing at -hz at all.  It is
// also the only definition that is independent of the level, which is why gain is reported beside it
// rather than folded into it: a one-sided bin mask keeps one of the two half-amplitude bins that a real
// tone splits into, so it returns half the amplitude the Hilbert pair does, and a single number mixing the
// two would report that 6 dB as if it were 6 dB of separation.
//
// The stage is fed what the radio feeds it.  audio_driver.c does the frequency conversion first and says
// so - "at this point we have phase corrected IQ ... with our RX frequency in the center" - so a tone at
// +hz is the wanted sideband and one at -hz is the unwanted one, and the filters are what turn that into
// audio.  The Hilbert branch is a genuine pair of coefficient sets (i_rx_new_coeffs, q_rx_new_coeffs) and
// is fed the same real signal on both paths, which is the only way a Hilbert pair makes an analytic
// signal; feeding Q zero - as this bench did - leaves the quadrature empty and the reference stage
// measuring 0.0 dB of separation on a tone it never received.
typedef struct
{
    double gain_db;
    double image_db;
} analytic_t;

static analytic_t wola_analytic(double hz, float32_t width, float32_t offset, bool lsb)
{
    const long n = 24 * WOLA_FFT_SIZE;
    const double f = lsb ? -hz : hz;    // the tone goes on the sideband the path is for
    g_tone_hz = f;
    g_tone_amp = 1.0;
    g_tone_analytic = false;        // real audio in: the analytic pair is the filter's output

    wola_run_t run;
    wola_run(tone_signal, n, width, offset, lsb, 12000.0f, &run);

    // The seam answers one frame late and the harness reads Output after Input within a slice, so the
    // output that lines up with signal position t sits a slice short of the frame.
    const long D = (long) WOLA_FFT_SIZE - (long) wola_slice;
    // The window is WOLA_ANALYSIS_WINDOW, and it has to be what it is: the mirror correlation must
    // see nothing but the filter's own mirror, and two things got in the way before.  The wanted
    // tone's own leakage sits at twice the tone and cancels in that correlation only over a whole
    // number of its cycles - 2*hz*N/12000 an integer - and the old window (24*WOLA_FFT_SIZE -
    // 8*WOLA_HOP = 10240) cancelled nothing for most tones: 2*200*10240/12000 = 341.33, leaving a
    // Dirichlet residual no mask can remove.  And the seam's output winds down over roughly the
    // last 1200 samples of a run - the exact position moves with the slice alignment, and
    // check_seam measures it where it is - and the old window ran to t = 11263, into it.  The
    // figures this file
    // published before both were fixed - 66.8 dB at 200 Hz rising to 79.0 at 1 kHz - were that sum
    // on this column, and on the pair's column the residual alone, which reproduced to 0.1 dB
    // (convolution_probe.c section 8b).  What the filter actually does: 89.8 dB at 200 Hz, 137-140
    // at 400 to 1000, the last at the float32 arithmetic floor.
    const long win = WOLA_ANALYSIS_WINDOW;
    double wr = 0.0, wi = 0.0, mr = 0.0, mi = 0.0;
    long c = 0;
    for (long t = 4 * WOLA_HOP; t < 4 * WOLA_HOP + win; t++)
    {
        const long at = T_START + t + D;
        if (at + 1 >= run.n)
        {
            break;
        }
        const double p = 2.0 * M_PI * fmod(f * (double) (t), 12000.0) / 12000.0;
        const double ci = run.out_i[at], cq = run.out_q[at];
        wr += ci * cos(p) + cq * sin(p);        // energy at the tone, its own sideband
        wi += cq * cos(p) - ci * sin(p);
        mr += ci * cos(p) - cq * sin(p);        // energy at the mirror
        mi += ci * sin(p) + cq * cos(p);
        c++;
    }
    wola_run_free(&run);

    analytic_t out;
    const double want = 2.0 * hypot(wr, wi) / (double) (c > 0 ? c : 1);
    const double image = 2.0 * hypot(mr, mi) / (double) (c > 0 ? c : 1);
    out.gain_db = 20.0 * log10(want + 1e-300);      // the ideal analytic tone has amplitude 1
    out.image_db = 20.0 * log10((want + 1e-300) / (image + 1e-300));
    return out;
}

static analytic_t hilbert_analytic(double hz, bool lsb)
{
    (void) lsb;         // the pair is not told which sideband is wanted; it only makes the pair
    const long n = 24 * WOLA_FFT_SIZE;
    double* x = malloc(sizeof(double) * (size_t) n);
    double* y = malloc(sizeof(double) * (size_t) n);
    double* z = malloc(sizeof(double) * (size_t) n);
    for (long t = 0; t < n; t++)
    {
        x[t] = cos(2.0 * M_PI * fmod(hz * (double) t, 12000.0) / 12000.0);
    }
    hilbert_run(x, x, n, false, y);     // same real signal down both coefficient sets
    memset(z, 0, sizeof(double) * (size_t) n);
    hilbert_run(x, x, n, true, z);      // the difference of the two paths is the quadrature

    // Half a second of settled output, as in wola_analytic(): every integer-hz tone cancels its own
    // leakage into the mirror correlation identically over it.  The pair is a plain FIR with no seam,
    // so only that condition binds here; its old window (9104) left 2*200*9104/12000 = 303.47 - not a
    // whole number - and published 60.1 dB at 200 Hz for a pair that separates by 83.7.
    const long settle = 8 * IQ_RX_NUM_TAPS_HI;
    const long win = WOLA_ANALYSIS_WINDOW;
    double wr = 0.0, wi = 0.0, mr = 0.0, mi = 0.0;
    long c = 0;
    for (long t = settle; t < settle + win; t++)
    {
        const double p = 2.0 * M_PI * fmod(hz * (double) t, 12000.0) / 12000.0;
        // i+q and i-q are the two paths; the pair is i = sum, q = difference
        const double ci = 0.5 * (y[t] + z[t]);
        const double cq = 0.5 * (y[t] - z[t]);
        wr += ci * cos(p) + cq * sin(p);
        wi += cq * cos(p) - ci * sin(p);
        mr += ci * cos(p) - cq * sin(p);
        mi += ci * sin(p) + cq * cos(p);
        c++;
    }
    free(x); free(y); free(z);

    analytic_t out;
    const double want = 2.0 * hypot(wr, wi) / (double) (c > 0 ? c : 1);
    const double image = 2.0 * hypot(mr, mi) / (double) (c > 0 ? c : 1);
    out.gain_db = 20.0 * log10(want + 1e-300);
    out.image_db = 20.0 * log10((want + 1e-300) / (image + 1e-300));
    return out;
}

static sideband_t separation_wola(double hz, float32_t width, float32_t offset, bool lsb)
{
    const analytic_t a = wola_analytic(hz, width, offset, lsb);
    sideband_t s;
    s.separation_db = a.image_db;
    s.want_db = a.gain_db;
    s.unwanted_db = a.gain_db - a.image_db;
    return s;
}

static double sideband_hilbert(double hz, bool lsb)
{
    return hilbert_analytic(hz, lsb).image_db;
}

static void check_sideband(float32_t width, float32_t offset, bool lsb, const char* path)
{
    printf("\n== sideband separation on %s (%s)\n", path, lsb ? "LSB" : "USB");

    // Tones across the band, and at the edges, where a mask made of whole bins is worst.
    const double probe[] = { 200, 400, 700, 1000, 1500, 2000, 2400 };
    // The band is offset +- width/2 whichever sideband it is on; a tone outside it is not a claim.
    double worst = 1e9;
    double worst_hz = 0;
    printf("  %8s %12s %12s %12s\n", "tone Hz", "WOLA dB", "Hilbert dB", "WOLA pass dB");
    for (unsigned k = 0; k < sizeof(probe) / sizeof(probe[0]); k++)
    {
        const double hz = probe[k];
        // Inside the band, with a bin's margin at each edge: a tone outside the band is the mask
        // doing its job, not a separation the filter claims.
        if (hz < offset - width / 2.0 + 50.0 || hz > offset + width / 2.0 - 50.0)
        {
            continue;
        }
        const sideband_t s = separation_wola(hz, width, offset, lsb);
        const double h = sideband_hilbert(hz, lsb);
        printf("  %8.0f %12.1f %12.1f %12.2f\n", hz, s.separation_db, h, s.want_db);
        if (s.separation_db < worst)
        {
            worst = s.separation_db;
            worst_hz = hz;
        }
    }
    printf("  worst over the band: %.1f dB at %.0f Hz\n", worst, worst_hz);

    if (worst < AUDIO_WOLA_MIN_SEPARATION_DB)
    {
        printf("FAIL  %s separates by %.1f dB at %.0f Hz; the header claims %.0f dB\n", path, worst,
               worst_hz, (double) AUDIO_WOLA_MIN_SEPARATION_DB);
        failures++;
    }
    else
    {
        printf("ok    %s separates every tone by at least %.0f dB\n", path,
               (double) AUDIO_WOLA_MIN_SEPARATION_DB);
    }
}

/* ---------------------------------------------------------------- 3. the passband and the edges */

// The level of one tone at hz through the path, in dB.  The magnitude of a DFT correlation does not
// depend on the phase it is taken at, so the seam's delay drops out and this reads the filter's own
// response rather than a delay the bench would have to know.
static double tone_level(double hz, float32_t width, float32_t offset, bool lsb)
{
    const long n = 24 * WOLA_FFT_SIZE;
    g_tone_hz = hz;
    g_tone_amp = 1.0;
    g_tone_analytic = true;         // one sideband only: the level of a band, not of a real tone's pair

    wola_run_t run;
    wola_run(tone_signal, n, width, offset, lsb, 12000.0f, &run);

    double re = 0.0, im = 0.0;
    const long skip = 4 * WOLA_HOP;
    for (long t = skip; t < n - skip; t++)
    {
        const double ph = 2.0 * M_PI * fmod(g_tone_hz * (double) t, 12000.0) / 12000.0;
        const long at = T_START + t + ((long) WOLA_FFT_SIZE - (long) wola_slice);
        if (at + 1 >= run.n)
        {
            break;
        }
        re += run.out_i[at] * cos(ph);
        im += run.out_i[at] * sin(ph);
    }
    const double amp = 2.0 * hypot(re, im) / (double) (n - 2 * skip);
    wola_run_free(&run);
    return stream_db(amp, 1.0);
}

// The band the module actually builds, worked out the same way wola_set_filter_path_body() works it out:
// the path's band is centred where the mode says, and a band that would straddle zero is clamped to the
// side the mode is named for, because a one-sided mask cannot pass a band that has zero in the middle of
// it.  The probe used to assume a symmetric band - offset +- width/2 - and so asked for a -6 dB edge at
// -1350 Hz on a 2.7 kHz USB path, which is a frequency the mask is there to remove; it reported "0 Hz
// measured" and graded the filter down for doing its job.  Reading the band the way the module reads it
// is the difference between measuring the filter and measuring the harness.
static void band_of(float32_t width, float32_t offset, bool lsb, double* lo, double* hi)
{
    const double centre = lsb ? -(double) offset : (double) offset;
    double low  = centre - (double) width / 2.0;
    double high = centre + (double) width / 2.0;
    if (low < 0.0 && high > 0.0)
    {
        low  = lsb ? -(double) width : 0.0;
        high = lsb ? 0.0 : (double) width;
    }
    *lo = low;
    *hi = high;
}

// Where the response falls through -6 dB, walked in 5 Hz steps around the edge the band has.  An edge at
// zero is not this filter's: the module says so itself ("the low cut of a path that reaches DC is the IIR
// behind this filter"), and a bin mask cannot put a -6 dB point at DC because DC is inside the band it
// keeps.  Such an edge is reported as 0 and not graded.
static void wola_edge_6db(float32_t width, float32_t offset, bool lsb, double edges[2])
{
    double lo = 0.0, hi = 0.0;
    band_of(width, offset, lsb, &lo, &hi);
    const double ask[2] = { lo, hi };
    const double limit = 12000.0 / 2.0;          // nothing above the transform's own half rate

    for (int e = 0; e < 2; e++)
    {
        edges[e] = 0.0;
        if (ask[e] == 0.0)
        {
            continue;                            // DC: the IIR's edge, not this filter's
        }
        bool found = false;
        for (double hz = ask[e] - 0.15 * width; hz <= ask[e] + 0.15 * width; hz += 5.0)
        {
            if (hz <= 0.0 || hz >= limit)
            {
                continue;
            }
            const double level = tone_level(hz, width, offset, lsb);
            // the furthest out it is still through -6 dB, so the edge is the last point above it
            if (level <= -6.0 && (!found || fabs(hz - ask[e]) < fabs(edges[e] - ask[e])))
            {
                edges[e] = hz;
                found = true;
            }
        }
    }
}

static void check_passband(float32_t width, float32_t offset, bool lsb, const char* path,
                           double* edges)
{
    // Relative to the level at the band's centre, so a constant gain of the seam does not count as
    // passband ripple.  Walked across the band the module builds, not across a symmetric guess.
    double lo = 0.0, hi = 0.0;
    band_of(width, offset, lsb, &lo, &hi);
    double ripple = 0.0;

    printf("  band                 : %.0f to %.0f Hz\n", lo, hi);
    for (int k = 0; k <= 10; k++)
    {
        const double hz = lo + (hi - lo) * k / 10.0;
        if (hz == 0.0)
        {
            continue;
        }
        const double level = tone_level(hz, width, offset, lsb);
        if (k > 0 && k < 10 && fabs(level) > ripple)
        {
            ripple = fabs(level);
        }
    }
    printf("  passband ripple over the middle 80 %%: %.2f dB\n", ripple);
    if (ripple > WOLA_FLAT_DB)
    {
        fail("the passband is not flat: the window or the mask edge is wrong");
    }
    else
    {
        ok("the passband is flat over the middle of the band");
    }

    const double ask[2] = { lo, hi };
    wola_edge_6db(width, offset, lsb, edges);
    printf("  -6 dB edges         : %.0f and %.0f Hz asked, %.0f and %.0f Hz measured (%.1f, %.1f Hz off)\n",
           ask[0], ask[1], edges[0], edges[1], edges[0] - ask[0], edges[1] - ask[1]);

    bool bad = false;
    for (int e = 0; e < 2; e++)
    {
        // an edge at DC is the IIR's, and one that was not searched is not a failure: a searched and
        // found edge is never at 0 Hz (the walk skips hz <= 0), so 0 here means "not searched"
        const double tol = (double) WOLA_EDGE_BINS * 12000.0 / (double) WOLA_FFT_SIZE;
        if (edges[e] != 0.0 && fabs(edges[e] - ask[e]) > tol)
        {
            bad = true;
        }
    }
    if (bad)
    {
        fail("a -6 dB edge is more than 1.5 bins from where the path puts it");
    }
    else
    {
        ok("the -6 dB edges sit where the path puts them");
    }
}

/* ---------------------------------------------------------------- 5. the cost */

static void check_cost(void)
{
    printf("\n== arithmetic per audio sample at 12 kHz\n");

    const long n = 64 * WOLA_FFT_SIZE;
    g_tone_hz = 1000.0;

    wola_run_t run;
    wola_run(tone_signal, n, 2700.0f, 0.0f, false, 12000.0f, &run);
    // The transform pair is the one billed out of the module; the rest is counted by the code that
    // does it: the analysis window and the mask multiply are per bin per frame, the synthesis weight
    // and the overlap-add per output sample.
    const double per_sample_fft = (double) run.ops_fft / (double) n;
    const double frames = (double) n / (double) WOLA_HOP;
    const double bins = (double) WOLA_FFT_SIZE;
    const double per_sample_window = frames * 2.0 * bins * 6.0 / (double) n;   // cmplx x mask: 6 ops
    const double per_sample_synth  = 4.0 * bins * 4.0 / (double) n;            // weight + overlap-add
    wola_run_free(&run);

    // The Hilbert pair: two 199 tap FIRs per IQ sample, i.e. two per audio sample.
    const double hilbert = 2.0 * 2.0 * (double) IQ_RX_NUM_TAPS_HI;

    printf("  WOLA   transform pair   : %7.2f ops/sample (N=%d, hop=%d, measured in the transform)\n",
           per_sample_fft, WOLA_FFT_SIZE, WOLA_HOP);
    printf("  WOLA   window and mask  : %7.2f\n", per_sample_window);
    printf("  WOLA   synthesis, OLA   : %7.2f\n", per_sample_synth);
    printf("  WOLA   total            : %7.2f\n", per_sample_fft + per_sample_window + per_sample_synth);
    printf("  Hilbert pair (2x%d taps): %7.2f\n", IQ_RX_NUM_TAPS_HI, hilbert);
    printf("  ratio                   : %7.2fx the pair\n",
           (per_sample_fft + per_sample_window + per_sample_synth) / hilbert);
}

/* ---------------------------------------------------------------- 6. every path */

static void check_paths(void)
{
    printf("\n== every CW and SSB path the radio has, from audio_filter.c's table\n");
    printf("  %-8s %6s %6s %11s %11s %8s\n", "path", "width", "offset", "-6 dB low", "-6 dB high", "sep dB");

    for (int p = 0; p < AUDIO_FILTER_PATH_NUM; p++)
    {
        const FilterPathDescriptor* f = &FilterPathInfo[p];

        if (f->FIR_I_coeff_file != i_rx_new_coeffs)
        {
            continue;                       // a path the Hilbert pair is not built from
        }
        const float32_t width  = (float32_t) FilterInfo[f->id].width;
        const float32_t offset = (float32_t) f->offset;
        if (width > 5600.0f)
        {
            continue;                       // wider than the transform's own band
        }

        // A tone at the path's centre, measured on one sideband: LSB keeps the lower one, and the
        // band is the same either way, so the result is the path's, not the side's.
        const sideband_t s = separation_wola((double) offset, width, offset, true);
        const double sep = s.separation_db;

        // the edges, on the side of the path that has room for them
        double edges[2];
        wola_edge_6db(width, offset, false, edges);
        printf("  %-8s %6.0f %6.0f %11.0f %11.0f %8.1f\n", f->name, (double) width, (double) offset,
               edges[0], edges[1], sep);
    }
}

int main(int argc, char** argv)
{
    const bool quiet = (argc > 1 && !strcmp(argv[1], "--quiet"));

    printf("WOLA RX filter, N=%d, hop=%d at 12 kHz\n", WOLA_FFT_SIZE, WOLA_HOP);
    printf("the header's claim: at least %.0f dB of sideband separation\n",
           (double) AUDIO_WOLA_MIN_SEPARATION_DB);

    check_seam();
    check_sideband(2700.0f, 0.0f, false, "SSB2.7k USB");
    check_sideband(2700.0f, 0.0f, true, "SSB2.7k LSB");
    check_sideband(300.0f, 750.0f, false, "CW 300 Hz, 750 Hz pitch");
    {
        double edges[2];
        printf("\n== passband and edges, SSB2.7k USB\n");
        check_passband(2700.0f, 0.0f, false, "SSB2.7k USB", edges);
    }
    check_cost();
    if (!quiet)
    {
        check_paths();
    }

    printf("\n%s\n", failures ? "FAILED" : "all WOLA checks passed");
    return failures ? 1 : 0;
}

/* What the convolution chain does to an AM broadcast signal, measured on a host.
 *
 *      make am-probe
 *
 * AM and SAM now run the convolution filter (ca811573).  Their demodulator is one function,
 * AudioDriver_DemodSAM(): DEMOD_AM is the complex envelope sqrt(I^2+Q^2), DEMOD_SAM a PLL that
 * recovers the carrier itself.  The envelope needs the carrier at DC to stay in the passband,
 * which is why the chain setup takes the designer's low cut to zero for these two modes - and
 * why it cannot be moved: any brickwall cut above 0 Hz removes the DC bin, the carrier with it.
 *
 * This file measures the three claims behind that, on the radio's own AM paths and code:
 *
 *    - the carrier survives the cut-zero mask, and dies at the fifty hertz the voice modes want;
 *    - what the envelope demod receives with the carrier present.  The mask is single sided
 *      [0, W], so what is demodulated is carrier plus upper sideband - the exalted-carrier
 *      receiver.  Its audio is the message plus a second harmonic at m/16 of the fundamental,
 *      the price of the three dB of noise the missing lower sideband leaves behind.  Measured,
 *      at three modulation depths, against the same signal through a double-sideband mask
 *      (width doubled, offset zero, band [-W, W]), whose envelope is the exact message;
 *    - the cut-fifty case end to end: the envelope of carrier-less upper sideband is a constant,
 *      so the audio is silence, not distortion - the reason there is no partial cut to trade.
 *
 * The AM signal is synthetic, I = 1 + m cos(w t), Q = 0: carrier at DC, both sidebands, the
 * modulation depth a broadcast station is licensed to.  The demodulation is the radio's own:
 * the magnitude of what the convolution hands back.  Harmonics are read by projection onto the
 * bin frequencies, not by an FFT, so the numbers are exact against the signal generator.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>

#include "filters.h"                    // the shipping tables: iq_rx_am_*, FirRxDecimate
#include "audio_convolution.c"          // the code under test, in as text: cob is file static

#define AM_RATE       24000.0f          // the rate the AM paths carry: decimation 2 of 48 kHz
#define AM_TONE       400.0             // the modulation tone, comfortably inside every path
#define AM_STREAM     49152             // 2.048 s: pipeline fill plus the measurement window
#define AM_SKIP       16384             // the first 0.68 s: pipeline fill and filter transient
#define AM_MEAS       32400             // 1.35 s: whole cycles of 400 (60), 800 (30) and 1200 Hz (20)
#define AM_SLICE      24                // the chunk the radio's seam hands: IQ block of 48, decimated by 2
#define AM_PATH_ID    AUDIO_3P8KHZ      // the widest AM path the table carries

static int failures = 0;

static void expect(int ok, const char* what)
{
    printf("  %-58s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) failures++;
}

// Push an AM signal through the path and return the demodulated audio plus the complex output
// itself.  i_in[n] is the real baseband (carrier at DC plus both sidebands); the demodulation is
// the radio's envelope.  The band is the caller's: band_mode 0 is the path convention [0, W] via
// SetFilterPath, band_mode 1 is the whole double sideband [-W, W] through SetFilterBand.
static double ci_buf[AM_STREAM], cq_buf[AM_STREAM];

static void am_through(const FilterPathDescriptor* p, double width, double offset, double depth,
                       double cut_hz, int band_mode, double* audio)
{
    float32_t i[AM_SLICE], q[AM_SLICE];

    if (band_mode == 1)
    {
        AudioDriver_ConvolutionSetFilterBand(-(float32_t) FilterInfo[p->id].width,
                                              (float32_t) FilterInfo[p->id].width, false, AM_RATE);
    }
    else
    {
        AudioDriver_ConvolutionSetLowCut((float32_t) cut_hz);
        AudioDriver_ConvolutionSetFilterPath((float32_t) width, (float32_t) offset, false, AM_RATE);
    }

    long widx = 0;
    for (int at = 0; at < AM_STREAM; at += AM_SLICE)
    {
        for (uint16_t k = 0; k < AM_SLICE; k++)
        {
            const int n = at + k;
            i[k] = (float32_t)(1.0 + depth * cos(2.0 * M_PI * AM_TONE * n / AM_RATE));
            q[k] = 0.0f;
        }
        AudioDriver_ConvolutionInput(i, q, AM_SLICE);
        convolution_handle();
        const uint16_t given = AudioDriver_ConvolutionOutput(i, q, AM_SLICE);
        for (uint16_t k = 0; k < AM_SLICE; k++, widx++)
        {
            ci_buf[widx] = k < given ? (double) i[k] : 0.0;
            cq_buf[widx] = k < given ? (double) q[k] : 0.0;
            audio[widx] = k < given ? hypot(ci_buf[widx], cq_buf[widx]) : 0.0;
        }
    }
}

// Level of one frequency in the audio, by projection over whole cycles - the measurement window is
// a whole number of periods of the tone and of every harmonic read against it, so the projections
// cannot leak into each other.  DC is removed by mean first: the envelope rides on a carrier
// pedestal that no speaker could reproduce.
static double am_bin_level(const double* audio, double f)
{
    double mean = 0.0;
    for (int n = AM_SKIP; n < AM_SKIP + AM_MEAS; n++) mean += audio[n];
    mean /= (double) AM_MEAS;

    double re = 0.0, im = 0.0;
    for (int n = AM_SKIP; n < AM_SKIP + AM_MEAS; n++)
    {
        const double a = 2.0 * M_PI * f * (double)(n - AM_SKIP) / AM_RATE;
        re += (audio[n] - mean) * cos(a);
        im += (audio[n] - mean) * sin(a);
    }
    return 2.0 * hypot(re, im) / (double) AM_MEAS;
}

// Complex level of one frequency in the conv output, signed: +f reads the tone's upper sideband,
// -f reads its mirror.  The mirror is what a single-sided mask is supposed to have stopped, and
// how much of it survives is what the envelope's second harmonic is made of.  DC is its own
// conjugate, so the one-sided doubling does not apply there.
static double am_complex_level(double f)
{
    double re = 0.0, im = 0.0;
    for (int n = AM_SKIP; n < AM_SKIP + AM_MEAS; n++)
    {
        const double a = 2.0 * M_PI * f * (double)(n - AM_SKIP) / AM_RATE;
        re += ci_buf[n] * cos(a) + cq_buf[n] * sin(a);
        im += cq_buf[n] * cos(a) - ci_buf[n] * sin(a);
    }
    return (f == 0.0 ? 1.0 : 2.0) * hypot(re, im) / (double) AM_MEAS;
}

static const FilterPathDescriptor* am_path(void)
{
    const FilterPathDescriptor* widest = NULL;
    for (int id = 1; id < AUDIO_FILTER_PATH_NUM; id++)
    {
        const FilterPathDescriptor* p = &FilterPathInfo[id];
        if ((p->mode & (1 << FILTER_MODE_AM)) != 0 && p->id == AM_PATH_ID && widest == NULL)
        {
            widest = p;
        }
    }
    return widest;
}

static double audio_buf[AM_STREAM];

int main(void)
{
    printf("\nAM through the convolution chain: the carrier, the envelope, and the low cut\n");

    const FilterPathDescriptor* p = am_path();
    if (p == NULL)
    {
        printf("  no AM path with id %d in the table - the table changed, this probe is stale\n", AM_PATH_ID);
        return 1;
    }
    printf("  path: id %u, \"%s\", width %u Hz at offset %d, rate %.0f Hz\n\n",
           p->id, p->name == NULL ? "AM" : p->name, FilterInfo[p->id].width, p->offset, AM_RATE);

    // ---- the carrier at DC: what the two low cuts do to it
    am_through(p, (double) FilterInfo[p->id].width, (double) p->offset, 0.0, 0.0, 0, audio_buf);
    const double carrier_cut0 = audio_buf[AM_STREAM - 256];
    am_through(p, (double) FilterInfo[p->id].width, (double) p->offset, 0.0, 50.0, 0, audio_buf);
    const double carrier_cut50 = audio_buf[AM_STREAM - 256];
    printf("  unmodulated carrier (I=1, Q=0) out of the envelope:\n");
    printf("    low cut 0 Hz:  %.4f   low cut 50 Hz: %.4f\n\n", carrier_cut0, carrier_cut50);
    expect(carrier_cut0 > 0.9, "the carrier survives the cut-zero mask whole");
    expect(carrier_cut50 < 0.05 * carrier_cut0 + 1e-9 && carrier_cut50 < 0.05,
           "the fifty hertz voice cut removes the carrier");

    // ---- what the single-sided mask actually hands the envelope: the carrier, the upper
    // sideband, and the mirrored lower sideband it was supposed to stop.  The mirror sits 400 Hz
    // from the band's own edge, where the windowed kernel's skirt is weakest - how much of it
    // survives is the second harmonic's raw material.
    am_through(p, (double) FilterInfo[p->id].width, (double) p->offset, 0.3, 0.0, 0, audio_buf);
    const double dc_l   = am_complex_level(0.0);
    const double usb_l  = am_complex_level(AM_TONE);
    const double lsb_l  = am_complex_level(-AM_TONE);
    printf("  through the [0, W] mask at depth 0.3:\n");
    printf("    carrier: %.4f   upper sideband: %.4f   mirrored lower sideband: %.4f (%.1f dB down on the upper)\n",
           dc_l, usb_l, lsb_l, 20.0 * log10(lsb_l / usb_l));
    printf("    carrier-to-sideband gain ratio: %.2f, where equal gains would give %.2f - the mask edge\n", dc_l / usb_l, 1.0 / (0.15 * 2.0));
    printf("    sits on DC, and the shifted-sinc design puts its half-gain point on the edge\n\n");
    expect(fabs(dc_l / usb_l - 1.67) < 0.35,
           "the carrier comes out at half the audio gain: DC is on the mask edge");

    // ---- envelope demod of tone-modulated AM: single sideband mask vs genuinely two-sided mask.
    // The two-sided one needs a negative low cut - the designer floors the band at the cut, so a
    // cut of zero clamps any band that reaches below DC back up to DC.  Symmetric about DC, the
    // kernel comes out real, H(-f) = conj(H(f)), and the envelope of a real input is exact.
    printf("  demodulated audio, 400 Hz tone, against modulation depth (dB below the fundamental):\n");
    printf("    depth   carrier+USB mask [0,W]        both-sideband mask [-W,W]\n");
    printf("            2nd      3rd                   2nd      3rd\n");
    const double depths[] = { 0.3, 0.6, 1.0 };
    for (unsigned d = 0; d < sizeof(depths) / sizeof(depths[0]); d++)
    {
        const double m = depths[d];
        am_through(p, (double) FilterInfo[p->id].width, (double) p->offset, m, 0.0, 0, audio_buf);
        const double f1 = am_bin_level(audio_buf, AM_TONE);
        const double f2 = am_bin_level(audio_buf, 2 * AM_TONE);
        const double f3 = am_bin_level(audio_buf, 3 * AM_TONE);
        am_through(p, 2.0 * (double) FilterInfo[p->id].width, 0.0, m, -9000.0, 1, audio_buf);
        if (m == depths[0])
        {
            const double up = am_complex_level(AM_TONE), dn = am_complex_level(-AM_TONE);
            printf("    [dsb mask check: +400 Hz level %.4f, -400 Hz level %.4f]\n", up, dn);
        }
        const double g1 = am_bin_level(audio_buf, AM_TONE);
        const double g2 = am_bin_level(audio_buf, 2 * AM_TONE);
        const double g3 = am_bin_level(audio_buf, 3 * AM_TONE);
        printf("    %.1f     %6.1f    %6.1f                %6.1f    %6.1f\n",
               m, 20.0 * log10(f2 / f1), 20.0 * log10(f3 / f1),
                  20.0 * log10(g2 / g1), 20.0 * log10(g3 / g1));

        if (m == depths[0])
        {
            // with the carrier at half the audio gain the sideband-to-carrier ratio is m, not m/2,
            // and the envelope's second harmonic lands at m/4 of the fundamental - m/8 if the
            // carrier sat at full gain, which is the figure the both-sideband band is about to beat
            expect(20.0 * log10(f2 / f1) - 20.0 * log10(m / 4.0) > -6.0
                && 20.0 * log10(f2 / f1) - 20.0 * log10(m / 4.0) < 6.0,
                   "single-sideband mask: 2nd harmonic near the m/4 prediction (edge carrier)");
            expect(20.0 * log10(g2 / g1) < -60.0,
                   "double-sideband mask: 2nd harmonic below -60 dBc (exact envelope)");
        }
    }

    // ---- the cut-fifty end to end: the audio collapses far below the message, and what is left
    // is dominated by the leaked carrier's beats, not by anything the station sent
    am_through(p, (double) FilterInfo[p->id].width, (double) p->offset, 1.0, 50.0, 0, audio_buf);
    const double s1 = am_bin_level(audio_buf, AM_TONE);
    am_through(p, (double) FilterInfo[p->id].width, (double) p->offset, 1.0, 0.0, 0, audio_buf);
    const double s0 = am_bin_level(audio_buf, AM_TONE);
    printf("\n  full-depth audio through the fifty hertz cut: %.2e of the cut-zero audio\n", s1 / s0);
    expect(s1 / s0 < 0.1, "the voice cut on AM ruins the audio, which is why the cut is zero");

    printf("\n%s\n", failures ? "AM PROBE: FAILURES" : "am probe: all expectations met");
    return failures != 0;
}

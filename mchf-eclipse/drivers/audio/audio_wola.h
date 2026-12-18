/*  -*-  mode: c; tab-width: 4; indent-tabs-mode: t; c-basic-offset: 4; coding: utf-8  -*-  */
/************************************************************************************
 **                                                                                 **
 **                                        UHSDR                                   **
 **               a powerful firmware for STM32 based SDR transceivers             **
 **                                                                                **
 **---------------------------------------------------------------------------------**
 **                                                                                 **
 **  Description:   The light SSB sideband filter: a band mask on a 50 % overlap-add**
 **                 of Blackman-windowed transforms, in place of two Hilbert FIRs   **
 **  Licence:		GNU GPLv3                                                      **
 ************************************************************************************/

#ifndef __AUDIO_WOLA_H
#define __AUDIO_WOLA_H

#include "arm_math.h"

/*
 * What this filter is
 *
 * The two 199-tap Hilbert FIRs in the RX chain shape I/Q so that I+Q is the upper sideband and I-Q the
 * lower one.  This replaces them with the operator's compromise: transform, mask, inverse, weighted
 * overlap-add at 50 %, Blackman window on both sides.  The filter is one-sided: the bins of the
 * wanted side of zero pass and their mirror images do not, so the filtered I/Q pair is itself the
 * analytic signal of the wanted sideband and I_f + jQ_f is the audio, as a real number to within the
 * transform's own leakage.  There is no i+q / i-q sum after this filter, and the other sideband is
 * absent rather than attenuated.
 *
 * The figures below are measured, by support/digi/wola_probe.c (make -C support/digi wola-check), and
 * they are not the figures this comment carried before that harness existed.  It claimed 84 dB on the
 * worst path against the Hilbert pair's 75, edges within 3 Hz and 21 ms of latency.  Measured through
 * the shipped seam: 89.8 dB of rejection at 200 Hz, 137-140 dB from 400 Hz to 1 kHz - the last at
 * the float32 arithmetic floor, which is as exact as a transform gets (see
 * AUDIO_WOLA_MIN_SEPARATION_DB), a passband flat to 0.00 dB, the -6 dB edge 35 Hz beyond where a
 * 2.7 kHz path asks for it - one and a half bins of a 512-point mask, which is the mask's granularity
 * and not an error - and 42.7 ms of latency, one whole frame rather than one hop: the module makes block
 * k from frame k, whose second half is block k+1, so block k cannot be finished until block k+1 has been
 * filled.  That is inherent to the 50 % overlap-add in this layout and is the price of the 0.41x cost
 * against the Hilbert pair, not something the next refactor will remove.
 *
 * What it costs
 *
 * One complex transform pair of WOLA_FFT_SIZE points per WOLA_FFT_SIZE samples, i.e. 0.5 + 0.5
 * transforms per sample: against 2 + 0.5 transforms of 256 for the partitioned convolution and 796
 * arithmetic operations per sample for the Hilbert pair.  A rectangular mask in the frequency domain
 * is a sinc-shaped bandpass in time, which is why nothing has to be designed per block: the mask is a
 * property of the filter path and is made once, when the path changes.
 *
 * The seam
 *
 * Like the convolution filter, this one is driven by the audio interrupt in blocks of WOLA_HOP
 * samples: AudioDriver_WolaInput() queues one, AudioDriver_WolaOutput() hands one back.  A block that
 * cannot be answered is silence, never one from another block, so a starved filter is a dropout of
 * audio and not a signal with the wrong phase.  What the interrupt cannot do - the inverses - is left
 * to the PendSV thread, which is where this build already runs high priority audio work; it is two
 * transforms and does not have to be in the interrupt, because a block is due one block of latency
 * after it went in.
 */

#ifdef USE_WOLA_FILTER

// The transform, in complex points: one block of the seam is half of it.
#ifndef WOLA_FFT_SIZE
#define WOLA_FFT_SIZE               512
#endif

#if   WOLA_FFT_SIZE == 128
#define WOLA_CFFT_INSTANCE          arm_cfft_sR_f32_len128
#elif WOLA_FFT_SIZE == 256
#define WOLA_CFFT_INSTANCE          arm_cfft_sR_f32_len256
#elif WOLA_FFT_SIZE == 512
#define WOLA_CFFT_INSTANCE          arm_cfft_sR_f32_len512
#elif WOLA_FFT_SIZE == 1024
#define WOLA_CFFT_INSTANCE          arm_cfft_sR_f32_len1024
#else
#error "USE_WOLA_FILTER: WOLA_FFT_SIZE must be one of the float32 CFFT lengths 128, 256, 512, 1024."
#endif

// The hop: one block of the seam, which is half a transform.
#define WOLA_HOP                    (WOLA_FFT_SIZE / 2)

// The mask reaches this many bins beyond the band the path asks for, so that a band whose edges fall
// between two bins is passed to its edges; the band itself is shrunk by an eighth of a bin at each
// edge, which is what puts the -6 dB points there.  See wola_make_mask() in audio_wola.c.
#define WOLA_MASK_EDGE_BINS         1.2f
#define WOLA_MASK_EDGE_INSET        0.125f

// The separation this filter delivers, in dB, for any tone inside a path's band: wanted sideband
// against its mirror, measured by support/digi/wola_probe.c through this seam.  It is a floor rather
// than a measurement, so the probe grades against it and a regression in the transform, the mask or
// the synthesis weight fails the bench instead of being noticed on the air.
//
// The figure is the one that was measured, not the one this header used to claim.  It said 70 dB, and
// the harness that replaced it first reported 66.8 dB at 200 Hz rising to 79.0 at 1 kHz - but those
// were the harness's own windows, not the filter's: its correlation window was neither a whole
// number of cycles of twice the tone (leaving a Dirichlet residual no mask can remove) nor clear of
// the seam's wind-down, and it measured that sum.  Fixed - half a second of settled output, whole
// cycles of twice every tone, the window's validity graded in the bench - the same harness measures
// 89.8 dB at 200 Hz, 137.3 at 400, 139.9 at 700, 137.4 at 1000, and 133 dB or better on every path
// in audio_filter.c's table, the very top rows reading at the bench's own noise floor.  The 65 dB
// below is kept where it is: it is a regression floor, not the measurement, and the margin is what a
// floor wants across targets that do not compile the same CMSIS.
#define AUDIO_WOLA_MIN_SEPARATION_DB  65.0f

/*
 * Portability, checked rather than assumed (2026-02).  This filter exists on F4 today and the H7 is a
 * later target, and the two builds do NOT compile the same CMSIS-DSP:
 *
 *   F4   basesw/mcHF/Drivers/CMSIS/DSP_Lib   1.4.5
 *   F7   basesw/ovi40/Drivers/CMSIS/DSP_Lib  1.4.5   (same API)
 *   H7   basesw/ovi40-h7/Drivers/CMSIS/DSP   1.5.1
 *
 * The three symbols this file uses - arm_cfft_sR_f32_len<size>, arm_cmplx_mag_f32 and
 * arm_cmplx_mult_cmplx_f32 - have the same names and signatures in both versions, so nothing here has
 * to change to build for the H7.  What does change with the version is the arithmetic inside the
 * transform, so any figure measured on F4 has to be measured again on the H7 rather than scaled by the
 * clock: it is a different library, not the same one faster.
 */
#ifdef USE_CONVOLUTION
// The two filters write the same stream and cannot both run; the radio decides, not the build.
#define WOLA_COEXISTS_WITH_CONVOLUTION  1
#endif

typedef struct
{
    float32_t window[WOLA_FFT_SIZE];        // Blackman, analysis and synthesis
    float32_t mask[2 * WOLA_FFT_SIZE];      // the band mask, interleaved re/im
    // The scratch buffer that used to be here (one transform's worth, 4 kB) had no reference anywhere
    // in the tree. With CCM down to its last 252 bytes after the WOLA state moved in, dead weight is
    // not weight worth keeping: if a transform ever needs one, it is a new field with a reason.
} WolaBuffers;

extern WolaBuffers wob;

// What has passed through the seam since boot, so that a silent radio can say why it is silent.
extern volatile uint32_t wola_stat_slices_in;    // blocks taken from the interrupt
extern volatile uint32_t wola_stat_slices_out;   // blocks handed back
extern volatile uint32_t wola_stat_dropped;      // blocks refused, or answered with silence
extern volatile uint32_t wola_stat_masks;        // band masks designed

#ifdef WOLA_MEASURE
// What the filter costs on real hardware, in DWT cycles - the same question CONVOLUTION_MEASURE asks
// of the other filter, so that the two can be compared on one radio rather than in a README.  A
// transform pair per block is the design; this measures whether that was lighter in practice.
extern volatile uint32_t wola_meas_isrin_cyc_max;    // AudioDriver_WolaInput() in the audio ISR
extern volatile uint32_t wola_meas_isrout_cyc_max;   // AudioDriver_WolaOutput() in the same ISR
extern volatile uint32_t wola_meas_worker_cyc_max;   // AudioDriver_WolaHighPrio() in the PendSV
extern volatile uint32_t wola_meas_worker_cyc_last;  // and the last pass, for a mean rather than a peak
extern volatile uint32_t wola_meas_design_cyc_max;   // AudioDriver_WolaSetFilterPath(), RX held off
#endif

/* The seam the audio interrupt drives, in blocks of WOLA_HOP samples. */
void     AudioDriver_WolaReset(void);
uint16_t AudioDriver_WolaInput(const float32_t* i, const float32_t* q, uint16_t count);
uint16_t AudioDriver_WolaOutput(float32_t* i, float32_t* q, uint16_t count);

/* The thread's side: invert the pair the interrupt left, if it left one.  Called once per pass of
 * the high priority handler (UiDriver_TaskHandler_HighPrioTasks), next to convolution_handle(). */
void     AudioDriver_WolaHighPrio(void);

/* The band to keep, for the filter path in use - the arguments AudioDriver_ConvolutionSetFilterPath()
 * takes.  A mask already made for that band is kept, so a re-selection that changes nothing costs a
 * comparison.  Called from AudioDriver_SetProcessingChain(), i.e. with the RX processor held off. */
void     AudioDriver_WolaSetFilterPath(float32_t width_hz, float32_t offset_hz, bool lsb, float32_t samplerate);

#endif // USE_WOLA_FILTER

#endif // __AUDIO_WOLA_H

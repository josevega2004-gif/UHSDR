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
 * absent rather than attenuated.  Measured on the host bench (support/digi/wola_probe.c): 84 dB of separation on the worst
 * path where the Hilbert pair gives 75, a passband exact to 0.16 dB, the band edges within 3 Hz of the
 * path's, and 32 ms of latency at 12 kHz (a whole window; the convolution filter is 11-15).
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

#ifdef USE_CONVOLUTION
// The two filters write the same stream and cannot both run; the radio decides, not the build.
#define WOLA_COEXISTS_WITH_CONVOLUTION  1
#endif

typedef struct
{
    float32_t window[WOLA_FFT_SIZE];        // Blackman, analysis and synthesis
    float32_t mask[2 * WOLA_FFT_SIZE];      // the band mask, interleaved re/im
    float32_t scratch[2 * WOLA_FFT_SIZE];   // one transform's worth of work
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

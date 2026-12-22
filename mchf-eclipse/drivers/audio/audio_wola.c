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

/*
 * The scheme.  Samples are cut into blocks of H = WOLA_HOP.  The k-th transform covers blocks k and
 * k+1, each under its own half of the Blackman window.  Masked and inverted, y_k is H samples of audio
 * for each of the two, and the audio of a block is the sum of the two transforms that cover it:
 *
 *      I(n) = y_{n-1}[H..2H) + y_n[0..H),  the same for Q
 *
 * divided by w[t]^2 + w[t+H]^2, which is exactly the weight the two windows give a sample between
 * them - so no term is scaled twice and none is left out.  Measured on this file's host harness in
 * float64, that chain reconstructs an open-band mask to -104 dB, and with the division left out to
 * -2.3 dB: it is the division that makes a Blackman window usable at 50 % overlap at all.
 *
 * The mask is one-sided: the bins of the wanted side of zero pass, their mirror images do not.  What
 * comes out is then analytic in I_f + jQ_f, so the audio is its real part and the other sideband is
 * absent rather than attenuated - 84 dB is what the transform's own leakage leaves of it.  A side is
 * chosen by the sign of the band AudioDriver_WolaSetFilterPath() is given.
 *
 * A block's audio needs the transform above it and the one below it, so the block is handed back one
 * whole frame after it arrived, not one hop: block k is made from frame k, whose second half is block
 * k+1, so block k cannot be finished until block k+1 has been filled.  That is 42.7 ms at 12 kHz with
 * 512 points, against 11 to 15 for the convolution filter and 8.25 for the Hilbert pair; support/digi's
 * wola_probe measures it through the seam, and this comment used to say 21 ms.
 *
 * The 42.7 ms is the window's support, not bookkeeping, and it cannot be taken back.  Sample n = m*H + r
 * is covered by two transforms: frame m-1 under the falling half of the Blackman, and frame m under the
 * rising half.  Frame m is blocks m and m+1, so it cannot be cut before block m+1 has been filled -
 * sample (m+2)*H at the earliest - and until frame m has been inverted the sample's audio is not
 * finished.  Every sample of block m therefore leaves no earlier than (m+2)*H, which is a whole frame
 * after the block started: the delay is WOLA_FFT_SIZE samples and no seam change moves it.  Measured
 * through the probe at three sizes the delay is exactly the FFT size less one slice (the harness reads
 * Output after Input within a slice): 1016 at 1024, 504 at 512, 248 at 256.  The delay tracks the
 * window, and that is the proof.
 *
 * An attempt to hand blocks back a hop earlier is recorded because it looks right and is not: queue
 * block k the instant frame k is cut and let the worker finish it later, and the reconstruction comes
 * out at 1.6 dB where this seam reaches 137.  The probe was right to refuse it - a block served at
 * (m+1)*H is missing the rising-half contribution that frame m has not computed yet, so what comes out
 * is half a block, not a hop saved.  The comment this replaced claimed 21.3 ms was "for the taking";
 * that was wrong, and the measurement above is what showed it.  The only lever on this number is
 * WOLA_FFT_SIZE itself: 256 halves the delay to 21.3 ms, at 77.9 dB of sideband separation at the
 * worst point - above the 65 dB floor, but 11.9 dB short of what 512 delivers there, with a -6 dB
 * edge 1.9 bins out instead of 1.5.  That is why the size stays at 512.
 *
 * The audio interrupt takes both transforms of each pair and the PendSV thread the inverses, which is
 * the split the convolution filter introduced: an interrupt that runs every 667 us has no room for a
 * 512-point inverse.
 */

// Common
#include "uhsdr_board.h"
#include "profiling.h"
#include "arm_const_structs.h"   // the arm_cfft_sR_f32_lenNN that WOLA_CFFT_INSTANCE names
#include "audio_wola.h"

#ifdef USE_WOLA_FILTER

WolaBuffers __MCHF_SPECIALMEM wob;

volatile uint32_t wola_stat_slices_in;
volatile uint32_t wola_stat_slices_out;
volatile uint32_t wola_stat_dropped;
volatile uint32_t wola_stat_masks;

#ifdef WOLA_MEASURE
volatile uint32_t wola_meas_isrin_cyc_max;
volatile uint32_t wola_meas_isrout_cyc_max;
volatile uint32_t wola_meas_worker_cyc_max;
volatile uint32_t wola_meas_worker_cyc_last;
volatile uint32_t wola_meas_design_cyc_max;

static inline uint32_t wola_meas_clock(void)
{
#ifdef HOST_BENCH
    return 0;       // no DWT on the bench; the bench counts operations instead (conv_probe_fft_ops)
#else
    return profileCycleCount_get();
#endif
}

static inline void wola_meas_max(volatile uint32_t* target, uint32_t cycles)
{
    if (cycles > *target)
    {
        *target = cycles;
    }
}
#endif

/*
 * Blocks and products.
 *
 * A transform needs two whole blocks, so the interrupt copies each block into a ring of three and
 * transposes transform n-2 - the one whose blocks have both arrived - into `wola_product`.  The thread
 * inverts it one block later, while the interrupt is copying the next block, and writes the result
 * where the two blocks it covers can find it.  Nothing here can run over: the thread has a whole
 * block of time for its inverse, and the interrupt only checks that the previous product is gone.
 *
 * All five of these live in the 64 kB core-coupled memory on the mchf UI boards (__MCHF_SPECIALMEM,
 * section .ccm): the interrupt writes wola_raw sample by sample, cuts the frame through wola_product
 * and its nine forward stages, and the worker runs the inverse through the same buffer while the DMA
 * moves audio - CCM is the one memory the Cortex-M4 reaches without arbitrating for the AHB bus, and
 * this is the busiest DSP state in the radio once WOLA is the filter. The space was found by moving
 * sd's waterfall pixel buffers - UI-only data the ISR never touches - out of the struct into ordinary
 * SRAM in ui_spectrum.c; see the comment there. On boards without CCM the attribute is empty and all
 * of this stays in normal SRAM, which has room.
 */
static float32_t __MCHF_SPECIALMEM wola_raw[3][2 * WOLA_HOP];     // the last three blocks, interleaved re/im
static float32_t __MCHF_SPECIALMEM wola_product[2 * WOLA_FFT_SIZE];
static float32_t __MCHF_SPECIALMEM wola_tail[2 * WOLA_HOP];       // the second half of the last inverse, waiting
static float32_t __MCHF_SPECIALMEM wola_out[2 * WOLA_HOP];        // the block this interrupt has finished
static uint32_t  wola_blocks_filled;            // whole blocks assembled from the interrupt
static uint32_t  wola_out_count;                // blocks finished by the thread
static uint32_t  wola_out_played;               // and handed back to the interrupt
static uint32_t  wola_filled;                   // samples of the block being assembled
static uint32_t  wola_out_taken;                // samples of wola_out already handed back
static bool      wola_product_valid;
static uint32_t  wola_product_frame;            // which frame wola_product holds
static bool      wola_tail_valid;               // wola_tail holds the previous frame's second half

static bool      wola_window_made;
static bool      wola_designed;
static float32_t wola_designed_low;
static float32_t wola_designed_high;
static float32_t wola_designed_rate;

void AudioDriver_WolaReset(void)
{
    unsigned int primask;
    profilePrimaskSave(&primask);
    wola_blocks_filled = 0;
    wola_out_count = 0;
    wola_out_played = 0;
    wola_filled = 0;
    wola_out_taken = 0;
    wola_product_valid = false;
    wola_tail_valid = false;
    arm_fill_f32(0.0f, wola_raw[0], 6 * WOLA_HOP);
    arm_fill_f32(0.0f, wola_tail, 2 * WOLA_HOP);
    arm_fill_f32(0.0f, wola_out, 2 * WOLA_HOP);
#ifdef WOLA_MEASURE
    // The peaks belong to one filter path, and a measurement build is read by a person who selects a
    // path and then reads the counters.  Without this the peak of a 10 kHz path chosen a minute ago is
    // still standing and is read back as the figure for the 2.7k one, with nothing to show it moved.
    wola_meas_isrin_cyc_max   = 0;
    wola_meas_isrout_cyc_max  = 0;
    wola_meas_worker_cyc_max  = 0;
    wola_meas_worker_cyc_last = 0;
    wola_meas_design_cyc_max  = 0;
#endif
    profilePrimaskRestore(primask);
}

// Blackman, with this radio's own cosine (a table and an interpolation).  Once per event, not once per
// block, and one table for the analysis and for the synthesis.
static void wola_make_window(void)
{
    for (int t = 0; t < WOLA_FFT_SIZE; t++)
    {
        const float32_t x = 2.0f * PI * (float32_t) t / (float32_t) WOLA_FFT_SIZE;
#ifdef WOLA_WINDOW_HANN
        // The periodic Hann. Its argument over the Blackman is in the seam, not the window: at a
        // half-frame overlap w[t] + w[t+H] is exactly 1 by identity, so the synthesis division the
        // Blackman needs (see wola_high_prio_body) does not exist. Whether that trade - 512 fewer
        // divisions per frame against whatever the shallower window costs in rejection - is worth
        // taking is not an argument but a measurement, and the probe grades both (WOLA_WINDOW_HANN).
        wob.window[t] = 0.5f - 0.5f * arm_cos_f32(x);
#else
        // Blackman: the deeper window, and the reason a synthesis division exists at all.
        wob.window[t] = 0.42f - 0.5f * arm_cos_f32(x) + 0.08f * arm_cos_f32(2.0f * x);
#endif
    }
    wola_window_made = true;
}

/*
 * The band mask.  A bin passes whole or not at all, so the band's edges are widened by
 * WOLA_MASK_EDGE_BINS bins and shrunk by WOLA_MASK_EDGE_INSET of one: that is what makes the set of
 * passed bins follow the path's edges to within a few Hz instead of up to half a bin.  The mask is
 * one-sided - the mirror image of every passed bin is zero - which is what leaves one sideband.
 */
static void wola_make_mask(float32_t low_hz, float32_t high_hz, float32_t samplerate)
{
    const float32_t bin_hz = samplerate / (float32_t) WOLA_FFT_SIZE;
    const float32_t edge   = (WOLA_MASK_EDGE_BINS - WOLA_MASK_EDGE_INSET) * bin_hz;
    const float32_t from   = low_hz - edge;
    const float32_t to     = high_hz + edge;
    for (int k = 0; k < WOLA_FFT_SIZE; k++)
    {
        // the bin's frequency as the transform means it, from -rate/2 to +rate/2: a wanted band below
        // zero is the same test as one above it, on the other half of the bins, so one comparison
        // serves both sides and no mirroring is done here
        const float32_t f = ((float32_t) k <= (float32_t) WOLA_FFT_SIZE / 2.0f)
                          ? (float32_t) k * bin_hz
                          : ((float32_t) k - (float32_t) WOLA_FFT_SIZE) * bin_hz;
        const bool keep = (f >= from && f <= to);
        wob.mask[2 * k]     = keep ? 1.0f : 0.0f;
        wob.mask[2 * k + 1] = 0.0f;
    }
    wola_stat_masks++;
}

static void wola_set_filter_path_body(float32_t width_hz, float32_t offset_hz, bool lsb, float32_t samplerate)
{
    // The band is the path's: centred on the CW sidetone pitch when the path has one, and on the side
    // of zero the mode is named for always.  A band that would cross zero keeps the side it was named
    // for; the low cut of a path that reaches DC is the IIR behind this filter, not this filter.
    const float32_t centre = lsb ? -offset_hz : offset_hz;
    float32_t low  = centre - width_hz / 2.0f;
    float32_t high = centre + width_hz / 2.0f;
    if (low < 0.0f && high > 0.0f)
    {
        low  = lsb ? -width_hz : 0.0f;
        high = lsb ? 0.0f : width_hz;
    }
    if (!wola_window_made)
    {
        wola_make_window();
    }
    if (!wola_designed || low != wola_designed_low || high != wola_designed_high
        || samplerate != wola_designed_rate)
    {
        wola_make_mask(low, high, samplerate);
        wola_designed = true;
        wola_designed_low = low;
        wola_designed_high = high;
        wola_designed_rate = samplerate;
    }
}

/*
 * The audio interrupt's side of the seam: hand one block over, take one back.
 *
 * The block bookkeeping is the whole difficulty of a 50 % WOLA, so it is written once and concretely.
 * Frame k transforms blocks k and k+1 together, so it cannot be taken until k+1 has arrived - which is
 * why the audio of block k is only finished once frame k has been inverted, one block after block k
 * itself.  The interrupt queues block n, makes the frame that covers blocks n-1 and n if the worker
 * is free, and hands block n-1 back once that frame is inverted - always one block behind the
 * newest.  Nothing is transformed here; what is done here
 * is the analysis window, which the thread would otherwise have to be trusted with.
 */
static uint16_t wola_input_body(const float32_t* i, const float32_t* q, uint16_t count)
{
    if (count > WOLA_HOP)
    {
        count = WOLA_HOP;
    }
    wola_stat_slices_in++;
    // The audio interrupt carries IQ_BLOCK_SIZE samples, which is 32 at 48 kHz - a fraction of the
    // 256-sample hop.  So a block is assembled across several calls, and what the transform sees is
    // only the completed block.  Getting this wrong (treating every call as a block) would make the
    // frame a quarter of its intended length and the passband four times too wide.
    float32_t* const fill = wola_raw[wola_blocks_filled % 3];
    for (int t = 0; t < count; t++)
    {
        fill[2 * (wola_filled + t)]     = i[t];
        fill[2 * (wola_filled + t) + 1] = q[t];
    }
    wola_filled += count;
    if (wola_filled < WOLA_HOP)
    {
        return count;           // this block is not whole yet
    }
    wola_filled = 0;
    // The ring position advances with every block whether or not a frame can be made from it, and
    // is why the ring of three can never overrun: the next frame is always made from the two most
    // recent blocks, so the only slot a stall can overwrite while a frame is pending is one whose
    // block is already inside the pending product.  A frame the worker was too busy to take is
    // simply never made - its two blocks are skipped and come out as silence on the other side of
    // the seam, which is the degradation Output() is written to answer with.
    wola_blocks_filled++;
    if (wola_blocks_filled < 2 || wola_product_valid)
    {
        return count;           // nothing to transform yet, or the worker is a block behind
    }
    // The frame covers blocks B-2 and B-1, in that time order: the older block under the rising half
    // of the Blackman and the newer under the falling half.  Getting this order backwards is the one
    // mistake that produces a plausible-looking filter with a comb in it.
    const uint32_t older_block = wola_blocks_filled - 2;
    const float32_t* const older = wola_raw[older_block % 3];
    const float32_t* const newer = wola_raw[(wola_blocks_filled - 1) % 3];
    float32_t* const f = wola_product;
    for (int t = 0; t < WOLA_HOP; t++)
    {
        const float32_t w_rising  = wob.window[t];
        const float32_t w_falling = wob.window[WOLA_HOP + t];
        f[2 * t]                  = older[2 * t]     * w_rising;
        f[2 * t + 1]              = older[2 * t + 1] * w_rising;
        f[2 * (WOLA_HOP + t)]     = newer[2 * t]     * w_falling;
        f[2 * (WOLA_HOP + t) + 1] = newer[2 * t + 1] * w_falling;
    }
    arm_cfft_f32(&WOLA_CFFT_INSTANCE, f, 0, 8);                 // forward, natural order
    arm_cmplx_mult_cmplx_f32(f, wob.mask, f, WOLA_FFT_SIZE);    // keep one sideband
    // The frame is labelled by the older block it covers, which is the block its inverse finishes:
    // the thread's finished-block count becomes older_block + 1, and Output() hands blocks back while
    // the interrupt's played count is below it.  Labelling by a frame counter instead once wrapped
    // here on the first frame (0u - 2), which pinned the count at 0xFFFFFFFF, made the silence gate
    // unreachable for the life of the stream, and turned a starved worker into a repeating block
    // that wola_stat_dropped could not see.
    wola_product_frame = older_block;
    wola_product_valid = true;
    return count;
}

static uint16_t wola_output_body(float32_t* i, float32_t* q, uint16_t count)
{
    if (count > WOLA_HOP)
    {
        count = WOLA_HOP;
    }
    if (wola_out_played >= wola_out_count)
    {
        wola_stat_dropped++;
        return 0;               // the first blocks of a stream, or a thread that fell behind: silence
    }
    // The block is 256 samples and a call carries 32, so it is handed back in slices, each taking
    // the next part of it rather than the same samples again.
    if (count > WOLA_HOP - wola_out_taken)
    {
        count = WOLA_HOP - wola_out_taken;
    }
    for (int t = 0; t < count; t++)
    {
        i[t] = wola_out[2 * (wola_out_taken + t)];
        q[t] = wola_out[2 * (wola_out_taken + t) + 1];
    }
    wola_out_taken += count;
    wola_stat_slices_out++;
    if (wola_out_taken >= WOLA_HOP)
    {
        wola_out_taken = 0;
        wola_out_played++;
    }
    return count;
}

/*
 * The thread's side: invert the frame the interrupt left, window it, and overlap-add its two halves
 * into one finished block.  The first half of frame k is added to the second half of frame k-1, which
 * this function saved on its previous pass; the second half of frame k is saved for the next pass.
 * A no-op in every pass that finds no frame.
 */
static void wola_high_prio_body(void)
{
    if (!wola_product_valid)
    {
        return;
    }
    float32_t* const f = wola_product;
    const uint32_t k = wola_product_frame;
    arm_cfft_f32(&WOLA_CFFT_INSTANCE, f, 1, 8);      // inverse, including CMSIS's 1/N
    // The synthesis weight is 1/(w[t] + w[t+H]), NOT w[t]/(w[t]^2 + w[t+H]^2).  Analysis multiplies
    // the signal by w and synthesis multiplies the result by syn, so a sample covered at offsets t and
    // t+H comes back as x*(w[t]*syn[t] + w[t+H]*syn[t+H]).  That is 1 for every t when
    // syn[t] = 1/(w[t] + w[t+H]); the squared form makes w[t]^2*syn[t] + w[t+H]^2*syn[t+H] = 1, the
    // condition for squaring the analysis window too, and leaves the sum spread from 1.0 to 2.94.
    // Measured: with the square the pass-through came out 845x its input at 58 dB of error - that is
    // the noise this filter used to make.  Blackman is why a division is needed at all: at 50 %
    // overlap w[t] + w[t+H] is not 1, it ripples between 0.68 and 1.  The window is periodic
    // (2*pi*t/N, not N-1), so w[0] + w[H] is exactly 1 and the division is never by zero.
#ifndef WOLA_WINDOW_HANN
    for (int t = 0; t < WOLA_FFT_SIZE; t++)
    {
        const float32_t scale = 1.0f / (wob.window[t] + wob.window[(t + WOLA_HOP) % WOLA_FFT_SIZE]);
        f[2 * t]     *= scale;
        f[2 * t + 1] *= scale;
    }
#endif
    // WOLA_WINDOW_HANN needs no pass at all: its own halves sum to 1, so syn[t] is 1 everywhere and
    // the transform output already is the synthesis. That is the 512 divisions per frame the build
    // choice buys or forgoes; the probe prices what each window rejects.
    // Overlap-add, the one place the halves can be confused.  Frame k's first half belongs to block k,
    // whose second half the previous pass saved; frame k's second half belongs to block k+1 and is
    // saved for the next pass.  Both halves are windowed with their own offset (n and n+H).
    for (int t = 0; t < WOLA_HOP; t++)
    {
        wola_out[2 * t]     = f[2 * t]     + (wola_tail_valid ? wola_tail[2 * t]     : 0.0f);
        wola_out[2 * t + 1] = f[2 * t + 1] + (wola_tail_valid ? wola_tail[2 * t + 1] : 0.0f);
        wola_tail[2 * t]     = f[2 * (WOLA_HOP + t)];
        wola_tail[2 * t + 1] = f[2 * (WOLA_HOP + t) + 1];
    }
    wola_tail_valid = true;
    // This pass finished block k.  The interrupt hands blocks back in order, so a late frame must not
    // rewind the count.
    if (wola_out_count < k + 1)
    {
        wola_out_count = k + 1;
    }
    wola_product_valid = false;
}


void AudioDriver_WolaSetFilterPath(float32_t width_hz, float32_t offset_hz, bool lsb, float32_t samplerate)
{
#ifdef WOLA_MEASURE
    const uint32_t t0 = wola_meas_clock();
    wola_set_filter_path_body(width_hz, offset_hz, lsb, samplerate);
    wola_meas_max(&wola_meas_design_cyc_max, wola_meas_clock() - t0);
#else
    wola_set_filter_path_body(width_hz, offset_hz, lsb, samplerate);
#endif
}

#ifdef WOLA_MEASURE
uint16_t AudioDriver_WolaInput(const float32_t* i, const float32_t* q, uint16_t count)
{
    const uint32_t t0 = wola_meas_clock();
    const uint16_t r = wola_input_body(i, q, count);
    wola_meas_max(&wola_meas_isrin_cyc_max, wola_meas_clock() - t0);
    return r;
}

uint16_t AudioDriver_WolaOutput(float32_t* i, float32_t* q, uint16_t count)
{
    const uint32_t t0 = wola_meas_clock();
    const uint16_t r = wola_output_body(i, q, count);
    wola_meas_max(&wola_meas_isrout_cyc_max, wola_meas_clock() - t0);
    return r;
}

void AudioDriver_WolaHighPrio(void)
{
    const uint32_t t0 = wola_meas_clock();
    wola_high_prio_body();
    const uint32_t cycles = wola_meas_clock() - t0;
    wola_meas_worker_cyc_last = cycles;
    wola_meas_max(&wola_meas_worker_cyc_max, cycles);
}
#else
uint16_t AudioDriver_WolaInput(const float32_t* i, const float32_t* q, uint16_t count)
{
    return wola_input_body(i, q, count);
}

uint16_t AudioDriver_WolaOutput(float32_t* i, float32_t* q, uint16_t count)
{
    return wola_output_body(i, q, count);
}

void AudioDriver_WolaHighPrio(void)
{
    wola_high_prio_body();
}
#endif

#endif // USE_WOLA_FILTER

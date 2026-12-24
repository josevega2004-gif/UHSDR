/*  -*-  mode: c; tab-width: 4; indent-tabs-mode: t; c-basic-offset: 4; coding: utf-8  -*-  */
/************************************************************************************
 **                                                                                **
 **                                        UHSDR                                   **
 **               a powerful firmware for STM32 based SDR transceivers             **
 **                                                                                **
 **--------------------------------------------------------------------------------**
 **                                                                                **
 **  Description:   Please provide one                                             **
 **  Licence:       GNU GPLv3                                                      **
 ************************************************************************************/

#ifndef __UHSDR_BOARD_CONFIG_H
#define __UHSDR_BOARD_CONFIG_H

#if defined(UI_BRD_MCHF) && defined(UI_BRD_OVI40)
    #error Only one ui board can be selected: UI_BRD_MCHF, UI_BRD_OVI40
#elif defined(UI_BRD_OVI40)
    #include "UHSDR_UI_ovi40_config.h"
#elif defined(UI_BRD_MCHF)
    #include "UHSDR_UI_mchf_config.h"
#else
    #error One ui board has to be selected: UI_BRD_MCHF, UI_BRD_OVI40
#endif

#if !defined(BOOTLOADER_BUILD)
// The rf boards we want to support, but the bootloader should compile for all if possible.
// so we don't tell the bootloader which one we have
    #if !defined(RF_BRD_OVI40) && !defined(RF_BRD_MCHF) && !defined(RF_BRD_LAPWING)
        #error At least one rf board must be selected: RF_BRD_MCHF, RF_BRD_OVI40, RF_BRD_LAPWING
    #else
        #if defined(RF_BRD_OVI40)
            #include "UHSDR_RF_ovi40_config.h"
        #endif
        #if defined(RF_BRD_MCHF)
            #include "UHSDR_RF_mchf_config.h"
        #endif
    #endif
#endif

#include "uhsdr_types.h"

//************DEFAULT_VALUES_IF_NOT_SET_IN_BOARD_CONFIG_FILES**********//

#if !defined(TRX_NAME)
    #define TRX_NAME "mcHF QRP"
#endif //TRX_NAME

#if !defined(TRX_ID)
    #define TRX_ID "mchf"
#endif // TRX_ID

#if !defined(TRX_HW_LIC)
    #define TRX_HW_LIC "CC BY-NC-SA 3.0"
    #define TRX_HW_CREATOR "K. Atanassov, M0NKA, www.m0nka.co.uk"
#endif // TRX_HW_LIC

#if !defined(__MCHF_SPECIALMEM)
    #define __MCHF_SPECIALMEM
#endif

#if !defined(__UHSDR_DMAMEM)
    #define __UHSDR_DMAMEM
#endif

#if !defined(DEVICE_STRING)
    #define DEVICE_STRING TRX_NAME " Transceiver"
#endif

/***
 * Please document all switches/parameters with what they are supposed to do and what values they can have.
 * Please use proper naming:
 * For capabilities of the software which can be enabled and disabled
 * use USE_<CAPABILITY/FEATURENAME>
 *
 * These should be defined using #define USE_CAPABILITY
 * or left undefined if not enabled so that these can be checked using #ifdef
 *
 * For related parameters DON'T USE USE_...
 *
 * In an ideal world please use PAR_<CAPABILITY/FEATURE>_<PARAMETERNAME> (we haven't done that yet)
 * Please don't define constant or local parameters here, only those a user (!) is supposed to change as part of
 * configuring a specific build variant.
 *
 */

// Fast convolution filtering: the RX selectivity path replaces the Hilbert pair's shaping with a
// partitioned FFT convolution.  DD4WH, 2018_08_18.  It sat here labelled "experimental" for years with
// the RX interpolation compiled out underneath it, so it could not have worked; that is fixed and the
// filter is now measured rather than described - see support/digi/README.md for the passband, latency
// and RAM table and for the geometry knobs (FFT_CONVOLUTION_SIZE 64/128/256, which trade receive
// latency for skirt sharpness).  Cost, measured on a fresh link of each: 55,472 bytes of .bss and 40,836
// of stack headroom at 256, 31,920 / 64,388 at 128, 20,144 / 76,164 at 64, against 93,964 / 96,304 with
// the option off.  Note that 64 fails the probe's DC check on the wide paths: the low edge needs taps to
// be made of, and at 256 of them on a 48 kHz path there are none to spare.
//#define USE_CONVOLUTION

// OPTION - variant builds of the convolution path.  They are listed here rather than only at their
// point of use because a switch the CI sweep cannot see is how the option above stayed broken: it
// compiles, nobody builds it, and the file it lives in looks fine.
//
// CONVOLUTION_OFF_FOR_TEST: keep the sample rate, block geometry, queues, counters and debug line
// exactly as a shipping convolution image has them, and route USB/LSB/CW back to the Hilbert pair the
// stock firmware runs.  A radio that is silent on a convolution image and audible on this one has its
// fault inside the filter, not in the gain, the AGC, the mute logic or the build.
// #define CONVOLUTION_OFF_FOR_TEST
//
// CONVOLUTION_LEVEL_STATS: also track the loudest |sample| handed in and back.  This is the one part
// of the counters that costs per-sample work - two absolute values and two compares for every sample
// in the audio path - and the diagnostic it was built for (a filter moving blocks on time and outputing
// silence) is answered, so it is off unless a build asks for it.  The variables still exist and read 0.
// #define CONVOLUTION_LEVEL_STATS
//
// CONVOLUTION_LINEAR_PHASE: leave the filter's taps as the designer makes them, symmetric, instead of
// converting them to minimum phase.  The two have the same passband, skirts and stop band; what
// differs is delay.  Linear phase delays every frequency alike, by half the response - 42.6 ms for
// the 1024 taps of the default geometry at 12 kHz - and minimum phase delays the middle of the band by
// about a millisecond for SSB and four to seven for the CW filters, more towards the band edges.  This
// switch is for hearing that difference on one radio, and for a mode where equal delay matters.
// #define CONVOLUTION_LINEAR_PHASE
//
// The light SSB sideband filter: the same seam and the same job as USE_CONVOLUTION, by a 50 % overlap-
// add of Blackman-windowed transforms with a rectangular band mask - no partition history, no minimum-
// phase design, no time-domain FIR.  It replaces the two 199-tap Hilbert FIRs in USB/LSB/CW and leaves
// every other mode alone - the same modes and the same seam as the convolution filter, so the two never
// both run and a build may have both compiled in.
//
// Measured, with the audio interrupt's real 32-sample slices: the rejected sideband sits at -136 to
// -142 dB across the 1.8/2.4/2.7/3.0 kHz paths and the passband reconstructs to 2.6e-07..3.4e-07, which
// is float32's own floor.  That beats the Hilbert pair (-75 dB) and the partitioned convolution
// (-110 dB) on image rejection while being the cheaper of the three: one transform pair per 256
// samples, no tap history, no minimum-phase design.
//
// Two properties to know when choosing a filter path.  The band edges are quantised to the transform's
// bins - 23.4 Hz at 12 kHz, 5.9 at 48 - so the edges land on a bin boundary rather than exactly where
// the path asks: a 300 Hz CW path measures 0..305 Hz.  That blunts the skirt rather than the passband,
// and less than it sounds: the 300 Hz path is 0 dB at its centre, +1.9 dB at +250 Hz and -72 dB at
// +500 Hz.  A tone that falls between two bins is a different matter: it is spread across the mask edge
// by the transform itself and reads poorly, which is a property of any FFT of this length.  The seam
// answers one whole frame (512 samples, 42.7 ms at 12 kHz) behind its input - NOT one hop: block k is
// built from frame k, whose second half is block k+1, so it cannot be finished until block k+1 exists.
// Against 8.25 ms for the Hilbert pair and 11-15 for the convolution this is the delay the operator
// hears, and it is the one number in this filter that got worse rather than better.
//
// The delay is the window's support, not bookkeeping: sample n = m*H + r needs frame m inverted, and
// frame m (blocks m, m+1) cannot be cut before block m+1 fills, so nothing leaves before (m+2)*H.
// Measured at 256/512/1024 the seam answers exactly WOLA_FFT_SIZE less one slice late at every size -
// the delay tracks the window, and an attempt to serve a block a hop earlier reconstructed at 1.6 dB
// because the block it served was missing half its samples.  The only lever is the FFT size itself:
// 256 would halve the delay to 21.3 ms, at 77.9 dB of sideband separation at the worst point - above
// the 65 dB floor, but 11.9 dB short of what 512 delivers there, with a -6 dB edge 1.9 bins out
// instead of 1.5.  See audio_wola.h for the three numbers the design is built on.
// OPT_DISABLE_WOLA, on the build command line, compiles the filter out entirely; it is the A/B
// lever for the L%/P% load readout, which the host arithmetic has never confirmed on hardware.
#ifndef OPT_DISABLE_WOLA
#define USE_WOLA_FILTER
#endif

// The transform WOLA uses, in complex points.  This is the one dial between cost and edge resolution:
// the arithmetic per sample is proportional to log2(size), while the bin width is rate/size.  Note that
// this does NOT halve the work: log2(512)/log2(256) is 9/8, so halving the size saves about an eighth
// of the arithmetic and doubles the granularity.  At 12 kHz, 512 gives 23.4 Hz bins and 256 gives 46.9.
// Measured by support/digi/wola_probe (make -C support/digi wola-check): 323.09 arithmetic operations
// per audio sample at 512, 290.34 at 256, against 796 for the Hilbert pair - so 10 % less arithmetic,
// against less sideband rejection on a 2.7 kHz band: the worst point falls from 89.8 dB (512) to 77.9
// (256), and at 400 Hz the gap is 47 dB, because 512 is there at the float32 arithmetic floor and 256
// is not - plus a -6 dB edge 1.9 bins out instead of 1.5.  Both sizes were re-measured after the
// harness's correlation window was fixed; the 66.8/59.8 pair this comment used to carry was the
// window's, not the filters'.  That is a poor trade and the reason the size
// stays at 512; it is worth revisiting only on a processor that cannot afford the 33 operations.
//
// Measured across every filter path, a bin-centred tone in the passband: 512 and 256 are
// indistinguishable for SSB1.4k..10k (-133 to -152 dB either way), because those bands are 30 to 215
// bins wide.  The narrow CW paths are where it shows, and only in the *transition*: on the 300 Hz
// path, a tone at +350 Hz is -17.1 dB at 512 and -4.5 dB at 256, while rejection further out stays
// usable (-68.7/-55.7 at +500 Hz, -95.4/-81.2 at +1 kHz).  Halve the size if the processor needs it,
// not for the sideband rejection.
//#define WOLA_FFT_SIZE 512
//#define WOLA_PAIRS   6

// CONVOLUTION_MEASURE: what the filter costs on real hardware, in DWT cycles and stack pointer values,
// printed on the debug overlay and readable as globals.  It answers the three questions that decide
// whether USE_CONVOLUTION can stop being a build option: how much audio a filter change eats (the
// design runs with the RX processor held off, so this is a hole in what you hear, not a background
// cost), what one block of filtering costs in the PendSV worker and in the audio interrupt, and how far
// the stack gets from the .bss the filter just grew.  Costs one clock read per call, so measure with it
// on and ship with it off.  See support/digi/README.md, "The measurement build", for the thresholds and
// for what to write down.
// #define CONVOLUTION_MEASURE

// WOLA_MEASURE: the same questions asked of the WOLA filter - DWT cycles for the interrupt's two
// ends, for the worker's inverse transform, and for designing a mask.  A separate switch so that a
// measurement build does not grow the other filter, and so that both sets of numbers can be taken on
// one radio and compared rather than argued about.  Read them from the debug overlay or as globals:
// wola_meas_isrin_cyc_max, wola_meas_isrout_cyc_max, wola_meas_worker_cyc_max (the peak of a pass),
// wola_meas_worker_cyc_last (the most recent one) and wola_meas_design_cyc_max.  Costs one clock read
// per call, so measure with it on and ship with it off.
// #define WOLA_MEASURE

// old LMS noise reduction
// will probably never used any more
//#define OBSOLETE_NR

// this switches on the autonotch filter based on LMS algorithm
// leave this switched on, until we have a new autonotch filter approach
#define USE_LMS_AUTONOTCH

// save processor time for the STM32F4
// changes lowpass decimation filters to 89 taps instead of 199 taps
// because they run at 48ksps, this is a considerable decrease in processing power
#ifdef STM32F4
//#define USE_SMALL_HILBERT_DECIMATION_FILTERS
#endif

// save processor time for the STM32F4
// changes lowpass decimation filters to 89 taps instead of 199 taps
// because they run at 48ksps, this is a considerable decrease in processing power
// this is ONLY relevant for STM32F4 which has SPI !
// in those machines when enabling NR and other features, ui slows down . . .
// thus we should enable the small decimation filter in those machines

/**
 * This parameter disables certain features / capabilites in order to achieve a minimum build size for
 * the 192k ram / 512k flash STM32F4 machines. Unless you have such a machine, leave this disabled.
 */
// #define IS_SMALL_BUILD

#if !defined(IS_SMALL_BUILD)
    #define USE_8bit_FONT
    #define USE_PREDEFINED_WINDOW_DATA

#endif // IS_SMALL_BUILD

// some special switches
//#define   DEBUG_BUILD

// if enabled the alternate (read new and better) noise reduction is active
// this is the standard NR now (Febr 2018)
#define USE_ALTERNATE_NR

// you may optionally define the list of supported GFX drivers externally
// if you just define EXTERNAL_USE_GFX_CONFIG and no USE_GFX_...
// you will get a headless system using a dummy display driver
#ifndef EXTERNAL_USE_GFX_CONFIG
    #define USE_GFX_ILI932x
    #define USE_GFX_ILI9486
    // SSD1289 support is not yet working, also requires USE_GFX_ILI932x to be enabled for now.
    // #define USE_GFX_SSD1289
    #define USE_DISP_480_320
    #if defined(STM32F7) || defined(STM32H7)
      #define USE_GFX_RA8875
    #endif
#endif

#define USE_FFT_1024

// OPTION
#define USE_RTTY_PROCESSOR

// OPTION
// Streaming NAVTEX / SITOR-B reception, drivers/digi/sitor_rx.c, selected as a digital mode ("NAVX")
// alongside RTTY and BPSK and fed from the same 12 kHz decimated audio the RTTY modem uses; received
// characters go to the same one-line text strip.  It is off by default because one receiver instance
// costs 28,296 bytes of .bss at the default grid - the grid of candidate bit clocks, which is what makes
// the mode lock down to 10 dB of noise and also what makes it expensive.  See support/digi/README.md for
// the measurement table and for what is still missing before this is a comfortable way to receive NAVTEX.
// #define USE_NAVTEX

// OPTION
// Streaming Hellschreiber (Feld-Hell) reception, drivers/digi/hell_rx.c, selected as a digital mode
// ("HELL") alongside RTTY, BPSK and NAVX and fed from the same 12 kHz decimated audio the RTTY modem
// uses.  The receiver prints the raster into the waterfall's space, since the board has no other area
// wide enough for a picture.  Reception only: there is no Hell modulator, so TX in this mode is the
// analog path.  It is off by default because one receiver instance costs 4,560 bytes of .bss - the grid
// of candidate pixel clocks - a fifth of what the NAVX receiver's grid costs (28,296), and because the
// mode has no on-air capture behind it yet: see
// support/digi/README.md for the table and for the seam the exact-nominal row still shows.
// #define USE_HELL_PROCESSOR

// OPTION
// MFSK16 and MFSK8, the two members of the ZL1BPU/IZ8BLY family.  Both are the same receiver
// (drivers/digi/mfsk_rx.c) with a different tone geometry, so one switch adds both modes and the panel
// offers whichever the build has. Off by default because of the RAM: sizeof(MfskRx) is 8,372 bytes
// measured as a file-scope instance - 30 % of what the NAVX receiver costs (28,296) and nearly twice
// what Hellschreiber costs (4,560) - and the F407 has 128 kB of it in every configuration.
// What is bought for that is graded by "make -C support/digi mfsk-stream": exact text from the third
// character of a clean MFSK16 message on, 7.7 % character error
// at 3 dB, and a symbol clock that follows a station 1 % off its nominal rate - which the reference
// modem, fitted to the whole take, cannot do because it has no clock to follow.  It also loses the lock
// at -16 dB, where the whole-take modem still decodes: the straddles that mark the symbol boundaries are
// what the streaming receiver runs on, and at that SNR they stop arriving.  See support/digi/README.md.
// #define USE_MFSK_PROCESSOR

// OPTION
// Olivia, the third member of the same comb family (drivers/digi/olivia_rx.c): 32 tones 31.25 Hz apart,
// one symbol every 384 samples at the digi seam's 12 kHz, and each character spread across a 64-symbol
// Hadamard block. Cheapest of the three text receivers - sizeof(OlRx) is 4,296 bytes, and the compiled
// object contributes 4,292 bytes of text and 132 of .bss - so the reason it is off by default is not RAM
// but maturity: nothing has been heard off-air yet, only the synthesised grades.
// Its latency is what an operator notices: a block is 64 symbols, which at 31.25 Bd is two seconds, and
// five characters arrive at once when the block completes. Graded by "make -C support/digi olivia-stream":
// 0.0 % character error from clean audio down to 12 dB below the noise, and 0.0 % against 2-, 8- and
// 20-symbol RFI bursts falling inside a block. See support/digi/README.md.
// #define USE_OLIVIA_PROCESSOR

// The modes that print received text in place of the waterfall share one page and one drawer
// (UiDriver_NavtexPutChar and friends). Named once here because the alternative was repeating this
// disjunction at every drawing and dispatch site, with each new text mode having to be added to all of them.
#if defined(USE_NAVTEX) || defined(USE_MFSK_PROCESSOR) || defined(USE_OLIVIA_PROCESSOR)
#define USE_DIGI_TEXT_PAGE
#endif

// OPTION
#define USE_USBHOST
#ifdef USE_USBHOST
    // define additional USBHOST related "switches" only here!
    // #define USE_USBDRIVE
    #define USE_USBKEYBOARD
#endif


// use the STM32 internal RTC with an external quartz and
// M1 and F3 connected to PD14 and PD15 (D0 and D1 of LCD) instead of PC14 and PC15 (to which the 32768 Hz quartz has to be connected)
#define USE_RTC_LSE

// multiple oscillators may be enabled, but only the first detected oscillator is issued
// i.e. there is currently only support for a single oscillator in a TRX.
// Support for LO based on SI570
#define USE_OSC_SI570
// Support for LO based on SI5351
#define USE_OSC_SI5351A
// RS-928 Plus variant: Si5351A-only LO.  Build with -DR928_PLUS; not enabled
// by default because it changes the LO clocking, not the receive filter.
//#define R928_PLUS
// Support for DUC/DDC board
#define USE_OSC_DUCDDC

// OPTION TO USE FLASH BASED CONFIGURATION STORAGE
#define USE_CONFIGSTORAGE_FLASH

// Option: If defined, high priority tasks are executed in the context of an PendSV interrupt
// which gives finishing these tasks a priority over "normal", less real-time critical longer running user control tasks
// such as display redraw.
// In general this should be defined but in case of issues one may want to execute High Prio tasks not concurrently
// to normal tasks, comment this in this case and see if the issue goes away. But this may cause other problems
// of course.
#define USE_PENDSV_FOR_HIGHPRIO_TASKS

// OPTION: Enable handling of TX/RX switching in an interrupt. Provides very low latency switching
// EXPERIMENTAL !!!
#define USE_HIGH_PRIO_PTT

// OPTION: IQ signal path now use 24bit samples from/to the codecs instead of the default 16bit. Slightly increases RAM usage (+0.5 - 1k).
// will finally work both on single and dual codec configurations.
#define USE_32_IQ_BITS
#define USE_32_AUDIO_BITS

// OPTION: Instead of band names for memories and enabling only band memories which are supported
// by the current RF board, use all available memories
// this changes the displayed memory name to Mem<Num> instead of Bnd<Wavelength>
#ifdef RF_BRD_LAPWING
    #define USE_MEMORY_MODE
    #define DEFAULT_MEMORY_FREQ (1240000000)
#endif

// for now: These are fixed.
#define IQ_SAMPLE_RATE (48000)
#define AUDIO_SAMPLE_RATE (48000)

// a lot of code pieces assume that this frequency
// is 1500 Hz, so don't change
#define IQ_INTERRUPT_FREQ (1500)

// we process one dma block of samples at once
// block sizes should be a power of two
// a lot of code process information in these blocks
#define IQ_BLOCK_SIZE (IQ_SAMPLE_RATE/IQ_INTERRUPT_FREQ)
#define AUDIO_BLOCK_SIZE (AUDIO_SAMPLE_RATE/IQ_INTERRUPT_FREQ)

// use for clocking based on DMA IRQ
#define SAMPLES_PER_DMA_CYCLE   (IQ_BLOCK_SIZE)
#define SAMPLES_PER_CENTISECOND (IQ_SAMPLE_RATE/100)




#if (IQ_SAMPLE_RATE) != 48000
    #error Only 48k sample frequency supported (yet).
#endif
#if (IQ_BLOCK_SIZE * 1500) != IQ_SAMPLE_RATE
    #error Audio Interrupt Frequency must be 1500.
#endif
#if (IQ_SAMPLE_RATE/IQ_BLOCK_SIZE) != (AUDIO_SAMPLE_RATE/AUDIO_BLOCK_SIZE)
    #error IQ Interrupt frequency must be idential to Audio Interrupt Frequency
#endif


//******************************CONFIGURATION_LOGIC_CHECKS************************************//

#if !defined(USE_OSC_SI570) && !defined(USE_OSC_SI5351A) && !defined(USE_OSC_DUCDDC)
    #error At least one of supported oscillators should be enabled.
#endif

#if !defined(USE_PENDSV_FOR_HIGHPRIO_TASKS) && defined(USE_HIGH_PRIO_PTT)
#error USE_HIGH_PRIO_PTT requires USE_PENDSV_FOR_HIGHPRIO_TASKS
#endif

#if defined(USE_32_IQ_BITS) && CODEC_NUM == 1
    #define USE_32_AUDIO_BITS
#endif

#if !defined(USE_GFX_ILI932x) && !defined(USE_GFX_ILI9486)
#warning Both USE_GFX_ILI932x and USE_GFX_ILI9486 are disabled, no display driver will be available!
#endif

#if defined(UI_BRD_MCHF) && defined(USE_TWO_CHANNEL_AUDIO)
#error UI_BRD_MCHF does not permit USE_TWO_CHANNEL_AUDIO
#endif

#if CODEC_NUM == 1 && (defined(USE_32_IQ_BITS) &&  !defined(USE_32_AUDIO_BITS)) || (!defined(USE_32_IQ_BITS) &&  defined(USE_32_AUDIO_BITS))
#error With only one codec bit width of iq and audio must match, either define both USE_32_IQ_BITS and USE_32_AUDIO_BITS or none
#endif

#endif

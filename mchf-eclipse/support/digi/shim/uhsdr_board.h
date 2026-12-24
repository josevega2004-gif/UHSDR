/* Host stand-in for the board header. The firmware sources included here only need the build
 * switches, which the bench passes on the command line (-DUSE_RTTY_PROCESSOR, -DRF_BRD_MCHF, ...).
 * Deliberately no hardware registers, no CMSIS, no HAL. */
#ifndef DIGI_BENCH_UHSDR_BOARD_H
#define DIGI_BENCH_UHSDR_BOARD_H
#define HOST_BENCH 1

// Placement attribute, mirrored as empty: the bench has no core-coupled memory, and the real header's
// own fallback (uhsdr_board_config.h) does the same. Firmware sources tagged with it must still
// compile here.
#ifndef __MCHF_SPECIALMEM
#define __MCHF_SPECIALMEM
#endif

// The demodulation modes are not a hardware detail and the bench has to check code that switches on
// them, so it takes the real list from hardware/ rather than keeping a copy that could disagree.
#include "../../hardware/uhsdr_demod_modes.h"
// the state stand-ins name float32_t and ulong, which the real uhsdr_types.h owns (and which is
// host-clean: it wants arm_math.h for the sample types, which this shim provides)
#include "../../hardware/uhsdr_types.h"

/* The Kenwood CAT bench compiles cat_kenwood.c, which reads and writes the radio's state - fields the
 * real firmware gets from uhsdr_board.h and radio_management.h, neither of which compiles on a host
 * (the board header pulls the MCU headers, the radio-management header pulls this very board header).
 * The stand-ins below carry exactly the fields the module touches and none of the hardware around
 * them; when the module starts touching another field, the bench build breaks here and this list
 * grows by that one field.  The types deliberately keep the real names so the module's code reads
 * unchanged on both sides. */
#ifndef DIGI_BENCH_UHSDR_BOARD_NO_STATE

/* audio_filter.h's own include of uhsdr_types.h resolves against this shim's include order, and the
 * enum it carries (FILTER_MODE_CW..) is host-clean - but the shim is also included by benches that
 * do not pull audio_filter.h first, so the dimension the filter memory needs is guarded here. */
#include "../../drivers/audio/audio_filter.h"

#define TRX_MODE_RX             0
#define TRX_MODE_TX             1
#define RX_AUDIO_MIC            0
#define RX_AUDIO_SPKR           1
#define FLAGS1_CAT_IN_SANDBOX   0x800

// The DSP_*_ENABLE bits come from the real audio_driver.h, which the bench compiles; the filter
// memories' dimensions come from audio_filter.h via audio_driver.h. Nothing here redefines them.

typedef struct Gain_s
{
    uint8_t value;
    uint8_t max;
    uint8_t value_old;
    float32_t active_value;
} Gain;

typedef struct DialFrequency
{
    ulong tune_new;                 // requested dial value in Hz, the only field the CAT path reads
} DialFrequency;

typedef struct TransceiverState
{
    uint8_t dmod_mode;
    uint8_t txrx_mode;
    uint8_t cw_lsb;
    uint16_t flags1;
    uint8_t cat_protocol;
    uint8_t cat_band_index;
    uint16_t conv_cut_low_hz;
    uint16_t conv_cut_high_hz;
    struct { uint8_t band_mode; } *band;
    struct
    {
        uint16_t active;            // the DSP feature bitmask, DSP_*_ENABLE bits
        uint8_t  nb_setting;        // noise blanker strength, 0..15
    } dsp;
    Gain rx_gain[2];
    uint8_t filter_path;                                        // active path index into FilterPathInfo
    const FilterPathDescriptor* filters_p;                      // the chain's pointer into the same table
#define FILTER_PATH_MEM_MAX 5                                   // hardware/uhsdr_board.h owns the real one
    uint16_t filter_path_mem[FILTER_MODE_MAX][FILTER_PATH_MEM_MAX];  // last used path per filter mode
} TransceiverState;

extern TransceiverState ts;
extern DialFrequency    df;

#endif  // DIGI_BENCH_UHSDR_BOARD_NO_STATE

#endif

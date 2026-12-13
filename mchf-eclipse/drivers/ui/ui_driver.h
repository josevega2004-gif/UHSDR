/*  -*-  mode: c; tab-width: 4; indent-tabs-mode: t; c-basic-offset: 4; coding: utf-8  -*-  */
/************************************************************************************
 **                                                                                 **
 **                                        UHSDR                                    **
 **               a powerful firmware for STM32 based SDR transceivers              **
 **                                                                                 **
 **---------------------------------------------------------------------------------**
 **                                                                                 **
 **  File name:                                                                     **
 **  Description:                                                                   **
 **  Last Modified:                                                                 **
 **  Licence:		GNU GPLv3                                                      **
 ************************************************************************************/

#ifndef __UI_DRIVER_H
#define __UI_DRIVER_H

#include "uhsdr_board.h"


// used by UpdateFrequency* family of functions
enum UpdateFrequencyMode_t
{
    UFM_AUTOMATIC = 0,
    UFM_LARGE,
    UFM_SMALL_RX,
    UFM_SMALL_TX,
    UFM_SECONDARY

};


// SI570 startup value (receive freq * 4)
//#define 	STARTUP_FREQ					112000000
#define 	STARTUP_FREQ					56000000

#define 	T_STEP_1HZ						1
#define 	T_STEP_10HZ						10
#define 	T_STEP_100HZ					100
#define 	T_STEP_500HZ					500
#define 	T_STEP_1KHZ						1000
#define 	T_STEP_5KHZ						5000
#define 	T_STEP_9KHZ						9000
#define 	T_STEP_10KHZ					10000
#define 	T_STEP_100KHZ					100000
#define		T_STEP_1MHZ						1000000		// Used for transverter offset adjust
#define		T_STEP_10MHZ					10000000	// Used for transverter offset adjust
//
enum
{
    T_STEP_1HZ_IDX = 0,
    T_STEP_10HZ_IDX,
    T_STEP_100HZ_IDX,
    T_STEP_500HZ_IDX,
    T_STEP_1KHZ_IDX,
    T_STEP_5KHZ_IDX,
    T_STEP_9KHZ_IDX,
    T_STEP_10KHZ_IDX,
    T_STEP_100KHZ_IDX,
    T_STEP_1MHZ_IDX,
    T_STEP_10MHZ_IDX,
    T_STEP_MAX_STEPS
};

//#define 	MAX_STEPS						6

// S meter
#define 	S_METER_V_POS					55
#define 	S_METER_SIZE					9
#define 	S_VERTI_SIZE					10
#define 	S_LEFT_SHIFT					20
#define 	S_BLOCK_GAP						2
#define 	S_COLOR_INCR					1
#define 	S_HEIGHT_INCR					12

// Button Definitions
#define 	BUTTON_NONE						0
#define		BUTTON_PRESS_DEBOUNCE			75		// time to debounce normal button press
#define 	BUTTON_HOLD_TIME				1000	// time of press-and-hold
#define 	AUTO_BLINK_TIME					200000
#define		DEBOUNCE_TIME_MAX				50000	// ceiling time of debounce counter to prevent overflow

typedef struct KeypadState
{
    // Actual time the button is pressed
    ulong	debounce_time;

    // ID of button as GPIO bit
    ulong	button_id;

    // Flag to indicate click event
    bool	button_pressed;

    // Flag to indicate release event
    bool	button_released;

    // Flag to indicate under process
    bool	button_processed;

    // Flag to indicate that the button had been continued to be pressed during debounce
    bool	button_just_pressed;

    // Flag to indicate that debounce check was complete
    bool	debounce_check_complete;

    // Flag to indicate a "press-and-hold" condition
    bool	press_hold;

    uchar	dummy;

} KeypadState;

#define	PRESS_HOLD_RELEASE_DELAY_TIME	10		// time after button being released before resetting press-and-hold flag

#define S_METER_MAX						34


//
// --------------------------------------------------------------------------
// Controls positions and some related colours
// --------------------

//



#define	PWR_DAMPENING_FACTOR				0.10		// dampening/averaging factor (e.g. amount of "new" reading each time) - for numerical power reading ONLY
//
// Coupling adjustment limits
//
#define	SWR_COUPLING_MIN					50
#define	SWR_COUPLING_MAX					150
#define	SWR_COUPLING_DEFAULT				100
//
//
//
#define	SWR_MIN_CALC_POWER					0.25	// Minimum forward power required for SWR calculation
//
//
#define	VSWR_DAMPENING_FACTOR				0.25		// dampening/averaging factor (e.g. amount of "new" reading each time) - for VSWR meter indication ONLY
//
#define MAX_VSWR_MOD_VALUE					75				// Maximum A/D value from FWD/REV power sensors before warning is displayed about not having done resistor modification
//
// Volt (DC power) meter
//
#define POWER_SAMPLES_CNT					32
//

//
#define	VOLTMETER_ADC_FULL_SCALE			4095
//
//
// Power supply
typedef struct PowerMeter
{
    uint32_t    pwr_aver;
    uint32_t    p_curr;

    uint32_t    voltage;

    bool        undervoltage_detected;
} PowerMeter;

typedef enum
{
    SPECTRUM_BLANK = 0,
    SPECTRUM_WATERFALL = 1,
    SPECTRUM_SCOPE = 2,
    SPECTRUM_DUAL = 3
} SpectrumMode_t;

typedef struct
{
	uint8_t dmod_mode;
	uint8_t digital_mode;
} ui_driver_mode_t;
//
// --------------------------------------------------------------------------
// Exports
void 	UiDriver_Init(void);
void 	UiDriver_TaskHandler_MainTasks(void);

void 	UiDriver_CreateTemperatureDisplay(void);
void 	UiDriver_UpdateFrequency(bool force_update, enum UpdateFrequencyMode_t mode);
void    UiDriver_FrequencyUpdateLOandDisplay(bool full_update);
void    UiDriver_RefreshEncoderDisplay(void);
void    UiDriver_DrawFButtonLabel(uint8_t button_num, const char* label, uint32_t label_color) ;
void 	UiDriver_DisplayFreqStepSize(void);
void 	UiDriver_DisplayDemodMode(void);
void	UiDriver_LcdBlankingStartTimer(void);
void    UiDriver_SpectrumChangeLayoutParameters(void);

void UiDriver_DebugInfo_DisplayEnable(bool enable);

void UiDriver_ChangeTuningStep(uchar is_up);
void UiDriver_UpdateDisplayAfterParamChange(void);
void UiDriver_UpdateDemodSpecificDisplayAfterParamChange(void);
void UiDriver_SetDemodMode(uint8_t new_mode);
void UiDriver_SetDigitalMode(uint8_t new_digital_mode);

void UiDriver_StartUpScreenInit(void);
void UiDriver_StartUpScreenFinish(void);

void UiDriver_DoCrossCheck(int16_t cross[]);
void UiAction_ToggleVfoAB(void);
void UiDriver_SetSplitMode(bool mode_active);


void UiDriver_StartupScreen_LogIfProblem(bool isError, const char* txt);

void UiDriver_BacklightDimHandler(void);

void UiDriver_TextMsgPutChar(char ch);

#ifdef USE_DIGI_TEXT_PAGE // one place decides which modes print text: hardware/uhsdr_board_config.h
#define NAVTEX_PAGE_MAX 512      // two pages of characters: more than any screen can show, and the
                                 // drawer decides how many rows and columns fit from the font

/* NAVTEX received text, kept in a page of its own.
 *
 * This exists because the radio has exactly one received-text facility - the 44-character strip that
 * UiDriver_TextMsgPutChar writes and system messages also write - and a transmission that takes a
 * minute to send is destroyed by a menu action in the middle of it.  The page is separate, so a
 * message change can no longer erase a station.
 *
 * The producer is the audio interrupt, so it does nothing but store bytes: no drawing, no allocation,
 * no length that could disagree with the geometry the drawer computes from the font.  When the page is
 * full the oldest line is dropped, which is the same rule a paper printer has.
 */
void UiDriver_NavtexPutChar(char ch);
void UiDriver_NavtexClear(void);
uint16_t UiDriver_NavtexTake(char* out, uint16_t max);   // drawer: copy and clear the dirty flag

// The receiver's own opinion, carried into the UI alongside the characters.  It is passed in rather
// than read from the receiver because the receiver belongs to the audio path and its instance is not
// the display's to reach - and because the status line is the one thing that tells an operator whether
// silence means nobody is transmitting or the clock has not been found.
void UiDriver_NavtexStatus(uint8_t locked, float confidence, uint32_t chars);
void UiDriver_NavtexTune(float hz);
uint8_t UiDriver_NavtexLocked(void);
float UiDriver_NavtexConfidence(void);
float UiDriver_NavtexTuneHz(void);
uint32_t UiDriver_NavtexChars(void);
#endif

#ifdef USE_HELL_PROCESSOR
#define HELL_PAGE_MAX 512       // pixel columns kept for the drawer: wider than any screen this builds
                                // for, so the paper always fills the line it is given

/* Hellschreiber received raster, kept as one row of paper.
 *
 * The mode has no alphabet, so there is nothing here to print as text: what the receiver produces is
 * pixel *columns*, seven pixels each, and the only faithful way to show them is as pixels.  One LCD
 * pixel per Hell pixel is used, which is deliberately the same footprint as the radio's own 5x7 font,
 * so a glyph occupies the space of a character.  The drawer puts the newest column at the right hand
 * end of the line and the rest moves left as it ages, which is the paper feed of every Hell display.
 *
 * The producer is the audio interrupt and stores one byte per column: no drawing, no allocation, no
 * geometry.  Grouping columns into characters is not done anywhere in this path, because the mode
 * gives no character boundary to group on - see drivers/digi/hell_rx.h.
 */
void UiDriver_HellPutColumn(uint8_t bits);
void UiDriver_HellClear(void);
uint16_t UiDriver_HellTake(uint8_t* out, uint16_t max);    // newest columns, oldest first, clears dirty
uint8_t UiDriver_HellDirty(void);             // nothing arrived since the last UiDriver_HellTake

// The receiver's own state, carried the same way NAVTEX carries it: the status line is what tells an
// operator that silence means the clock was not found rather than that nothing is being transmitted,
// and `period_q7` is the pixel clock in 1/128 samples, which is the number that separates a station
// running at 122.5 Bd from one running at some other rate.
void UiDriver_HellStatus(uint8_t locked, float confidence, int period_q7);
uint8_t UiDriver_HellLocked(void);
float UiDriver_HellConfidence(void);
int UiDriver_HellPeriodQ7(void);
uint32_t UiDriver_HellColumns(void);
#endif
void UiDriver_TextMsgPutSign(const char *s);
void UiDriver_TextMsgDisplay(void);
void UiDriver_TextMsgClear(void);
void UiDriver_DisplayFButton_F1MenuExit(void);

void UiDriver_SetSpectrumMode(SpectrumMode_t mode);
SpectrumMode_t UiDriver_GetSpectrumMode(void);

//some exports for layout definitions
void UiAction_ChangeLowerMeterUp(void);
void UiAction_ToggleWaterfallScopeDisplay(void);
void UiAction_ChangeSpectrumSize(void);
void UiAction_ChangeSpectrumZoomLevelDown(void);
void UiAction_ChangeSpectrumZoomLevelUp(void);
void UiAction_CheckSpectrumTouchActions(void);
void UiAction_ChangeFrequencyToNextKhz(void);
void UiAction_ChangeDemodMode(void);
void UiAction_ChangePowerLevel(void);
void UiAction_ChangeAudioSource(void);
void UiAction_ChangeBandDownOrUp(void);
void UiAction_ChangeBandUpOrDown(void);
void UiAction_ChangeDigitalMode(void);
void UiAction_ChangeDynamicTuning(void);
void UiAction_ChangeDebugInfoDisplay(void);
void UiAction_CycleDebugInfoDisplay(void);
void UiAction_ChangeRfModPresence(void);
void UiAction_ChangeVhfUhfModPresence(void);
void UiAction_ChangeFrequencyByTouch(void);
void Codec_RestartI2S(void);
uint32_t UiDriver_GetActiveDSPFunctions(void);
void UiDriver_UpdateDSPmode(uint8_t new_dsp_mode);
bool UiDriver_CheckTouchRegion(const UiArea_t* tr_p);
void UiDriver_Power2String(char* txt, size_t txt_len,uint32_t power_mW);

uint32_t UiDriver_GetNBColor(void);

void UiDriver_InitBandSet(void);
void UiDriver_SelectBandMemory(uint16_t vfo_sel, uint8_t new_band_index);


void UiDriver_Callback_AudioISR(void);

// Items that are timed using ts.sysclock (operates at 100 Hz)
//
#define	DSP_STARTUP_DELAY					350		// Delay, in 100ths of seconds, after startup, before allowing DSP NR or Notch to be enabled.
#define	DSP_REENABLE_DELAY					13		// Delay, in 100ths of seconds, after return to RX before allowing DSP NR or Notch to be re-enabled
#define	DSP_BAND_CHANGE_DELAY				100		// Delay, in 100ths of a second, after changing bands before restoring DSP NR
//
#define TUNING_LARGE_STEP_MUTING_TIME_DSP_ON	5	// Delay, in 100ths of a second, for audio to be muted after a "large" frequency step (to avoid audio "POP") when DSP on
#define TUNING_LARGE_STEP_MUTING_TIME_DSP_OFF	3	// Delay, in 100ths of a second, for audio to be muted after a "large" frequency step (to avoid audio "POP") when DSP on
#define	RX_MUTE_START_DELAY					(DSP_STARTUP_DELAY + TUNING_LARGE_STEP_MUTING_TIME_DSP_ON)	// establish earliest time after system start before audio muting will work
//
#define	THREAD_TIMING_DELAY					1				// Delay, in 100ths of a second, between thread tasks
//
#define TXRX_SWITCH_AUDIO_MUTE_DELAY_DEFAULT     1          // Default, in 100ths of a second, that audio will be muted after PTT (key-up/key-down) to prevent "clicks" and "clunks"
#define	TXRX_SWITCH_AUDIO_MUTE_DELAY_MAX	25			// Maximum delay, in 100ths of a second, that audio will be muted after PTT (key-up/key-down) to prevent "clicks" and "clunks"


// UI Driver State machine definitions
enum
{
    STATE_S_METER = 0,
    STATE_HANDLE_POWERSUPPLY,
    STATE_LO_TEMPERATURE,
    STATE_TASK_CHECK,
    STATE_UPDATE_FREQUENCY,
    STATE_PROCESS_KEYBOARD,
    STATE_DISPLAY_SAM_CARRIER,
    STATE_MAX
};

//
// Used for press-and-hold "temporary" step size adjust
//
#define	STEP_PRESS_OFF						0
#define	STEP_PRESS_MINUS					1
#define	STEP_PRESS_PLUS						2
//


// ------------------------------------------------
// Keypad state
extern __IO KeypadState				ks;

// ------------------------------------------------
// Power supply meter
extern PowerMeter				pwmt;

// ------------------------------------------------

extern const ulong tune_steps[T_STEP_MAX_STEPS];

#endif

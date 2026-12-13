/*  -*-  mode: c; tab-width: 4; indent-tabs-mode: t; c-basic-offset: 4; coding: utf-8  -*-  */
/************************************************************************************
**                                                                                 **
**                               mcHF QRP Transceiver                              **
**                             K Atanassov - M0NKA 2014                            **
**                                                                                 **
**---------------------------------------------------------------------------------**
**                                                                                 **
**  File name:                                                                     **
**  Description: Simple Timing Profiler                                                                   **
**  Last Modified:                                                                 **
**  Licence:        GNU GPLv3                                                      **
************************************************************************************/

#ifndef __PROFILING_H
#define __PROFILING_H

typedef enum {
    ProfileAudioInterrupt = 0,
    ProfileTP1,
    ProfileTP2,
    ProfileTP3,
    ProfileTP4,
    ProfileTP5,
    ProfileTP6,
    ProfileTP7,
    ProfileTP8,
    ProfileTP9,
    ProfileNoiseBlanker,
    ProfileNoiseReductionFftForward,
    ProfileNoiseReductionFftInverse,
    // The PendSV that follows an audio interrupt, timed against the clock reading the interrupt
    // stamped into the two events below.  See profileFrameStamp().
    ProfileHighPrioThread,
    // Not durations but the timestamps of one audio interrupt, so that a handler which runs in two
    // pieces on two preemption levels can be measured as one: .start is the interrupt taking the DMA
    // buffer, .stop is the PendSV that released it, and the frame is that difference.  Counted and
    // peak-stamped like the others but never duration-summed, because a sum of absolute clock values
    // is meaningless; read them with profileFrameCycles().
    ProfileAudioFrameStamp,
    ProfileAudioFrameDone,
    EventProfileMax
} ProfiledEventNames;

typedef struct {
    uint32_t count;
    uint32_t start;
    uint32_t stop;
    uint64_t duration; // to get average divide duration by count
    uint32_t peak;     // longest single run, in cycles.  The average is the wrong number for asking
                       // whether a handler fits in its interval: an audio interrupt that averages 60 %
                       // and peaks at 130 % misses one block in ten and sounds like a click, while one
                       // that averages 60 % flat sounds perfect.  The impulse blanker is exactly this
                       // shape - it exits cheaply when a frame has no impulse in it and runs an
                       // autocorrelation, a Levinson-Durbin recursion and two FIR passes when it does -
                       // so on a noisy band its cost is a duty cycle, not a level.
} ProfilingTimedEvent;

typedef struct {
    ProfilingTimedEvent event[EventProfileMax];
} EventProfile_t;

extern EventProfile_t eventProfile;

#define PROFILE_EVENTS
inline void profileEvent(const ProfiledEventNames pe) {
#ifdef PROFILE_EVENTS
    if (pe<EventProfileMax) {
        eventProfile.event[pe].count++;
    }
#endif
}


/***
 * How to use:
 * First start the cycle timer with profileTimeEventInit()
 * This resets the timer and makes it run.
 *
 * At any time call profileTimedEventStart(EventName)
 * to have the start being recorded
 * at the end of the event call profileTimedEventStop(EventName)
 * Duration of a single event should not be longer then 2^32 / clock frequency
 * i.e. ~25s @168 Mhz for a single event
 * total duration recorded should not be more than 2^64 cycles
 * which is quite a lot, i.e. there is no limit on that for the
 * average person in this universe
 *
 * Due to the approach multiple events can be recorded correctly but
 * outer events include the overhead of the calculation of the duration
 * only the innermost events are more or less accurate unless you time the profile functions and
 * remove the overhead later.
 */

void profileEventsTracePrint();


// INLINE IMPLEMENTATIONS

#define DWT_CYCCNT    ((volatile uint32_t *)0xE0001004)
#define DWT_CONTROL   ((volatile uint32_t *)0xE0001000)
#define SCB_DEMCR     ((volatile uint32_t *)0xE000EDFC)
#define DWT_LAR       ((volatile uint32_t *)0xE0001FB0)

static inline void profileCycleCount_reset(){
    *SCB_DEMCR   |= 0x01000000;
#ifdef STM32F7
    *DWT_LAR = 0xC5ACCE55;                // <-- added unlock access to DWT (ITM, etc.)registers
#endif
    *DWT_CYCCNT  = 0; // reset the counter
    *DWT_CONTROL = 0;
}

static inline void profileCycleCount_start()
{
    *DWT_CONTROL = *DWT_CONTROL | 1;
}

static inline void profileCycleCount_stop()
{
    *DWT_CONTROL = *DWT_CONTROL  & ~1; //
}

static inline uint32_t profileCycleCount_get()
{
    return *DWT_CYCCNT;
}

static inline void profileTimedEventInit()
{
    profileCycleCount_reset();
    profileCycleCount_start();
}

static inline void profileTimedEventStart(const ProfiledEventNames pe)
{
#ifdef PROFILE_EVENTS
    if (pe<EventProfileMax) {
        eventProfile.event[pe].start = profileCycleCount_get();
    }
#endif

}
static inline void profileTimedEventStop(const ProfiledEventNames pe)
{

#ifdef PROFILE_EVENTS
    uint32_t stop = profileCycleCount_get();
    if (pe<EventProfileMax) {
        eventProfile.event[pe].stop = stop;
        eventProfile.event[pe].count++;
        const uint32_t run = stop - eventProfile.event[pe].start;
        eventProfile.event[pe].duration += run;
        if (run > eventProfile.event[pe].peak)
        {
            eventProfile.event[pe].peak = run;
        }
    }
#endif

}
static inline void profileTimedEventReset(const ProfiledEventNames pe)
{
#ifdef PROFILE_EVENTS
    if (pe<EventProfileMax) {
        eventProfile.event[pe].start = 0;
        eventProfile.event[pe].stop = 0;
        eventProfile.event[pe].count = 0;
        eventProfile.event[pe].duration = 0;
        eventProfile.event[pe].peak = 0;
    }
#endif
}

static inline  ProfilingTimedEvent* profileTimedEventGet(const ProfiledEventNames pe)
{
    ProfilingTimedEvent* pe_ptr = NULL;
#ifdef PROFILE_EVENTS
    if (pe<EventProfileMax) {
        pe_ptr = &eventProfile.event[pe];
    }
#endif
    return pe_ptr;
}

/*
 * How long a whole audio frame takes from the interrupt that takes the DMA buffer to the PendSV that
 * hands it back, regardless of how many loops that work is split across.
 *
 * The L nn% readout used to be the audio interrupt's own time, which is all the original firmware
 * measured - and that is why moving work out of the interrupt (the partitioned convolution does, into
 * the PendSV handler UiDriver_HighPrioHandler()) makes the figure drop far more than the processor
 * load does: the work still happens, after the interrupt returns.  The interrupt and the thread it
 * pends are consecutive by construction, so one clock read at each end bounds the frame, and it bounds
 * it from both sides: whatever the thread does, finishing off the ADC's frame, is radio work as well.
 *
 * The stamp is one struct rather than two globals: it is only ever written with interrupts off (the
 * interrupt side) or from a thread the interrupt cannot re-enter (the PendSV side), which is what keeps
 * the frame valid even on a platform without a PendSV split.
 */
typedef struct {
    uint32_t start;             // clock of the audio interrupt taking the frame
    uint32_t start_cycles;      // that interrupt's own duration
    uint32_t stop;              // clock of the PendSV handing the frame back, 0 while it is in flight
    uint32_t last_cycles;       // the previous frame, start to stop
    uint64_t total_cycles;      // over frames
    uint32_t frames;            // over the same
    uint32_t peak_cycles;
} ProfilingFrameStamp;

extern ProfilingFrameStamp profileFrameStamp;

static inline void profilePrimaskSave(unsigned int* primask)
{
#ifdef __ARM_ARCH
    *primask = __get_PRIMASK();
    __disable_irq();
#else
    *primask = 0;
#endif
}

static inline void profilePrimaskRestore(unsigned int primask)
{
#ifdef __ARM_ARCH
    __set_PRIMASK(primask);
#else
    (void) primask;
#endif
}

// The audio interrupt took a DMA buffer: its start is the frame's start, and its own duration is kept
// beside it so that a frame can still be split into "interrupt" and "the rest of the processor".
static inline void profileFrameStart(uint32_t now, uint32_t isr_cycles)
{
#ifdef PROFILE_EVENTS
    unsigned int primask;
    profilePrimaskSave(&primask);
    profileFrameStamp.start = now;
    profileFrameStamp.start_cycles = isr_cycles;
    profileFrameStamp.stop = 0;
    profilePrimaskRestore(primask);
#endif
}

// The PendSV that ran for this frame is done with it, so that the readout can split the frame into the
// interrupt and the thread.  It deliberately does not close the frame: the interrupt closes it.
static inline void profileFrameMarkDone(uint32_t now)
{
#ifdef PROFILE_EVENTS
    unsigned int primask;
    profilePrimaskSave(&primask);
    profileFrameStamp.stop = now;
    profilePrimaskRestore(primask);
#endif
}

// Close the frame, and this is called from the audio interrupt that started it rather than from the
// thread that may or may not have run for it.
//
// It used to be closed at the end of the high priority task handler, which counts only the frames that
// handler ran for - and the handler is pended by the interrupt for the filter's sake, so it does not
// run at all in a mode that has no filter.  Every report of the load of AM therefore read 0%, which
// looks like a free signal path and is really an absence of measurement.  Closing the frame here means
// every block is counted whether or not anything of the thread ran for it, so the modes can be
// compared with each other - which is the whole reason the line exists.
static inline void profileFrameStop(uint32_t now)
{
#ifdef PROFILE_EVENTS
    if (profileFrameStamp.start != 0)
    {
        const uint32_t frame = now - profileFrameStamp.start;
        profileFrameStamp.last_cycles = frame;
        profileFrameStamp.total_cycles += frame;
        profileFrameStamp.frames++;
        if (frame > profileFrameStamp.peak_cycles)
        {
            profileFrameStamp.peak_cycles = frame;
        }
        profileFrameStamp.start = 0;
    }
#endif
}

// A frame still in flight is dropped rather than closed against a session that no longer exists: the
// audio interrupt stamps the next one anyway.
static inline void profileFrameReset(void)
{
#ifdef PROFILE_EVENTS
    unsigned int primask;
    profilePrimaskSave(&primask);
    profileFrameStamp.start = 0;
    profileFrameStamp.start_cycles = 0;
    profileFrameStamp.stop = 0;
    profileFrameStamp.last_cycles = 0;
    profileFrameStamp.total_cycles = 0;
    profileFrameStamp.frames = 0;
    profileFrameStamp.peak_cycles = 0;
    profileTimedEventReset(ProfileHighPrioThread);
    profileTimedEventReset(ProfileAudioFrameStamp);
    profileTimedEventReset(ProfileAudioFrameDone);
    profilePrimaskRestore(primask);
#endif
}



#endif

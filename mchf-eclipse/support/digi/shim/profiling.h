/* Host stand-in: the firmware's profiling counters are compiled out here.
 *
 * It is not entirely empty, because two of the helpers in misc/profiling.h are not about measuring
 * anything: profilePrimaskSave/Restore are the module's way of saying "no audio interrupt may land
 * inside this", and a filter that changes its geometry has to say it.  On a host there is no PRIMASK
 * and no interrupt to defer, so they collapse to nothing - which is correct rather than a stand-in:
 * a bench runs one thread at a time, so there is never a seam for an interrupt to land in.  The
 * signatures match the target's so that a caller compiled here and a caller compiled for the radio
 * are the same source.
 */
#ifndef DIGI_BENCH_PROFILING_H
#define DIGI_BENCH_PROFILING_H

static inline void profilePrimaskSave(unsigned int* primask)
{
    *primask = 0;
}

static inline void profilePrimaskRestore(unsigned int primask)
{
    (void) primask;
}

#endif

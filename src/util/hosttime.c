// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Host Time *********************************************
 * @file hosttime.c
 * @author Lubrin, Clarence, U.
 * @details The host's clock and sleep, one branch per platform.
 *
 * Clock:
 * - It must be monotonic: it only moves forward, and setting the wall clock does not move it.
 *   The callers subtract two readings, a clock that jumps would show as a guest that stalls or races.
 * - The starting point is not defined, only differences between two readings are.
 * > Windows - QueryPerformanceCounter, a tick count, and QueryPerformanceFrequency, its ticks per second
 * > Others  - clock_gettime(CLOCK_MONOTONIC)
 *
 * Sleep:
 * - The host decides when the sleeper runs again, so a sleep is always a little long.
 *   A caller that keeps time must measure again after it, not add up the lengths it asked for.
 * > Windows - Sleep, whole milliseconds. Less than one millisecond is not slept at all.
 * > Others  - nanosleep, started again with the time that is left when a signal cuts it short
 */
#include "util/hosttime.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <errno.h>
#include <time.h>
#endif

#define NS_PER_SEC 1000000000ull
#define NS_PER_MS  1000000ull

/* Host time in nanoseconds, from a clock that never jumps */
u64 host_now_ns(void) {
#ifdef _WIN32
    // The frequency is fixed while the system runs, it is asked for once
    static u64 frequency = 0;
    if(frequency == 0) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        frequency = (u64) f.QuadPart;
    }
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    u64 ticks = (u64) t.QuadPart;
    // Whole seconds and the rest are scaled apart, ticks * NS_PER_SEC alone would overflow
    return (ticks / frequency) * NS_PER_SEC
         + (ticks % frequency) * NS_PER_SEC / frequency;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64) ts.tv_sec * NS_PER_SEC + (u64) ts.tv_nsec;
#endif
}
/* Give the host CPU away for about ns nanoseconds */
void host_sleep_ns(u64 ns) {
    if(ns == 0) return;
#ifdef _WIN32
    // Sleep(0) only gives up the rest of the time slice, so a sleep under one millisecond returns at once
    Sleep((DWORD)(ns / NS_PER_MS));
#else
    struct timespec left = {
        .tv_sec  = (time_t)(ns / NS_PER_SEC),
        .tv_nsec = (long)(ns % NS_PER_SEC),
    };
    // A signal ends the sleep early and leaves the time that remains in left
    while(nanosleep(&left, &left) != 0 && errno == EINTR) { }
#endif
}

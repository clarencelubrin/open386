// SPDX-License-Identifier: GPL-2.0-or-later
/********************************************* Host Time *********************************************
 * @file hosttime.h
 * @author Lubrin, Clarence, U.
 * @details The host's clock and sleep, the only two things the emulator asks of host time.
 *          The guest keeps its own time as a cycle count. These are used to hold that count to the
 *          speed of the real world (pacing) and to limit how often a frame is drawn.
 */
#ifndef open386_UTIL_HOSTTIME_H
#define open386_UTIL_HOSTTIME_H

#include "types.h"

/* Host time in nanoseconds from a clock that never jumps. Only differences between two calls mean anything. */
u64 host_now_ns(void);
/* Give the host CPU away for about ns nanoseconds. It may sleep longer, never much shorter. */
void host_sleep_ns(u64 ns);

#endif /* open386_UTIL_HOSTTIME_H */

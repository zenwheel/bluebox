#include "bbclock.h"

#include <stdatomic.h>
#include <time.h>

#if defined(__APPLE__)
#include <mach/mach_time.h>
#endif

uint64_t bb_clock_ticks_ns(uint64_t ticks, uint32_t numer, uint32_t denom)
{
    if (numer == denom || !denom)
        return ticks;
    /* q·numer + r·numer/denom: neither product overflows for a counter's
     * ticks (centuries of them at 24 MHz) */
    uint64_t q = ticks / denom, r = ticks % denom;
    return q * numer + r * numer / denom;
}

#if defined(__APPLE__)
/* The counter's rate, numer << 32 | denom: one word, so that a thread
 * never sees half of it.  0 until first read. */
BB_HOST static _Atomic uint64_t timebase;

static uint64_t read_timebase(void)
{
    mach_timebase_info_data_t tb;
    if (mach_timebase_info(&tb) != KERN_SUCCESS || !tb.denom)
        tb.numer = tb.denom = 1;
    uint64_t v = (uint64_t)tb.numer << 32 | tb.denom;
    atomic_store_explicit(&timebase, v, memory_order_relaxed);
    return v;
}

uint64_t bb_clock_ns(void)
{
    uint64_t ticks = mach_continuous_time();
    uint64_t tb = atomic_load_explicit(&timebase, memory_order_relaxed);
    if (!tb)
        tb = read_timebase();
    return bb_clock_ticks_ns(ticks, (uint32_t)(tb >> 32), (uint32_t)tb);
}
#else
uint64_t bb_clock_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}
#endif

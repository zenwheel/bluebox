/*
 * The host's monotonic clock, for every part of Blue Box that times
 * itself by it: the machine's clock with a host or --realtime, pacing,
 * the presenters, the network's timers.  Read many times a millisecond
 * by the machine's thread (each slice's interrupt-time work, each poll),
 * so it is the cheapest read that keeps the clock's meaning: on macOS
 * the counter mach_continuous_time reads, which goes on while the host
 * sleeps as CLOCK_MONOTONIC there does, without clock_gettime's trip
 * through gettimeofday and the boot time (a quarter of the cost); on
 * other hosts CLOCK_MONOTONIC.  One clock for all of them: times from it
 * are compared across files and threads.
 */
#ifndef CCORE_BBCLOCK_H
#define CCORE_BBCLOCK_H

#include <stdint.h>

/* Nanoseconds since some fixed point (a boot); never goes back. */
uint64_t bb_clock_ns(void);

/* The counter's ticks as nanoseconds at numer/denom nanoseconds a tick,
 * exactly (rounded down) and without 128-bit division. */
uint64_t bb_clock_ticks_ns(uint64_t ticks, uint32_t numer, uint32_t denom);

#endif

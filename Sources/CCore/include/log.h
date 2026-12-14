#ifndef CCORE_LOG_H
#define CCORE_LOG_H

#include <stdio.h>

enum {
    LOG_TRAPS = 1 << 0,  /* every trap call */
    LOG_UNIMPL = 1 << 1, /* unimplemented traps */
    LOG_SEG = 1 << 2,    /* segment loader */
    LOG_RSRC = 1 << 3,   /* resource manager */
    LOG_MEM = 1 << 4,    /* memory manager */
    LOG_CPU = 1 << 5,    /* instruction trace */
    LOG_SPEECH = 1 << 6, /* the Speech Manager's callbacks, with their host times */
    LOG_DEBUGGER = 1 << 7, /* Debugger, DebugStr and SysBreak entered (on by default; --log keeps it) */
    LOG_IDLE = 1 << 8,   /* a program found waiting by spinning, the host asleep meanwhile, and when it goes on */
    LOG_KEYS = 1 << 9,   /* the keyboard as the host tells it and as the program sees it, timed */
};

extern unsigned g_log_mask;
extern FILE *g_log_file; /* defaults to stderr */

void log_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* The standard streams, for Swift: glibc's stdout and stderr are
 * variables, which Swift 6 refuses to read as shared mutable state. */
static inline FILE *bb_stdout(void) { return stdout; }
static inline FILE *bb_stderr(void) { return stderr; }

#define LOGF(mask, ...)                      \
    do {                                     \
        if (g_log_mask & (mask))             \
            log_printf(__VA_ARGS__);         \
    } while (0)

#endif

/*
 * SIGINT, SIGTERM and SIGHUP, handled safely (hostsignals.c): the handler
 * itself only notes the signal down a pipe and starts the backstop; what
 * the signal asks for is done on a thread of its own, outside the handler,
 * where anything may be called.
 */
#ifndef TOOLBOX_HOSTSIGNALS_H
#define TOOLBOX_HOSTSIGNALS_H

#include <stdbool.h>

/* fn(signal) on the signals' own thread, for each SIGINT, SIGTERM or
 * SIGHUP that comes (one at a time).  Each also starts the backstop: three
 * seconds later SIGALRM's default ends the process, if fn hasn't.  The
 * handler is a real one, not SIG_IGN, so a program the process starts gets
 * the signals' defaults back.  Installed once; false if it could not be. */
typedef void (*hostsignals_fn)(int sig);
bool hostsignals_install(hostsignals_fn fn);

/* What the handler does with a signal, without one coming: for the tests. */
void hostsignals_note(int sig);

#endif

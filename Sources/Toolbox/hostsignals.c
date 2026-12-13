/*
 * SIGINT, SIGTERM and SIGHUP (hostsignals.h), by the self-pipe: the
 * handler writes the signal's number to a pipe and calls alarm, both safe
 * in a handler, and a thread reading the pipe does the rest.  (A dispatch
 * source did that before, but on Linux libdispatch takes a signal from a
 * signalfd, which sees it only if no thread's handler got it first: the
 * run then ended by the backstop, SIGALRM, as though it had crashed.)
 */
#include "hostsignals.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>

BB_HOST static int fds[2] = { -1, -1 };
BB_HOST static hostsignals_fn handler;

void hostsignals_note(int sig)
{
    int saved = errno;
    alarm(3); /* the backstop: SIGALRM's default ends the process */
    unsigned char b = (unsigned char)sig;
    ssize_t n = write(fds[1], &b, 1); /* full (signals queued already): one is enough */
    (void)n;
    errno = saved;
}

static void caught(int sig) { hostsignals_note(sig); }

static void *watch(void *arg)
{
    (void)arg;
    for (;;) {
        unsigned char b;
        ssize_t n = read(fds[0], &b, 1);
        if (n == 1)
            handler(b);
        else if (n < 0 && errno == EINTR)
            continue;
        else
            return NULL;
    }
}

bool hostsignals_install(hostsignals_fn fn)
{
    if (handler)
        return true;
    if (pipe(fds) != 0)
        return false;
    for (int i = 0; i < 2; i++)
        fcntl(fds[i], F_SETFD, FD_CLOEXEC);
    fcntl(fds[1], F_SETFL, fcntl(fds[1], F_GETFL) | O_NONBLOCK); /* never blocks the handler */
    handler = fn;
    pthread_t t;
    if (pthread_create(&t, NULL, watch, NULL) != 0) {
        close(fds[0]);
        close(fds[1]);
        fds[0] = fds[1] = -1;
        handler = NULL;
        return false;
    }
    pthread_detach(t);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = caught;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    const int sigs[] = { SIGINT, SIGTERM, SIGHUP };
    sigset_t set;
    sigemptyset(&set);
    for (int i = 0; i < 3; i++) {
        sigaction(sigs[i], &sa, NULL);
        sigaddset(&set, sigs[i]);
    }
    /* A parent may have left them (and the backstop's SIGALRM) blocked in
     * the mask a process inherits (Foundation's Process on Linux does):
     * taken here, and by the threads made from here on. */
    sigaddset(&set, SIGALRM);
    pthread_sigmask(SIG_UNBLOCK, &set, NULL);
    return true;
}

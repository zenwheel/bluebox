/*
 * Thread Manager (ThreadDispatch, $ABF2): cooperative threads.
 *
 * Each thread runs on a host thread of its own, and only one runs at a
 * time: a Thread Manager call that switches threads (YieldToThread,
 * SetThreadState, DisposeThread, or the entry routine returning) saves the
 * running thread's registers and nesting (calls into guest code, traps run
 * for PowerPC code), loads the next thread's, hands it the baton and waits
 * for its own turn.  So a thread may switch from any depth: inside 68k or
 * PowerPC code, inside a callback, inside a trap a PowerPC program called.
 *
 * Each thread has a stack of its own in the application heap: the 68k
 * part at its top and, for PowerPC programs, the PowerPC part below.
 *
 * Preemptive threads, as Mac OS 7.5 to 9 had them: only for 68k code
 * (ThreadsLib, the PowerPC Thread Manager, refuses them with paramErr), and
 * never truly concurrent: the Thread Manager's timer took the processor
 * from the running thread at the end of its time slice, and only where it
 * was safe to.  Here a time slice is a tick, and the preemption points are
 * the machine's slice boundaries (between two instructions, every 20,000)
 * where the running thread is at its own level, in its own code rather
 * than a routine the Toolbox called, with interrupts enabled and no thread
 * in a critical section (ThreadBeginCritical); and WaitNextEvent, where an
 * application with nothing to do leaves the processor to its preemptive
 * threads.  At a slice's end a cooperative thread is interrupted for a
 * ready preemptive one and gets the processor back before any other
 * cooperative thread (InterruptedCoopThreadID), so cooperative threads
 * still only ever switch where they yield; a preemptive thread gives way
 * to the next preemptive thread, the interrupted cooperative one, or any
 * ready thread.
 *
 * A custom scheduler set with SetThreadScheduler is asked at every
 * rescheduling: a yield, a thread stopping itself or ending, and a
 * preemption.  Its SchedulerInfoRec has the current thread, the one the
 * Thread Manager suggests and the cooperative thread a preemptive one
 * interrupted; it answers the thread to run (one that can't run, or
 * kNoThreadID, leaves the suggestion; the current thread keeps the
 * processor at a yield or a preemption).  The debugger's notification
 * procedures are told of each thread made and disposed of and of each
 * rescheduling.
 *
 * Hibernating (drain.c) needs every thread but the application's waiting
 * at its own level: in a Thread Manager call (YieldToThread,
 * SetThreadState, SuspendThread) made straight from its entry routine's
 * code, not from a routine the Toolbox called, nor from 68k code run for
 * PowerPC code.  Each thread notes, as it switches away, whether it waits
 * so (park).  Its registers and its stacks are in the snapshot (the
 * context, the stack block in the guest's heap); its host thread is not.
 * In a resumed process each such thread gets a new host thread when its
 * turn comes, which answers the call it waited in (noErr, as it would
 * have) and goes on with the entry routine's call where the hibernated
 * process's left it.  A thread that never ran starts as any new one.
 * A restore in the same process (a save point put back) ends the host
 * threads of the timeline it leaves behind, as a disposed-of thread's
 * waiting one is ended: woken, each leaves from where it waited.
 */
#include <pthread.h>
#include <setjmp.h>
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>

#include "carbon_events.h"
#include "cfm68k.h"
#include "machine.h"
#include "ppc.h"
#include "tb_internal.h"
#include "trap.h"

enum { kNoThreadID = 0, kCurrentThreadID = 1, kApplicationThreadID = 2 };
enum { kReadyThreadState = 0, kStoppedThreadState = 1, kRunningThreadState = 2 };
enum { kCooperativeThread = 1, kPreemptiveThread = 2 };
enum { kNewSuspend = 1, kUsePremadeThread = 2, kCreateIfNeeded = 4 };
enum { threadTooManyReqsErr = -617, threadNotFoundErr = -618, threadProtocolErr = -619 };

#define MAX_THREADS 64
#define DEFAULT_STACK 0x6000u
#define STACK_68K 0x4000u          /* the 68k part of a PowerPC program's thread stack */
#define HOST_STACK (16u << 20)     /* emulation nests deeply on the host's stack */

/* What a thread keeps while another runs. */
typedef struct {
    cpu68k cpu;
    ppc_cpu ppc;
    trap_ctx trap;
    ppc_trap_ctx ppc_trap;
    bool ppc_returned;
    int ppc_depth;
    gaddr level_68k; /* 68k code run at the program's level for PowerPC code (mixedmode.c) */
} exec_ctx;

/* The host thread a guest thread runs on: it may go on only when told. */
typedef struct {
    pthread_t th;
    pthread_cond_t cv;
    bool run;
    bool started;
    bool quit;     /* its guest thread is gone: it leaves when woken, touching nothing */
    jmp_buf top;   /* where a thread that disposes of itself leaves from */
} host_thread;

typedef struct {
    bool used;
    uint32_t id;
    int16_t state;
    int32_t style;
    gaddr stack;   /* NewPtr'd stack (0 for the application's) */
    uint32_t stack_size;
    gaddr entry, param;
    gaddr result;  /* where the entry routine's result goes */
    gaddr terminator, term_param;
    gaddr switch_in, switch_in_param, switch_out, switch_out_param;
    exec_ctx *ctx;
    void (*exit_hook)(uint32_t id, uint32_t result); /* native code told it ended */
    uint32_t exit_to;                                /* the thread to run then */
    uint8_t park;                                    /* how it waits while another runs: PARK_* */
    gaddr park_sp0;                                  /* a 68k call's: what its caller pushed */
    uint8_t park_args[64];
    uint16_t park_trapword;                          /* the trap word before it */
    char park_in[40];                                /* the call it switched away in, for a refusal */
} thread;

/* How a thread waits while another runs: not at all yet (or running), in
 * a Thread Manager call at its own level (PowerPC or 68k), at an idle call
 * of its own level it has not made, set aside for a drain (PowerPC or
 * 68k), elsewhere, or a Multiprocessing task in a wait of its own level
 * that it makes again once resumed (mp_call_remade). */
enum { PARK_NONE, PARK_PPC, PARK_68K, PARK_DEEP, PARK_IDLE_PPC, PARK_IDLE_68K, PARK_REMAKE_PPC, PARK_PREEMPT_68K };

/* (PARK_PREEMPT_68K: a preemptive thread whose time slice ended between two
 * instructions of its own 68k code; it goes on from there.) */
static bool parked_at_level(uint8_t park)
{
    return park == PARK_PPC || park == PARK_68K || park == PARK_IDLE_PPC || park == PARK_IDLE_68K ||
           park == PARK_REMAKE_PPC || park == PARK_PREEMPT_68K;
}

static thread threads[MAX_THREADS];
static int current; /* index of the running thread */
static uint32_t next_id;
static int pool[3]; /* premade threads by style */
static int16_t critical;           /* ThreadBeginCritical's nesting: no preemption */
static uint32_t interrupted_coop;  /* the cooperative thread a preemptive one interrupted */
static uint32_t slice_from;        /* the Ticks the running thread's time slice began at */
#define SLICE_TICKS 1u             /* a preemptive time slice */
bool time_in_interrupt(void);
/* A switch away from the running thread at a preemption point. */
BB_HOST static bool preempting;
BB_HOST static pthread_mutex_t baton = PTHREAD_MUTEX_INITIALIZER;
BB_HOST static host_thread app_host;
/* Each thread's host thread, by its index: the host's memory, never
 * saved.  One whose guest thread is gone while it waits (disposed of by
 * another thread, or left behind by a restore) is told to leave (end_host)
 * and frees its record as it goes. */
BB_HOST static host_thread *hosts[MAX_THREADS];
/* The host threads started and not yet gone, and their going told. */
BB_HOST static int hosts_running;
BB_HOST static pthread_cond_t host_gone = PTHREAD_COND_INITIALIZER;
/* Each thread that waited at its own level in the process that hibernated,
 * until its first turn in this one. */
BB_HOST static bool resumed[MAX_THREADS];
/* A thread set aside for a drain (thread_park_idle): the idle call it
 * waits at, as it switches away; and the application's thread, when its
 * turn comes, abandons its call. */
BB_HOST static const char *parking_idle;
BB_HOST static bool drain_handoff;

static host_thread *new_host(void)
{
    host_thread *h = bb_host_calloc(1, sizeof *h);
    if (h)
        pthread_cond_init(&h->cv, NULL);
    return h;
}

static void free_host(host_thread *h)
{
    pthread_cond_destroy(&h->cv);
    bb_host_free(h);
}

/* With the baton's lock held: a host thread whose guest thread is gone,
 * waiting (never running: only the current thread runs) or never started,
 * goes.  Woken, it leaves from where it waited without running anything
 * more of the guest's, and frees its record. */
static void end_host(host_thread *h)
{
    if (!h || h == &app_host)
        return;
    if (!h->started) {
        free_host(h);
        return;
    }
    h->quit = true;
    pthread_cond_signal(&h->cv);
}

/* A host thread told to leave, woken (with the baton's lock held): to
 * host_main's top, which lets it go. */
static void leave_if_ended(host_thread *h)
{
    if (h->quit) {
        pthread_mutex_unlock(&baton);
        longjmp(h->top, 2);
    }
}

/* The host threads of the threads this process had, left behind by a
 * restore in it (a save point put back, or a snapshot resumed in the tests'
 * process) or by a machine started again: each waits for a turn that will
 * not come.  They leave (end_host) and are gone before the machine goes
 * on, so none wakes into the timeline put back nor stays for good.  (The
 * running thread is this one: the application's, at a safe point.) */
static void end_hosts_left_behind(void)
{
    pthread_mutex_lock(&baton);
    for (int i = 1; i < MAX_THREADS; i++)
        if (i != current) {
            end_host(hosts[i]);
            hosts[i] = NULL;
        }
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += 5;
    while (hosts_running > (current != 0))
        if (pthread_cond_timedwait(&host_gone, &baton, &until)) {
            LOGF(LOG_IDLE, "threads: %d host thread%s left behind still there\n", hosts_running,
                 hosts_running == 1 ? "" : "s");
            break;
        }
    pthread_mutex_unlock(&baton);
}

static void (*main_pump)(void);
static gaddr scheduler, dbg_new, dbg_dispose, dbg_schedule; /* the custom scheduler, the debugger's procs */

void machine_set_main_thread_pump(void (*fn)(void)) { main_pump = fn; }

static void free_thread(thread *t)
{
    if (t->ctx)
        bb_free(t->ctx);
    t->ctx = NULL;
}

void threads_reset(void)
{
    for (int i = 1; i < MAX_THREADS; i++)
        free_thread(&threads[i]);
    end_hosts_left_behind(); /* a machine before this one's */
    memset(threads, 0, sizeof threads);
    if (!app_host.started) {
        pthread_cond_init(&app_host.cv, NULL);
        app_host.started = true;
    }
    app_host.run = true;
    threads[0] = (thread){ .used = true, .id = kApplicationThreadID, .state = kRunningThreadState,
                           .style = kCooperativeThread, .ctx = NULL };
    for (int i = 1; i < MAX_THREADS; i++)
        hosts[i] = NULL, resumed[i] = false;
    hosts[0] = &app_host;
    current = 0;
    next_id = kApplicationThreadID + 1;
    memset(pool, 0, sizeof pool);
    scheduler = dbg_new = dbg_dispose = dbg_schedule = 0;
    critical = 0;
    interrupted_coop = kNoThreadID;
    slice_from = 0;
    preempting = false;
}

/* The program's own threads, besides the application's: each on a host
 * thread a snapshot cannot carry. */
int threads_live(void)
{
    int n = 0;
    for (int i = 1; i < MAX_THREADS; i++)
        n += threads[i].used;
    return n;
}

static int find(int32_t id)
{
    if (id == kCurrentThreadID)
        return current;
    for (int i = 0; i < MAX_THREADS; i++)
        if (threads[i].used && threads[i].id == (uint32_t)id)
            return i;
    return -1;
}

/* A preemptive thread of the program's (Multiprocessing Services' tasks,
 * which are threads too, are scheduled by multiprocessing.c). */
static bool is_preemptive(int i)
{
    return threads[i].used && threads[i].style == kPreemptiveThread && !mp_is_task_thread(threads[i].id);
}

/* Whether thread i may have the processor next: ready, and while a
 * preemptive thread has interrupted a cooperative one, a preemptive thread
 * or that one. */
static bool may_run(int i)
{
    if (i < 0 || i == current || !threads[i].used || threads[i].state != kReadyThreadState)
        return false;
    if (interrupted_coop && threads[i].style != kPreemptiveThread && threads[i].id != interrupted_coop) {
        int c = find((int32_t)interrupted_coop);
        return c < 0 || !threads[c].used; /* gone: no one to give way to */
    }
    return true;
}

/* The next thread after the current one, round robin, that may run (and,
 * with only_preemptive, is preemptive), or -1. */
static int next_of(bool only_preemptive)
{
    for (int k = 1; k <= MAX_THREADS; k++) {
        int i = (current + k) % MAX_THREADS;
        if (may_run(i) && (!only_preemptive || is_preemptive(i)))
            return i;
    }
    return -1;
}

static int next_ready(void) { return next_of(false); }

/* PowerPC programs give ThreadsLib their routines as transition vectors;
 * routine descriptors and 68k programs' routines are 68k calls. */
/* A routine called as PowerPC code's: a PowerPC program's, or a CFM-68K
 * program's routine pointer (a transition vector, which ppc_call runs as
 * 68k code), as its CFM-68K ThreadsLib called it. */
static bool native_ppc(gaddr fn) { return (g_ppc_mode && !mm_is_descriptor(fn)) || cfm68k_is_tvector(fn); }

/* Call a switcher or terminator: pascal (ThreadID, void *). */
static void call_proc(gaddr fn, uint32_t id, gaddr param)
{
    if (!fn)
        return;
    if (native_ppc(fn)) {
        uint32_t args[2] = { id, param };
        ppc_call(fn, args, 2);
        return;
    }
    cpu68k *c = g_cpu;
    gaddr sp0 = c->a[7];
    cpu_push32(c, id);
    cpu_push32(c, param);
    guest_call(fn);
    guest_result(sp0, 0);
}

/* Call a routine that takes a ThreadID or a pointer and gives a ThreadID
 * (the scheduler, the debugger's scheduling notification). */
static uint32_t call_ret(gaddr fn, uint32_t arg)
{
    if (native_ppc(fn))
        return ppc_call(fn, &arg, 1);
    cpu68k *c = g_cpu;
    gaddr sp0 = c->a[7];
    cpu_push32(c, 0);
    cpu_push32(c, arg);
    guest_call(fn);
    return guest_result(sp0, 4);
}

/* A rescheduling: the thread to run next, given the Thread Manager's own
 * choice (suggested, if it may run, else the next that may), and the custom
 * scheduler's answer and the debugger's notification.  The current thread
 * when it is to keep the processor (only if can_stay: a yield or a
 * preemption), -1 when none may run. */
static int reschedule(int suggested, bool can_stay)
{
    int i = may_run(suggested) ? suggested : next_ready();
    if (!scheduler && !dbg_schedule)
        return i;
    gaddr rec = tb_NewPtr(16, false, true);
    if (!rec)
        return i;
    /* SchedulerInfoRec: size, current, suggested, interrupted cooperative */
    wr32(rec, 16);
    wr32(rec + 4, threads[current].used ? threads[current].id : kNoThreadID);
    wr32(rec + 8, i >= 0 ? threads[i].id : kNoThreadID);
    wr32(rec + 12, interrupted_coop);
    if (dbg_schedule)
        call_ret(dbg_schedule, rec);
    if (scheduler) {
        uint32_t id = call_ret(scheduler, rec);
        int j = id == kNoThreadID ? -1 : find((int32_t)id);
        if (j == current && can_stay && threads[current].used)
            i = current;
        else if (may_run(j))
            i = j;
    }
    tb_DisposePtr(rec);
    return i;
}

/* ---- Saving and loading a thread's state ---- */

static void save_ctx(exec_ctx *x)
{
    x->cpu = *g_cpu;
    x->ppc = g_ppc;
    trap_ctx_save(&x->trap);
    ppc_trap_ctx_save(&x->ppc_trap);
    x->ppc_returned = mm_ctx_returned();
    x->ppc_depth = mm_call_depth();
    x->level_68k = mm_level_ctx();
}

/* The registers and nesting; the instruction count, the machine's halt and
 * the hooks stay as they are. */
static void load_ctx(const exec_ctx *x)
{
    cpu68k *c = g_cpu;
    memcpy(c->d, x->cpu.d, sizeof c->d);
    memcpy(c->a, x->cpu.a, sizeof c->a);
    c->pc = x->cpu.pc;
    c->sr = x->cpu.sr;
    c->usp = x->cpu.usp;
    c->isp = x->cpu.isp;
    memcpy(c->fp, x->cpu.fp, sizeof c->fp);
    c->fpcr = x->cpu.fpcr;
    c->fpsr = x->cpu.fpsr;
    c->fpiar = x->cpu.fpiar;
    c->op_pc = x->cpu.op_pc;
    c->op = x->cpu.op;
    c->stopped = x->cpu.stopped;
    ppc_cpu *p = &g_ppc;
    memcpy(p->gpr, x->ppc.gpr, sizeof p->gpr);
    memcpy(p->fpr, x->ppc.fpr, sizeof p->fpr);
    p->cr = x->ppc.cr;
    p->lr = x->ppc.lr;
    p->ctr = x->ppc.ctr;
    p->xer = x->ppc.xer;
    p->fpscr = x->ppc.fpscr;
    memcpy(p->vr, x->ppc.vr, sizeof p->vr); /* AltiVec's, as Mac OS keeps them per thread and task */
    p->vscr = x->ppc.vscr;
    p->vrsave = x->ppc.vrsave;
    p->pc = x->ppc.pc;
    p->op_pc = x->ppc.op_pc;
    p->prev_pc = x->ppc.prev_pc;
    p->op = x->ppc.op;
    p->reserve_addr = x->ppc.reserve_addr;
    p->reserved = x->ppc.reserved;
    p->halted = x->ppc.halted; /* a nested PowerPC call's own stop */
    memcpy(p->halt_reason, x->ppc.halt_reason, sizeof p->halt_reason);
    trap_ctx_load(&x->trap);
    ppc_trap_ctx_load(&x->ppc_trap);
    mm_ctx_set_returned(x->ppc_returned);
    mm_ctx_set_depth(x->ppc_depth);
    mm_set_level_ctx(x->level_68k);
}

/* ---- Where a thread waits ---- */

/* A Thread Manager call that may switch away and answers noErr when its
 * thread's turn comes again. */
static bool switching_ppc(gaddr native_word)
{
    uint32_t op = rd32(native_word);
    if ((op & 0xFC000000u) != PPC_NATIVE_OP)
        return false;
    const char *n = cfm_native_name(op & 0x03FFFFFFu);
    return !strcmp(n, "YieldToThread") || !strcmp(n, "YieldToAnyThread") || !strcmp(n, "SetThreadState") ||
           !strcmp(n, "SetThreadStateEndCritical") || !strcmp(n, "SuspendThread");
}

static bool switching_68k(uint32_t d0)
{
    /* The glue loads the selector with MOVE.W: D0's high word is whatever
     * it was (IPNetRouter's threads call with FFFF0512). */
    uint16_t selector = (uint16_t)d0;
    return selector == 0x205 || selector == 0x508 || selector == 0x512; /* Yield, SetThreadState, ...EndCritical */
}

/* As thread f switches away (its context just saved): whether it waits at
 * its own level, inside its entry routine's call (one call from native
 * code into guest code: guest_call or ppc_call) and nothing else, in a
 * call that answers noErr when it goes on. */
static void note_park(thread *f)
{
    const exec_ctx *x = f->ctx;
    /* Its entry routine's call is one call from native code; the
     * application's thread has none. */
    int base = f == &threads[0] ? 0 : 1;
    f->park = PARK_DEEP;
    if (preempting) {
        preempting = false;
        /* Between two instructions of its own 68k code (thread_preempt_point
         * checked), its entry routine's call the one call it is in. */
        snprintf(f->park_in, sizeof f->park_in, "%s", "its time slice's end");
        if (base && !g_ppc_mode && x->trap.call_depth == base && x->ppc_depth == 0 && x->ppc_trap.depth == 0) {
            f->park = PARK_PREEMPT_68K;
            f->park_trapword = x->trap.last_trapword;
        }
        return;
    }
    if (parking_idle) {
        snprintf(f->park_in, sizeof f->park_in, "%s", parking_idle);
        f->park = x->ppc_depth == base ? PARK_IDLE_PPC : PARK_IDLE_68K;
        f->park_trapword = x->trap.last_trapword;
        parking_idle = NULL;
        return;
    }
    uint32_t op = g_ppc_mode ? rd32(x->ppc.pc - 4) : 0;
    uint16_t tw = trap_current_word();
    if (x->ppc_trap.depth == 0 && (op & 0xFC000000u) == PPC_NATIVE_OP)
        snprintf(f->park_in, sizeof f->park_in, "%s", cfm_native_name(op & 0x03FFFFFFu));
    else
        snprintf(f->park_in, sizeof f->park_in, "%s", tw ? trap_name(tw) : "a call of the Toolbox's");
    if (x->ppc_trap.depth != 0)
        return;
    /* The application's thread runs PowerPC code at its level, or 68k code
     * (a 68k program's, or a PowerPC program's it called there). */
    bool main_ppc = g_ppc_mode && !x->level_68k;
    if (x->ppc_depth == base && x->trap.call_depth == 0 && (base || main_ppc)) {
        /* The glue has not answered yet: the program counter is past the
         * NATIVE word, the return in lr. */
        if (switching_ppc(x->ppc.pc - 4))
            f->park = PARK_PPC;
        else if (base && mp_is_task_thread(f->id) && mp_call_remade(f->park_in))
            f->park = PARK_REMAKE_PPC;
    } else if (x->trap.call_depth == base && x->ppc_depth == 0 && (base || !main_ppc)) {
        /* The glue has popped its arguments: A7 is at the result, and the
         * program counter is the return address the caller pushed. */
        gaddr sp0;
        if (!trap_tm_call(base, &sp0, f->park_args, &f->park_trapword) || !switching_68k(x->cpu.d[0]))
            return;
        uint32_t ret = (uint32_t)f->park_args[0] << 24 | f->park_args[1] << 16 | f->park_args[2] << 8 | f->park_args[3];
        if (ret != x->cpu.pc || x->cpu.a[7] <= sp0 + 4 || x->cpu.a[7] - sp0 > sizeof f->park_args - 2)
            return;
        f->park_sp0 = sp0;
        f->park = PARK_68K;
    }
}

int thread_current_index(void) { return current; }

/* Whether a lies in the running thread's own stack (a block in the heap). */
bool thread_stack_holds(gaddr a)
{
    const thread *t = &threads[current];
    return t->used && t->stack && a >= t->stack && a < t->stack + t->stack_size;
}

/* The threads a snapshot carries waiting (for the log). */
int threads_parked(void)
{
    int n = 0;
    for (int i = 1; i < MAX_THREADS; i++)
        n += threads[i].used && parked_at_level(threads[i].park);
    return n;
}

const char *threads_blocker(void)
{
    BB_HOST static char reason[200];
    if (current != 0)
        return "one of the program's threads (Thread Manager) is running";
    for (int i = 1; i < MAX_THREADS; i++) {
        const thread *t = &threads[i];
        if (!t->used || !hosts[i] || !hosts[i]->started || parked_at_level(t->park))
            continue;
        const exec_ctx *x = t->ctx;
        bool deep = !x || x->ppc_trap.depth || x->trap.call_depth + x->ppc_depth > 1;
        if (mp_is_task_thread(t->id))
            snprintf(reason, sizeof reason, "a Multiprocessing Services task (thread %u) waits in %s, %s", t->id,
                     t->park_in,
                     deep ? "called from a routine of its own the Toolbox called"
                          : "not a wait or a yield of Multiprocessing Services' it could make again");
        else
            snprintf(reason, sizeof reason, "thread %u of the program's (Thread Manager) waits in %s, %s", t->id,
                     t->park_in,
                     deep ? "called from a routine of its own the Toolbox called" : "not a Thread Manager call");
        return reason;
    }
    return NULL;
}

/* The Thread Manager's host threads running (started and not gone), for
 * the tests. */
int threads_host_running(void)
{
    pthread_mutex_lock(&baton);
    int n = hosts_running;
    pthread_mutex_unlock(&baton);
    return n;
}

void threads_after_resume(void)
{
    /* Each thread that waited in the process that hibernated, and each
     * that never ran, gets a host thread of its own when its turn comes;
     * this process's own leave first. */
    end_hosts_left_behind();
    app_host.run = true; /* the application's thread runs */
    hosts[0] = &app_host;
    for (int i = 1; i < MAX_THREADS; i++) {
        thread *t = &threads[i];
        hosts[i] = t->used ? new_host() : NULL;
        resumed[i] = t->used && parked_at_level(t->park);
        if (t->used && !hosts[i])
            cpu_halt(g_cpu, "Thread Manager: no host thread for thread %u", t->id);
    }
}

/* A resumed thread's first turn: the Thread Manager call it waited in
 * answers noErr, as the glue would have, and its entry routine goes on.
 * Returns the entry routine's result. */
static uint32_t resume_entry(thread *t)
{
    cpu68k *c = g_cpu;
    LOGF(LOG_IDLE, "threads: thread %u goes on after resuming, from %s at %08X\n", t->id, t->park_in,
         t->park == PARK_PPC ? g_ppc.lr : t->park == PARK_IDLE_PPC || t->park == PARK_REMAKE_PPC ? g_ppc.pc : c->pc);
    /* Set aside at an idle call: it makes the call now. */
    if (t->park == PARK_IDLE_PPC)
        return ppc_call_resume();
    if (t->park == PARK_IDLE_68K || t->park == PARK_PREEMPT_68K) {
        guest_call_resume(t->park_trapword);
        return cpu_pop32(c);
    }
    if (t->park == PARK_REMAKE_PPC) {
        g_ppc.pc -= 4; /* back on its NATIVE word: the call made again */
        return ppc_call_resume();
    }
    if (t->park == PARK_PPC) {
        g_ppc.gpr[3] = noErr;
        g_ppc.pc = g_ppc.lr;
        return ppc_call_resume();
    }
    wr16(c->a[7], noErr);
    /* The trap's dispatcher puts back what the return address covered. */
    gaddr slot = c->a[7] - 4;
    if (slot > t->park_sp0 && slot - t->park_sp0 <= sizeof t->park_args - 4)
        gput(slot, t->park_args + (slot - t->park_sp0), 4);
    guest_call_resume(t->park_trapword);
    return cpu_pop32(c);
}

/* ---- Handing over ---- */

static void *host_main(void *arg);

/* Wait (holding the baton lock) until this host thread may go on.  The
 * process's main thread keeps serving the host meanwhile: host code that
 * a guest thread calls may wait for it. */
static bool on_main_thread(void)
{
#ifdef __APPLE__
    return pthread_main_np() != 0;
#else
    return false;
#endif
}

/* Serve the host's main thread once, when the machine runs on it (a
 * headless run): the speech synthesizers report there. */
void machine_serve_main_thread(void)
{
    if (main_pump && on_main_thread())
        main_pump();
}

static void wait_turn(host_thread *h)
{
    bool serve = main_pump && on_main_thread();
    while (!h->run && !h->quit) {
        if (serve) {
            /* Pumped every 2 ms, but woken at once when its turn comes. */
            pthread_mutex_unlock(&baton);
            main_pump();
            pthread_mutex_lock(&baton);
            if (h->run || h->quit)
                break;
            struct timespec until;
            clock_gettime(CLOCK_REALTIME, &until);
            until.tv_nsec += 2000000;
            if (until.tv_nsec >= 1000000000) {
                until.tv_sec++;
                until.tv_nsec -= 1000000000;
            }
            pthread_cond_timedwait(&h->cv, &baton, &until);
        } else {
            pthread_cond_wait(&h->cv, &baton);
        }
    }
}

/* Run thread `to` instead of the current one.  Unless the current one is
 * leaving (it has finished), it waits here for its next turn. */
static void switch_to(int to, bool leaving)
{
    int from = current;
    thread *f = &threads[from], *t = &threads[to];
    host_thread *mine = hosts[from];
    if (to == from)
        return;
    if (!leaving) {
        call_proc(f->switch_out, f->id, f->switch_out_param);
        if (!f->ctx)
            f->ctx = bb_calloc(1, sizeof *f->ctx, BB_TAG(exec_ctx));
        save_ctx(f->ctx);
        note_park(f);
        if (f->state == kRunningThreadState)
            f->state = kReadyThreadState;
    }
    current = to;
    t->state = kRunningThreadState;
    /* A cooperative thread running again: none waits to be given way to. */
    if (t->style != kPreemptiveThread)
        interrupted_coop = kNoThreadID;
    slice_from = rd32(LM_Ticks);
    if (t->ctx)
        load_ctx(t->ctx);
    call_proc(t->switch_in, t->id, t->switch_in_param);

    pthread_mutex_lock(&baton);
    if (!leaving)
        mine->run = false;
    host_thread *h = hosts[to];
    h->run = true;
    if (!h->started) {
        h->started = true;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, HOST_STACK);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&h->th, &attr, host_main, t) != 0)
            cpu_halt(g_cpu, "Thread Manager: no host thread for thread %u", t->id);
        else
            hosts_running++;
        pthread_attr_destroy(&attr);
    } else {
        pthread_cond_signal(&h->cv);
    }
    if (!leaving) {
        wait_turn(mine);
        leave_if_ended(mine);
    }
    pthread_mutex_unlock(&baton);
    /* The application's thread, going on because another was set aside
     * for a drain: its call is made again once the machine goes on. */
    if (!leaving && from == 0 && drain_handoff) {
        drain_handoff = false;
        drain_abandon();
    }
}

bool thread_drains_aside(void)
{
    if (current == 0 || !threads[current].used || !parked_at_level(threads[0].park) ||
        threads[0].park == PARK_IDLE_PPC || threads[0].park == PARK_IDLE_68K || ppc_trap_depth() != 0 ||
        mm_level_68k())
        return false;
    return (mm_call_depth() == 1 && trap_call_depth() == 0) || (trap_call_depth() == 1 && mm_call_depth() == 0);
}

void thread_park_idle(const char *name)
{
    LOGF(LOG_IDLE, "threads: thread %u set aside at %s for a drain\n", threads[current].id, name);
    parking_idle = name;
    drain_handoff = true;
    switch_to(0, false);
}

static void finish_thread(int i, uint32_t result_value, bool store)
{
    thread *t = &threads[i];
    if (store && t->result)
        wr32(t->result, result_value);
    call_proc(t->terminator, t->id, t->term_param);
    if (t->exit_hook)
        t->exit_hook(t->id, result_value);
    t->used = false;
    t->state = kStoppedThreadState;
}

/* After thread i has finished: the one it said to hand back to, the next
 * one, or the application's. */
static int successor(int i)
{
    if (g_cpu->halted)
        return 0; /* the machine is stopping: the application thread unwinds */
    int to = threads[i].exit_to ? find((int32_t)threads[i].exit_to) : -1;
    if (to >= 0 && to != i && threads[to].used && threads[to].state == kReadyThreadState)
        return to;
    to = threads[i].exit_hook ? next_ready() : reschedule(-1, false);
    if (to < 0) {
        to = 0; /* the application thread is always there */
        if (threads[0].state == kStoppedThreadState)
            threads[0].state = kReadyThreadState;
    }
    return to;
}

/* A thread's host thread: its turn comes with its registers loaded (its
 * stack set up by NewThread); it calls the entry routine, as pascal
 * void *entry(void *param), and leaves when that returns. */
static void *host_main(void *arg)
{
    thread *t = arg;
    int i = (int)(t - threads);
    pthread_mutex_lock(&baton);
    host_thread *h = hosts[i];
    wait_turn(h);
    bool quit = h->quit;
    pthread_mutex_unlock(&baton);
    gaddr stack = quit ? 0 : t->stack;
    if (!quit && !setjmp(h->top)) {
        cpu68k *c = g_cpu;
        uint32_t result;
        if (resumed[i]) {
            resumed[i] = false;
            result = resume_entry(t);
        } else if (native_ppc(t->entry)) {
            result = ppc_call(t->entry, &t->param, 1);
        } else {
            gaddr sp0 = c->a[7];
            cpu_push32(c, 0); /* the result */
            cpu_push32(c, t->param);
            guest_call(t->entry);
            result = guest_result(sp0, 4);
        }
        if (!c->halted && threads[i].used) {
            LOGF(LOG_IDLE, "threads: thread %u ended (%08X)\n", t->id, result);
            finish_thread(i, result, true);
        }
    }
    /* Ended by its entry routine's return, by disposing of itself, or by
     * the machine stopping; or told to leave (its guest thread gone, its
     * machine perhaps replaced): nothing of the guest's is touched. */
    if (!h->quit) {
        /* The next thread chosen while this one's stack is still there:
         * the custom scheduler runs on it. */
        int to = successor(i);
        if (stack && !g_cpu->halted)
            tb_DisposePtr(stack);
        free_thread(&threads[i]);
        switch_to(to, true);
    }
    pthread_mutex_lock(&baton);
    if (hosts[i] == h)
        hosts[i] = NULL;
    free_host(h);
    hosts_running--;
    pthread_cond_broadcast(&host_gone);
    pthread_mutex_unlock(&baton);
    return NULL;
}

/* ---------------------------------------------------------------------- */

static bool style_refused(int32_t style);

int16_t tb_CreateThreadPool(int32_t style, int16_t n, int32_t stack_size)
{
    if (style_refused(style))
        return paramErr;
    pool[style] += n;
    return noErr;
}

int16_t tb_GetFreeThreadCount(int32_t style, gaddr countp)
{
    if (countp)
        wr16(countp, (uint16_t)(style == kCooperativeThread || style == kPreemptiveThread ? pool[style] : 0));
    return noErr;
}

int16_t tb_GetSpecificFreeThreadCount(int32_t style, int32_t stack_size, gaddr countp)
{
    return tb_GetFreeThreadCount(style, countp);
}

int16_t tb_GetDefaultThreadStackSize(int32_t style, gaddr sizep)
{
    if (sizep)
        wr32(sizep, DEFAULT_STACK);
    return noErr;
}

/* A thread's free stack: down to the bottom of its stack block, or of the
 * application's stack for the main thread.  A PowerPC program's stack is
 * r1's, below the 68k one in a thread's block (Chris' Puzzle fills what
 * is free with a pattern, from the bottom up: given the 68k stack's room,
 * it wrote over its own code). */
static uint32_t stack_space(int i)
{
    bool cur = i == current;
    if (g_ppc_mode) {
        uint32_t sp = cur ? g_ppc.gpr[1] : threads[i].ctx ? threads[i].ctx->ppc.gpr[1] : 0;
        gaddr base = threads[i].stack ? threads[i].stack : cfm_ppc_stack_lo;
        uint32_t space = sp > base ? sp - base : 0;
        /* The main stack shared the partition with the heap: ApplLimit
         * raised above where it was takes as much from the stack (Abalone
         * gives the heap all but 64K of its stack, a K at a time, until
         * StackSpace says so, and went on for ever while it didn't). */
        gaddr limit = rd32(LM_ApplLimit);
        if (!threads[i].stack && cfm_ppc_appl_limit && limit > cfm_ppc_appl_limit)
            space = space > limit - cfm_ppc_appl_limit ? space - (limit - cfm_ppc_appl_limit) : 0;
        return space;
    }
    uint32_t sp = cur ? g_cpu->a[7] : threads[i].ctx ? threads[i].ctx->cpu.a[7] : 0;
    if (!threads[i].stack) {
        gaddr limit = rd32(LM_ApplLimit);
        return sp > limit ? sp - limit : 0;
    }
    return sp > threads[i].stack ? sp - threads[i].stack : 0;
}

uint32_t thread_stack_space(void) { return stack_space(current); }

/* The bottom of the running thread's stack block, or of the application's
 * PowerPC stack, when sp is in it; 0 for a stack of the program's own. */
gaddr thread_ppc_stack_bottom(gaddr sp)
{
    const thread *t = &threads[current];
    if (t->stack)
        return sp > t->stack && sp - t->stack <= t->stack_size ? t->stack : 0;
    gaddr lo = cfm_ppc_stack_lo;
    return lo && sp > lo && sp - lo <= CFM_PPC_STACK_SIZE ? lo : 0;
}

int16_t tb_ThreadCurrentStackSpace(int32_t id, gaddr freep)
{
    int i = find(id);
    if (i < 0)
        return threadNotFoundErr;
    if (freep)
        wr32(freep, stack_space(i));
    return noErr;
}

/* PowerPC code has no preemptive threads: ThreadsLib took only cooperative
 * ones (a 68k program's, CFM-68K's included, may have them). */
static bool style_refused(int32_t style)
{
    return (style != kCooperativeThread && style != kPreemptiveThread) || (style == kPreemptiveThread && g_ppc_mode);
}

int16_t tb_NewThread(int32_t style, gaddr entry, gaddr param, int32_t stack_size, int32_t options, gaddr resultp,
                     gaddr madep)
{
    if (madep)
        wr32(madep, kNoThreadID);
    if (style_refused(style))
        return paramErr;
    return thread_new(style, entry, param, stack_size, options, resultp, madep);
}

/* A thread of either style, for Multiprocessing Services' tasks too. */
int16_t thread_new(int32_t style, gaddr entry, gaddr param, int32_t stack_size, int32_t options, gaddr resultp,
                   gaddr madep)
{
    if (madep)
        wr32(madep, kNoThreadID);
    if ((style != kCooperativeThread && style != kPreemptiveThread) || !entry)
        return paramErr;
    if (options & kUsePremadeThread) {
        if (pool[style] > 0)
            pool[style]--;
        else if (!(options & kCreateIfNeeded))
            return threadTooManyReqsErr;
    }
    int i = 1;
    while (i < MAX_THREADS && threads[i].used)
        i++;
    if (i == MAX_THREADS)
        return threadTooManyReqsErr;
    uint32_t size = stack_size > 0 ? (uint32_t)stack_size : DEFAULT_STACK;
    if (g_ppc_mode)
        size += STACK_68K;
    gaddr stack = tb_NewPtr((int32_t)size, false, false);
    exec_ctx *x = bb_calloc(1, sizeof *x, BB_TAG(exec_ctx));
    host_thread *h = new_host();
    if (!stack || !x || !h) {
        if (stack)
            tb_DisposePtr(stack);
        bb_free(x);
        if (h)
            free_host(h);
        return memFullErr;
    }
    hosts[i] = h;
    resumed[i] = false;
    thread *t = &threads[i];
    *t = (thread){ .used = true, .id = next_id++, .style = style, .stack = stack, .stack_size = size,
                   .entry = entry, .param = param, .result = resultp, .ctx = x,
                   .state = (options & kNewSuspend) ? kStoppedThreadState : kReadyThreadState };
    /* It starts with the creator's registers (A5 and the rest), its own
     * stacks, and nothing nested. */
    save_ctx(x);
    gaddr top = (stack + size) & ~15u;
    x->cpu.a[7] = top - 16;
    if (g_ppc_mode) {
        gaddr r1 = (top - STACK_68K - 64) & ~15u;
        wr32(r1, 0); /* the back chain ends here */
        x->ppc.gpr[1] = r1;
    }
    x->ppc.halted = false;
    memset(&x->trap, 0, sizeof x->trap);
    memset(&x->ppc_trap, 0, sizeof x->ppc_trap);
    x->ppc_returned = false;
    x->ppc_depth = 0;
    if (madep)
        wr32(madep, t->id);
    if (dbg_new)
        call_proc(dbg_new, t->id, 0);
    return noErr;
}

/* Multiprocessing Services' tasks run as threads (multiprocessing.c): its
 * code is told when one ends, and the thread to hand back to then. */
void thread_set_exit(uint32_t id, void (*hook)(uint32_t id, uint32_t result), uint32_t exit_to)
{
    int i = find((int32_t)id);
    if (i > 0) {
        threads[i].exit_hook = hook;
        threads[i].exit_to = exit_to;
    }
}

uint32_t thread_current_id(void) { return threads[current].id; }

int16_t tb_SetThreadScheduler(gaddr proc)
{
    scheduler = proc;
    return noErr;
}

int16_t tb_SetThreadSwitcher(int32_t id, gaddr proc, gaddr param, int8_t in)
{
    int i = find(id);
    if (i < 0)
        return threadNotFoundErr;
    if (in) {
        threads[i].switch_in = proc;
        threads[i].switch_in_param = param;
    } else {
        threads[i].switch_out = proc;
        threads[i].switch_out_param = param;
    }
    return noErr;
}

int16_t tb_SetThreadTerminator(int32_t id, gaddr proc, gaddr param)
{
    int i = find(id);
    if (i < 0)
        return threadNotFoundErr;
    threads[i].terminator = proc;
    threads[i].term_param = param;
    return noErr;
}

int16_t tb_SetDebuggerNotificationProcs(gaddr a, gaddr b, gaddr c)
{
    dbg_new = a;
    dbg_dispose = b;
    dbg_schedule = c;
    return noErr;
}

int16_t tb_DisposeThread(int32_t id, gaddr result, int8_t recycle)
{
    int i = find(id);
    if (i < 0)
        return threadNotFoundErr;
    if (i == 0)
        return threadProtocolErr; /* not the application thread */
    int style = threads[i].style;
    if (dbg_dispose)
        call_proc(dbg_dispose, threads[i].id, 0);
    finish_thread(i, result, true);
    if (recycle && (style == kCooperativeThread || style == kPreemptiveThread))
        pool[style]++;
    if (i == current)          /* a thread ending itself does not return: */
        longjmp(hosts[i]->top, 1); /* its host thread leaves */
    /* Another thread: its host thread, waiting, leaves. */
    pthread_mutex_lock(&baton);
    end_host(hosts[i]);
    hosts[i] = NULL;
    pthread_mutex_unlock(&baton);
    if (threads[i].stack)
        tb_DisposePtr(threads[i].stack);
    free_thread(&threads[i]);
    return noErr;
}

int16_t tb_YieldToThread(int32_t suggested)
{
    int i = reschedule(suggested == kNoThreadID ? -1 : find(suggested), true);
    if (i >= 0 && i != current) {
        idle_work(); /* another thread's turn; with none ready, a yield is a query */
        switch_to(i, false);
    }
    return noErr;
}

int16_t tb_GetCurrentThread(gaddr idp)
{
    if (idp)
        wr32(idp, threads[current].id);
    return noErr;
}

int16_t tb_GetThreadState(int32_t id, gaddr statep)
{
    int i = find(id);
    if (i < 0)
        return threadNotFoundErr;
    if (statep)
        wr16(statep, (uint16_t)threads[i].state);
    return noErr;
}

int16_t tb_SetThreadState(int32_t id, int16_t state, int32_t suggested)
{
    int i = find(id);
    if (i < 0)
        return threadNotFoundErr;
    if (state != kReadyThreadState && state != kStoppedThreadState && state != kRunningThreadState)
        return paramErr;
    if (i != current) {
        if (state == kRunningThreadState) { /* run it now */
            threads[i].state = kReadyThreadState;
            switch_to(i, false);
        } else {
            threads[i].state = state;
        }
        return noErr;
    }
    if (state == kStoppedThreadState) {
        int to = suggested == kNoThreadID ? -1 : find(suggested);
        /* (A Multiprocessing task handing back is no rescheduling.) */
        if (mp_is_task_thread(threads[current].id))
            to = to >= 0 && to != current && threads[to].state == kReadyThreadState ? to : next_ready();
        else
            to = reschedule(to, false);
        if (to < 0)
            return threadProtocolErr; /* nothing else could run */
        threads[current].state = kStoppedThreadState;
        switch_to(to, false);
    }
    return noErr;
}

/* Critical sections: no preemption while any thread is in one (they nest);
 * SetThreadStateEndCritical leaves one as it changes the state, so that a
 * thread can stop itself with nothing preempting it in between. */
int16_t tb_SetThreadStateEndCritical(int32_t id, int16_t state, int32_t suggested)
{
    if (critical > 0)
        critical--;
    return tb_SetThreadState(id, state, suggested);
}

int16_t tb_ThreadBeginCritical(void)
{
    if (critical < 0x7FFF)
        critical++;
    return noErr;
}

int16_t tb_ThreadEndCritical(void)
{
    if (critical > 0)
        critical--;
    return noErr;
}

/* A preemption point (the machine's slice boundaries, guest calls' pumps,
 * WaitNextEvent with waiting set): at the end of the running thread's time
 * slice, or at once when waiting, the processor goes to the next ready
 * preemptive thread (or, from a preemptive thread, the interrupted
 * cooperative one or any ready thread), where preemption is allowed. */
void thread_preempt_point(bool waiting)
{
    cpu68k *c = g_cpu;
    if (g_ppc_mode || critical || !c || c->halted || (c->sr & 0x0700) || time_in_interrupt())
        return;
    /* At the running thread's own level only: its own code, or (waiting)
     * a call it made from there. */
    int base = current == 0 ? 0 : 1;
    if (trap_call_depth() != base || mm_call_depth() != 0 || ppc_trap_depth() != 0 || mm_level_68k())
        return;
    bool mine = is_preemptive(current);
    if (mp_is_task_thread(threads[current].id))
        return;
    /* While the machine runs on to a safe point (drain.c), a cooperative
     * thread keeps the processor: the application's is to reach it. */
    if (!mine && drain_wanted())
        return;
    int to = next_of(true);
    if (to < 0 && !mine)
        return; /* no preemptive thread to give the processor to */
    if (!waiting && rd32(LM_Ticks) - slice_from < SLICE_TICKS)
        return;
    if (to < 0) {
        int coop = interrupted_coop ? find((int32_t)interrupted_coop) : -1;
        to = may_run(coop) ? coop : next_ready();
        if (to < 0) {
            slice_from = rd32(LM_Ticks); /* nothing else to run: a new slice */
            return;
        }
    }
    uint32_t was = interrupted_coop;
    if (!mine && !interrupted_coop)
        interrupted_coop = threads[current].id;
    to = reschedule(to, true);
    if (to < 0 || to == current) {
        interrupted_coop = was;
        slice_from = rd32(LM_Ticks);
        return;
    }
    LOGF(LOG_IDLE, "threads: thread %u preempted for thread %u\n", threads[current].id, threads[to].id);
    preempting = true; /* (note_park takes it) */
    switch_to(to, false);
}

/* Whether a preemptive thread is ready to run (WaitNextEvent doesn't
 * sleep then). */
bool thread_preemptive_ready(void) { return !g_ppc_mode && next_of(true) >= 0; }

int16_t tb_GetThreadCurrentTaskRef(gaddr refp)
{
    if (refp)
        wr32(refp, 1); /* one application */
    return noErr;
}

int16_t tb_GetThreadStateGivenTaskRef(int32_t ref, int32_t id, gaddr statep) { return tb_GetThreadState(id, statep); }

int16_t tb_SetThreadReadyGivenTaskRef(int32_t ref, int32_t id)
{
    int i = find(id);
    if (i < 0)
        return threadNotFoundErr;
    if (threads[i].state == kStoppedThreadState)
        threads[i].state = kReadyThreadState;
    return noErr;
}

/* ---- What ThreadsLib's own calls (os9left_threads.c) ask of the threads ---- */

gaddr thread_scheduler(void) { return scheduler; }
gaddr thread_debug_proc(int which) { return which == 0 ? dbg_new : which == 1 ? dbg_dispose : dbg_schedule; }

/* A thread's record: size 32, ID, state, style, stack size, stack base,
 * entry, parameter. */
int16_t thread_info(int32_t id, gaddr out)
{
    int i = find(id);
    if (i < 0)
        return threadNotFoundErr;
    const thread *t = &threads[i];
    uint32_t v[8] = { 32, t->id, (uint32_t)t->state, (uint32_t)t->style, t->stack_size, t->stack, t->entry, t->param };
    for (int k = 0; k < 8; k++)
        wr32(out + 4u * (unsigned)k, v[k]);
    return noErr;
}

unsigned thread_ids(uint32_t *ids, unsigned max)
{
    unsigned n = 0;
    for (int i = 0; i < MAX_THREADS && n < max; i++)
        if (threads[i].used)
            ids[n++] = threads[i].id;
    return n;
}

/* The PowerPC registers of a thread: 32 GPRs, LR, CTR, CR, XER and the PC,
 * 37 longs; read from the running thread's live registers or the others'
 * saved ones, and written back. */
int16_t thread_registers(int32_t id, bool write, gaddr rec)
{
    int i = find(id);
    if (i < 0)
        return threadNotFoundErr;
    ppc_cpu *p = i == current ? &g_ppc : threads[i].ctx ? &threads[i].ctx->ppc : NULL;
    if (!p)
        return threadProtocolErr;
    uint32_t *f[37];
    for (int k = 0; k < 32; k++)
        f[k] = &p->gpr[k];
    f[32] = &p->lr; f[33] = &p->ctr; f[34] = &p->cr; f[35] = &p->xer; f[36] = &p->pc;
    for (int k = 0; k < 37; k++) {
        if (write)
            *f[k] = rd32(rec + 4u * (unsigned)k);
        else
            wr32(rec + 4u * (unsigned)k, *f[k]);
    }
    return noErr;
}

/* The program's threads but its own are done with: CleanupThreadsPowerPC. */
void thread_cleanup(void)
{
    for (int i = 1; i < MAX_THREADS; i++)
        if (threads[i].used && i != current)
            tb_DisposeThread((int32_t)threads[i].id, 0, false);
    memset(pool, 0, sizeof pool);
}

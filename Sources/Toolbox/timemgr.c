/*
 * Time Manager and Vertical Retrace Manager tasks.
 *
 * Both ran at interrupt time.  Here they run between slices of emulation
 * (every few thousand instructions) and at the Event Manager's safe points,
 * unless the application has raised the interrupt mask.  A task runs with
 * all registers and the status register preserved around it, as an
 * interrupt handler would.
 *
 * Time Manager tasks get A1 = the task; a primed task runs once when its
 * time is up.  Extended tasks (InsXTime) are re-primed from their last
 * wake-up time rather than from now, so periodic tasks don't drift.
 * VBL tasks run at 60 Hz: each tick decrements vblCount and the task runs
 * when it reaches zero, getting A0 = the task.
 */
#include <string.h>
#include <time.h>

#include "m68k.h"
#include "hw68k.h"
#include "legacy.h"
#include "os9svc.h"
#include "tb_internal.h"

#define MAX_TASKS 64
#define TM_ACTIVE 0x8000
#define TM_EXTENDED 0x4000

static struct {
    gaddr tm;
    bool active;
    uint64_t due;  /* host ns */
    uint64_t wake; /* last wake-up time, for extended tasks */
} timers[MAX_TASKS];

static gaddr vbls[MAX_TASKS];
BB_HOST unsigned g_restore_epoch; /* tb_internal.h's scan_top */
BB_HOST static scan_top timers_top; /* the slots that may hold a task */
static int timers_in_use(void) { return scan_top_of(&timers_top, MAX_TASKS); }
static uint32_t vbl_ticks; /* Ticks when VBL tasks last ran */
static bool in_interrupt;
bool time_in_interrupt(void) { return in_interrupt; }

static uint64_t now(void) { return machine_time_ns(); }

static int find_timer(gaddr tm)
{
    for (int i = 0; i < MAX_TASKS; i++)
        if (timers[i].tm == tm)
            return i;
    return -1;
}

static void ins_time(gaddr tm, bool extended)
{
    if (!tm || find_timer(tm) >= 0)
        return;
    for (int i = 0; i < MAX_TASKS; i++)
        if (!timers[i].tm) {
            timers[i].tm = tm;
            scan_top_use(&timers_top, i, MAX_TASKS);
            timers[i].active = false;
            timers[i].wake = 0;
            uint16_t type = rd16(tm + TMTask_qType_off) & (uint16_t)~TM_ACTIVE;
            if (extended)
                type |= TM_EXTENDED;
            wr16(tm + TMTask_qType_off, type);
            if (extended)
                wr32(tm + TMTask_tmWakeUp_off, 0);
            return;
        }
}

/* What a call leaves in the task, for idle.c: a loop re-arming the same
 * task the same way each time round is nothing new.  The time left that
 * RmvTime gives back is a reading of the clock, as TickCount's is: what
 * the program does with it shows. */
static void tm_wrote(gaddr tm)
{
    if (tm)
        idle_wrote(tm + TMTask_qType_off, 2);
}

void tb_InsTime(gaddr taskp)
{
    ins_time(taskp, false);
    tm_wrote(taskp);
}

void tb_InsXTime(gaddr taskp)
{
    ins_time(taskp, true);
    tm_wrote(taskp);
}

/* count > 0: milliseconds; count < 0: microseconds, negated. */
static uint64_t count_ns(int32_t count)
{
    return count >= 0 ? (uint64_t)count * 1000000u : (uint64_t)(-(int64_t)count) * 1000u;
}

void tb_PrimeTime(gaddr taskp, int32_t count)
{
    int i = find_timer(taskp);
    if (i < 0)
        return;
    uint64_t base = now();
    bool extended = rd16(taskp + TMTask_qType_off) & TM_EXTENDED;
    if (extended && rd32(taskp + TMTask_tmWakeUp_off) && timers[i].wake)
        base = timers[i].wake;
    timers[i].due = base + count_ns(count);
    timers[i].active = true;
    wr16(taskp + TMTask_qType_off, rd16(taskp + TMTask_qType_off) | TM_ACTIVE);
    tm_wrote(taskp);
}

void tb_RmvTime(gaddr taskp)
{
    int i = find_timer(taskp);
    if (i < 0)
        return;
    /* tmCount gets the time left: in negated microseconds when it fits,
     * otherwise in positive milliseconds, as the Time Manager kept it.
     * A Director 4 projector (Total Distortion) times its frames this
     * way, priming a task for 16777215 ms and taking what is left from
     * that: clamped to 2147 seconds of microseconds, every frame looked
     * hours long and the score raced past its tempo settings. */
    int32_t left = 0;
    if (timers[i].active) {
        uint64_t t = now();
        uint64_t us = timers[i].due > t ? (timers[i].due - t) / 1000u : 0;
        if (us <= 0x7FFFFFFF)
            left = -(int32_t)us;
        else
            left = us / 1000u > 0x7FFFFFFF ? 0x7FFFFFFF : (int32_t)(us / 1000u);
    }
    wr32(taskp + TMTask_tmCount_off, (uint32_t)left);
    wr16(taskp + TMTask_qType_off, rd16(taskp + TMTask_qType_off) & (uint16_t)~TM_ACTIVE);
    memset(&timers[i], 0, sizeof timers[i]);
    tm_wrote(taskp);
}

/* The VBL queue in low memory (VBLQueue: qFlags, qHead, qTail), which
 * programs walk to find their tasks: the installed tasks, linked through
 * their qLink fields in the order they run. */
static gaddr system_vbl; /* stands for the system's own tasks, ahead of any program's */

static void link_vbl_queue(void)
{
    gaddr head = system_vbl, prev = system_vbl;
    if (system_vbl)
        wr32(system_vbl, 0);
    for (int i = 0; i < MAX_TASKS; i++) {
        gaddr v = vbls[i];
        if (!v)
            continue;
        wr32(v, 0);
        if (prev)
            wr32(prev, v);
        else
            head = v;
        prev = v;
    }
    wr16(LM_VBLQueue, 0);
    wr32(LM_VBLQueue + 2, head);
    wr32(LM_VBLQueue + 6, prev);
}

int16_t tb_VInstall(gaddr vtaskp)
{
    if (!vtaskp)
        return -2; /* qErr */
    for (int i = 0; i < MAX_TASKS; i++)
        if (vbls[i] == vtaskp)
            return noErr;
    for (int i = 0; i < MAX_TASKS; i++)
        if (!vbls[i]) {
            vbls[i] = vtaskp;
            link_vbl_queue();
            return noErr;
        }
    return -2;
}

int16_t tb_VRemove(gaddr vtaskp)
{
    for (int i = 0; i < MAX_TASKS; i++)
        if (vbls[i] == vtaskp) {
            vbls[i] = 0;
            link_vbl_queue();
            return noErr;
        }
    return -1; /* qErr for a task not in the queue */
}

int16_t tb_SlotVInstall(gaddr vtaskp, int16_t slot) { return tb_VInstall(vtaskp); }
int16_t tb_SlotVRemove(gaddr vtaskp, int16_t slot) { return tb_VRemove(vtaskp); }

/* Run guest code as an interrupt handler would: everything preserved.
 * The stack holds what the interrupt left there: the exception frame (the
 * interrupted SR and PC, a level 1 autovector's format word) under the
 * registers the handler saved (D0-D3/A0-A3).  A task may change the PC
 * there to send the interrupted code elsewhere when the interrupt
 * returns: MPW Shell's waits for the next tick in BRA.S *, and its VBL
 * task finds that PC on the stack and steps it past the loop.  A 68000's
 * frame has no format word.  Between the saved registers and the task,
 * depth longs stand for the returns of the routines that dispatched the
 * interrupt to it. */
static void interrupt_call_at(gaddr fn, gaddr a0, gaddr a1, uint32_t d0, gaddr arg, int depth)
{
    cpu68k *c = g_cpu;
    uint32_t d[8], a[8];
    memcpy(d, c->d, sizeof d);
    memcpy(a, c->a, sizeof a);
    uint16_t sr = c->sr;
    uint32_t pc = c->pc;
    if (c->model != 68000)
        cpu_push16(c, 0x0064); /* format 0, vector 25 */
    cpu_push32(c, pc);
    cpu_push16(c, sr);
    gaddr frame = c->a[7];
    for (int i = 3; i >= 0; i--)
        cpu_push32(c, a[i]);
    for (int i = 3; i >= 0; i--)
        cpu_push32(c, d[i]);
    while (depth-- > 0)
        cpu_push32(c, 0);
    if (arg)
        cpu_push32(c, arg);
    c->d[0] = d0;
    c->a[0] = a0;
    c->a[1] = a1;
    c->sr = (uint16_t)((c->sr & ~0x0700) | 0x0100); /* level 1, as the VIA interrupt */
    guest_call(fn);
    uint32_t back = rd32((frame + 2) & c->addr_mask);
    memcpy(c->d, d, sizeof d);
    memcpy(c->a, a, sizeof a);
    c->sr = sr;
    if (back != pc && (!g_ppc_mode || mm_level_68k()) && !c->halted)
        c->pc = back;
}

static void interrupt_call_arg(gaddr fn, gaddr a0, gaddr a1, uint32_t d0, gaddr arg)
{
    interrupt_call_at(fn, a0, a1, d0, arg, 0);
}
static void interrupt_call_d0(gaddr fn, gaddr a0, gaddr a1, uint32_t d0) { interrupt_call_arg(fn, a0, a1, d0, 0); }
static void interrupt_call(gaddr fn, gaddr a0, gaddr a1) { interrupt_call_d0(fn, a0, a1, 0); }

/* A completion routine gets the parameter block in A0 and the result in
 * D0; MacTCP's are C functions, void (*)(TCPiopb *), and take the block
 * on the stack as well (QuickDNS Lite's TCPCreate completion). */
static void call_completion(gaddr fn, gaddr pb, int16_t result)
{
    interrupt_call_arg(fn, pb, 0, (uint32_t)(int32_t)result, mactcp_pb(pb) ? pb : 0);
}
void time_interrupt_call(gaddr fn, gaddr a0, gaddr a1) { interrupt_call(fn, a0, a1); }

/* Completion routines of asynchronous File and Device Manager calls: our
 * calls finish at once, and their completions run soon after, at interrupt
 * level, with the parameter block in A0 and the result in D0, as when the
 * I/O finished. Not from inside the call: a completion that queues the
 * next read would otherwise recurse. */
enum { MAX_COMPLETIONS = 64 };
typedef struct {
    gaddr pb;
    int16_t result;
    gaddr dce; /* the driver whose queue holds the request, or 0 */
} completion;
static completion completions[MAX_COMPLETIONS];
static int ncompletions;

static void complete_later(gaddr pb, int16_t result, gaddr dce)
{
    if (ncompletions < MAX_COMPLETIONS) {
        completions[ncompletions++] = (completion){ pb, result, dce };
        /* Until its completion runs the call is still going on, as the
         * I/O was: a program that waits for ioResult and then forgets the
         * block (MacGLQuake's, on the stack) must not get the completion
         * after the block has gone. */
        if (rd32(pb + 12))
            wr16(pb + 16, (uint16_t)ioInProgress);
    }
}

void io_complete_later(gaddr pb, int16_t result) { complete_later(pb, result, 0); }

/* A request a driver keeps in its DCE's queue until it finishes, as the
 * Device Manager queued them: the request finished is the one at the
 * queue's head when its completion runs, as IODone took it, not the block
 * the call was made with.  StartSound's glue (THINK C's and MPW's), asked
 * for a sound while one plays, copies the playing write's block to a
 * larger one with the new sound after it, frees the old and puts the copy
 * at the head of SoundDCE's queue; the old block's ioCompletion is soon
 * something else's (Continuum's sound, at interrupt level, into the
 * middle of its own code). */
void io_complete_later_queued(gaddr dce, gaddr pb, int16_t result) { complete_later(pb, result, dce); }

/* The head of a driver's queue taken off it (the request finishing), or
 * pb when the queue is empty. */
static gaddr dequeue_head(gaddr dce, gaddr pb)
{
    gaddr q = dce + DCtlEntry_dCtlQHdr_off;
    gaddr head = rd32(q + 2);
    if (!head)
        return pb;
    gaddr next = rd32(head); /* qLink */
    wr32(q + 2, next);
    if (!next)
        wr32(q + 6, 0);
    return head;
}

void io_complete_queued_now(gaddr dce, gaddr pb, int16_t result)
{
    pb = dequeue_head(dce, pb);
    wr16(pb + 16, (uint16_t)result);
    gaddr fn = rd32(pb + 12);
    if (fn)
        call_completion(fn, pb, result);
}

/* A queued call finishes: its result in ioResult, then its completion. */
static int completing; /* inside a completion routine */
static void complete(gaddr pb, int16_t result, gaddr dce)
{
    if (dce)
        pb = dequeue_head(dce, pb);
    wr16(pb + 16, (uint16_t)result); /* ioResult */
    gaddr fn = rd32(pb + 12);        /* ioCompletion */
    if (fn) {
        completing++;
        call_completion(fn, pb, result);
        completing--;
    }
}

/* A File or Device Manager call that finished at once: as on a Mac whose
 * disk needed no waiting, its completion runs before the call returns
 * (MacGLQuake's GUSI then never waits for one, a wait it isn't set up
 * for).  One a completion routine makes waits for the pump instead, so a
 * completion that issues the next read doesn't recurse. */
void io_complete_soon(gaddr pb, int16_t result)
{
    if (completing)
        io_complete_later(pb, result);
    else
        complete(pb, result, 0);
}

/* Deferred tasks (DTInstall): run once at the next interrupt pump. */
static gaddr deferred[MAX_COMPLETIONS];
static int ndeferred;

int16_t tb_DTInstall(gaddr task)
{
    if (!task || rd16(task + 4) != 7) /* dtQType */
        return -1; /* vTypErr */
    if (ndeferred >= MAX_COMPLETIONS)
        return -1;
    deferred[ndeferred++] = task;
    return noErr;
}

static void run_deferred(void)
{
    int n = ndeferred;
    gaddr due[MAX_COMPLETIONS];
    memcpy(due, deferred, sizeof due[0] * (size_t)n);
    ndeferred = 0;
    for (int i = 0; i < n; i++) {
        gaddr fn = rd32(due[i] + 8);
        if (fn)
            interrupt_call(fn, due[i], rd32(due[i] + 12));
    }
}

/* A request killed (KillIO): its completion runs now, inside the call, as
 * the Device Manager finished killed requests, with any still waiting for
 * the same parameter block first.  The program may dispose of the block
 * as soon as KillIO returns (Continuum and The Colony do, then reuse the
 * memory), so later would read a stale ioCompletion. */
/* KillIO on a driver: the completions of its requests that finished but
 * have not run yet run now, for the same reason. */
void io_complete_now_for(int16_t refnum)
{
    for (int i = 0; i < ncompletions;) {
        gaddr pb = completions[i].pb, dce = completions[i].dce;
        /* A queued request's block may have moved: its driver says. */
        int16_t of = (int16_t)rd16(dce ? dce + DCtlEntry_dCtlRefNum_off : pb + 24); /* ioRefNum */
        if (of == refnum) {
            int16_t r = completions[i].result;
            memmove(completions + i, completions + i + 1, sizeof completions[0] * (size_t)(--ncompletions - i));
            complete(pb, r, dce);
            i = 0; /* a completion may have queued more */
        } else {
            i++;
        }
    }
}

void io_complete_now(gaddr pb, int16_t result)
{
    for (int i = 0; i < ncompletions;) {
        if (completions[i].pb == pb) {
            int16_t r = completions[i].result;
            gaddr dce = completions[i].dce;
            memmove(completions + i, completions + i + 1, sizeof completions[0] * (size_t)(--ncompletions - i));
            complete(pb, r, dce);
        } else {
            i++;
        }
    }
    gaddr fn = rd32(pb + 12); /* ioCompletion */
    if (fn)
        call_completion(fn, pb, result);
}

/* Whether a completion routine or deferred task waits for the next pump. */
bool time_io_pending(void) { return ncompletions || ndeferred; }

static void run_completions(void)
{
    /* Those a completion queues wait for the next pump. */
    int n = ncompletions;
    completion due[MAX_COMPLETIONS];
    memcpy(due, completions, sizeof due[0] * (size_t)n);
    ncompletions = 0;
    for (int i = 0; i < n; i++)
        complete(due[i].pb, due[i].result, due[i].dce);
}

/* One tick's VBL tasks: each count down, those reaching zero run. */
static void vbl_tick(void)
{
    for (int i = 0; i < MAX_TASKS; i++) {
        gaddr v = vbls[i];
        if (!v)
            continue;
        int16_t count = (int16_t)rd16(v + VBLTask_vblCount_off);
        if (count <= 0)
            continue;
        wr16(v + VBLTask_vblCount_off, (uint16_t)(count - 1));
        /* As the Mac Plus's VBL interrupt reached it, through the level 1
         * dispatch table and the retrace handler: its SR at 44(SP).  The
         * Talking Moose's Quick Stop finds the interrupted PC at 46(SP) and
         * the interrupted code's return address at 50(SP) (on a 68000). */
        if (count == 1)
            interrupt_call_at(rd32(v + VBLTask_vblAddr_off), v, 0, 0, 0, 2);
    }
}

/* Whether a Time Manager or VBL task is waiting to run. */
bool time_busy(void)
{
    for (int i = 0; i < timers_in_use(); i++)
        if (timers[i].tm && timers[i].active)
            return true;
    return time_vbl_tasks();
}

/* Whether a VBL task is installed: it runs at every tick. */
bool time_vbl_tasks(void)
{
    for (int i = 0; i < MAX_TASKS; i++)
        if (vbls[i])
            return true;
    return false;
}

/* When the next Time Manager task is due (machine ns), 0 if none. */
uint64_t time_next_due(void)
{
    uint64_t due = 0;
    for (int i = 0; i < timers_in_use(); i++)
        if (timers[i].tm && timers[i].active && (!due || timers[i].due < due))
            due = timers[i].due;
    return due;
}

void time_pump(void)
{
    cpu68k *c = g_cpu;
    if (in_interrupt || !c || c->halted || (c->sr & 0x0700))
        return;
    in_interrupt = true;
    idle_interrupt_enter();
    run_completions();
    run_deferred();
    sound_pump(); /* sound completion ran at interrupt time too */
    midi_pump();
    opentransport_poll(); /* Open Transport's notifiers, at deferred task time */
    ot_tasks_pump();      /* and its timer, deferred and system tasks */
    os9svc_pump();        /* Driver Services' timers and queued secondary handlers */
    mactcp_poll();        /* MacTCP's calls in progress and its notification routines */
    serial_poll();        /* serial reads waiting for their bytes */
    ctb_poll();           /* Communications Toolbox connections and their completion routines */
    appletalk_poll();     /* datagrams for socket listeners, NBP's answers */
    ppc_toolbox_poll();   /* PPC Toolbox sessions: requests, answers and blocks */
    qt_callbacks_periodic(); /* QuickTime's time base callbacks at interrupt time */
    speech_interrupt();   /* the Speech Manager's callbacks, as the voice reaches them */
    adb_pump();
    hw_pump();            /* the VIA's timers and interrupts, the sound buffer */
    bool armed = false; /* the clock read only with a task waiting */
    int top = timers_in_use();
    for (int i = 0; i < top && !armed; i++)
        armed = timers[i].tm && timers[i].active;
    if (!armed) {
        while (top > 0 && !timers[top - 1].tm)
            top--;
        scan_top_trim(&timers_top, top);
    }
    uint64_t t = armed ? now() : 0;
    /* (A task may install another: the bound is read again each time.) */
    for (int i = 0; armed && i < timers_in_use(); i++) {
        if (!timers[i].tm || !timers[i].active || timers[i].due > t)
            continue;
        gaddr tm = timers[i].tm;
        timers[i].active = false;
        timers[i].wake = timers[i].due;
        wr16(tm + TMTask_qType_off, rd16(tm + TMTask_qType_off) & (uint16_t)~TM_ACTIVE);
        if (rd16(tm + TMTask_qType_off) & TM_EXTENDED)
            wr32(tm + TMTask_tmWakeUp_off, (uint32_t)(timers[i].due / 1000000u) | 1);
        gaddr fn = rd32(tm + TMTask_tmAddr_off);
        if (fn)
            interrupt_call(fn, fn, tm);
    }
    /* VBL tasks: once per elapsed tick, at most a few ticks' worth at once. */
    uint32_t ticks = rd32(LM_Ticks);
    uint32_t n = ticks - vbl_ticks;
    if (n > 4)
        n = 4;
    vbl_ticks = ticks;
    while (n--)
        vbl_tick();
    idle_interrupt_leave();
    in_interrupt = false;
}

/* DoVBLTask: a slot's retrace, its tasks run as on a tick (all are the
 * built-in video's: SlotVInstall is VInstall's). */
void time_vbl_task(void)
{
    if (in_interrupt)
        return;
    in_interrupt = true;
    idle_interrupt_enter();
    vbl_tick();
    idle_interrupt_leave();
    in_interrupt = false;
}

void time_reset(void)
{
    midi_reset();
    memset(timers, 0, sizeof timers);
    memset(vbls, 0, sizeof vbls);
    /* A real Mac's queue always holds system tasks (the cursor's, ADB's), so
     * programs that find theirs by its predecessor's link find it.  Ours
     * waits for ever (vblCount 0) and would only return. */
    system_vbl = mm_new_ptr_in(rd32(LM_SysZone), VBLTask_SIZEOF + 2, true);
    if (system_vbl) {
        wr16(system_vbl + 4, 1); /* qType: vType */
        wr16(system_vbl + VBLTask_SIZEOF, 0x4E75); /* RTS */
        wr32(system_vbl + VBLTask_vblAddr_off, system_vbl + VBLTask_SIZEOF);
    }
    link_vbl_queue();
    vbl_ticks = 0;
    ncompletions = 0;
    ndeferred = 0;
    in_interrupt = false;
}

/*
 * Process Manager: one program per host process (PLAN.md M21 phase 2), and
 * the Process Manager's list made from the runs listening for Apple events
 * (aem_remote.c's folder of sockets, every run's, headless ones too).
 * This program is first; the Finder follows it in the list (programs find
 * it by its type and creator to send it events): a run of Apple's Finder
 * when there is one, otherwise a name only, whose events aem.c carries
 * out; then the other runs, as serial numbers {1, their process ID}, so
 * programs can find each other by signature and send events.  One the
 * program told to quit leaves its list without being told (quit_runs).
 * When the run is the Finder itself (bluebox run on a 'FNDR' file), it is
 * that Finder process, first in the list.
 *
 * Bringing a process forward goes through the host (machine_set_process_
 * host: AppKit's activation, whose suspend and resume events the host
 * posts); headless, by a control message to the run ('actv'), this run
 * taking its suspend event itself.  Restart, Shut Down and Quit All from
 * the Finder ask every other run to quit, the Finder last.  Temporary
 * memory comes from the growable application heap.
 */
#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <limits.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "carbon_hi.h"
#include "machine.h"
#include "tb_internal.h"

enum { procNotFound = -600 };
#define OUR_PSN 0x1000u
#define FINDER_PSN 0x1001u
#define kCurrentProcess 2u
#define kSystemProcess 1u

static uint32_t our_psn(void) { return g_is_finder ? FINDER_PSN : OUR_PSN; }

/* The Finder has been told to quit: an installer making way quits every
 * other application and waits for each to leave the list (Internet
 * Explorer 4.01's Installer VISE waited for ever on the Finder), so it is
 * no longer listed.  Starting it again lists it again. */
static bool finder_quit;

/* Other Blue Box runs this program told to quit, by process ID.  An
 * installer making way sends Quit to every process it lists and waits for
 * each to go; the other runs are the user's own programs, so the Quit is
 * not delivered (aem_remote_quit) and the run is taken off this program's
 * list instead, as if it had quit.  Programs that only look another up
 * and send it events still find it, and a run the program launched
 * itself is its own to quit. */
static int quit_runs[32];
static int nquit_runs;

/* The Finder brought to the front by SetFrontProcess, until this
 * process is again: GetFrontProcess says so.  (FinderLaunch brings the
 * Finder forward and waits until it is in front, asking for ever.) */
static bool finder_in_front;

/* This process hidden by ShowHideProcess (below). */
static bool proc_hidden;
static int proc_nhidden;

/* The host's side (machine_set_process_host); none headless. */
BB_HOST static machine_process_host phost;

void machine_set_process_host(const machine_process_host *host)
{
    if (host)
        phost = *host;
    else
        memset(&phost, 0, sizeof phost);
}

/* Headless (no host activation): the run SetFrontProcess brought forward,
 * in front until this one is again; and whether this one was sent behind,
 * so that coming forward again is a resume event. */
static int front_run;
static bool sent_behind;
static void go_behind(void);

void process_reset(void)
{
    finder_quit = false;
    nquit_runs = 0;
    proc_hidden = false;
    proc_nhidden = 0;
    finder_in_front = false;
    front_run = 0;
    sharedheap_reset();
    /* Launched behind its launcher (launchDontSwitch): a resume when it
     * comes forward. */
    const char *behind = getenv("BLUEBOX_LAUNCH_BEHIND");
    sent_behind = behind && *behind == '1';
}

void process_finder_quit(void) { finder_quit = true; }

bool process_other_run_quit_by_us(int pid)
{
    for (int i = 0; i < nquit_runs; i++)
        if (quit_runs[i] == pid)
            return true;
    return false;
}

void process_other_run_quit(int pid)
{
    if (process_other_run_quit_by_us(pid))
        return;
    if (nquit_runs == 32) /* the oldest makes way */
        memmove(quit_runs, quit_runs + 1, sizeof quit_runs - sizeof *quit_runs), nquit_runs--;
    quit_runs[nquit_runs++] = pid;
}

static bool listed(int pid, machine_ae_process *found);

/* A run of Apple's Finder (type 'FNDR', or the Finder's signature) other
 * than this one: its listing entry. */
static bool finder_run(machine_ae_process *found)
{
    if (g_is_finder || finder_quit)
        return false;
    machine_ae_process procs[64];
    int n = machine_ae_processes(procs, 64);
    for (int i = 0; i < n; i++) {
        if (procs[i].pid == getpid() || process_other_run_quit_by_us(procs[i].pid))
            continue;
        uint8_t name[32];
        uint32_t type = 0;
        char path[8];
        if (procs[i].signature == fourcc("MACS") ||
            (machine_ae_process_info(procs[i].pid, procs[i].signature, name, &type, path, sizeof path) &&
             type == fourcc("FNDR"))) {
            *found = procs[i];
            return true;
        }
    }
    return false;
}

/* The Finder's serial number, {0, $1001}, the number a Finder run is
 * listed under ({1, its process ID} names it too); when the run is the
 * Finder, that is us. */
bool process_is_finder(uint32_t hi, uint32_t lo)
{
    if (hi == 0 && lo == FINDER_PSN)
        return true;
    machine_ae_process f;
    return hi == 1 && finder_run(&f) && (uint32_t)f.pid == lo;
}
static bool is_finder(gaddr psn) { return !g_is_finder && !finder_quit && process_is_finder(rd32(psn), rd32(psn + 4)); }

uint32_t process_our_psn(void) { return our_psn(); }
/* Ours: our serial number, kCurrentProcess, or the number the other runs
 * know us by. */
bool process_is_us(uint32_t hi, uint32_t lo)
{
    return (hi == 0 && (lo == our_psn() || lo == kCurrentProcess)) || (hi == 1 && lo == (uint32_t)getpid());
}
static bool is_us(gaddr psn) { return process_is_us(rd32(psn), rd32(psn + 4)); }

/* A run's serial number as this program sees it. */
static void put_psn_of(gaddr psn, int pid)
{
    machine_ae_process f;
    if (pid == getpid()) {
        wr32(psn, 0);
        wr32(psn + 4, our_psn());
    } else if (finder_run(&f) && f.pid == pid) {
        wr32(psn, 0);
        wr32(psn + 4, FINDER_PSN);
    } else {
        wr32(psn, 1);
        wr32(psn + 4, (uint32_t)pid);
    }
}

static void put_us(gaddr psn)
{
    wr32(psn, 0);
    wr32(psn + 4, our_psn());
}

int16_t tb_GetCurrentProcess(gaddr psn)
{
    put_us(psn);
    return noErr;
}

/* The runs LaunchApplication started, by process ID: a Mac's Process
 * Manager lists a process from its launch, but a run is listed only once
 * it listens for events, a moment later. */
static int launched[32];
static int nlaunched, last_launched;

void machine_launched_process(int pid) { last_launched = pid; }

static bool listed(int pid, machine_ae_process *found)
{
    machine_ae_process procs[64];
    int n = machine_ae_processes(procs, 64);
    for (int i = 0; i < n; i++)
        if (procs[i].pid == pid && !process_other_run_quit_by_us(pid)) {
            *found = procs[i];
            return true;
        }
    return false;
}

bool process_launched_by_us(int pid)
{
    for (int i = 0; i < nlaunched; i++)
        if (launched[i] == pid)
            return true;
    return false;
}

bool process_await_launched(int pid)
{
    if (!process_launched_by_us(pid) || pid <= 0 || process_other_run_quit_by_us(pid))
        return false;
    machine_ae_process p;
    for (int waited = 0; waited < 30000; waited += 20) { /* a program starting up, at most half a minute */
        if (listed(pid, &p))
            return true;
        if (kill(pid, 0) != 0 && errno == ESRCH)
            return false;
        usleep(20000);
    }
    return false;
}

/* Another run, by its serial number: its listing entry.  The Finder's
 * number is a Finder run's, when one listens. */
static bool other_run(gaddr psn, machine_ae_process *found)
{
    if (is_us(psn))
        return false;
    if (rd32(psn) == 0 && rd32(psn + 4) == FINDER_PSN)
        return finder_run(found);
    if (rd32(psn) != 1)
        return false;
    int pid = (int)rd32(psn + 4);
    return listed(pid, found) || (process_await_launched(pid) && listed(pid, found));
}

int16_t tb_GetNextProcess(gaddr psn)
{
    if (rd32(psn) == 0 && rd32(psn + 4) == 0) { /* kNoProcess: the first one */
        put_us(psn);
        return noErr;
    }
    if (is_us(psn) && !g_is_finder && !finder_quit) { /* then the Finder */
        wr32(psn, 0);
        wr32(psn + 4, FINDER_PSN);
        return noErr;
    }
    /* Then the other runs, in process ID order (a Finder run is listed
     * as the Finder, above). */
    uint32_t after = is_finder(psn) || is_us(psn) ? 0 : rd32(psn) == 1 ? rd32(psn + 4) : UINT32_MAX;
    machine_ae_process procs[64], finder;
    int finder_pid = finder_run(&finder) ? finder.pid : 0;
    int n = machine_ae_processes(procs, 64);
    uint32_t next = UINT32_MAX;
    for (int i = 0; i < n; i++)
        if (procs[i].pid != getpid() && procs[i].pid != finder_pid && !process_other_run_quit_by_us(procs[i].pid) &&
            (uint32_t)procs[i].pid > after && (uint32_t)procs[i].pid < next)
            next = (uint32_t)procs[i].pid;
    if (next != UINT32_MAX) {
        wr32(psn, 1);
        wr32(psn + 4, next);
        return noErr;
    }
    wr32(psn, 0);
    wr32(psn + 4, 0);
    return procNotFound;
}

uint16_t g_app_size_flags;

extern char g_app_path[];
extern uint32_t g_app_creator;

static bool listed_or_us(int pid)
{
    machine_ae_process p;
    return pid == getpid() || listed(pid, &p);
}

/* The partition reported for the Finder and other runs that have not
 * told theirs (an older run): about a System 7.5 Finder's. */
#define OTHER_PARTITION 0x100000u

/* ---- Memory, told between runs ----
 * Each run is a host process of its own, so its memory is not another's
 * to see; it tells the others its partition and what is in use in it
 * (machine_ae_publish_memory), at its event calls, for About This
 * Macintosh's bars and GetProcessInformation in the others.  The
 * partition is what the SIZE resource asked (the heap MaxApplZone makes),
 * or what is in use when the program has grown its zone on demand past
 * that (Blue Box lets it), with the stack above it; what is in use is the
 * zone's blocks that are not free, with the stack. */
void process_own_memory(uint32_t *partition, uint32_t *used)
{
    uint32_t stack = rd32(LM_DefltStack);
    uint32_t heap = mm_appl_heap_size(), in_use = mm_appl_zone_used();
    if (!heap)
        heap = mm_appl_zone_extent(); /* no SIZE resource: the zone as it is */
    *partition = (heap > in_use ? heap : in_use) + stack;
    *used = in_use + stack;
    if (*used > *partition)
        *used = *partition;
}

/* Told about once a second, in whole K so that it changes only as the
 * memory does. */
void process_memory_poll(void)
{
    BB_HOST static uint32_t last;
    uint32_t now = rd32(LM_Ticks);
    if (last && now - last < 60)
        return;
    last = now;
    uint32_t partition, used;
    process_own_memory(&partition, &used);
    machine_ae_publish_memory(partition & ~0x3FFu, (used + 0x3FF) & ~0x3FFu);
}

/* Another run's partition and use, as it told them; false if it has not
 * (an older run, or one not yet at its event loop). */
static bool other_memory(int pid, uint32_t sig, uint32_t *partition, uint32_t *used)
{
    machine_ae_run_detail d;
    if (!machine_ae_run_details(pid, sig, &d) || !d.partition)
        return false;
    *partition = d.partition;
    *used = d.used < d.partition ? d.used : d.partition;
    return true;
}

/* The partitions of the other runs, which a Finder's run counts out of
 * the machine's memory as a Mac's Process Manager did (process_temp_room):
 * looked at again at most every half second of real time, or when the
 * folder of runs changes (process_memory_forget). */
BB_HOST static double others_when;
BB_HOST static uint32_t others_sum;

void process_memory_forget(void) { others_when = 0; }

uint32_t process_other_partitions(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    double now = (double)t.tv_sec + (double)t.tv_nsec / 1e9;
    if (others_when > 0 && now - others_when < 0.5)
        return others_sum;
    others_when = now;
    uint32_t sum = 0;
    machine_ae_process procs[64];
    int n = machine_ae_processes(procs, 64);
    for (int i = 0; i < n; i++) {
        uint32_t part, used;
        if (procs[i].pid != getpid() && !process_other_run_quit_by_us(procs[i].pid) &&
            other_memory(procs[i].pid, procs[i].signature, &part, &used))
            sum += part;
    }
    others_sum = sum;
    return sum;
}

/* OSDispatch $75's answer for a process (finder.c): this run's own
 * figures, another's as it told them; the system process's ({0, 1}) is
 * what the machine's memory leaves after the largest unused block
 * (unused) and every process's partition, of which the system heap's free
 * space is not in use. */
int16_t process_memory_use(gaddr psn, uint32_t *partition, uint32_t *used, uint32_t unused)
{
    if (rd32(psn) == 0 && rd32(psn + 4) == kSystemProcess) {
        /* The Finder's partition is the system's, as About This
         * Computer shows it (it leaves the Finder out of its list). */
        uint32_t ram = gestalt_value(fourcc("ram "), g_mem_report_cap), own = 0, own_used = 0;
        if (!g_is_finder)
            process_own_memory(&own, &own_used);
        uint64_t taken = (uint64_t)unused + process_other_partitions() + own;
        uint32_t sys = taken < ram ? ram - (uint32_t)taken : 0;
        uint32_t sys_free = (uint32_t)tb_FreeMem(true);
        *partition = sys;
        *used = sys_free < sys ? sys - sys_free : 0;
        return noErr;
    }
    if (is_us(psn)) {
        process_own_memory(partition, used);
        return noErr;
    }
    machine_ae_process other;
    if (other_run(psn, &other)) {
        if (!other_memory(other.pid, other.signature, partition, used)) {
            *partition = OTHER_PARTITION;
            *used = OTHER_PARTITION - OTHER_PARTITION / 4;
        }
        return noErr;
    }
    return procNotFound;
}

static int16_t process_info(gaddr psn, gaddr info)
{
    machine_ae_process other;
    if (other_run(psn, &other)) {
        /* What the listing says: its signature, and what the run tells of
         * itself: its name, type and application file (Cumulus's Slide
         * Show opens the running Cumulus's file by it). */
        uint8_t other_name[32] = { 0 };
        uint32_t other_type = fourcc("APPL");
        char other_path[1024] = "";
        machine_ae_process_info(other.pid, other.signature, other_name, &other_type, other_path, sizeof other_path);
        gaddr name = ProcessInfoRec_processName(info);
        if (name)
            gput(name, other_name, 1 + (uint32_t)other_name[0]);
        put_psn_of(info + ProcessInfoRec_processNumber_off, other.pid);
        ProcessInfoRec_set_processType(info, other_type);
        ProcessInfoRec_set_processSignature(info, (int32_t)other.signature);
        /* What it says of itself: its SIZE flags, who launched it, when
         * (as Ticks here, which it would have been on one Mac). */
        machine_ae_run_detail d;
        bool detailed = machine_ae_run_details(other.pid, other.signature, &d);
        ProcessInfoRec_set_processMode(info, (detailed ? d.size_flags : 0) | 0x0040); /* takes high-level events */
        ProcessInfoRec_set_processLocation(info, 0);
        /* A partition of its own, as a Finder's or an application's,
         * as the run told it: memory monitors divide by it (Monitor
         * showed each one's use), About This Macintosh draws its bar. */
        uint32_t part = OTHER_PARTITION, used = OTHER_PARTITION - OTHER_PARTITION / 4;
        other_memory(other.pid, other.signature, &part, &used);
        ProcessInfoRec_set_processSize(info, part);
        ProcessInfoRec_set_processFreeMem(info, part - used);
        wr32(info + ProcessInfoRec_processLauncher_off, 0);
        wr32(info + ProcessInfoRec_processLauncher_off + 4, 0);
        if (detailed && d.launcher > 0 && listed_or_us(d.launcher))
            put_psn_of(info + ProcessInfoRec_processLauncher_off, d.launcher);
        uint32_t launched_at = 0;
        if (detailed && d.started > 0) {
            int64_t ago = (int64_t)time(NULL) - d.started;
            uint32_t ticks = rd32(LM_Ticks);
            launched_at = ago > 0 && (uint64_t)ago * 60 < ticks ? ticks - (uint32_t)ago * 60 : 0;
        }
        ProcessInfoRec_set_processLaunchDate(info, launched_at);
        ProcessInfoRec_set_processActiveTime(info, 0);
        gaddr spec = ProcessInfoRec_processAppSpec(info);
        if (spec) {
            gmemset(spec, 0, FSSpec_SIZEOF);
            if (other_path[0] == '/' && access(other_path, F_OK) == 0)
                fm_spec_for_path(other_path, spec);
        }
        return noErr;
    }
    if (is_finder(psn)) {
        gaddr name = ProcessInfoRec_processName(info);
        if (name)
            gput(name, "\006Finder", 7);
        gmemcpy(info + ProcessInfoRec_processNumber_off, psn, 8);
        ProcessInfoRec_set_processType(info, fourcc("FNDR"));
        ProcessInfoRec_set_processSignature(info, fourcc("MACS"));
        ProcessInfoRec_set_processMode(info, 0x0040); /* takes high-level events */
        ProcessInfoRec_set_processLocation(info, 0);
        ProcessInfoRec_set_processSize(info, OTHER_PARTITION);
        ProcessInfoRec_set_processFreeMem(info, OTHER_PARTITION / 4);
        wr32(info + ProcessInfoRec_processLauncher_off, 0);
        wr32(info + ProcessInfoRec_processLauncher_off + 4, 0);
        ProcessInfoRec_set_processLaunchDate(info, 0);
        ProcessInfoRec_set_processActiveTime(info, 0);
        gaddr spec = ProcessInfoRec_processAppSpec(info);
        if (spec)
            gmemset(spec, 0, FSSpec_SIZEOF);
        return noErr;
    }
    if (!is_us(psn))
        return procNotFound;
    gaddr name = ProcessInfoRec_processName(info);
    if (name)
        gmemcpy(name, LM_CurApName, (uint32_t)rd8(LM_CurApName) + 1);
    put_us(info + ProcessInfoRec_processNumber_off);
    ProcessInfoRec_set_processType(info, fourcc(g_is_finder ? "FNDR" : "APPL"));
    ProcessInfoRec_set_processSignature(info, (int32_t)g_app_creator);
    ProcessInfoRec_set_processMode(info, g_app_size_flags); /* the SIZE flags, as the Process Manager gave */
    ProcessInfoRec_set_processLocation(info, rd32(LM_ApplZone));
    uint32_t part, used;
    process_own_memory(&part, &used);
    ProcessInfoRec_set_processSize(info, part);
    ProcessInfoRec_set_processFreeMem(info, part - used);
    wr32(info + ProcessInfoRec_processLauncher_off, 0);
    wr32(info + ProcessInfoRec_processLauncher_off + 4, 0);
    /* The run that launched this one, if it is still there. */
    const char *launcher = getenv("BLUEBOX_LAUNCHER");
    int lpid = launcher ? atoi(launcher) : 0;
    if (lpid > 0 && lpid != getpid() && listed_or_us(lpid))
        put_psn_of(info + ProcessInfoRec_processLauncher_off, lpid);
    ProcessInfoRec_set_processLaunchDate(info, 0);
    ProcessInfoRec_set_processActiveTime(info, rd32(LM_Ticks));
    gaddr spec = ProcessInfoRec_processAppSpec(info);
    if (spec && g_app_path[0])
        fm_spec_for_path(g_app_path, spec);
    return noErr;
}

/* The record is filled as far as its processInfoLength says, as the
 * Process Manager filled it: a program with a shorter one (System 7.0's,
 * without processAppSpec) has whatever follows it as the pointer to the
 * FSSpec, and TakeABreak's had a 4-byte block's header written over. */
int16_t tb_GetProcessInformation(gaddr psn, gaddr info)
{
    uint32_t len = rd32(info);
    LOGF(LOG_TRAPS, "  GetProcessInformation: a %u-byte record, processAppSpec %08X\n", len,
         len >= ProcessInfoRec_SIZEOF ? ProcessInfoRec_processAppSpec(info) : 0);
    if (len >= ProcessInfoRec_SIZEOF)
        return process_info(psn, info);
    gaddr tmp = mm_scratch_ptr(ProcessInfoRec_SIZEOF, true);
    if (!tmp)
        return memFullErr;
    gmemcpy(tmp, info, len);
    if (len < ProcessInfoRec_processName_off + 4)
        wr32(tmp + ProcessInfoRec_processName_off, 0);
    int16_t err = process_info(psn, tmp);
    if (len > 4)
        gmemcpy(info + 4, tmp + 4, len - 4);
    tb_DisposePtr(tmp);
    return err;
}

void hfs_make_fsref(gaddr ref, const char *path); /* hfsplus.c */

/* GetProcessBundleLocation (CarbonLib): the FSRef of the process's
 * application file, another run's as it tells it; the Finder has none here. */
int16_t process_bundle_location(gaddr psn, gaddr ref)
{
    machine_ae_process other;
    if (!psn || !ref)
        return paramErr;
    if (is_us(psn)) {
        char full[PATH_MAX];
        if (!g_app_path[0] || !realpath(g_app_path, full)) /* by the path the File Manager knows it by */
            return fnfErr;
        hfs_make_fsref(ref, full);
        return noErr;
    }
    if (other_run(psn, &other)) {
        uint8_t name[32];
        uint32_t type;
        char path[1024];
        if (!machine_ae_process_info(other.pid, other.signature, name, &type, path, sizeof path) || path[0] != '/' ||
            access(path, F_OK) != 0)
            return fnfErr;
        hfs_make_fsref(ref, path);
        return noErr;
    }
    return is_finder(psn) ? fnfErr : procNotFound;
}

/* A process's name as GetProcessInformation gives it (a Pascal string,
 * Mac Roman, into name[256]), for CopyProcessName (CarbonLib). */
int16_t process_name(gaddr psn, uint8_t *name)
{
    machine_ae_process other;
    name[0] = 0;
    if (!psn)
        return paramErr;
    if (is_us(psn)) {
        gget(name, LM_CurApName, (uint32_t)rd8(LM_CurApName) + 1);
        return noErr;
    }
    if (is_finder(psn)) {
        memcpy(name, "\006Finder", 7);
        return noErr;
    }
    if (!other_run(psn, &other))
        return procNotFound;
    uint32_t type;
    char path[1024];
    if (!machine_ae_process_info(other.pid, other.signature, name, &type, path, sizeof path))
        name[0] = 0;
    return noErr;
}

/* Two serial numbers for one process: ours however written, the Finder's
 * and a Finder run's {1, pid}. */
int16_t tb_SameProcess(gaddr a, gaddr b, gaddr same_out)
{
    bool same = (is_us(a) && is_us(b)) || (is_finder(a) && is_finder(b)) ||
                (rd32(a) == rd32(b) && rd32(a + 4) == rd32(b + 4));
    wr8(same_out, same);
    return noErr;
}

/* This run sent behind (headless): its suspend event, as the Process
 * Manager gave it at the switch. */
static void go_behind(void)
{
    if (!sent_behind)
        machine_post_suspend_resume(false, false);
    sent_behind = true;
}

/* This run in front again (headless): its resume event. */
static void come_forward(void)
{
    front_run = 0;
    finder_in_front = false;
    if (sent_behind)
        machine_post_suspend_resume(true, false);
    sent_behind = false;
}

int16_t tb_SetFrontProcess(gaddr psn)
{
    machine_ae_process other;
    if (is_us(psn)) {
        if (phost.activate)
            phost.activate(getpid(), phost.ctx);
        else
            come_forward();
        return noErr;
    }
    if (other_run(psn, &other)) {
        /* Another run: the host brings its process forward, and the
         * activation gives both their events; headless, it is told. */
        finder_in_front = false;
        if (phost.activate)
            return phost.activate(other.pid, phost.ctx) ? noErr : procNotFound;
        if (aem_remote_control(other.pid, other.signature, fourcc("actv"), getpid()) != noErr)
            return procNotFound;
        front_run = other.pid;
        go_behind();
        return noErr;
    }
    if (!is_finder(psn))
        return procNotFound;
    finder_in_front = true; /* the Finder that is only a name */
    return noErr;
}

int16_t process_control(uint32_t command, int arg)
{
    (void)arg;
    if (command == fourcc("actv")) {
        if (phost.activate)
            phost.activate(getpid(), phost.ctx);
        else
            come_forward();
        return noErr;
    }
    if (command == fourcc("quit")) {
        machine_request_quit();
        return noErr;
    }
    return paramErr;
}

/* This process hidden (ShowHideProcess, proc_hidden above), and the
 * windows that were shown then, to show again. */
static gaddr proc_hidden_windows[64];

/* IsProcessVisible(psn): this process's windows shown unless it hid them;
 * the Finder's and the other runs' are theirs to show. */
int8_t tb_IsProcessVisible(gaddr psn)
{
    if (!psn)
        return 0;
    if (is_us(psn))
        return !proc_hidden;
    machine_ae_process other;
    if (other_run(psn, &other))
        return !phost.hidden || !phost.hidden(other.pid, phost.ctx);
    return is_finder(psn);
}

/* ShowHideProcess(psn, visible): this process's shown windows hidden, or
 * shown again, as the Application menu's Hide does it; another run's
 * through the host, which hides its process. */
int16_t tb_ShowHideProcess(gaddr psn, int8_t visible)
{
    machine_ae_process other;
    if (!psn)
        return paramErr;
    if (!is_us(psn)) {
        if (other_run(psn, &other)) {
            if (phost.hide)
                phost.hide(other.pid, !visible, phost.ctx);
            return noErr;
        }
        return is_finder(psn) ? noErr : procNotFound;
    }
    if (!visible && !proc_hidden) {
        proc_nhidden = 0;
        for (gaddr w = rd32(LM_WindowList); w && proc_nhidden < 64; w = WindowRecord_nextWindow(w))
            if (WindowRecord_visible(w))
                proc_hidden_windows[proc_nhidden++] = w;
        for (int i = 0; i < proc_nhidden; i++)
            tb_ShowHide(proc_hidden_windows[i], 0);
        proc_hidden = true;
    } else if (visible && proc_hidden) {
        for (int i = proc_nhidden - 1; i >= 0; i--)
            if (wm_is_window(proc_hidden_windows[i]))
                tb_ShowHide(proc_hidden_windows[i], 1);
        proc_nhidden = 0;
        proc_hidden = false;
    }
    return noErr;
}
void ev_wake_process(void);

/* Woken, this process's sleep in WaitNextEvent ends; the Finder of
 * another run is only a name here. */
int16_t tb_WakeUpProcess(gaddr psn)
{
    if (is_us(psn)) {
        ev_wake_process();
        return noErr;
    }
    machine_ae_process other; /* another run sleeps on its own host's terms */
    return is_finder(psn) || other_run(psn, &other) ? noErr : procNotFound;
}
int16_t tb_GetProcessSerialNumberFromPortName(gaddr port_name, gaddr psn) { return procNotFound; }

/* Our high-level event port, named as the Process Manager names them: the
 * application's name, its creator and the type 'ep01'. */
int16_t tb_GetPortNameFromProcessSerialNumber(gaddr port, gaddr psn)
{
    if (!is_us(psn))
        return procNotFound;
    gmemset(port, 0, PPCPortRec_SIZEOF);
    uint32_t len = rd8(LM_CurApName);
    gmemcpy(port + PPCPortRec_name_off, LM_CurApName, (len > 31 ? 31 : len) + 1);
    if (len > 31)
        wr8(port + PPCPortRec_name_off, 31);
    PPCPortRec_set_portKindsSelector(port, 1); /* ppcByCreatorAndType */
    wr32(port + PPCPortRec_u_port_creator_off, g_app_creator);
    wr32(port + PPCPortRec_u_port_type_off, fourcc("ep01"));
    return noErr;
}

/* MultiFinder's calls, kept by the Process Manager for Microsoft's programs.
 * GetSwitchInfo gives the system process's signature ('TWIT') and version;
 * GetActiveTaskInfo lists the applications (ours) as TaskInfoRecs
 * (ProcessID word, signature, the 'VERS' 0 version long; 10 bytes). */
void tb_GetSwitchInfo(gaddr info)
{
    wr32(info, fourcc("TWIT"));
    wr32(info + 4, rd16(LM_SysVersion));
}

int16_t tb_GetActiveTaskInfo(gaddr info, int16_t slots)
{
    if (slots > 0 && info) {
        gaddr vers = tb_GetResource((int32_t)fourcc("VERS"), 0);
        wr16(info, 1);
        wr32(info + 2, g_app_creator);
        wr32(info + 6, vers && rd32(vers) ? rd32(rd32(vers)) : 0);
    }
    return 1;
}

/* The Application menu's extra item data (its icons) for the standard
 * MDEF.  There is no Process Manager's Application menu here, so no menu
 * has any: the record is cleared and the MDEF told so. */
int16_t tb_GetAuxMenuItem(gaddr menu, gaddr item, gaddr rec, int32_t size)
{
    (void)menu;
    (void)item;
    if (rec && size > 0)
        gmemset(rec, 0, (uint32_t)(size < 256 ? size : 256));
    return paramErr;
}

void tb_CancelSwitch(void) {}
int16_t tb_BeginSystemMode(void) { return 0; }
int16_t tb_EndSystemMode(void) { return 0; }

/* ---- Temporary memory ---- */

/* Temporary memory comes from the application zone, as far as the
 * machine has room (mm_machine_room): About This Macintosh's Largest
 * Unused Block is TempMaxMem's, and its System Software what the total
 * leaves after that and the programs' partitions, the system heap and the
 * Finder's own then, as on a Mac (with the zone's free arena it was none). */
static int32_t temp_room(int32_t zone_answer)
{
    uint32_t room = mm_machine_room(gestalt_value(fourcc("ram "), g_mem_report_cap));
    /* A Finder's run counts the other runs' partitions out too, so that
     * its About box's Largest Unused Block, the programs' bars and the
     * system's add up to the machine's memory as on a Mac.  Other runs
     * don't: each is a host process with memory of its own, and a
     * program's temporary memory should not run short for its siblings. */
    if (g_is_finder) {
        uint32_t others = process_other_partitions();
        room = others < room ? room - others : 0;
    }
    return zone_answer > 0 && (uint32_t)zone_answer > room ? (int32_t)room : zone_answer;
}

int32_t tb_TempFreeMem(void) { return temp_room(tb_FreeMem(false)); }

int32_t tb_TempMaxMem(gaddr grow)
{
    if (grow)
        wr32(grow, 0);
    return temp_room(tb_MaxBlock(false));
}

gaddr tb_TempTopMem(void) { return rd32(LM_ApplLimit); }

/* From the partition's own zone, not whatever ApplZone a program has
 * made current: temporary memory was the Process Manager's, outside the
 * program's heaps.  Mac OS 8's Disk Tools Finder points ApplZone at its
 * segment zone, sized to the byte, and makes 222 temporary handles. */
gaddr tb_TempNewHandle(int32_t logical_size, gaddr result_code)
{
    /* A negative size fails, as NewHandle's does, rather than giving an
     * empty block the program goes on to fill. */
    gaddr h = 0;
    if (logical_size < 0)
        wr16(LM_MemErr, (uint16_t)memFullErr);
    else
        h = mm_new_handle_in(GA_APPHEAP, (uint32_t)logical_size, false);
    LOGF(LOG_MEM, "TempNewHandle(%d) -> %08X\n", logical_size, h);
    if (result_code)
        wr16(result_code, rd16(LM_MemErr));
    return h;
}

void tb_TempHLock(gaddr h, gaddr result_code)
{
    tb_HLock(h);
    if (result_code)
        wr16(result_code, rd16(LM_MemErr));
}

void tb_TempHUnlock(gaddr h, gaddr result_code)
{
    tb_HUnlock(h);
    if (result_code)
        wr16(result_code, rd16(LM_MemErr));
}

void tb_TempDisposeHandle(gaddr h, gaddr result_code)
{
    tb_DisposeHandle(h);
    if (result_code)
        wr16(result_code, rd16(LM_MemErr));
}

/* The front process: the host's frontmost application when it is a run
 * (another host application in front leaves this one the front process,
 * as it was the Mac's last); headless, the run this one brought forward. */
int16_t tb_GetFrontProcess(gaddr psn, int32_t dummy)
{
    machine_ae_process p;
    if (finder_in_front && !g_is_finder && !finder_quit && !finder_run(&p)) {
        wr32(psn, 0);
        wr32(psn + 4, FINDER_PSN);
        return noErr;
    }
    int front = phost.front ? phost.front(phost.ctx) : front_run;
    if (front > 0 && front != getpid() && listed(front, &p)) {
        put_psn_of(psn, front);
        return noErr;
    }
    put_us(psn);
    return noErr;
}

/* ---- The Application menu (menu.c draws and tracks it) ----
 * Hide this program, Hide Others, Show All, then the processes as the
 * list has them, the front one checked; choosing one brings it forward. */

static uint32_t app_menu_psn[2 * 32];
static int app_menu_n;

int process_app_menu(uint8_t names[][32], int max, int *front)
{
    gaddr psn = tb_NewPtr(8, false, true), fr = tb_NewPtr(8, false, true), same = tb_NewPtr(2, false, true);
    tb_GetFrontProcess(fr, 0);
    int n = 0;
    *front = 0;
    while (n < max && n < 32 && tb_GetNextProcess(psn) == noErr) {
        uint8_t name[256];
        if (process_name(psn, name) != noErr || !name[0])
            continue;
        memcpy(names[n], name, name[0] > 31 ? 32 : (size_t)name[0] + 1);
        if (name[0] > 31)
            names[n][0] = 31;
        app_menu_psn[2 * n] = rd32(psn);
        app_menu_psn[2 * n + 1] = rd32(psn + 4);
        tb_SameProcess(psn, fr, same);
        if (rd8(same))
            *front = n + 1;
        n++;
    }
    app_menu_n = n;
    tb_DisposePtr(psn);
    tb_DisposePtr(fr);
    tb_DisposePtr(same);
    return n;
}

void process_app_menu_choose(int item)
{
    enum { HIDE = 1, HIDE_OTHERS = 2, SHOW_ALL = 3, FIRST = 5 };
    gaddr psn = tb_NewPtr(8, false, true);
    if (item == HIDE) {
        /* Hidden, the next process comes forward, as the Process
         * Manager switched away from a hidden application. */
        for (int i = 0; i < app_menu_n; i++) {
            wr32(psn, app_menu_psn[2 * i]);
            wr32(psn + 4, app_menu_psn[2 * i + 1]);
            if (!is_us(psn)) {
                tb_SetFrontProcess(psn);
                break;
            }
        }
        put_us(psn);
        tb_ShowHideProcess(psn, false);
    } else if (item == HIDE_OTHERS || item == SHOW_ALL) {
        for (int i = 0; i < app_menu_n; i++) {
            wr32(psn, app_menu_psn[2 * i]);
            wr32(psn + 4, app_menu_psn[2 * i + 1]);
            if (item == SHOW_ALL || !is_us(psn))
                tb_ShowHideProcess(psn, item == SHOW_ALL);
        }
    } else if (item >= FIRST && item - FIRST < app_menu_n) {
        wr32(psn, app_menu_psn[2 * (item - FIRST)]);
        wr32(psn + 4, app_menu_psn[2 * (item - FIRST) + 1]);
        if (is_us(psn) && proc_hidden)
            tb_ShowHideProcess(psn, true);
        tb_SetFrontProcess(psn);
    }
    tb_DisposePtr(psn);
}

/* The Finders the last Restart, Shut Down or Quit All asked to quit, by
 * their programs' paths: a restart starts them again. */
#define MAX_QUIT_FINDERS 4
BB_HOST static char quit_finders[MAX_QUIT_FINDERS][PATH_MAX];
BB_HOST static int nquit_finders;

static void note_quit_finder(const char *path)
{
    if (!path[0] || nquit_finders == MAX_QUIT_FINDERS)
        return;
    for (int i = 0; i < nquit_finders; i++)
        if (!strcmp(quit_finders[i], path))
            return;
    snprintf(quit_finders[nquit_finders++], PATH_MAX, "%s", path);
}

/* Restart, Shut Down and Quit All: every other run asked to quit (as the
 * Finder asked: its Quit Application event, or its own Quit command), the
 * Finder's runs after the rest; true once all have gone, false if one is
 * still there after timeout_ms (its user cancelled). */
bool machine_quit_other_runs(int timeout_ms)
{
    nquit_finders = 0;
    for (int finders = 0; finders < 2; finders++) {
        machine_ae_process procs[64];
        int n = machine_ae_processes(procs, 64), asked[64], nasked = 0;
        for (int i = 0; i < n; i++) {
            if (procs[i].pid == getpid())
                continue;
            uint8_t name[32];
            uint32_t type = 0;
            char path[PATH_MAX] = "";
            bool known = machine_ae_process_info(procs[i].pid, procs[i].signature, name, &type, path, sizeof path);
            bool finder = procs[i].signature == fourcc("MACS") || (known && type == fourcc("FNDR"));
            if (finder != (finders == 1))
                continue;
            if (aem_remote_control(procs[i].pid, procs[i].signature, fourcc("quit"), getpid()) == noErr) {
                asked[nasked++] = procs[i].pid;
                if (finder)
                    note_quit_finder(path);
            }
        }
        for (int waited = 0; nasked; waited += 50) {
            for (int k = 0; k < nasked;)
                if (kill(asked[k], 0) != 0 && errno == ESRCH)
                    asked[k] = asked[--nasked];
                else
                    k++;
            if (!nasked)
                break;
            if (waited >= timeout_ms)
                return false;
            usleep(50000);
        }
    }
    return true;
}

/* After a restart: a Mac came up again in its Finder, with what was
 * installed in the System Folder loaded at startup.  Here that is a new
 * run of each Finder the restart quit (this run, when it is the Finder),
 * which starts with the System Folder as it is now; the programs that
 * were running stay quit, as on a Mac.  With no Finder running there is
 * nothing to start again: every later run starts with the new System
 * Folder.  How many runs were started. */
int process_restart_finders(void)
{
    if (g_is_finder)
        note_quit_finder(g_app_path);
    int started = 0;
    for (int i = 0; i < nquit_finders; i++)
        if (process_launch(quit_finders[i], NULL, 0)) {
            LOGF(LOG_TRAPS, "restart: the Finder starts again (%s)\n", quit_finders[i]);
            started++;
        }
    if (!nquit_finders)
        LOGF(LOG_TRAPS, "restart: no Finder was running; later runs start with the System Folder as it is now\n");
    nquit_finders = 0;
    return started;
}

/* ---------------------------------------------------------------------- */
/* LaunchApplication: the host starts the other application as its own run.
 * Without launchContinue the caller ends, as the Process Manager did,
 * unless the caller is the Finder, which goes on beside it. */

int aem_launch_documents(gaddr params, char ***paths_out);
uint8_t *aem_launch_event_flat(gaddr params, uint32_t *len);
BB_HOST static machine_launch_fn launch_fn;
BB_HOST static void *launch_ctx;

void machine_set_launch_handler(machine_launch_fn fn, void *ctx)
{
    launch_fn = fn;
    launch_ctx = ctx;
}

/* What LaunchApplication asks of the run it starts, for the handler to
 * read while it starts it: its control flags, and its first event when
 * that is not Open Documents (or Open Application). */
BB_HOST static uint16_t launch_flags;
BB_HOST static const uint8_t *launch_event;
BB_HOST static uint32_t launch_event_len;

uint16_t machine_launch_flags(void) { return launch_flags; }

const uint8_t *machine_launch_first_event(uint32_t *len)
{
    *len = launch_event_len;
    return launch_event;
}

bool process_launch(const char *app, const char *const *docs, int ndocs)
{
    last_launched = 0;
    if (!launch_fn || !launch_fn(app, docs, ndocs, launch_ctx))
        return false;
    if (last_launched > 0) {
        if (nlaunched == (int)(sizeof launched / sizeof launched[0]))
            memmove(launched, launched + 1, sizeof launched - sizeof launched[0]), nlaunched--;
        launched[nlaunched++] = last_launched;
    }
    return true;
}

BB_HOST static machine_url_fn url_fn;
BB_HOST static void *url_ctx;

void machine_set_url_handler(machine_url_fn fn, void *ctx)
{
    url_fn = fn;
    url_ctx = ctx;
}

bool process_open_url(const char *url) { return url_fn && url_fn(url, url_ctx); }

int16_t tb_LaunchApplication(gaddr pb)
{
    char path[1024];
    if (rd16(pb + LaunchParamBlockRec_launchBlockID_off) != 0x4C43) { /* not extendedBlock 'LC' */
        /* The old _Launch: a file name (in the default directory) and a
         * configuration word; the caller is replaced by any file with code,
         * whatever its type (Dark Castle's application launches "Data A"). */
        gaddr name = rd32(pb);
        if (!name || !fm_host_path(0, 0, name, true, path, sizeof path))
            return fnfErr;
        if (!process_launch(path, NULL, 0))
            return -600;
        if (g_is_finder)
            return noErr;
        rm_update_all();
        fm_flush_disks(); /* a program's disks written back through their drivers */
        cpu_halt(g_cpu, "ExitToShell (launched %s)", path);
        return noErr;
    }
    gaddr spec = rd32(pb + LaunchParamBlockRec_launchAppSpec_off);
    uint16_t flags = rd16(pb + LaunchParamBlockRec_launchControlFlags_off);
    if (!spec || !fm_host_path((int16_t)rd16(spec), (int32_t)rd32(spec + 2), spec + 6, true, path, sizeof path))
        return fnfErr;
    /* Documents to open come as an Open Documents event in the parameters;
     * any other high-level event there goes to the new run as its first
     * (in place of Open Application). */
    char **docs = NULL;
    gaddr params = LaunchParamBlockRec_launchAppParameters(pb);
    int ndocs = aem_launch_documents(params, &docs);
    uint32_t elen = 0;
    uint8_t *event = ndocs ? NULL : aem_launch_event_flat(params, &elen);
    launch_flags = flags;
    launch_event = event;
    launch_event_len = elen;
    bool ok = process_launch(path, (const char *const *)docs, ndocs);
    launch_flags = 0;
    launch_event = NULL;
    launch_event_len = 0;
    bb_free(event);
    for (int i = 0; i < ndocs; i++)
        bb_free(docs[i]);
    bb_free(docs);
    if (!ok)
        return -600; /* procNotFound: nothing could be started */
    /* It comes forward unless launchDontSwitch says not (its host does
     * not activate it; BLUEBOX_LAUNCH_BEHIND); headless, this run takes
     * its suspend event, as at a switch. */
    if (last_launched > 0 && !(flags & 0x0200) && !phost.activate && ((flags & 0x4000) || g_is_finder)) {
        front_run = last_launched;
        go_behind();
    }
    /* The new run's serial number, as the other runs are listed ({1, its
     * process ID}), for the events the caller sends it (Cumulus's Slide
     * Show asks the Cumulus it launched for its catalog's records); none
     * when the run was only reported (headless). */
    wr32(pb + LaunchParamBlockRec_launchProcessSN_off, last_launched > 0 ? 1 : 0);
    wr32(pb + LaunchParamBlockRec_launchProcessSN_off + 4, last_launched > 0 ? (uint32_t)last_launched : 0);
    /* The Finder keeps running whatever it asks: the program is its own
     * run beside it. */
    if (!(flags & 0x4000) && !g_is_finder) { /* launchContinue */
        rm_update_all();
        fm_flush_disks(); /* a program's disks written back through their drivers */
        cpu_halt(g_cpu, "ExitToShell (launched %s)", path);
    }
    return noErr;
}


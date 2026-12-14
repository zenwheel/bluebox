/*
 * The Shutdown Manager (_ShutDown, $A895): procedures programs install to
 * run at shut down or restart, and ShutDwnPower and ShutDwnStart, which
 * here end every run (M21: the Finder's Shut Down and Restart, and any
 * program's): the others asked to quit, then this one's procedures run,
 * stage by stage, its files written out and the run ended; after a
 * restart the Finder starts again as a new run.
 */
#include "tb_internal.h"
#include "machine.h"
#include "trap.h"

enum { sdOnPowerOff = 1, sdOnRestart = 2, sdOnUnmount = 4, sdOnDrivers = 8, sdOnBootVolUnmount = 16 };

#define MAX_SD 32
static struct {
    gaddr proc;
    int16_t flags;
} procs[MAX_SD];
static int nprocs;

void shutdown_reset(void) { nprocs = 0; }

void tb_ShutDwnInstall(gaddr proc, int16_t flags)
{
    if (!proc || nprocs >= MAX_SD)
        return;
    procs[nprocs].proc = proc;
    procs[nprocs].flags = flags;
    nprocs++;
}

void tb_ShutDwnRemove(gaddr proc)
{
    for (int i = 0; i < nprocs; i++)
        if (procs[i].proc == proc) {
            procs[i] = procs[--nprocs];
            return;
        }
}

/* Each procedure for a stage, with the stage in D0 as the Shutdown Manager
 * called them. */
static void run_stage(int16_t stage)
{
    for (int i = 0; i < nprocs; i++)
        if (procs[i].flags & stage)
            hook_call(procs[i].proc, (uint16_t)stage, 0, g_cpu->a[7]);
}

static void shut_down(bool restart)
{
    /* Restart or Shut Down, the Finder's or any program's (an installer's
     * restart): the other runs asked to quit first, the Finder's last (a
     * minute each at most), as the Process Manager quit every application
     * and then the Finder; nothing more happens to the host.  One whose
     * user cancelled stops it, and the call returns, as on a Mac. */
    if (!machine_quit_other_runs(60000))
        return;
    run_stage(sdOnDrivers);
    run_stage(sdOnUnmount);
    run_stage(sdOnBootVolUnmount);
    run_stage(restart ? sdOnRestart : sdOnPowerOff);
    rm_update_all();
    fm_flush_disks(); /* a program's disks written back through their drivers */
    fm_flush_dirty();
    /* A restart comes up again in the Finder: those it quit (this run, if
     * it is the Finder) start as new runs, with what was just installed
     * in the System Folder (process_restart_finders). */
    int finders = restart ? process_restart_finders() : 0;
    /* The program's own end (a Finder's Restart, an installer's): as at
     * ExitToShell, a quit, not a failure. */
    cpu_halt(g_cpu, !restart   ? "ExitToShell (the program shut the Mac down: ShutDwnPower)"
                    : finders ? "ExitToShell (the program restarted the Mac: ShutDwnStart; the Finder starts again)"
                              : "ExitToShell (the program restarted the Mac: ShutDwnStart)");
}

void tb_ShutDwnPower(void) { shut_down(false); }
void tb_ShutDwnStart(void) { shut_down(true); }

/* System 7's Finder: its Restart and Shut Down post Quit All Applications
 * to the system process with 'rest' or 'shut' as the refCon, and the
 * Process Manager quit every application, then the Finder, then restarted
 * or powered off.  Here the Finder's run is told to quit (aem.c); when it
 * ends, it ends as that Restart or Shut Down: a restart starts it again.
 * (Mac OS 8's and 9's Finders are answered instead, and call ShutDwnStart
 * or ShutDwnPower themselves.)  Set from the host's thread that waits for
 * the other runs. */
static uint32_t finder_asked;

void shutdown_finder_asked(uint32_t kind) { __atomic_store_n(&finder_asked, kind, __ATOMIC_RELEASE); }

/* At ExitToShell or main's return: the reason the run ends with. */
const char *shutdown_exit_reason(void)
{
    uint32_t kind = __atomic_exchange_n(&finder_asked, 0, __ATOMIC_ACQ_REL);
    if (kind == 0x72657374) /* 'rest' */
        return process_restart_finders() ? "ExitToShell (the Finder restarted the Mac; the Finder starts again)"
                                         : "ExitToShell (the Finder restarted the Mac)";
    if (kind == 0x73687574) /* 'shut' */
        return "ExitToShell (the Finder shut the Mac down)";
    return "ExitToShell";
}

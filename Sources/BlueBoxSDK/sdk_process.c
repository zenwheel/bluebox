/*
 * LaunchApplication from a native program (docs/SDK.md): a classic
 * application is started as a run of Blue Box's own executable (`bluebox
 * run APP DOC...`), another native program as its own executable (`PROG
 * --open DOC...`); a native program is not the `bluebox` it would start a
 * classic one with.  Headless, the launch is reported (as `bluebox run
 * --headless` reports one) and, with BLUEBOX_HEADLESS_LAUNCH=1, made a
 * headless run of its own.  Windowed, the shell's launcher does the same
 * (NativeRun.swift).
 */
#include <fcntl.h>
#include <limits.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#include "machine.h"
#include "sdk_internal.h"

extern char **environ;

Boolean BBIsNativeProgram(const char *path)
{
    struct stat st;
    if (!path || stat(path, &st) || !S_ISREG(st.st_mode) || !(st.st_mode & S_IXUSR))
        return false;
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return false;
    uint8_t m[4] = { 0 };
    ssize_t n = read(fd, m, 4);
    close(fd);
    if (n != 4)
        return false;
    uint32_t be = (uint32_t)m[0] << 24 | (uint32_t)m[1] << 16 | (uint32_t)m[2] << 8 | m[3];
    return be == 0xCFFAEDFEu || be == 0xCEFAEDFEu || be == 0xFEEDFACFu || be == 0xFEEDFACEu ||
           be == 0xCAFEBABEu || be == 0x7F454C46u /* ELF */;
}

/* Blue Box's executable: $BLUEBOX, else the bluebox beside this program
 * (SwiftPM builds them side by side; an installed program's bundle has it
 * there too), else bluebox on the PATH. */
static void bluebox_path(char *out, size_t size)
{
    const char *env = getenv("BLUEBOX");
    if (env && *env) {
        snprintf(out, size, "%s", env);
        return;
    }
    char me[PATH_MAX] = "";
#ifdef __APPLE__
    uint32_t len = sizeof me;
    if (_NSGetExecutablePath(me, &len))
        me[0] = 0;
#else
    ssize_t n = readlink("/proc/self/exe", me, sizeof me - 1);
    me[n > 0 ? n : 0] = 0;
#endif
    char real[PATH_MAX];
    if (me[0] && realpath(me, real)) {
        char *slash = strrchr(real, '/');
        if (slash) {
            snprintf(slash + 1, sizeof real - (size_t)(slash + 1 - real), "bluebox");
            if (!access(real, X_OK)) {
                snprintf(out, size, "%s", real);
                return;
            }
        }
    }
    snprintf(out, size, "bluebox");
}

int BBLaunchCommand(const char *path, const char *const *docs, int ndocs, Boolean headless, char **argv, int max,
                    char *exe, size_t exesize)
{
    int n = 0;
#define ARG(s) (n < max - 1 ? (void)(argv[n++] = (char *)(s)) : (void)0)
    if (BBIsNativeProgram(path)) {
        snprintf(exe, exesize, "%s", path);
        ARG(exe);
        for (int i = 0; i < ndocs; i++) {
            ARG("--open");
            ARG(docs[i]);
        }
        if (headless) {
            ARG("--headless");
            ARG("--realtime");
        }
    } else {
        bluebox_path(exe, exesize);
        ARG(exe);
        ARG("run");
        ARG(path);
        for (int i = 0; i < ndocs; i++)
            ARG(docs[i]);
        if (headless) {
            ARG("--headless");
            ARG("--realtime");
        }
    }
#undef ARG
    argv[n] = NULL;
    return n;
}

static bool launch_headless(const char *path, const char *const *docs, int ndocs, void *ctx)
{
    (void)ctx;
    if (!path)
        return false;
    printf("launch: %s", path);
    for (int i = 0; i < ndocs; i++)
        printf(" %s", docs[i]);
    printf("\n");
    fflush(stdout);
    const char *real = getenv("BLUEBOX_HEADLESS_LAUNCH");
    if (!real || strcmp(real, "1"))
        return true;
    char *argv[160], exe[PATH_MAX];
    BBLaunchCommand(path, docs, ndocs > 64 ? 64 : ndocs, true, argv, 160, exe, sizeof exe);
    pid_t pid;
    int e = strchr(exe, '/') ? posix_spawn(&pid, exe, NULL, NULL, argv, environ)
                             : posix_spawnp(&pid, exe, NULL, NULL, argv, environ);
    if (e)
        return false;
    machine_launched_process(pid);
    return true;
}

void sdk_install_launcher(bool headless)
{
    if (headless)
        machine_set_launch_handler(launch_headless, NULL);
}

/* LaunchApplication: the block copied into a guest one, its FSSpec and
 * the program's AppParameters (the Mac's bytes) with it. */
OSErr LaunchApplication(LaunchPBPtr p)
{
    if (!p)
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, "LaunchApplication");
    enum { PB = 44 };
    gaddr g = sdk_alloc(&f, PB);
    gmemset(g, 0, PB);
    wr32(g, (uint32_t)p->reserved1);
    wr16(g + 4, (uint16_t)p->reserved2);
    wr16(g + 6, p->launchBlockID);
    wr32(g + 8, p->launchEPBLength);
    wr16(g + 12, p->launchFileFlags);
    wr16(g + 14, p->launchControlFlags);
    gaddr spec = 0;
    if (p->launchAppSpec) {
        spec = sdk_alloc(&f, 70);
        wr16(spec, (uint16_t)p->launchAppSpec->vRefNum);
        wr32(spec + 2, (uint32_t)p->launchAppSpec->parID);
        gput(spec + 6, p->launchAppSpec->name, 64);
    }
    wr32(g + 16, spec);
    wr32(g + 28, p->launchPreferredSize);
    wr32(g + 32, p->launchMinimumSize);
    wr32(g + 36, p->launchAvailableSize);
    gaddr params = 0;
    if (p->launchAppParameters) {
        /* theMsgEvent (16), eventRefCon, messageLength, the message */
        const uint8_t *a = p->launchAppParameters;
        uint32_t len = 24 + ((uint32_t)a[20] << 24 | (uint32_t)a[21] << 16 | (uint32_t)a[22] << 8 | a[23]);
        params = len < 0x1000000u ? sdk_buf_in(&f, a, len) : 0;
    }
    wr32(g + 40, params);
    OSErr e = (OSErr)tb_LaunchApplication(g);
    p->launchProcessSN.highLongOfPSN = rd32(g + 20);
    p->launchProcessSN.lowLongOfPSN = rd32(g + 24);
    p->launchAvailableSize = rd32(g + 36);
    sdk_leave(&f);
    /* Without launchContinue the caller makes way for it, as on a Mac. */
    if (e == noErr && p->launchBlockID == extendedBlock && !(p->launchControlFlags & launchContinue))
        ExitToShell();
    return e;
}

/*
 * Windowed runs for native programs (docs/SDK.md): a program linking
 * BlueBoxSDKWindowed runs in windows when BBRun is not given --headless,
 * on the shell's host (rootless windows, the host's menu bar), as `bluebox
 * run` runs a classic program.  Linking it is enough: the shell's host is
 * handed to BBRun before main.  A program linking only BlueBoxSDK runs
 * headless.
 */
#ifndef BLUEBOXSDKWINDOWED_H
#define BLUEBOXSDKWINDOWED_H

#ifdef __cplusplus
extern "C" {
#endif

/* The shell's host for BBRun (BBSetWindowedHost); done before main, and
 * nothing on a host without one (Linux, for now). */
void BBUseShellHost(void);

#ifdef __cplusplus
}
#endif

#endif

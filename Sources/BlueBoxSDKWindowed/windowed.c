/*
 * BlueBoxSDKWindowed (docs/SDK.md): the shell's host (BlueBoxShell's
 * NativeRun.swift) given to BBRun before the program's main, so a native
 * program that links this runs in windows without a call of its own.
 */
#include "BlueBoxSDK.h"
#include "BlueBoxSDKWindowed.h"

#ifdef __APPLE__
/* BlueBoxShell's windowed host (@_cdecl, NativeRun.swift). */
void bb_shell_run_native(const char *app, int noptions, const char *const *options, void (*body)(void));
/* Its PDF renderer, for a headless run's --print-to. */
Boolean bb_shell_print_pdf(const void *job, const char *path);
#endif

void BBUseShellHost(void)
{
#ifdef __APPLE__
    BBSetWindowedHost(bb_shell_run_native);
    BBSetPrintToFileHost(bb_shell_print_pdf);
#endif
}

__attribute__((constructor)) static void use_shell_host(void) { BBUseShellHost(); }

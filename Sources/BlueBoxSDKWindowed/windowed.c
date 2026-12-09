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
#endif
/* Its PDF renderer, for a headless run's --print-to (CoreGraphics, or
 * cairo on Linux). */
Boolean bb_shell_print_pdf(const void *job, const char *path);

void BBUseShellHost(void)
{
#ifdef __APPLE__
    BBSetWindowedHost(bb_shell_run_native);
#endif
    BBSetPrintToFileHost(bb_shell_print_pdf);
}

__attribute__((constructor)) static void use_shell_host(void) { BBUseShellHost(); }

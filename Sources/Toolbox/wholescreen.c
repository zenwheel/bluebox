/*
 * Rootless or the whole screen: the decisions every rootless host makes
 * from the windows it is given (machine_windows), so that macOS's and
 * Linux's show a program the same way (machine.h).
 */
#include <stddef.h>
#include <stdint.h>

#include "machine.h"
#include "qd_internal.h"
#include "hw68k.h"
#include "tb_internal.h"

const char *machine_rootless_whole_screen(const machine_window *list, int n)
{
    const char *why = machine_screen_mode_wanted();
    if (why)
        return why;
    int sw = 0, sh = 0;
    machine_screen_size(&sw, &sh);
    for (int i = 0; i < n; i++)
        if (list[i].left <= 0 && list[i].top <= 0 && list[i].right >= sw && list[i].bottom >= sh)
            return "it opens a window covering the screen";
    return NULL;
}

const char *machine_windows_together(const machine_window *list, int n)
{
    int placed = 0;
    for (int i = 0; i < n; i++)
        if ((list[i].flags & (MACHINE_WINDOW_PLACED | MACHINE_WINDOW_COVERED)) == MACHINE_WINDOW_PLACED)
            placed++;
    return placed >= 2 ? "its windows belong together at the places it gives them" : NULL;
}

int machine_menu_bar_shown(void)
{
    int h = (int16_t)rd16(LM_MBarHeight);
    return h > 0 ? h : 0;
}

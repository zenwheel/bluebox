/*
 * PrintMonitor: the Background Printing queue (print_spool.c), as System
 * 7's PrintMonitor showed it.  The window says what is printing ("Nothing
 * is printing", or that printing is stopped) and lists the documents
 * waiting, oldest first, each with its printer and when it will print;
 * Cancel Printing takes the one selected out of the queue, Set Print
 * Time... prints it at a time of day or postpones it until it is given a
 * time again.  Its PrintMonitor menu has Stop Printing (the queue waits,
 * from run to run, until Resume Printing) and Resume Printing.
 *
 * A desktop printer opened (dtprint.c) shows the same window as Desktop
 * PrintMonitor's for that printer: titled with its name, its jobs only,
 * Hold and Resume for the one selected, and a Printing menu (Stop and
 * Start Print Queue, Set Default Printer).
 *
 * PrintMonitor was a program of its own in the Extensions folder; Blue
 * Box prints the queue itself as programs wait for events, so this is a
 * desk accessory of ours in the Apple menu that looks at the same queue.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "deskacc_internal.h"
#include "chooser.h"
#include "lw.h"

uint32_t mac_now(void); /* osutil.c */

static const char *const icon[32] = {
    "                                ",
    "        ################        ",
    "        #              #        ",
    "        #  ##########  #        ",
    "        #              #        ",
    "        #  ########    #        ",
    "        #              #        ",
    "    ########################    ",
    "   #                        #   ",
    "  #                          #  ",
    " #                            # ",
    " ############################## ",
    " #                            # ",
    " #                       ##   # ",
    " #                       ##   # ",
    " #                            # ",
    " ############################## ",
    "                                ",
    "      ####################      ",
    "     #                    #     ",
    "    #    ###  ##  ###      #    ",
    "    #   #    #  #  #       #    ",
    "    #   #    #  #  #       #    ",
    "    #    ###  ##   #       #    ",
    "    #                      #    ",
    "     #                    #     ",
    "      ####################      ",
    "                                ",
    "                                ",
    "                                ",
    "                                ",
    "                                ",
};

enum { WIN_W = 380, WIN_H = 230, MENU_ID = -15803, MAX_SHOWN = 32, ROW_H = 16 };
enum { ITEM_STOP = 1, ITEM_RESUME = 2 };
static const qrect list_box = { 70, 12, 70 + 8 * ROW_H, 368 };
static const qrect cancel_rect = { 204, 12, 224, 132 }, time_rect = { 204, 144, 224, 264 };

static struct {
    gaddr window, cancel, settime;
    spool_entry *q;
    int n, selected;
    uint32_t looked;
} pm;

/* The desktop printer shown, when the window is one's. */
static struct {
    char spec[400]; /* its printer spec (UTF-8) */
    char name[64];  /* its name (UTF-8) */
    bool on;
    gaddr hold;
} desk;
static const qrect hold_rect = { 204, 276, 224, 368 };

void printmonitor_for_printer(const char *spec, const char *name)
{
    snprintf(desk.spec, sizeof desk.spec, "%s", spec ? spec : "");
    snprintf(desk.name, sizeof desk.name, "%s", name ? name : "");
    desk.on = desk.spec[0] != 0;
}

/* A job's printer is the one shown (its spec before what its dialogs chose). */
static bool of_desk(const spool_entry *e)
{
    if (!desk.on)
        return true;
    size_t n = strcspn(e->printer, "/"), m = strcspn(desk.spec, "/");
    return n == m && !strncmp(e->printer, desk.spec, n);
}

static void refresh(void)
{
    if (!pm.q)
        pm.q = bb_malloc(sizeof *pm.q * MAX_SHOWN, BB_BYTES);
    char was[1024] = "";
    if (pm.selected >= 0 && pm.selected < pm.n)
        snprintf(was, sizeof was, "%s", pm.q[pm.selected].path);
    pm.n = pm.q ? spool_list(pm.q, MAX_SHOWN) : 0;
    int kept = 0;
    for (int i = 0; i < pm.n; i++)
        if (of_desk(&pm.q[i]))
            pm.q[kept++] = pm.q[i];
    pm.n = kept;
    pm.selected = -1;
    for (int i = 0; i < pm.n; i++)
        if (was[0] && !strcmp(was, pm.q[i].path))
            pm.selected = i;
    pm.looked = rd32(LM_Ticks);
}

int printmonitor_rows(void) { return pm.window ? pm.n : -1; }

/* The time a job prints, as words (MacRoman). */
static void when_text(uint32_t at, char *out, size_t size)
{
    if (!at)
        snprintf(out, size, "next");
    else if (at == SPOOL_URGENT)
        snprintf(out, size, "urgent");
    else if (at == 0xFFFFFFFFu)
        snprintf(out, size, "postponed");
    else {
        gaddr dt = da_block(16);
        tb_SecondsToDate(at, dt);
        int h = rd16(dt + 6), m = rd16(dt + 8);
        snprintf(out, size, "at %d:%02d %s", (h + 11) % 12 + 1, m, h < 12 ? "AM" : "PM");
    }
}

static void to_mac(const char *utf8, char *out, size_t size)
{
    uint8_t m[256];
    size_t n = utf8_to_macroman(utf8, m, size - 1 < 255 ? size - 1 : 255);
    memcpy(out, m, n);
    out[n] = 0;
}

static void draw(void)
{
    da_font(0, 12, 0);
    qrect all = { 0, 0, WIN_H, WIN_W };
    tb_EraseRect(da_rect(all));
    da_draw_text(12, 22, "Printing:");
    da_font(1, 9, 0); /* Geneva 9 */
    da_draw_text(90, 22, spool_stopped() ? "Printing is stopped (Resume Printing in the PrintMonitor menu)."
                                         : "Nothing is printing.");
    da_font(0, 12, 0);
    da_draw_text(12, 60, "Waiting:");
    qrect frame = { (int16_t)(list_box.top - 1), (int16_t)(list_box.left - 1), (int16_t)(list_box.bottom + 1),
                    (int16_t)(list_box.right + 1) };
    tb_FrameRect(da_rect(frame));
    da_font(1, 9, 0);
    if (!pm.n)
        da_draw_text(list_box.left + 6, list_box.top + 12, "No documents are waiting to print.");
    for (int i = 0; i < pm.n && i < 8; i++) {
        int v = list_box.top + i * ROW_H;
        char title[120], printer[120], when[40], line[400];
        to_mac(pm.q[i].title, title, 40);
        const char *spec = pm.q[i].printer, *colon = strchr(spec, ':');
        char named[256];
        if (!strcmp(spec, "pdf"))
            snprintf(named, sizeof named, "Save as PDF");
        else if (!strncmp(spec, "imagewriter:", 12))
            snprintf(named, sizeof named, "ImageWriter");
        else
            snprintf(named, sizeof named, "%s", colon ? colon + 1 : spec);
        char *at = !strncmp(spec, "laserwriter:", 12) ? strrchr(named, '@') : NULL;
        if (at)
            *at = 0;
        to_mac(named, printer, 40);
        when_text(pm.q[i].print_at, when, sizeof when);
        snprintf(line, sizeof line, "%s  \xD1  %s, %d page%s, %s", title, printer[0] ? printer : "the print panel",
                 pm.q[i].pages, pm.q[i].pages == 1 ? "" : "s", when);
        char fitted[400];
        snprintf(fitted, sizeof fitted, "%s", line);
        while (strlen(fitted) > 4 && da_text_width(fitted) > list_box.right - list_box.left - 10) {
            fitted[strlen(fitted) - 4] = 0;
            strcat(fitted, "\xC9");
        }
        da_draw_text(list_box.left + 6, v + 12, fitted);
        if (i == pm.selected) {
            qrect r = { (int16_t)v, list_box.left, (int16_t)(v + ROW_H), list_box.right };
            tb_InvertRect(da_rect(r));
        }
    }
    da_font(0, 12, 0);
    tb_HiliteControl(pm.cancel, (int16_t)(pm.selected >= 0 ? 0 : 255));
    tb_HiliteControl(pm.settime, (int16_t)(pm.selected >= 0 ? 0 : 255));
    if (desk.hold) {
        bool held = pm.selected >= 0 && pm.q[pm.selected].print_at == 0xFFFFFFFFu;
        tb_SetControlTitle(desk.hold, da_pstr(held ? "Resume" : "Hold"));
        tb_HiliteControl(desk.hold, (int16_t)(pm.selected >= 0 ? 0 : 255));
    }
    tb_DrawControls(pm.window);
}

static void redraw(void)
{
    tb_SetPort(pm.window);
    draw();
}

/* Set Print Time...: a time of day (the next one), or postponed. */
static void set_time(void)
{
    if (pm.selected < 0)
        return;
    const spool_entry *e = &pm.q[pm.selected];
    uint32_t at = e->print_at;
    char shown[16] = "";
    uint32_t base = at && at != 0xFFFFFFFFu ? at : mac_now() + 3600;
    gaddr dt = da_block(16);
    tb_SecondsToDate(base, dt);
    snprintf(shown, sizeof shown, "%d:%02d", rd16(dt + 6), rd16(dt + 8));
    char head[300], title[120];
    to_mac(e->title, title, 60);
    snprintf(head, sizeof head, "Set the time \xD2%s\xD3 prints:", title);
    kit_item items[] = {
        { 104, 260, 124, 330, KIT_BUTTON, "OK" },
        { 104, 170, 124, 240, KIT_BUTTON, "Cancel" },
        { 10, 14, 26, 340, KIT_STATIC, head },
        { 38, 30, 54, 120, KIT_RADIO, "Print at:" },
        { 38, 124, 54, 184, KIT_EDIT, shown },
        { 38, 192, 54, 330, KIT_STATIC, "(hours:minutes, 0:00 to 23:59)" },
        { 66, 30, 82, 240, KIT_RADIO, "Postpone indefinitely" },
    };
    gaddr port = qd_port();
    gaddr d = kit_dialog(items, 7, 346, 136);
    if (!d)
        return;
    bool postponed = at == 0xFFFFFFFFu;
    kit_set_value(d, 4, !postponed);
    kit_set_value(d, 7, postponed);
    tb_SelectDialogItemText(d, 5, 0, 32767);
    int hit;
    for (;;) {
        hit = kit_run(d, 1, 2);
        if (hit == 1 || hit == 2 || g_cpu->halted)
            break;
        if (hit == 4 || hit == 5 || hit == 7) {
            kit_set_value(d, 4, hit != 7);
            kit_set_value(d, 7, hit == 7);
        }
    }
    if (hit == 1) {
        if (kit_value(d, 7)) {
            spool_set_print_time(e->path, 0xFFFFFFFFu);
        } else {
            char t[32];
            kit_get_text(d, 5, t, sizeof t);
            int h = 0, m = 0;
            if (sscanf(t, "%d:%d", &h, &m) >= 1 && h >= 0 && h < 24 && m >= 0 && m < 60) {
                uint32_t now = mac_now();
                uint32_t day = now - now % 86400, when = day + (uint32_t)(h * 3600 + m * 60);
                if (when <= now)
                    when += 86400; /* the next time that comes */
                spool_set_print_time(e->path, when);
            }
        }
    }
    kit_close(d, port);
    refresh();
    redraw();
}

static void click(gaddr evt)
{
    uint32_t where = da_local_where(evt);
    gaddr chp = da_long();
    int16_t part = tb_FindControl(where, pm.window, chp);
    gaddr ctl = rd32(chp);
    if (part && ctl && ctl == desk.hold) {
        /* Hold: postponed until resumed; Resume: as soon as it can */
        if (tb_TrackControl(ctl, where, 0) && pm.selected >= 0) {
            spool_set_print_time(pm.q[pm.selected].path, pm.q[pm.selected].print_at == 0xFFFFFFFFu ? 0 : 0xFFFFFFFFu);
            refresh();
            redraw();
        }
        return;
    }
    if (part && (ctl == pm.cancel || ctl == pm.settime)) {
        if (tb_TrackControl(ctl, where, 0)) {
            if (ctl == pm.cancel && pm.selected >= 0) {
                spool_cancel(pm.q[pm.selected].path);
                pm.selected = -1;
                refresh();
                redraw();
            } else if (ctl == pm.settime) {
                set_time();
            }
        }
        return;
    }
    int h = pt_h(where), v = pt_v(where);
    if (v >= list_box.top && v < list_box.bottom && h >= list_box.left && h < list_box.right) {
        int row = (v - list_box.top) / ROW_H;
        pm.selected = row < pm.n ? row : -1;
        redraw();
    }
}

static void pm_event(gaddr evt)
{
    switch ((int16_t)rd16(evt + EventRecord_what_off)) {
    case da_mouseDown: click(evt); break;
    case da_updateEvt:
        tb_BeginUpdate(pm.window);
        draw();
        tb_EndUpdate(pm.window);
        break;
    default: break;
    }
}

static void check_menu(void)
{
    gaddr m = da_menu();
    if (!m)
        return;
    if (spool_stopped()) {
        tb_DisableItem(m, ITEM_STOP);
        tb_EnableItem(m, ITEM_RESUME);
    } else {
        tb_EnableItem(m, ITEM_STOP);
        tb_DisableItem(m, ITEM_RESUME);
    }
}

enum { ITEM_DEFAULT = 4 };

static void pm_menu(int item)
{
    if (item == ITEM_STOP || item == ITEM_RESUME)
        spool_set_stopped(item == ITEM_STOP);
    if (item == ITEM_DEFAULT && desk.on) { /* Set Default Printer: the Chooser's */
        chooser_set_printer(desk.spec);
        dtp_update();
    }
    check_menu();
    redraw();
}

/* Every two seconds: the queue looked at again (the background step
 * printed one, or another program spooled one). */
static void pm_run(void)
{
    if (rd32(LM_Ticks) - pm.looked < 120)
        return;
    int was = pm.n;
    char first[1024] = "";
    if (pm.n)
        snprintf(first, sizeof first, "%s", pm.q[0].path);
    refresh();
    if (pm.n != was || (pm.n && strcmp(first, pm.q[0].path)))
        redraw();
}

static bool pm_open(void)
{
    memset(&pm, 0, sizeof pm);
    pm.selected = -1;
    qrect b = { 60, 120, 60 + WIN_H, 120 + WIN_W };
    char title[64] = "PrintMonitor";
    if (desk.on) {
        uint8_t m[64];
        size_t n = utf8_to_macroman(desk.name, m, 63);
        memcpy(title, m, n);
        title[n] = 0;
    }
    pm.window = da_new_window(b, title, 4 /* noGrowDocProc */, true, false);
    if (!pm.window)
        return false;
    tb_SetPort(pm.window);
    pm.cancel = tb_NewControl(pm.window, da_rect(cancel_rect), da_pstr("Cancel Printing"), 1, 0, 0, 1, 0, 0);
    pm.settime = tb_NewControl(pm.window, da_rect(time_rect), da_pstr("Set Print Time\xC9"), 1, 0, 0, 1, 0, 0);
    desk.hold = desk.on ? tb_NewControl(pm.window, da_rect(hold_rect), da_pstr("Hold"), 1, 0, 0, 1, 0, 0) : 0;
    gaddr m = tb_NewMenu(MENU_ID, da_pstr(desk.on ? "Printing" : "PrintMonitor"));
    if (m) {
        tb_AppendMenu(m, da_pstr(desk.on ? "Stop Print Queue;Start Print Queue;(-;Set Default Printer"
                                         : "Stop Printing;Resume Printing"));
        da_set_menu(m);
    }
    refresh();
    check_menu();
    tb_ShowWindow(pm.window);
    tb_SelectWindow(pm.window);
    return true;
}

static void pm_close(void)
{
    da_dispose_window(pm.window);
    pm.window = 0;
    desk.hold = 0;
    desk.on = false;
    bb_free(pm.q);
    pm.q = NULL;
    pm.n = 0;
}

/* Opened again (another desktop printer): shown for that one. */
static void pm_reopen(void)
{
    if (!pm.window)
        return;
    char title[64] = "PrintMonitor";
    if (desk.on) {
        uint8_t m[64];
        size_t n = utf8_to_macroman(desk.name, m, 63);
        memcpy(title, m, n);
        title[n] = 0;
    }
    tb_SetWTitle(pm.window, da_pstr(title));
    refresh();
    tb_SelectWindow(pm.window);
    redraw();
}

/* A desktop printer opened: its queue, in PrintMonitor's window. */
bool printmonitor_open_desktop(const char *spec, const char *name)
{
    printmonitor_for_printer(spec, name);
    gaddr s = tb_NewPtr(32, false, true);
    if (!s)
        return false;
    static const char dn[] = "\x0D\0PrintMonitor";
    gput(s, dn, sizeof dn - 1);
    int16_t rn = tb_OpenDeskAcc(s);
    tb_DisposePtr(s);
    return rn < 0;
}

const da_class da_printmonitor = {
    .name = "PrintMonitor",
    .creator = 0x62625052u, /* 'bbPR' */
    .emask = (1 << da_mouseDown) | (1 << da_updateEvt) | (1 << da_activateEvt),
    .delay = 30,
    .menu_id = MENU_ID,
    .icon = icon,
    .open = pm_open,
    .close = pm_close,
    .event = pm_event,
    .run = pm_run,
    .menu = pm_menu,
    .reopen = pm_reopen,
};

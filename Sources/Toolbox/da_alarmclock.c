/*
 * The Alarm Clock: the time, ticking, in a small window; the lever at its
 * right opens the lower part, where the time, the date and the alarm are
 * set.  Three icons choose which (the clock, the calendar, the alarm
 * clock); a click on a part (hours, minutes, seconds, AM or PM; month,
 * day, year) selects it and the arrows at the right change it.  Setting
 * the time or the date sets the machine's clock for this run
 * (SetDateTime), not the host's.  A click on the alarm clock's icon while
 * it is chosen turns the alarm on or off (it rings when on).
 *
 * The alarm is the System's, as it was: parameter RAM's SPAlarm (the
 * moment it goes off) and AlarmState's enable bit, which any program may
 * set (WriteParam).  The system looks at it as programs wait for events
 * (alarm_pump), whether or not the Alarm Clock is open: when its moment
 * comes, a notice says so with the alert sound (the Notification
 * Manager), and the alarm turns off.  Parameter RAM lasts only the run
 * here, so the alarm (its time of day and whether it is on) is kept in
 * the System Folder's Preferences, "Alarm Clock Prefs", with whether the
 * window was open below, and put back into parameter RAM as a run starts.
 */
#include <stdio.h>
#include <string.h>

#include "deskacc_internal.h"

static const char *const icon[32] = {
    "                                ",
    "                                ",
    "      ###              ###      ",
    "     #####   ######   #####     ",
    "     ####  ##      ##  ####     ",
    "      ##  #    #     #  ##      ",
    "         #     #      #         ",
    "        #      #       #        ",
    "        #      #       #        ",
    "       #       #        #       ",
    "       #       #        #       ",
    "       #       ######   #       ",
    "       #                #       ",
    "       #                #       ",
    "        #              #        ",
    "        #              #        ",
    "         #            #         ",
    "          ##        ##          ",
    "         #  ########  #         ",
    "        #              #        ",
    "                                ",
    "                                ",
    "                                ",
    "                                ",
    "                                ",
    "                                ",
    "                                ",
    "                                ",
    "                                ",
    "                                ",
    "                                ",
    "                                ",
};

enum { WIN_W = 168, TOP_H = 24, FULL_H = 92 };
enum { MODE_TIME, MODE_DATE, MODE_ALARM };
static const qrect lever = { 4, WIN_W - 18, 20, WIN_W - 6 };
static const qrect up_arrow = { 30, WIN_W - 22, 41, WIN_W - 8 }, down_arrow = { 42, WIN_W - 22, 53, WIN_W - 8 };
static const qrect edit_line = { 28, 6, 55, WIN_W - 26 };

static struct {
    gaddr window, notice, notice_text;
    bool open_below;
    int mode;
    int field;            /* the part selected, -1 none */
    bool alarm_on;
    int32_t alarm;        /* seconds into the day */
    uint32_t shown;       /* the second shown */
    uint32_t last_check;  /* the second the alarm was last looked at */
} ac;

uint32_t mac_now(void); /* osutil.c */

static uint32_t now(void) { return mac_now(); }

/* ---- The System's alarm, in parameter RAM ---- */

enum { LM_AlarmState = 0x21F, ALARM_ENABLED = 0x01, ALARM_BEEPED = 0x40 };

static BB_HOST bool alarm_loaded; /* this process put the kept alarm into parameter RAM */
static uint32_t alarm_seen;       /* SPAlarm as last kept */
static uint8_t alarm_seen_state;

/* A machine booted: its parameter RAM to be given the kept alarm. */
void alarm_reset(void)
{
    alarm_loaded = false;
    alarm_seen = 0;
    alarm_seen_state = 0;
}

/* The next moment a time of day comes. */
static uint32_t next_moment(int32_t secs_of_day)
{
    uint32_t t = now();
    uint32_t at = t - t % 86400 + (uint32_t)secs_of_day;
    return at <= t ? at + 86400 : at;
}

static void alarm_put(bool on, int32_t secs_of_day)
{
    uint32_t at = next_moment(secs_of_day);
    uint8_t st = (uint8_t)((rd8(LM_AlarmState) & ~(ALARM_ENABLED | ALARM_BEEPED)) | (on ? ALARM_ENABLED : 0));
    wr32(LM_SPAlarm, at);
    wr8(LM_AlarmState, st);
    xpram_set(0x14, (uint8_t)(at >> 24)); /* parameter RAM's copy of SPAlarm */
    xpram_set(0x15, (uint8_t)(at >> 16));
    xpram_set(0x16, (uint8_t)(at >> 8));
    xpram_set(0x17, (uint8_t)at);
    alarm_seen = at;
    alarm_seen_state = st;
}

static bool alarm_on(void) { return rd8(LM_AlarmState) & ALARM_ENABLED; }
static int32_t alarm_time(void) { return (int32_t)(rd32(LM_SPAlarm) % 86400); }

static void prefs_path(char *out, size_t size) { da_system_path("Preferences", "Alarm Clock Prefs", out, size); }

static void save_alarm(bool on, int32_t alarm, bool open_below)
{
    uint8_t b[12] = { 'B', 'B', 'a', 'c', on, open_below, 0, 0 };
    for (int i = 0; i < 4; i++)
        b[8 + i] = (uint8_t)((uint32_t)alarm >> (24 - 8 * i));
    char path[1024];
    prefs_path(path, sizeof path);
    da_write_file(path, b, sizeof b, NULL, 0, fourcc("pref"), fourcc("bbAC"));
}

static bool load_alarm(bool *on, int32_t *alarm, bool *open_below)
{
    char path[1024];
    prefs_path(path, sizeof path);
    uint8_t *b;
    size_t n;
    *on = false;
    *open_below = false;
    *alarm = 7 * 3600; /* seven in the morning */
    if (!da_read_fork(path, false, &b, &n))
        return false;
    bool ok = n >= 12 && !memcmp(b, "BBac", 4);
    if (ok) {
        *on = b[4];
        *open_below = b[5];
        *alarm = (int32_t)((uint32_t)b[8] << 24 | (uint32_t)b[9] << 16 | (uint32_t)b[10] << 8 | b[11]) % 86400;
    }
    bb_free(b);
    return ok;
}

/* The window's part kept, the alarm as parameter RAM has it. */
static void save(void) { save_alarm(alarm_on(), alarm_time(), ac.open_below); }

static void load(void)
{
    bool on;
    int32_t alarm;
    load_alarm(&on, &alarm, &ac.open_below);
}

static void ring(void);

/* As programs wait for events: the kept alarm put into parameter RAM at
 * the first; then, once a second, the alarm rung when its moment has
 * come (and turned off), and one a program set (WriteParam) kept. */
void alarm_pump(void)
{
    static uint32_t last;
    uint32_t t = now();
    if (!alarm_loaded) {
        alarm_loaded = true;
        last = t;
        bool on, open_below;
        int32_t alarm;
        load_alarm(&on, &alarm, &open_below);
        alarm_put(on, alarm);
        return;
    }
    if (t == last)
        return;
    last = t;
    uint8_t st = rd8(LM_AlarmState);
    if ((st & ALARM_ENABLED) && !(st & ALARM_BEEPED) && rd32(LM_SPAlarm) <= t) {
        ring();
        wr8(LM_AlarmState, (uint8_t)((st | ALARM_BEEPED) & ~ALARM_ENABLED));
        LOGF(LOG_TRAPS, "  the alarm went off\n");
    }
    st = rd8(LM_AlarmState);
    if (rd32(LM_SPAlarm) != alarm_seen || (st & ALARM_ENABLED) != (alarm_seen_state & ALARM_ENABLED)) {
        alarm_seen = rd32(LM_SPAlarm);
        alarm_seen_state = st;
        bool on, open_below;
        int32_t alarm;
        load_alarm(&on, &alarm, &open_below);
        save_alarm(st & ALARM_ENABLED, alarm_time(), open_below);
    }
}


/* The parts of the line being set, as text with where each part is. */
typedef struct {
    char text[40];
    int start[4], len[4];
    int n;
} parts;

static void time_parts(uint32_t secs, parts *p)
{
    int s = (int)(secs % 86400), h = s / 3600, m = s / 60 % 60, sec = s % 60;
    int h12 = h % 12 ? h % 12 : 12;
    snprintf(p->text, sizeof p->text, "%d:%02d:%02d %s", h12, m, sec, h < 12 ? "AM" : "PM");
    const char *c1 = strchr(p->text, ':'), *sp = strchr(p->text, ' ');
    p->n = 4;
    p->start[0] = 0, p->len[0] = (int)(c1 - p->text);
    p->start[1] = p->len[0] + 1, p->len[1] = 2;
    p->start[2] = p->start[1] + 3, p->len[2] = 2;
    p->start[3] = (int)(sp - p->text) + 1, p->len[3] = 2;
}

static void date_parts(uint32_t secs, parts *p)
{
    gaddr d = da_block(16);
    tb_SecondsToDate(secs, d);
    int y = (int16_t)rd16(d + DateTimeRec_year_off), mo = (int16_t)rd16(d + DateTimeRec_month_off),
        day = (int16_t)rd16(d + DateTimeRec_day_off);
    snprintf(p->text, sizeof p->text, "%d/%d/%d", mo, day, y);
    const char *s1 = strchr(p->text, '/'), *s2 = strrchr(p->text, '/');
    p->n = 3;
    p->start[0] = 0, p->len[0] = (int)(s1 - p->text);
    p->start[1] = p->len[0] + 1, p->len[1] = (int)(s2 - s1) - 1;
    p->start[2] = (int)(s2 - p->text) + 1, p->len[2] = (int)strlen(s2 + 1);
}

static void current_parts(parts *p)
{
    if (ac.mode == MODE_DATE)
        date_parts(now(), p);
    else if (ac.mode == MODE_ALARM)
        time_parts((uint32_t)alarm_time(), p);
    else
        time_parts(now(), p);
}

static int part_left(const parts *p, int i)
{
    char t[40];
    snprintf(t, sizeof t, "%.*s", p->start[i], p->text);
    return edit_line.left + 4 + da_text_width(t);
}

static int part_width(const parts *p, int i)
{
    char t[40];
    snprintf(t, sizeof t, "%.*s", p->len[i], p->text + p->start[i]);
    return da_text_width(t);
}

static void draw_top(void)
{
    qrect r = { 0, 0, TOP_H, (int16_t)(WIN_W - 22) };
    tb_EraseRect(da_rect(r));
    da_font(0, 12, 0);
    char t[40];
    gaddr s = da_pstr("");
    tb_IUTimeString((int32_t)now(), 1, s);
    int n = rd8(s);
    gget(t, s + 1, (uint32_t)n);
    t[n] = 0;
    da_draw_text(8, 17, t);
    /* the lever: up when the lower part is shut, down when it is open */
    tb_EraseRect(da_rect(lever));
    tb_FrameRect(da_rect(lever));
    int cx = (lever.left + lever.right) / 2;
    if (ac.open_below) {
        tb_MoveTo((int16_t)cx, (int16_t)(lever.top + 4));
        tb_LineTo((int16_t)cx, (int16_t)(lever.bottom - 2));
        tb_PaintRect(da_rect((qrect){ (int16_t)(lever.bottom - 6), (int16_t)(cx - 3), (int16_t)(lever.bottom - 2), (int16_t)(cx + 3) }));
    } else {
        tb_MoveTo((int16_t)cx, (int16_t)(lever.top + 2));
        tb_LineTo((int16_t)cx, (int16_t)(lever.bottom - 4));
        tb_PaintRect(da_rect((qrect){ (int16_t)(lever.top + 2), (int16_t)(cx - 3), (int16_t)(lever.top + 6), (int16_t)(cx + 3) }));
    }
}

static void draw_arrow(qrect r, bool up)
{
    tb_EraseRect(da_rect(r));
    tb_FrameRect(da_rect(r));
    int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    for (int i = 0; i < 4; i++) {
        int y = up ? cy - 2 + i : cy + 1 - i;
        tb_MoveTo((int16_t)(cx - i), (int16_t)y);
        tb_LineTo((int16_t)(cx + i), (int16_t)y);
    }
}

static void draw_line(void)
{
    tb_EraseRect(da_rect(edit_line));
    tb_FrameRect(da_rect(edit_line));
    da_font(0, 12, 0);
    parts p;
    current_parts(&p);
    da_draw_text(edit_line.left + 4, edit_line.bottom - 8, p.text);
    if (ac.field >= 0 && ac.field < p.n) {
        int l = part_left(&p, ac.field), w = part_width(&p, ac.field);
        tb_InvertRect(da_rect((qrect){ (int16_t)(edit_line.top + 3), (int16_t)(l - 1), (int16_t)(edit_line.bottom - 3),
                                       (int16_t)(l + w + 1) }));
    }
    if (ac.mode == MODE_ALARM) {
        da_font(3, 9, 0);
        da_draw_text(edit_line.right - 22, edit_line.bottom - 9, ac.alarm_on ? "On" : "Off");
        da_font(0, 12, 0);
    }
    draw_arrow(up_arrow, true);
    draw_arrow(down_arrow, false);
}

static qrect icon_rect(int i)
{
    int left = 18 + i * 50;
    return (qrect){ 60, (int16_t)left, 88, (int16_t)(left + 28) };
}

static void draw_icon(int i)
{
    qrect r = icon_rect(i);
    tb_EraseRect(da_rect(r));
    qrect in = { (int16_t)(r.top + 3), (int16_t)(r.left + 4), (int16_t)(r.bottom - 3), (int16_t)(r.right - 4) };
    int cx = (in.left + in.right) / 2, cy = (in.top + in.bottom) / 2;
    if (i == MODE_TIME) { /* a clock face */
        tb_FrameOval(da_rect(in));
        tb_MoveTo((int16_t)cx, (int16_t)cy);
        tb_LineTo((int16_t)cx, (int16_t)(in.top + 4));
        tb_MoveTo((int16_t)cx, (int16_t)cy);
        tb_LineTo((int16_t)(in.right - 5), (int16_t)cy);
    } else if (i == MODE_DATE) { /* a calendar's page */
        tb_FrameRect(da_rect(in));
        tb_PaintRect(da_rect((qrect){ in.top, in.left, (int16_t)(in.top + 5), in.right }));
        for (int y = in.top + 8; y < in.bottom - 2; y += 4)
            for (int x = in.left + 3; x < in.right - 2; x += 4)
                tb_PaintRect(da_rect((qrect){ (int16_t)y, (int16_t)x, (int16_t)(y + 2), (int16_t)(x + 2) }));
    } else { /* an alarm clock, ringing when the alarm is on */
        qrect face = { (int16_t)(in.top + 3), (int16_t)(in.left + 2), (int16_t)(in.bottom), (int16_t)(in.right - 2) };
        tb_FrameOval(da_rect(face));
        tb_PaintOval(da_rect((qrect){ (int16_t)(in.top), (int16_t)(in.left), (int16_t)(in.top + 5), (int16_t)(in.left + 5) }));
        tb_PaintOval(da_rect((qrect){ (int16_t)(in.top), (int16_t)(in.right - 5), (int16_t)(in.top + 5), (int16_t)in.right }));
        int fx = (face.left + face.right) / 2, fy = (face.top + face.bottom) / 2;
        tb_MoveTo((int16_t)fx, (int16_t)fy);
        tb_LineTo((int16_t)fx, (int16_t)(face.top + 3));
        if (ac.alarm_on) {
            tb_MoveTo((int16_t)(r.left), (int16_t)(r.top + 4));
            tb_LineTo((int16_t)(r.left + 2), (int16_t)(r.top + 8));
            tb_MoveTo((int16_t)(r.right - 1), (int16_t)(r.top + 4));
            tb_LineTo((int16_t)(r.right - 3), (int16_t)(r.top + 8));
        }
    }
    if (i == ac.mode)
        tb_InvertRect(da_rect(r));
}

static void draw_all(void)
{
    draw_top();
    if (!ac.open_below)
        return;
    tb_MoveTo(0, TOP_H);
    tb_LineTo(WIN_W, TOP_H);
    draw_line();
    for (int i = 0; i < 3; i++)
        draw_icon(i);
}

static void set_open_below(bool on)
{
    ac.open_below = on;
    tb_SizeWindow(ac.window, WIN_W, on ? FULL_H : TOP_H, 1);
    tb_InvalRect(da_rect((qrect){ 0, 0, FULL_H, WIN_W }));
    save();
}

/* The part selected moved by one. */
static void step(int by)
{
    if (ac.field < 0)
        ac.field = 0;
    if (ac.mode == MODE_DATE) {
        gaddr d = da_block(16);
        tb_SecondsToDate(now(), d);
        uint32_t off = ac.field == 0 ? DateTimeRec_month_off : ac.field == 1 ? DateTimeRec_day_off : DateTimeRec_year_off;
        int v = (int16_t)rd16(d + off) + by;
        if (ac.field == 0)
            v = (v + 11) % 12 + 1;
        else if (ac.field == 1)
            v = v < 1 ? 31 : v > 31 ? 1 : v;
        else
            v = v < 1904 ? 2040 : v > 2040 ? 1904 : v;
        wr16(d + off, (uint16_t)v);
        uint32_t secs;
        tb_DateToSeconds(d, &secs);
        tb_SetDateTime(secs);
    } else {
        uint32_t base = ac.mode == MODE_ALARM ? (uint32_t)alarm_time() : now();
        int32_t day = (int32_t)(base % 86400);
        static const int32_t unit[4] = { 3600, 60, 1, 12 * 3600 };
        int32_t delta = ac.field == 3 ? (day < 12 * 3600 ? unit[3] : -unit[3]) : by * unit[ac.field];
        int32_t nd = ((day + delta) % 86400 + 86400) % 86400;
        if (ac.mode == MODE_ALARM) {
            alarm_put(alarm_on(), nd);
            save();
        } else {
            tb_SetDateTime(base - (uint32_t)day + (uint32_t)nd);
        }
    }
    draw_line();
    draw_top();
}

static void click(gaddr evt)
{
    uint32_t where = da_local_where(evt);
    int h = pt_h(where), v = pt_v(where);
    if (v >= lever.top && v < lever.bottom && h >= lever.left && h < lever.right) {
        set_open_below(!ac.open_below);
        return;
    }
    if (!ac.open_below)
        return;
    for (int i = 0; i < 3; i++) {
        qrect r = icon_rect(i);
        if (v >= r.top && v < r.bottom && h >= r.left && h < r.right) {
            if (i == MODE_ALARM && ac.mode == MODE_ALARM) {
                alarm_put(!alarm_on(), alarm_time());
                save();
            }
            ac.mode = i;
            ac.field = -1;
            draw_line();
            for (int k = 0; k < 3; k++)
                draw_icon(k);
            return;
        }
    }
    if (v >= up_arrow.top && v < down_arrow.bottom && h >= up_arrow.left && h < up_arrow.right) {
        bool up = v < up_arrow.bottom;
        uint32_t next = rd32(LM_Ticks) + 20;
        step(up ? 1 : -1);
        while (ev_still_down()) { /* held: again and again */
            if (rd32(LM_Ticks) >= next) {
                step(up ? 1 : -1);
                next = rd32(LM_Ticks) + 6;
            }
            ev_wait_tick();
        }
        return;
    }
    if (v >= edit_line.top && v < edit_line.bottom) {
        da_font(0, 12, 0);
        parts p;
        current_parts(&p);
        for (int i = 0; i < p.n; i++)
            if (h >= part_left(&p, i) - 2 && h < part_left(&p, i) + part_width(&p, i) + 2) {
                ac.field = i;
                draw_line();
                return;
            }
    }
}

static void ring(void)
{
    if (!ac.notice) {
        ac.notice = tb_NewPtr(36, true, true);
        static const char msg[] = "The Alarm Clock is ringing.";
        ac.notice_text = tb_NewPtr(sizeof msg, true, true);
        wr8(ac.notice_text, sizeof msg - 1);
        gput(ac.notice_text + 1, msg, sizeof msg - 1);
    }
    if (!ac.notice)
        return;
    gmemset(ac.notice, 0, 36);
    wr16(ac.notice + NMRec_qType_off, 8 /* nmType */);
    wr32(ac.notice + NMRec_nmSound_off, 0xFFFFFFFFu); /* the alert sound */
    wr32(ac.notice + NMRec_nmStr_off, ac.notice_text);
    wr32(ac.notice + NMRec_nmResp_off, 0xFFFFFFFFu); /* taken away once shown */
    tb_NMInstall(ac.notice);
}

static void ac_run(void)
{
    uint32_t t = now();
    if (t != ac.shown) {
        ac.shown = t;
        tb_SetPort(ac.window);
        draw_top();
        if (ac.open_below && ac.mode != MODE_ALARM)
            draw_line();
    }
    if (alarm_on() != ac.alarm_on) { /* the system rang it, or a program set it */
        ac.alarm_on = alarm_on();
        if (ac.open_below) {
            tb_SetPort(ac.window);
            draw_icon(MODE_ALARM);
            if (ac.mode == MODE_ALARM)
                draw_line();
        }
    }
}

static void ac_event(gaddr evt)
{
    switch ((int16_t)rd16(evt + EventRecord_what_off)) {
    case da_mouseDown: click(evt); break;
    case da_keyDown:
    case da_autoKey: {
        uint8_t ch = (uint8_t)rd32(evt + EventRecord_message_off);
        if (!ac.open_below)
            break;
        if (ch == 0x1E)
            step(1);
        else if (ch == 0x1F)
            step(-1);
        else if (ch == 9 || ch == 0x1D) {
            parts p;
            current_parts(&p);
            ac.field = (ac.field + 1) % p.n;
            draw_line();
        } else if (ch == 0x1C) {
            parts p;
            current_parts(&p);
            ac.field = (ac.field + p.n - 1) % p.n;
            draw_line();
        }
        break;
    }
    case da_updateEvt:
        tb_BeginUpdate(ac.window);
        draw_all();
        tb_EndUpdate(ac.window);
        break;
    default: break;
    }
}

static bool ac_open(void)
{
    gaddr notice = ac.notice, notice_text = ac.notice_text;
    memset(&ac, 0, sizeof ac);
    ac.notice = notice, ac.notice_text = notice_text;
    ac.field = -1;
    load();
    if (!alarm_loaded)
        alarm_pump();
    ac.alarm_on = alarm_on();
    qrect b = { 40, 400, (int16_t)(40 + (ac.open_below ? FULL_H : TOP_H)), 400 + WIN_W };
    ac.window = da_new_window(b, "Alarm Clock", 4 /* noGrowDocProc */, true, true);
    if (!ac.window)
        return false;
    tb_ShowWindow(ac.window);
    tb_SelectWindow(ac.window);
    return true;
}

static void ac_close(void)
{
    save();
    da_dispose_window(ac.window);
    ac.window = 0;
}

const da_class da_alarmclock = {
    .name = "Alarm Clock",
    .creator = 0x62624143u, /* 'bbAC' */
    .emask = (1 << da_mouseDown) | (1 << da_keyDown) | (1 << da_autoKey) | (1 << da_updateEvt) | (1 << da_activateEvt),
    .delay = 30,
    .icon = icon,
    .open = ac_open,
    .close = ac_close,
    .event = ac_event,
    .run = ac_run,
};

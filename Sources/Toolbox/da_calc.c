/*
 * The Calculator: the classic four-function desk accessory, laid out as
 * System 7.5's: a display above five rows of keys (C = / *, 7 8 9 -,
 * 4 5 6 +, 1 2 3 and a tall =, 0 two keys wide and .), worked with the
 * mouse or the keyboard (the keypad, Return and Enter for =, Clear or
 * Escape for C, E for Clear Entry, % for a percentage, neither of which
 * has a key).  Arithmetic goes left to right with no precedence: an
 * operator finishes the one before it.  Copy takes the number shown;
 * Paste types what the Clipboard's text holds.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "deskacc_internal.h"

/* ---------------------------------------------------------------------- */
/* The arithmetic */

enum { MAX_DIGITS = 12 };

void calc_reset(calc_state *s)
{
    memset(s, 0, sizeof *s);
    snprintf(s->text, sizeof s->text, "0");
}

static int digits_in(const char *t)
{
    int n = 0;
    for (; *t; t++)
        n += *t >= '0' && *t <= '9';
    return n;
}

static bool apply(calc_state *s)
{
    double a = s->acc, b = s->entry, r = b;
    switch (s->op) {
    case '+': r = a + b; break;
    case '-': r = a - b; break;
    case '*': r = a * b; break;
    case '/':
        if (b == 0) {
            s->error = true;
            return false;
        }
        r = a / b;
        break;
    default: break;
    }
    if (!isfinite(r) || fabs(r) >= 1e100) {
        s->error = true;
        return false;
    }
    s->acc = r;
    s->entry = r;
    return true;
}

bool calc_key(calc_state *s, char key)
{
    if (key == 'c')
        key = 'C';
    if (key == 'e')
        key = 'E';
    if (s->error && key != 'C' && key != 'E')
        return strchr("0123456789.+-*/=%", key) != NULL;
    switch (key) {
    case 'C': calc_reset(s); return true;
    case 'E':
        s->error = false;
        s->entry = 0;
        s->typing = false;
        snprintf(s->text, sizeof s->text, "0");
        return true;
    case '.':
        if (!s->typing) {
            snprintf(s->text, sizeof s->text, "0.");
            s->typing = true;
        } else if (!strchr(s->text, '.') && digits_in(s->text) < MAX_DIGITS) {
            strcat(s->text, ".");
        }
        s->entry = atof(s->text);
        return true;
    case '+':
    case '-':
    case '*':
    case '/':
        if (s->op && s->typing) {
            if (!apply(s))
                return true;
        } else if (!s->op) {
            s->acc = s->entry;
        }
        s->op = key;
        s->typing = false;
        s->entry = s->acc;
        return true;
    case '=':
        if (s->op && !apply(s))
            return true;
        s->op = 0;
        s->typing = false;
        return true;
    case '%':
        /* of the number before it for + and -, a hundredth for * and / */
        s->entry = s->op == '+' || s->op == '-' ? s->acc * s->entry / 100 : s->entry / 100;
        s->typing = true; /* stands as typed: the operator waiting takes it */
        {
            char t[32];
            snprintf(t, sizeof t, "%.10g", s->entry);
            snprintf(s->text, sizeof s->text, "%s", t);
        }
        return true;
    default: break;
    }
    if (key < '0' || key > '9')
        return false;
    if (!s->typing) {
        s->text[0] = 0;
        s->typing = true;
    }
    if (!strcmp(s->text, "0"))
        s->text[0] = 0;
    if (digits_in(s->text) < MAX_DIGITS) {
        size_t n = strlen(s->text);
        s->text[n] = key;
        s->text[n + 1] = 0;
    }
    s->entry = atof(s->text);
    return true;
}

void calc_display(const calc_state *s, char *out, size_t size)
{
    if (s->error) {
        snprintf(out, size, "Error");
        return;
    }
    if (s->typing) {
        snprintf(out, size, "%s", s->text[0] ? s->text : "0");
        return;
    }
    double v = s->entry;
    if (v == 0)
        v = 0; /* no "-0" */
    char t[64];
    for (int prec = MAX_DIGITS; prec > 0; prec--) {
        snprintf(t, sizeof t, "%.*g", prec, v);
        if (strlen(t) <= MAX_DIGITS)
            break;
    }
    snprintf(out, size, "%s", t);
}

/* ---------------------------------------------------------------------- */
/* The window */

static const char *const icon[32] = {
    "                                ",
    "    ########################    ",
    "    #                      #    ",
    "    # #################### #    ",
    "    # #                  # #    ",
    "    # #          ## ###  # #    ",
    "    # #         # # # #  # #    ",
    "    # #           # ###  # #    ",
    "    # #################### #    ",
    "    #                      #    ",
    "    # #### #### #### #### ##    ",
    "    # #  # #  # #  # #  # ##    ",
    "    # #### #### #### #### ##    ",
    "    #                      #    ",
    "    # #### #### #### #### ##    ",
    "    # #  # #  # #  # #  # ##    ",
    "    # #### #### #### #### ##    ",
    "    #                      #    ",
    "    # #### #### #### #### ##    ",
    "    # #  # #  # #  # #  # ##    ",
    "    # #### #### #### #### ##    ",
    "    #                      #    ",
    "    # #### #### #### #### ##    ",
    "    # #  # #  # #  # #  # ##    ",
    "    # #### #### #### #  # ##    ",
    "    #                #  #  #    ",
    "    # ######### #### #  # ##    ",
    "    # #       # #  # #  # ##    ",
    "    # ######### #### #### ##    ",
    "    #                      #    ",
    "    ########################    ",
    "                                ",
};

/* System 7.5's Calculator, as measured: a rounded-corner window 104 by
 * 148, framed, a body of blue-grey dots on lavender (light grey in black
 * and white) with a 2-pixel shadow, a display 86 by 20 at the top, and
 * keys 18 by 16 (the 0 two wide, the = at the bottom right two high)
 * with their labels in Geneva 9 and 2-pixel shadows. */
enum { WIN_W = 104, WIN_H = 148, BODY_W = 102, BODY_H = 146 };
static const qrect display_rect = { 7, 7, 27, 93 };

typedef struct {
    char label;
    qrect r;
} calc_keydef;

static const calc_keydef keys[] = {
    { 'C', { 32, 8, 48, 26 } },    { '=', { 32, 30, 48, 48 } },   { '/', { 32, 52, 48, 70 } },
    { '*', { 32, 74, 48, 92 } },   { '7', { 54, 8, 70, 26 } },    { '8', { 54, 30, 70, 48 } },
    { '9', { 54, 52, 70, 70 } },   { '-', { 54, 74, 70, 92 } },   { '4', { 76, 8, 92, 26 } },
    { '5', { 76, 30, 92, 48 } },   { '6', { 76, 52, 92, 70 } },   { '+', { 76, 74, 92, 92 } },
    { '1', { 98, 8, 114, 26 } },   { '2', { 98, 30, 114, 48 } },  { '3', { 98, 52, 114, 70 } },
    { '0', { 120, 8, 136, 48 } },  { '.', { 120, 52, 136, 70 } }, { '=', { 98, 74, 136, 92 } },
};
enum { NKEYS = sizeof keys / sizeof keys[0] };

static struct {
    gaddr window, body; /* the body's pixel pattern */
    calc_state calc;
    int flashed;          /* the key shown pressed by the keyboard, -1 none */
    uint32_t flash_ticks;
} cs;

static qrect key_rect(int i) { return keys[i].r; }

/* The body's dots: one in four, a blue-grey on lavender, the rows offset
 * by two (light grey in black and white). */
static gaddr body_pattern(void)
{
    static const uint8_t dots[8] = { 0x88, 0x22, 0x88, 0x22, 0x88, 0x22, 0x88, 0x22 };
    static const uint16_t colours[2][3] = { { 0xCCCC, 0xCCCC, 0xFFFF }, { 0x7332, 0x7332, 0x8FFF } };
    return da_two_colour_pattern(dots, colours);
}

static void draw_key(int i, bool down)
{
    qrect r = key_rect(i);
    tb_EraseRect(da_rect(r));
    da_font(1, 9, 0); /* the application font, Geneva, 9 */
    tb_MoveTo((int16_t)(r.left + 6), (int16_t)(r.bottom - 4));
    tb_DrawChar(keys[i].label);
    tb_FrameRect(da_rect(r));
    tb_PenSize(2, 2);
    tb_MoveTo((int16_t)(r.left + 2), r.bottom);
    tb_LineTo(r.right, r.bottom);
    tb_LineTo(r.right, (int16_t)(r.top + 2));
    tb_PenNormal();
    if (down)
        tb_InvertRect(da_rect((qrect){ (int16_t)(r.top + 1), (int16_t)(r.left + 1), (int16_t)(r.bottom - 1),
                                       (int16_t)(r.right - 1) }));
}

static void draw_display(void)
{
    qrect r = display_rect;
    tb_EraseRect(da_rect((qrect){ (int16_t)(r.top + 1), (int16_t)(r.left + 1), (int16_t)(r.bottom - 1),
                                  (int16_t)(r.right - 1) }));
    tb_FrameRect(da_rect(r));
    char t[40];
    calc_display(&cs.calc, t, sizeof t);
    da_font(1, 9, 0);
    da_draw_text(r.right - da_text_width(t) - 4, r.bottom - 6, t);
}

static void draw_body(void)
{
    qrect port = { 0, 0, WIN_H, WIN_W }, body = { 0, 0, BODY_H, BODY_W };
    tb_FrameRect(da_rect(port));
    tb_PaintRect(da_rect((qrect){ 0, 101, 3, 103 }));
    tb_PaintRoundRect(da_rect((qrect){ 2, 2, BODY_H + 2, BODY_W + 2 }), 8, 8);
    if (cs.body)
        tb_FillCRoundRect(da_rect(body), 8, 8, cs.body);
}

static void draw_all(void)
{
    draw_body();
    draw_display();
    for (int i = 0; i < NKEYS; i++)
        draw_key(i, i == cs.flashed);
}

static int key_at(int h, int v)
{
    for (int i = 0; i < NKEYS; i++) {
        qrect r = key_rect(i);
        if (v >= r.top && v < r.bottom && h >= r.left && h < r.right)
            return i;
    }
    return -1;
}

static int key_of(char ch)
{
    for (int i = 0; i < NKEYS; i++)
        if (keys[i].label == ch)
            return i;
    return -1;
}

static void unflash(void)
{
    if (cs.flashed >= 0) {
        int k = cs.flashed;
        cs.flashed = -1;
        draw_key(k, false);
    }
}

static void press(char ch)
{
    if (!calc_key(&cs.calc, ch))
        return;
    draw_display();
}

/* A character from the keyboard or the Clipboard, as the key it is for. */
static char key_char(uint8_t ch, uint8_t code)
{
    if (ch == 13 || ch == 3)
        return '=';
    if (ch == 27 || code == 0x47) /* Escape, the keypad's Clear */
        return 'C';
    if (ch == 'c' || ch == 'C')
        return 'C';
    if (ch == 'e' || ch == 'E')
        return 'E';
    if (ch == 'x' || ch == 'X')
        return '*';
    if (strchr("0123456789.+-*/=%", ch) && ch)
        return (char)ch;
    return 0;
}

static void click(gaddr evt)
{
    uint32_t where = da_local_where(evt);
    int i = key_at(pt_h(where), pt_v(where));
    if (i < 0)
        return;
    unflash();
    bool in = true;
    draw_key(i, true);
    while (ev_still_down()) {
        gaddr pt = da_long();
        tb_GetMouse(pt);
        uint32_t m = rd32(pt);
        bool now = key_at(pt_h(m), pt_v(m)) == i;
        if (now != in) {
            in = now;
            draw_key(i, in);
        }
        ev_wait_tick();
    }
    if (in) {
        draw_key(i, false);
        press(keys[i].label);
    }
}

static void calc_event(gaddr evt)
{
    switch ((int16_t)rd16(evt + EventRecord_what_off)) {
    case da_mouseDown: click(evt); break;
    case da_keyDown:
    case da_autoKey: {
        uint32_t msg = rd32(evt + EventRecord_message_off);
        char k = key_char((uint8_t)msg, (uint8_t)(msg >> 8));
        if (!k)
            break;
        unflash();
        int i = key_of(k);
        if (i >= 0) {
            cs.flashed = i;
            cs.flash_ticks = rd32(LM_Ticks);
            draw_key(i, true);
        }
        press(k);
        break;
    }
    case da_updateEvt:
        tb_BeginUpdate(cs.window);
        draw_all();
        tb_EndUpdate(cs.window);
        break;
    default: break;
    }
}

static void calc_run(void)
{
    if (cs.flashed >= 0 && rd32(LM_Ticks) - cs.flash_ticks >= 6) {
        tb_SetPort(cs.window);
        unflash();
    }
}

static void calc_edit(int cmd)
{
    tb_SetPort(cs.window);
    if (cmd == da_accCopy || cmd == da_accCut) {
        char t[40];
        calc_display(&cs.calc, t, sizeof t);
        gaddr p = da_pstr(t);
        tb_ZeroScrap();
        tb_PutScrap((int32_t)strlen(t), (int32_t)fourcc("TEXT"), p + 1);
        if (cmd == da_accCut)
            press('E');
    } else if (cmd == da_accPaste) {
        gaddr h = tb_NewHandle(0, false, false);
        gaddr off = da_long();
        int32_t n = tb_GetScrap(h, (int32_t)fourcc("TEXT"), off);
        for (int32_t i = 0; i < n && i < 256; i++) {
            char k = key_char(rd8(rd32(h) + (uint32_t)i), 0);
            if (k)
                calc_key(&cs.calc, k);
        }
        tb_DisposeHandle(h);
        draw_display();
    } else if (cmd == da_accClear) {
        press('E');
    }
}

static bool calc_open(void)
{
    memset(&cs, 0, sizeof cs);
    cs.flashed = -1;
    calc_reset(&cs.calc);
    /* where 7.5's opens: across the middle of the screen, a quarter of the
     * way down below twice the menu bar */
    gaddr wmgr = rd32(LM_WMgrPort);
    qrect scr = wmgr ? qrect_get(wmgr + GrafPort_portRect_off) : (qrect){ 0, 0, 768, 1024 };
    int mbar = (int16_t)rd16(LM_MBarHeight);
    int left = scr.left + (scr.right - scr.left - WIN_W) / 2;
    int top = scr.top + 2 * mbar + (scr.bottom - scr.top - WIN_H - 2 * mbar) / 4;
    qrect b = { (int16_t)top, (int16_t)left, (int16_t)(top + WIN_H), (int16_t)(left + WIN_W) };
    cs.window = da_new_window(b, "Calculator", 16 /* rDocProc */, true, true);
    if (!cs.window)
        return false;
    cs.body = body_pattern();
    tb_ShowWindow(cs.window);
    tb_SelectWindow(cs.window);
    return true;
}

static void calc_close(void)
{
    da_dispose_window(cs.window);
    if (cs.body)
        tb_DisposePixPat(cs.body);
    cs.window = 0;
    cs.body = 0;
}

const da_class da_calculator = {
    .name = "Calculator",
    .creator = 0x6262434Cu, /* 'bbCL' */
    .emask = (1 << da_mouseDown) | (1 << da_keyDown) | (1 << da_autoKey) | (1 << da_updateEvt) | (1 << da_activateEvt),
    .delay = 3,
    .icon = icon,
    .open = calc_open,
    .close = calc_close,
    .event = calc_event,
    .run = calc_run,
    .edit = calc_edit,
};

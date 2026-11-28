/*
 * The Calculator: the classic four-function desk accessory.  A display
 * above five rows of keys (C E = *, 7 8 9 /, 4 5 6 -, 1 2 3 +, 0 .; the
 * 0 two keys wide, the + two high), worked with the mouse or the keyboard
 * (the keypad, Return and Enter for =, Clear or Escape for C, E for
 * Clear Entry, % for a percentage).  Arithmetic goes left to right with no
 * precedence: an operator finishes the one before it.  Copy takes the
 * number shown; Paste types what the Clipboard's text holds.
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

enum { WIN_W = 124, WIN_H = 164, KW = 24, KH = 19, GX = 28, GY = 23, X0 = 8, Y0 = 38 };
static const qrect display_rect = { 7, 8, 29, 116 };

typedef struct {
    char label;
    int row, col, w, h; /* in keys */
} calc_keydef;

static const calc_keydef keys[] = {
    { 'C', 0, 0, 1, 1 }, { 'E', 0, 1, 1, 1 }, { '=', 0, 2, 1, 1 }, { '*', 0, 3, 1, 1 },
    { '7', 1, 0, 1, 1 }, { '8', 1, 1, 1, 1 }, { '9', 1, 2, 1, 1 }, { '/', 1, 3, 1, 1 },
    { '4', 2, 0, 1, 1 }, { '5', 2, 1, 1, 1 }, { '6', 2, 2, 1, 1 }, { '-', 2, 3, 1, 1 },
    { '1', 3, 0, 1, 1 }, { '2', 3, 1, 1, 1 }, { '3', 3, 2, 1, 1 }, { '+', 3, 3, 1, 2 },
    { '0', 4, 0, 2, 1 }, { '.', 4, 2, 1, 1 },
};
enum { NKEYS = sizeof keys / sizeof keys[0] };

static struct {
    gaddr window;
    calc_state calc;
    int flashed;          /* the key shown pressed by the keyboard, -1 none */
    uint32_t flash_ticks;
} cs;

static qrect key_rect(int i)
{
    const calc_keydef *k = &keys[i];
    int top = Y0 + k->row * GY, left = X0 + k->col * GX;
    return (qrect){ (int16_t)top, (int16_t)left, (int16_t)(top + (k->h - 1) * GY + KH),
                    (int16_t)(left + (k->w - 1) * GX + KW) };
}

static void draw_key(int i, bool down)
{
    qrect r = key_rect(i);
    qrect shadow = { (int16_t)(r.top + 1), (int16_t)(r.left + 1), (int16_t)(r.bottom + 1), (int16_t)(r.right + 1) };
    qrect clear = { r.top, r.left, (int16_t)(r.bottom + 2), (int16_t)(r.right + 2) };
    tb_EraseRect(da_rect(clear));
    if (!down)
        tb_PaintRoundRect(da_rect(shadow), 6, 6);
    qrect face = down ? shadow : r;
    tb_EraseRoundRect(da_rect(face), 6, 6);
    tb_FrameRoundRect(da_rect(face), 6, 6);
    char label[2] = { keys[i].label, 0 };
    da_font(0, 12, 0); /* Chicago 12 */
    int w = da_text_width(label);
    int h = (face.left + face.right - w) / 2, v = (face.top + face.bottom) / 2 + 4;
    da_draw_text(h, v, label);
    if (down) {
        qrect in = { (int16_t)(face.top + 1), (int16_t)(face.left + 1), (int16_t)(face.bottom - 1),
                     (int16_t)(face.right - 1) };
        tb_InvertRoundRect(da_rect(in), 4, 4);
    }
}

static void draw_display(void)
{
    qrect r = display_rect;
    tb_EraseRect(da_rect(r));
    tb_FrameRect(da_rect(r));
    qrect in = { (int16_t)(r.top + 2), (int16_t)(r.left + 2), (int16_t)(r.bottom - 2), (int16_t)(r.right - 2) };
    tb_FrameRect(da_rect(in));
    char t[40];
    calc_display(&cs.calc, t, sizeof t);
    da_font(0, 12, 0);
    int w = da_text_width(t);
    da_draw_text(in.right - 4 - w, in.bottom - 5, t);
}

static void draw_all(void)
{
    for (int i = 0; i < NKEYS; i++)
        draw_key(i, i == cs.flashed);
    draw_display();
}

static int key_at(int h, int v)
{
    for (int i = 0; i < NKEYS; i++) {
        qrect r = key_rect(i);
        if (v >= r.top && v < r.bottom + 1 && h >= r.left && h < r.right + 1)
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
    qrect b = { 60, 40, 60 + WIN_H, 40 + WIN_W };
    cs.window = da_new_window(b, "Calculator", 4 /* noGrowDocProc */, true, true);
    if (!cs.window)
        return false;
    tb_ShowWindow(cs.window);
    tb_SelectWindow(cs.window);
    return true;
}

static void calc_close(void)
{
    da_dispose_window(cs.window);
    cs.window = 0;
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

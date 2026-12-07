/*
 * Key Caps: the keyboard drawn with what each key types in the font
 * chosen from its Font menu, through the keyboard layout in use (the
 * Script Manager's 'KCHR').  Holding Shift, Option, Control or Caps Lock
 * shows what the keys type with them; with Option, the dead keys are
 * outlined, and after one is typed the keys it combines with show what
 * they become.  Keys typed, or clicked, go into the line of text above
 * the keyboard, which Copy takes and Clear empties.  The keyboard is the
 * Apple Extended Keyboard's: function keys, the main block, the editing
 * keys and arrows, and the keypad.
 */
#include <stdio.h>
#include <string.h>

#include "deskacc_internal.h"

static const char *const icon[32] = {
    "                                ",
    "                                ",
    "                                ",
    "                                ",
    "                                ",
    "                                ",
    "  ############################  ",
    "  #                          #  ",
    "  # ## ## ## ## ## ## ## ## ##  ",
    "  # ## ## ## ## ## ## ## ## ##  ",
    "  #                          #  ",
    "  # ### ## ## ## ## ## ## ####  ",
    "  # ### ## ## ## ## ## ## ####  ",
    "  #                          #  ",
    "  # #### ## ## ## ## ## ## ###  ",
    "  # #### ## ## ## ## ## ## ###  ",
    "  #                          #  ",
    "  # ##### ## ## ## ## ## #####  ",
    "  # ##### ## ## ## ## ## #####  ",
    "  #                          #  ",
    "  # ### ### ########## ### ###  ",
    "  # ### ### ########## ### ###  ",
    "  #                          #  ",
    "  ############################  ",
    "                                ",
    "                                ",
    "                                ",
    "                                ",
    "                                ",
    "                                ",
    "                                ",
    "                                ",
};

/* The keys: virtual key code and rectangle, System 7.5's Key Caps's
 * Apple Extended Keyboard as measured, the keys 21 square on a pitch of
 * 20, their outlines shared. */
typedef struct {
    uint8_t code;
    qrect r;
} kc_key;

static const kc_key keyboard[] = {
    { 0x35, { 50, 10, 71, 31 } }, { 0x7A, { 50, 50, 71, 71 } }, { 0x78, { 50, 70, 71, 91 } },
    { 0x63, { 50, 90, 71, 111 } }, { 0x76, { 50, 110, 71, 131 } }, { 0x60, { 50, 140, 71, 161 } },
    { 0x61, { 50, 160, 71, 181 } }, { 0x62, { 50, 180, 71, 201 } }, { 0x64, { 50, 200, 71, 221 } },
    { 0x65, { 50, 230, 71, 251 } }, { 0x6D, { 50, 250, 71, 271 } }, { 0x67, { 50, 270, 71, 291 } },
    { 0x6F, { 50, 290, 71, 311 } }, { 0x69, { 50, 320, 71, 341 } }, { 0x6B, { 50, 340, 71, 361 } },
    { 0x71, { 50, 360, 71, 381 } }, { 0x32, { 90, 10, 111, 31 } }, { 0x12, { 90, 30, 111, 51 } },
    { 0x13, { 90, 50, 111, 71 } }, { 0x14, { 90, 70, 111, 91 } }, { 0x15, { 90, 90, 111, 111 } },
    { 0x17, { 90, 110, 111, 131 } }, { 0x16, { 90, 130, 111, 151 } }, { 0x1A, { 90, 150, 111, 171 } },
    { 0x1C, { 90, 170, 111, 191 } }, { 0x19, { 90, 190, 111, 211 } }, { 0x1D, { 90, 210, 111, 231 } },
    { 0x1B, { 90, 230, 111, 251 } }, { 0x18, { 90, 250, 111, 271 } }, { 0x1E, { 110, 260, 131, 281 } },
    { 0x21, { 110, 240, 131, 261 } }, { 0x23, { 110, 220, 131, 241 } }, { 0x1F, { 110, 200, 131, 221 } },
    { 0x22, { 110, 180, 131, 201 } }, { 0x20, { 110, 160, 131, 181 } }, { 0x10, { 110, 140, 131, 161 } },
    { 0x11, { 110, 120, 131, 141 } }, { 0x0F, { 110, 100, 131, 121 } }, { 0x0E, { 110, 80, 131, 101 } },
    { 0x0D, { 110, 60, 131, 81 } }, { 0x0C, { 110, 40, 131, 61 } }, { 0x00, { 130, 45, 151, 66 } },
    { 0x01, { 130, 65, 151, 86 } }, { 0x02, { 130, 85, 151, 106 } }, { 0x03, { 130, 105, 151, 126 } },
    { 0x05, { 130, 125, 151, 146 } }, { 0x04, { 130, 145, 151, 166 } }, { 0x26, { 130, 165, 151, 186 } },
    { 0x28, { 130, 185, 151, 206 } }, { 0x25, { 130, 205, 151, 226 } }, { 0x29, { 130, 225, 151, 246 } },
    { 0x27, { 130, 245, 151, 266 } }, { 0x2C, { 150, 235, 171, 256 } }, { 0x2F, { 150, 215, 171, 236 } },
    { 0x2B, { 150, 195, 171, 216 } }, { 0x2E, { 150, 175, 171, 196 } }, { 0x2D, { 150, 155, 171, 176 } },
    { 0x0B, { 150, 135, 171, 156 } }, { 0x09, { 150, 115, 171, 136 } }, { 0x08, { 150, 95, 171, 116 } },
    { 0x07, { 150, 75, 171, 96 } }, { 0x06, { 150, 55, 171, 76 } }, { 0x72, { 90, 320, 111, 341 } },
    { 0x73, { 90, 340, 111, 361 } }, { 0x74, { 90, 360, 111, 381 } }, { 0x79, { 110, 360, 131, 381 } },
    { 0x77, { 110, 340, 131, 361 } }, { 0x75, { 110, 320, 131, 341 } }, { 0x7E, { 150, 340, 171, 361 } },
    { 0x7B, { 170, 320, 191, 341 } }, { 0x7D, { 170, 340, 191, 361 } }, { 0x7C, { 170, 360, 191, 381 } },
    { 0x41, { 170, 430, 191, 451 } }, { 0x55, { 150, 430, 171, 451 } }, { 0x54, { 150, 410, 171, 431 } },
    { 0x53, { 150, 390, 171, 411 } }, { 0x56, { 130, 390, 151, 411 } }, { 0x57, { 130, 410, 151, 431 } },
    { 0x58, { 130, 430, 151, 451 } }, { 0x45, { 130, 450, 151, 471 } }, { 0x4E, { 110, 450, 131, 471 } },
    { 0x5C, { 110, 430, 131, 451 } }, { 0x5B, { 110, 410, 131, 431 } }, { 0x59, { 110, 390, 131, 411 } },
    { 0x47, { 90, 390, 111, 411 } }, { 0x51, { 90, 410, 111, 431 } }, { 0x4B, { 90, 430, 111, 451 } },
    { 0x43, { 90, 450, 111, 471 } }, { 0x3A, { 170, 40, 191, 66 } }, { 0x3D, { 170, 255, 191, 281 } },
    { 0x30, { 110, 10, 131, 41 } }, { 0x2A, { 110, 280, 131, 311 } }, { 0x3E, { 170, 280, 191, 311 } },
    { 0x37, { 170, 225, 191, 256 } }, { 0x37, { 170, 65, 191, 96 } }, { 0x3B, { 170, 10, 191, 41 } },
    { 0x39, { 130, 10, 151, 46 } }, { 0x33, { 90, 270, 111, 311 } }, { 0x52, { 170, 390, 191, 431 } },
    { 0x38, { 150, 10, 171, 56 } }, { 0x24, { 130, 265, 151, 311 } }, { 0x3C, { 150, 255, 171, 311 } },
    { 0x31, { 170, 95, 191, 226 } }, { 0x4C, { 150, 450, 191, 471 } },
};
enum { NKEYS = sizeof keyboard / sizeof keyboard[0] };

/* The window 480 by 200, the line typed into across the top. */
enum { WIN_W = 480, WIN_H = 200 };
static const qrect text_rect = { 8, 38, 40, 447 };
enum { MENU_ID = -15800 };
/* The modifier keys, shown down while held: Shift, Caps Lock, Option, Control, Command. */
static const struct {
    uint8_t code;
    uint16_t mod;
} mod_keys[] = { { 0x38, 0x0200 }, { 0x3C, 0x0200 }, { 0x39, 0x0400 }, { 0x3A, 0x0800 }, { 0x3D, 0x0800 },
                 { 0x3B, 0x1000 }, { 0x3E, 0x1000 }, { 0x37, 0x0100 } };

static struct {
    gaddr window;
    int16_t font;
    uint16_t mods;          /* the modifiers shown */
    uint32_t dead;          /* a dead key's state, waiting */
    int down;               /* the key shown pressed, -1 none */
    uint32_t down_ticks;
    char text[256];         /* the line typed (MacRoman) */
    int len;
} kc;

static qrect key_rect(int i) { return keyboard[i].r; }

static gaddr layout(void) { return (gaddr)tb_GetScriptManagerVariable(38 /* smKCHRCache */); }

/* What a key types with the modifiers shown, and whether it is a dead key
 * (with nothing waiting) or one the waiting dead key combines with. */
static uint8_t key_char(int i, bool *dead, bool *combines)
{
    gaddr state = da_long();
    wr32(state, kc.dead);
    uint16_t code = (uint16_t)(((kc.mods >> 8) & 0xFF) << 8 | keyboard[i].code);
    uint32_t r = tb_KeyTranslate(layout(), code, state);
    *dead = !kc.dead && rd32(state) != 0;
    *combines = kc.dead && !(r >> 16) && (r & 0xFF);
    if (*dead) {
        /* shown as the accent it waits with */
        gaddr s2 = da_long();
        wr32(s2, rd32(state));
        uint32_t alone = tb_KeyTranslate(layout(), 0x31 /* space */, s2);
        return (uint8_t)(alone >> 16 ? alone >> 16 : alone);
    }
    return (uint8_t)r;
}

static bool mod_held(int i)
{
    for (unsigned m = 0; m < sizeof mod_keys / sizeof mod_keys[0]; m++)
        if (mod_keys[m].code == keyboard[i].code && (kc.mods & mod_keys[m].mod))
            return true;
    return false;
}

static void grey(uint16_t g) { da_rgb_fore(g, g, g); }

/* A key raised as 7.5's are: inside its outline two pixels lit (light grey)
 * at the top and left and shaded (dark grey) at the bottom and right,
 * meeting in white on the diagonals, a white line inside the lit edges and
 * a grey face.  Down, the light and shade change places. */
static void draw_bevel(qrect r, bool down)
{
    int w = r.right - r.left - 2, h = r.bottom - r.top - 2;
    uint16_t lit = down ? 0x8888 : 0xDDDD, shade = down ? 0xDDDD : 0x8888;
    gaddr rgb = da_block(6);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int rx = w - 1 - x, by = h - 1 - y;
            uint16_t g;
            if (x < 2 && y < 2)
                g = x == y ? 0xEEEE : lit;
            else if (x < 2 && by < 2)
                g = x == by ? 0xEEEE : x > by ? shade : lit;
            else if (y < 2)
                g = rx == y + 1 ? 0xEEEE : rx <= y ? shade : lit;
            else if (rx < 2 || by < 2)
                g = shade;
            else if (x < 2)
                g = lit;
            else if (rx == 2 && by == 2)
                g = shade;
            else if ((y == 2 && rx > 2) || (x == 2 && by > 1))
                g = 0xEEEE;
            else
                g = 0xCCCC;
            wr16(rgb, g), wr16(rgb + 2, g), wr16(rgb + 4, g);
            tb_SetCPixel((int16_t)(r.left + 1 + x), (int16_t)(r.top + 1 + y), rgb);
        }
}

static void draw_key(int i)
{
    qrect r = key_rect(i);
    bool down = i == kc.down || mod_held(i);
    grey(0);
    tb_PaintRect(da_rect(r));
    draw_bevel(r, down);
    bool dead, combines;
    uint8_t ch = key_char(i, &dead, &combines);
    qrect in = { (int16_t)(r.top + 1), (int16_t)(r.left + 1), (int16_t)(r.bottom - 1), (int16_t)(r.right - 1) };
    if (ch >= 0x20 && ch != 0x7F && !(keyboard[i].code == 0x31 && ch == ' ')) {
        da_font(kc.font, 12, 0);
        char s[2] = { (char)ch, 0 };
        int w = da_text_width(s);
        da_draw_text((in.left + in.right - w) / 2, in.bottom - 5, s);
    }
    if (dead || combines) { /* outlined */
        qrect o = { (int16_t)(in.top + 2), (int16_t)(in.left + 2), (int16_t)(in.bottom - 2), (int16_t)(in.right - 2) };
        tb_FrameRect(da_rect(o));
    }
}

static void draw_keys(void)
{
    for (int i = 0; i < NKEYS; i++)
        draw_key(i);
}

static void draw_text_line(void)
{
    qrect r = text_rect;
    grey(0);
    tb_EraseRect(da_rect(r));
    tb_PenSize(2, 2); /* a 2-pixel frame, as 7.5's */
    tb_FrameRect(da_rect(r));
    tb_PenNormal();
    da_font(kc.font, 12, 0);
    /* the end of the line, as much as fits */
    int from = 0;
    char s[260];
    for (;;) {
        snprintf(s, sizeof s, "%.*s", kc.len - from, kc.text + from);
        if (from >= kc.len || da_text_width(s) <= r.right - r.left - 8)
            break;
        from++;
    }
    da_draw_text(r.left + 4, r.top + 20, s);
}

/* The body: grey, with a darker dot in every four, the rows offset by
 * two. */
static void draw_body(void)
{
    static const uint8_t dots[8] = { 0x88, 0x22, 0x88, 0x22, 0x88, 0x22, 0x88, 0x22 };
    static const uint16_t colours[2][3] = { { 0x8888, 0x8888, 0x8888 }, { 0x7777, 0x7777, 0x7777 } };
    gaddr pp = da_two_colour_pattern(dots, colours);
    if (pp) {
        tb_FillCRect(da_rect((qrect){ 0, 0, WIN_H, WIN_W }), pp);
        tb_DisposePixPat(pp);
    }
}

static void draw_all(void)
{
    draw_body();
    draw_text_line();
    draw_keys();
}

static void type_char(uint32_t r)
{
    uint8_t chars[2] = { (uint8_t)(r >> 16), (uint8_t)r };
    for (int k = 0; k < 2; k++) {
        uint8_t ch = chars[k];
        if (!ch)
            continue;
        if (ch == 8) { /* Delete */
            if (kc.len)
                kc.len--;
        } else if (ch >= 0x20 && ch != 0x7F) {
            if (kc.len >= (int)sizeof kc.text - 1) {
                memmove(kc.text, kc.text + 1, (size_t)--kc.len);
            }
            kc.text[kc.len++] = (char)ch;
        }
    }
    draw_text_line();
}

static int key_index(uint8_t code)
{
    for (int i = 0; i < NKEYS; i++)
        if (keyboard[i].code == code)
            return i;
    return -1;
}

static void show_down(int i)
{
    int was = kc.down;
    kc.down = i;
    kc.down_ticks = rd32(LM_Ticks);
    if (was >= 0 && was != i)
        draw_key(was);
    if (i >= 0)
        draw_key(i);
}

/* A key typed (from the keyboard or a click): what it gives through the
 * layout, a dead key waiting or what it combines into. */
static void press(uint8_t code, uint16_t mods)
{
    gaddr state = da_long();
    uint32_t was = kc.dead;
    wr32(state, kc.dead);
    uint32_t r = tb_KeyTranslate(layout(), (uint16_t)(((mods >> 8) & 0xFF) << 8 | code), state);
    kc.dead = rd32(state);
    type_char(r);
    show_down(key_index(code));
    if ((was != 0) != (kc.dead != 0))
        draw_keys(); /* the dead key's combinations shown, or no longer */
}

static void set_mods(uint16_t mods)
{
    mods &= 0x1F00;
    if (mods == kc.mods)
        return;
    kc.mods = mods;
    draw_keys();
}

static void click(gaddr evt)
{
    uint32_t where = da_local_where(evt);
    int h = pt_h(where), v = pt_v(where);
    int16_t mods = (int16_t)rd16(evt + EventRecord_modifiers_off);
    for (int i = 0; i < NKEYS; i++) {
        qrect r = key_rect(i);
        if (v >= r.top && v < r.bottom && h >= r.left && h < r.right) {
            set_mods((uint16_t)mods);
            press(keyboard[i].code, (uint16_t)mods);
            return;
        }
    }
}

static void kc_event(gaddr evt)
{
    switch ((int16_t)rd16(evt + EventRecord_what_off)) {
    case da_mouseDown: click(evt); break;
    case da_keyDown:
    case da_autoKey: {
        uint32_t msg = rd32(evt + EventRecord_message_off);
        uint16_t mods = rd16(evt + EventRecord_modifiers_off);
        set_mods(mods);
        press((uint8_t)((msg >> 8) & 0x7F), mods);
        break;
    }
    case da_updateEvt:
        tb_BeginUpdate(kc.window);
        draw_all();
        tb_EndUpdate(kc.window);
        break;
    default: break;
    }
}

static void kc_run(void)
{
    tb_SetPort(kc.window);
    set_mods(ev_modifiers());
    if (kc.down >= 0 && rd32(LM_Ticks) - kc.down_ticks >= 8)
        show_down(-1);
}

static void check_font(void)
{
    gaddr m = da_menu();
    if (!m)
        return;
    int n = tb_CountMItems(m);
    gaddr name = da_pstr(""), num = da_long();
    for (int i = 1; i <= n; i++) {
        tb_GetMenuItemText(m, (int16_t)i, name);
        tb_GetFNum(name, num);
        tb_CheckItem(m, (int16_t)i, (int16_t)rd16(num) == kc.font);
    }
}

static void kc_menu(int item)
{
    gaddr m = da_menu();
    gaddr name = da_pstr(""), num = da_long();
    tb_GetMenuItemText(m, (int16_t)item, name);
    tb_GetFNum(name, num);
    kc.font = (int16_t)rd16(num);
    check_font();
    tb_SetPort(kc.window);
    tb_InvalRect(da_rect((qrect){ 0, 0, WIN_H, WIN_W }));
}

static void kc_edit(int cmd)
{
    if (cmd == da_accCopy || cmd == da_accCut) {
        tb_ZeroScrap();
        gaddr p = da_block((uint32_t)kc.len + 1);
        gput(p, kc.text, (uint32_t)kc.len);
        tb_PutScrap(kc.len, (int32_t)fourcc("TEXT"), p);
    }
    if (cmd == da_accCut || cmd == da_accClear) {
        kc.len = 0;
        draw_text_line();
    }
}

static bool kc_open(void)
{
    memset(&kc, 0, sizeof kc);
    kc.down = -1;
    kc.font = 0; /* the system font, as it began */
    qrect b = { 60, 45, 60 + WIN_H, 45 + WIN_W }; /* where 7.5's first opens */
    kc.window = da_new_window(b, "Key Caps", 4 /* noGrowDocProc */, true, true);
    if (!kc.window)
        return false;
    gaddr m = tb_NewMenu(MENU_ID, da_pstr("Font"));
    if (m) {
        tb_AppendResMenu(m, (int32_t)fourcc("FONT"));
        da_set_menu(m);
        check_font();
    }
    tb_ShowWindow(kc.window);
    tb_SelectWindow(kc.window);
    return true;
}

static void kc_close(void)
{
    da_dispose_window(kc.window);
    kc.window = 0;
}

const da_class da_keycaps = {
    .name = "Key Caps",
    .creator = 0x62624B43u, /* 'bbKC' */
    .emask = (1 << da_mouseDown) | (1 << da_keyDown) | (1 << da_autoKey) | (1 << da_updateEvt) | (1 << da_activateEvt),
    .delay = 2,
    .menu_id = MENU_ID,
    .icon = icon,
    .open = kc_open,
    .close = kc_close,
    .event = kc_event,
    .run = kc_run,
    .edit = kc_edit,
    .menu = kc_menu,
};

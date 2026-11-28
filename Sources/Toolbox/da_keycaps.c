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

/* The keys: virtual key code, place in quarter keys across, row (0 the
 * function keys), width in quarters, height in rows. */
typedef struct {
    uint8_t code;
    uint8_t x, row, w, h;
} kc_key;

static const kc_key keyboard[] = {
    /* function keys */
    { 0x35, 0, 0, 4, 1 }, { 0x7A, 8, 0, 4, 1 }, { 0x78, 12, 0, 4, 1 }, { 0x63, 16, 0, 4, 1 }, { 0x76, 20, 0, 4, 1 },
    { 0x60, 26, 0, 4, 1 }, { 0x61, 30, 0, 4, 1 }, { 0x62, 34, 0, 4, 1 }, { 0x64, 38, 0, 4, 1 },
    { 0x65, 44, 0, 4, 1 }, { 0x6D, 48, 0, 4, 1 }, { 0x67, 52, 0, 4, 1 }, { 0x6F, 56, 0, 4, 1 },
    { 0x69, 62, 0, 4, 1 }, { 0x6B, 66, 0, 4, 1 }, { 0x71, 70, 0, 4, 1 },
    /* the main block */
    { 0x32, 0, 1, 4, 1 }, { 0x12, 4, 1, 4, 1 }, { 0x13, 8, 1, 4, 1 }, { 0x14, 12, 1, 4, 1 }, { 0x15, 16, 1, 4, 1 },
    { 0x17, 20, 1, 4, 1 }, { 0x16, 24, 1, 4, 1 }, { 0x1A, 28, 1, 4, 1 }, { 0x1C, 32, 1, 4, 1 }, { 0x19, 36, 1, 4, 1 },
    { 0x1D, 40, 1, 4, 1 }, { 0x1B, 44, 1, 4, 1 }, { 0x18, 48, 1, 4, 1 }, { 0x33, 52, 1, 8, 1 },
    { 0x30, 0, 2, 6, 1 }, { 0x0C, 6, 2, 4, 1 }, { 0x0D, 10, 2, 4, 1 }, { 0x0E, 14, 2, 4, 1 }, { 0x0F, 18, 2, 4, 1 },
    { 0x11, 22, 2, 4, 1 }, { 0x10, 26, 2, 4, 1 }, { 0x20, 30, 2, 4, 1 }, { 0x22, 34, 2, 4, 1 }, { 0x1F, 38, 2, 4, 1 },
    { 0x23, 42, 2, 4, 1 }, { 0x21, 46, 2, 4, 1 }, { 0x1E, 50, 2, 4, 1 }, { 0x2A, 54, 2, 6, 1 },
    { 0x39, 0, 3, 7, 1 }, { 0x00, 7, 3, 4, 1 }, { 0x01, 11, 3, 4, 1 }, { 0x02, 15, 3, 4, 1 }, { 0x03, 19, 3, 4, 1 },
    { 0x05, 23, 3, 4, 1 }, { 0x04, 27, 3, 4, 1 }, { 0x26, 31, 3, 4, 1 }, { 0x28, 35, 3, 4, 1 }, { 0x25, 39, 3, 4, 1 },
    { 0x29, 43, 3, 4, 1 }, { 0x27, 47, 3, 4, 1 }, { 0x24, 51, 3, 9, 1 },
    { 0x38, 0, 4, 9, 1 }, { 0x06, 9, 4, 4, 1 }, { 0x07, 13, 4, 4, 1 }, { 0x08, 17, 4, 4, 1 }, { 0x09, 21, 4, 4, 1 },
    { 0x0B, 25, 4, 4, 1 }, { 0x2D, 29, 4, 4, 1 }, { 0x2E, 33, 4, 4, 1 }, { 0x2B, 37, 4, 4, 1 }, { 0x2F, 41, 4, 4, 1 },
    { 0x2C, 45, 4, 4, 1 }, { 0x3C, 49, 4, 11, 1 },
    { 0x3B, 0, 5, 6, 1 }, { 0x3A, 6, 5, 5, 1 }, { 0x37, 11, 5, 6, 1 }, { 0x31, 17, 5, 26, 1 }, { 0x37, 43, 5, 6, 1 },
    { 0x3D, 49, 5, 5, 1 }, { 0x3E, 54, 5, 6, 1 },
    /* the editing keys and arrows */
    { 0x72, 62, 1, 4, 1 }, { 0x73, 66, 1, 4, 1 }, { 0x74, 70, 1, 4, 1 },
    { 0x75, 62, 2, 4, 1 }, { 0x77, 66, 2, 4, 1 }, { 0x79, 70, 2, 4, 1 },
    { 0x7E, 66, 4, 4, 1 }, { 0x7B, 62, 5, 4, 1 }, { 0x7D, 66, 5, 4, 1 }, { 0x7C, 70, 5, 4, 1 },
    /* the keypad */
    { 0x47, 76, 1, 4, 1 }, { 0x51, 80, 1, 4, 1 }, { 0x4B, 84, 1, 4, 1 }, { 0x43, 88, 1, 4, 1 },
    { 0x59, 76, 2, 4, 1 }, { 0x5B, 80, 2, 4, 1 }, { 0x5C, 84, 2, 4, 1 }, { 0x4E, 88, 2, 4, 1 },
    { 0x56, 76, 3, 4, 1 }, { 0x57, 80, 3, 4, 1 }, { 0x58, 84, 3, 4, 1 }, { 0x45, 88, 3, 4, 1 },
    { 0x53, 76, 4, 4, 1 }, { 0x54, 80, 4, 4, 1 }, { 0x55, 84, 4, 4, 1 }, { 0x4C, 88, 4, 4, 2 },
    { 0x52, 76, 5, 8, 1 }, { 0x41, 84, 5, 4, 1 },
};
enum { NKEYS = sizeof keyboard / sizeof keyboard[0] };

enum { Q = 5, KH = 20, LEFT = 10, TEXT_TOP = 8, TEXT_H = 22, KB_TOP = 40, WIN_W = 92 * Q + 2 * LEFT, WIN_H = KB_TOP + 6 * KH + 6 + 10 };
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

static qrect key_rect(int i)
{
    const kc_key *k = &keyboard[i];
    int top = KB_TOP + k->row * KH + (k->row > 0 ? 6 : 0);
    int left = LEFT + k->x * Q;
    return (qrect){ (int16_t)top, (int16_t)left, (int16_t)(top + k->h * KH - 1), (int16_t)(left + k->w * Q - 1) };
}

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

static void draw_key(int i)
{
    qrect r = key_rect(i);
    tb_EraseRect(da_rect(r));
    tb_FrameRect(da_rect(r));
    bool dead, combines;
    uint8_t ch = key_char(i, &dead, &combines);
    if (ch >= 0x20 && ch != 0x7F && !(keyboard[i].code == 0x31 && ch == ' ')) {
        da_font(kc.font, 12, 0);
        char s[2] = { (char)ch, 0 };
        int w = da_text_width(s);
        da_draw_text((r.left + r.right - w) / 2, r.bottom - 5, s);
    }
    if (dead || combines) { /* outlined */
        qrect in = { (int16_t)(r.top + 1), (int16_t)(r.left + 1), (int16_t)(r.bottom - 1), (int16_t)(r.right - 1) };
        tb_FrameRect(da_rect(in));
    }
    if (i == kc.down || mod_held(i)) {
        qrect in = { (int16_t)(r.top + 1), (int16_t)(r.left + 1), (int16_t)(r.bottom - 1), (int16_t)(r.right - 1) };
        tb_InvertRect(da_rect(in));
    }
}

static void draw_keys(void)
{
    for (int i = 0; i < NKEYS; i++)
        draw_key(i);
}

static void draw_text_line(void)
{
    qrect r = { TEXT_TOP, LEFT, TEXT_TOP + TEXT_H, WIN_W - LEFT };
    tb_EraseRect(da_rect(r));
    tb_FrameRect(da_rect(r));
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
    da_draw_text(r.left + 4, r.bottom - 6, s);
}

static void draw_all(void)
{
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
        if (v >= r.top && v <= r.bottom && h >= r.left && h <= r.right) {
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
    qrect b = { 220, 40, 220 + WIN_H, 40 + WIN_W };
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

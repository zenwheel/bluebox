/* OS Utilities, trap table access and other small routines. */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "hw68k.h"
#include "m68k.h"
#include "machine.h"
#include "tb_internal.h"
#include "trap.h"

/* ---- Time ---- */

/* Seconds between 1904-01-01 and 1970-01-01. */
#define MAC_EPOCH_OFFSET 2082844800u

static int64_t clock_set; /* SetDateTime's change to the host's clock */

/* The date by the host's clock, moved as SetDateTime and --date moved it. */
static uint32_t host_now(void)
{
    time_t t = time(NULL);
    struct tm lt;
    localtime_r(&t, &lt);
    /* Mac time is local time. */
    return (uint32_t)((int64_t)t + lt.tm_gmtoff + MAC_EPOCH_OFFSET + clock_set);
}

/* The date: the host's with a host attached; headless, Time's, which
 * follows the instructions (machine_clock_date).  A headless run reading
 * the host's read a later second the slower the host ran it, and two runs
 * of a game seeding its random numbers from the date went differently
 * (Firefall). */
uint32_t mac_now(void)
{
    uint32_t secs = machine_wall_clock() ? 0 : machine_clock_date();
    return secs ? secs : host_now();
}

/* Now as the host's time() counts it (seconds since 1970, UTC), for the
 * rest of what the program sees of the date: the host's on the wall clock
 * (a host attached, or --realtime); headless, the machine's (mac_now), as
 * for GetDateTime. */
int64_t machine_unix_now(void)
{
    if (machine_wall_clock())
        return (int64_t)time(NULL);
    time_t t = (time_t)((int64_t)mac_now() - MAC_EPOCH_OFFSET); /* local */
    struct tm lt;
    localtime_r(&t, &lt);
    return (int64_t)t - lt.tm_gmtoff;
}

/* Random numbers for what the Toolbox makes up itself (the Moose's
 * remarks, UUIDs, a QuickTime movie's random operand): seeded from the
 * host's clock with a host attached; headless, from the machine's date and
 * clock, so that a run makes the same ones each time, and a snapshot
 * carries where the sequence was. */
static uint64_t random_state;

uint32_t machine_random(void)
{
    if (!random_state) {
        if (machine_wall_clock()) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            random_state = (uint64_t)ts.tv_sec * 1000003u ^ (uint64_t)ts.tv_nsec << 20;
        } else {
            random_state = (uint64_t)mac_now() << 32 ^ machine_time_ns();
        }
        random_state |= 1;
    }
    random_state ^= random_state << 13;
    random_state ^= random_state >> 7;
    random_state ^= random_state << 17;
    return (uint32_t)(random_state >> 16);
}

/* A resumed program whose date does not catch up (reattach.c): the
 * clock as it was when it hibernated, the seconds away taken off. */
void osutil_clock_back(int64_t secs) { clock_set -= secs; }

/* The clock back to the host's, for a process that boots more than one
 * machine (the tests): SetDateTime in one must not date the next one's files
 * and boot time.  (--date comes before the boot, so a boot cannot do this.) */
void machine_reset_clock(void) { clock_set = 0; }

/* --date, before machine_boot: the clock starts at that moment (a time
 * since 1970, as the host's), not at the host's date, so that a run that
 * reads the date (or seeds its random numbers from it) repeats exactly. */
void machine_set_date(int64_t unix_secs)
{
    time_t t = (time_t)unix_secs;
    struct tm lt;
    localtime_r(&t, &lt);
    clock_set += unix_secs + lt.tm_gmtoff + MAC_EPOCH_OFFSET - (int64_t)host_now();
}

/* SetDateTime: the clock set, for the session (the host's stays). */
int16_t tb_SetDateTime(uint32_t secs)
{
    clock_set += (int64_t)secs - (int64_t)host_now();
    machine_set_time(secs);
    return noErr;
}

/* SetTime: SetDateTime from a date. */
void tb_SetTime(gaddr d)
{
    uint32_t secs = 0;
    if (d) {
        tb_DateToSeconds(d, &secs);
        tb_SetDateTime(secs);
    }
}

uint32_t tb_TickCount(void)
{
    idle_poll();
    machine_tick_polled();
    sound_pump();
    return rd32(LM_Ticks);
}

int16_t tb_ReadDateTime(gaddr secs)
{
    wr32(secs, mac_now());
    return noErr;
}

void tb_GetDateTime(gaddr p) { wr32(p, mac_now()); }

void tb_Delay(int32_t n, uint32_t *ftp)
{
    if (dialog_probing()) /* a dialog's filter tried out (dialogs.c): no time passes */
        n = 0;
    else if (n > 0)
        wmhold_dialog_end(); /* a dialog held off the screen is to be seen meanwhile */
    if (n > 0 && machine_wall_clock()) {
        /* On the wall clock (a host attached, or --realtime), really
         * wait, as a Mac did, with interrupt-time work (sound refills,
         * Time Manager and VBL tasks) going on in 5 ms slices.  Skipping
         * the clock ahead instead would leave it ahead of the host's:
         * tasks paced by it then catch up all at once, and the sound they
         * queue plays seconds late (Apeiron's). */
        machine_advance_ticks();
        uint32_t until = rd32(LM_Ticks) + (uint32_t)n;
        while ((int32_t)(rd32(LM_Ticks) - until) < 0 && !g_cpu->halted) {
            if (drain_wanted()) {
                drain_abandon(); /* at the program's level: Delay again after resuming */
                break;
            }
            machine_sleep_ns(5000000);
            machine_advance_ticks();
            sound_pump();
            time_pump();
        }
    } else if (n > 0) {
        /* Headless, the clock follows instructions: it skips ahead rather
         * than spin. */
        machine_skip_time((uint64_t)n * 1000000000u / 60);
    }
    machine_advance_ticks();
    *ftp = rd32(LM_Ticks);
}

void tb_SysBeep(int16_t i)
{
    if (!dialog_probing()) /* a dialog's filter tried out with keys it may not take */
        sound_beep();
}

/* ---- Environment ---- */

/* Parameter RAM: the low-memory copy (SysParam) is the only one there is,
 * always valid, so InitUtil has nothing to set up and WriteParam nothing
 * to write through to. */
int16_t tb_InitUtil(void) { return noErr; }
int16_t tb_WriteParam(void) { return noErr; }

/* SysEnvirons as the machine presented answers it (hw68k.c's profile).  The
 * record's version is the one asked for, up to the 2 this System knows; the
 * record is the same in every version (Inside Macintosh V describes version
 * 1 with the AppleTalk driver's version and the System Folder's volume, and
 * later versions only know more machines), so every field is filled: Anthem
 * asks for version 1 and opens its files on sysVRefNum.  A newer version
 * than 2 is answered as version 2 with envVersTooBig; version 0 or less is
 * envBadVers. */
int16_t tb_SysEnvirons(int16_t vers, gaddr p)
{
    if (vers < 1)
        return -5501; /* envBadVers */
    const hw_profile *m = hw_machine();
    int v = vers > 2 ? 2 : vers;
    SysEnvRec_set_environsVersion(p, (int16_t)v);
    SysEnvRec_set_machineType(p, (int16_t)machine_env_type());
    SysEnvRec_set_systemVersion(p, (int16_t)rd16(LM_SysVersion));
    /* Numbered as Gestalt's: env68000 1, env68010 2, env68020 3, env68030 4,
     * env68040 5. */
    int model = machine_cpu_model();
    SysEnvRec_set_processor(p, (int16_t)(model == 68000 ? 1 : (model - 68000) / 10 + 1));
    SysEnvRec_set_hasFPU(p, gestalt_value(fourcc("fpu "), 0) != 0);
    SysEnvRec_set_hasColorQD(p, m->color_qd);
    SysEnvRec_set_keyBoardType(p, (int16_t)m->env_keyboard);
    SysEnvRec_set_atDrvrVersNum(p, 0);
    SysEnvRec_set_sysVRefNum(p, fm_system_vref());
    return vers > 2 ? -5502 : noErr; /* envVersTooBig */
}

/* In 24-bit mode the top byte is flags, and goes. */
gaddr tb_StripAddress(gaddr p) { return g_mem_24bit && !rd8(LM_MMU32Bit) ? p & 0x00FFFFFFu : p; }

/* SwapMMUMode: a machine started in 24-bit mode switches between 24- and
 * 32-bit addressing as asked (D0's low byte: 0 false32b, 1 true32b) and
 * answers the mode it was in.  Started in 32-bit mode it stays there, as
 * the 32-bit System had it. */
void tb_SwapMMUMode(uint32_t *bp)
{
    uint8_t was = rd8(LM_MMU32Bit);
    /* Not a 68000's 24 lines, or a compact Mac's bus, whatever its CPU. */
    if (g_mem_24bit && g_cpu && g_cpu->model != 68000 && g_mem_layout != MEM_LAYOUT_COMPACT) {
        bool to32 = (*bp & 0xFF) != 0;
        wr8(LM_MMU32Bit, to32);
        g_cpu->addr_mask = to32 ? 0xFFFFFFFFu : 0x00FFFFFFu;
    }
    /* The old mode alone, the rest of D0 cleared: Prince of Persia 2 counts
     * a loop in D0's low word after the call and tests the whole of it. */
    *bp = was;
}

/* Translate24To32 ($A091, D0 in and out): in 24-bit mode an address's
 * own 24 bits name the same memory with 32-bit addressing (the screen and
 * the ROM are inside the 16 MB); in 32-bit mode it is already one. */
uint32_t tb_Translate24To32(uint32_t addr24) { return g_mem_24bit ? addr24 & 0x00FFFFFFu : addr24; }
/* HWPriv: the caches.  0 SwapInstructionCache and 2 SwapDataCache turn a
 * cache on or off (A0) and answer whether it was on (A0); 1
 * FlushInstructionCache and 9 FlushCodeCacheRange (A0 address, A1 count)
 * empty the 68020's or 68030's instruction cache (all of it, or the
 * range) and drop what was translated from the range; 3 FlushDataCache
 * and the external cache's 4 to 6 have nothing to do, a data cache here
 * never being stale. */
void tb_HWPriv(int32_t d0, int32_t a0)
{
    cpu68k *c = g_cpu;
    int model = c->model;
    uint32_t icache = model >= 68040 ? 0x8000u : model >= 68020 ? 0x1u : 0;
    uint32_t dcache = model >= 68040 ? 0x80000000u : model == 68030 ? 0x100u : 0;
    switch (d0 & 0xFFFF) {
    case 0:
    case 2: {
        uint32_t bit = (d0 & 0xFFFF) == 0 ? icache : dcache;
        c->a[0] = (c->cacr & bit) != 0;
        if (bit)
            c->cacr = a0 & 0xFF ? c->cacr | bit : c->cacr & ~bit;
        if (bit == icache)
            cpu_icache_flush(c, 0, 0);
        break;
    }
    case 1: cpu_icache_flush(c, 0, 0); break;
    case 9:
        cpu_icache_flush(c, (uint32_t)a0, c->a[1] ? c->a[1] : 1);
        if (g_code_map && c->a[1])
            mem_code_range((gaddr)a0, c->a[1]);
        break;
    default: break;
    }
    c->d[0] = 0;
}

/* FlushCodeCache ($A0BD): the whole instruction cache. */
void tb_FlushCodeCache(void) { cpu_icache_flush(g_cpu, 0, 0); }

/* Debugger and DebugStr are in debugger.c. */

/* ---- Trap table access ---- */

static uint32_t table_slot(uint16_t n, bool newTraps, bool tool)
{
    if (!newTraps && (n & 0xF000) == 0xA000) {
        tool = (n & 0x0800) != 0; /* a whole trap word says which table */
    } else if (!newTraps) {
        n &= 0x1FF;
        tool = n > 0x4F && n != 0x54 && n != 0x57;
    }
    return tool ? TB_TRAP_TABLE + (n & 0x3FFu) * 4 : OS_TRAP_TABLE + (n & 0xFFu) * 4;
}

gaddr tb_GetTrapAddress(uint16_t n, bool newTraps, bool tool)
{
    uint32_t slot = table_slot(n, newTraps, tool);
    gaddr a = trap_visible_address(rd32(slot));
    /* Mixed Mode was a Power Mac's alone: a 68k Mac had no _MixedModeDispatch,
     * and fat programs take it for a sign to load their PowerPC code
     * (ultraSECURE's Administrator, its 'Ptch' fragments through the Code
     * Fragment Manager), which a Power Mac's 68k code has here. */
    if (slot == TB_TRAP_TABLE + 0x2FEu * 4 && native_index_for(a) >= 0 && gestalt_value(fourcc("sysa"), 1) != 2)
        a = trap_unimplemented_address();
    LOGF(LOG_TRAPS, "GetTrapAddress(%04X%s) = %08X\n", n, newTraps ? (tool ? ", tool" : ", OS") : "", a);
    return a;
}

void tb_SetTrapAddress(gaddr addr, uint16_t n, bool newTraps, bool tool)
{
    LOGF(LOG_TRAPS, "SetTrapAddress(%04X) = %08X\n", n, addr);
    wr32(table_slot(n, newTraps, tool), addr);
}

/* ---- Desk accessories (none are installed) ---- */

int8_t tb_SystemEdit(int16_t editcmd) { return drv68k_system_edit(editcmd); } /* else the app does it */
/* A desk accessory by name: one in the Apple Menu Items folder opens as
 * the Finder would open it (applications launch). */
int16_t tb_OpenDeskAcc(gaddr acc)
{
    uint8_t name[256];
    int n = rd8(acc);
    gget(name, acc + 1, (uint32_t)n);
    if (n && name[0] == 0) { /* desk accessories' names start with a NUL */
        memmove(name, name + 1, (size_t)--n);
    }
    /* From the Finder, one of the System file's own: a run of its own. */
    if (finder_open_system_da(acc))
        return 0;
    bool found;
    int16_t rn = drv68k_open_desk_acc(acc, &found);
    if (found)
        return rn;
    drv68k_take_opened();
    if (fm_open_apple_menu_item(name, n))
        return drv68k_take_opened(); /* a desk accessory file's: its refnum */
    return 0;
}
void tb_CloseDeskAcc(int16_t rn) { drv68k_close_desk_acc(rn); }
void tb_SystemMenu(int32_t menu) { drv68k_system_menu(menu); }

/* ---- String comparison (register-based OS traps) ---- */

/* MacRoman upper case without diacriticals (for comparisons that ignore
 * marks) and with them. */
static uint8_t upper_mac(uint8_t c)
{
    if (c >= 'a' && c <= 'z')
        return (uint8_t)(c - 32);
    switch (c) {
    case 0x8A: return 0x80; case 0x8C: return 0x81; case 0x8D: return 0x82; case 0x8E: return 0x83;
    case 0x96: return 0x84; case 0x9A: return 0x85; case 0x9F: return 0x86; case 0x88: return 0xCB;
    case 0x8B: return 0xCC; case 0x9B: return 0xCD; case 0xBE: return 0xAE; case 0xBF: return 0xAF;
    case 0xCF: return 0xCE; case 0xD8: return 0xD9;
    default: return c;
    }
}

uint8_t mac_upper(uint8_t c) { return upper_mac(c); }

static uint8_t strip_mark(uint8_t c)
{
    static const char plain[] = "AACENOUaaaaaaceeeeiiiinooooouuuu";
    if (c >= 0x80 && c <= 0x9F)
        return (uint8_t)plain[c - 0x80];
    switch (c) {
    case 0xCB: case 0xCC: return 'A';
    case 0xCD: case 0xAF: return 'O';
    case 0xD8: return 'y';
    case 0xD9: return 'Y';
    default: return c;
    }
}

static int cmp_char(uint8_t a, uint8_t b, bool case_sens, bool ignore_marks)
{
    if (ignore_marks) {
        a = strip_mark(a);
        b = strip_mark(b);
    }
    if (!case_sens) {
        a = upper_mac(a);
        b = upper_mac(b);
    }
    return (int)a - (int)b;
}

/* CmpString (EqualString): A0, A1 the strings, D0 = len1 << 16 | len2.
 * Trap bits: $0200 ignore diacriticals, $0400 case sensitive.  D0 = 0 if
 * equal, else 1. */
void raw_CmpString(cpu68k *c, uint16_t tw)
{
    uint32_t a = c->a[0], b = c->a[1];
    int la = (int)(c->d[0] >> 16), lb = (int)(c->d[0] & 0xFFFF);
    bool case_sens = (tw & 0x0400) != 0, marks = (tw & 0x0200) != 0;
    int r = la != lb;
    for (int i = 0; !r && i < la; i++)
        r = cmp_char(rd8(a + (uint32_t)i), rd8(b + (uint32_t)i), case_sens, marks) != 0;
    c->d[0] = (uint32_t)r;
}

/* RelString: like CmpString, returning -1, 0 or 1 in D0. */
void raw_RelString(cpu68k *c, uint16_t tw)
{
    uint32_t a = c->a[0], b = c->a[1];
    int la = (int)(c->d[0] >> 16), lb = (int)(c->d[0] & 0xFFFF);
    bool case_sens = (tw & 0x0400) != 0, marks = (tw & 0x0200) != 0;
    int n = la < lb ? la : lb, r = 0;
    for (int i = 0; !r && i < n; i++)
        r = cmp_char(rd8(a + (uint32_t)i), rd8(b + (uint32_t)i), case_sens, marks);
    if (!r)
        r = la - lb;
    c->d[0] = (uint32_t)(r < 0 ? -1 : r > 0 ? 1 : 0);
}

/* StripDiacritics(text, len, script): the marks taken off, in place. */
void tb_StripDiacritics(gaddr textp, int16_t len, int16_t script) { intl_convert_text(textp, len, false, true); }

/* UprString: A0 the text, D0 its length; bit $0200 also strips marks. */
void raw_UprString(cpu68k *c, uint16_t tw)
{
    uint32_t a = c->a[0];
    int n = (int)(c->d[0] & 0xFFFF);
    for (int i = 0; i < n; i++) {
        uint8_t ch = rd8(a + (uint32_t)i);
        if (tw & 0x0200)
            ch = strip_mark(ch);
        wr8(a + (uint32_t)i, upper_mac(ch));
    }
}

/* A character's comparison key: upper case unless case matters, without its
 * diacritical mark when marks don't. */
int mac_char_key(uint8_t c, bool case_sens, bool ignore_marks)
{
    if (ignore_marks)
        c = strip_mark(c);
    if (!case_sens)
        c = upper_mac(c);
    return c;
}

/* LowerText (A056) and its variants: A0 the text, D0.W its length; trap bit
 * $0200 strips diacritical marks and $0400 makes upper case (StripText
 * only strips).  The script's 'itl2' tables (intl.c). */
void raw_LowerText(cpu68k *c, uint16_t tw)
{
    intl_convert_text(c->a[0], (int32_t)(c->d[0] & 0xFFFF), (tw & 0x0400) != 0, (tw & 0x0200) != 0);
    c->d[0] = 0;
}

/* LowercaseText, UppercaseText, StripDiacritics and UppercaseStripDiacritics:
 * one ScriptUtil entry, the selector $400 for upper case and $800 for
 * stripping marks (Roman script rules for every script). */
void tb_TextUtilFunctions(gaddr textp, int16_t len, int16_t script, int16_t selector)
{
    intl_convert_text(textp, len, (selector & 0x0400) != 0, (selector & 0x0800) != 0);
}

/* Extended parameter RAM: 256 bytes, kept for the session.  A0 the buffer,
 * D0 = count << 16 | first address. */
static uint8_t xpram[256];

void xpram_set(int at, uint8_t v) { xpram[at & 0xFF] = v; }

/* $7C, a word: the alert sound's 'snd ' ID, which the Sound control
 * panel reads and writes; it is the alert sound SimpleSound keeps. */
enum { XP_ALERT = 0x7C };
static bool covers_alert(uint32_t at, uint32_t n) { return at <= XP_ALERT + 1 && at + n > XP_ALERT; }

void raw_ReadXPRam(cpu68k *c, uint16_t tw)
{
    uint32_t n = c->d[0] >> 16, at = c->d[0] & 0xFFFF;
    if (covers_alert(at, n)) {
        int16_t id = simplesound_alert_id();
        xpram[XP_ALERT] = (uint8_t)(id >> 8);
        xpram[XP_ALERT + 1] = (uint8_t)id;
    }
    for (uint32_t i = 0; i < n; i++)
        wr8(c->a[0] + i, xpram[(at + i) & 0xFF]);
    c->d[0] = 0;
}

void raw_WriteXPRam(cpu68k *c, uint16_t tw)
{
    uint32_t n = c->d[0] >> 16, at = c->d[0] & 0xFFFF;
    for (uint32_t i = 0; i < n; i++)
        xpram[(at + i) & 0xFF] = rd8(c->a[0] + i);
    c->d[0] = 0;
    if (covers_alert(at, n))
        simplesound_choose_id((int16_t)(xpram[XP_ALERT] << 8 | xpram[XP_ALERT + 1]));
}

/* SysError: on a real Mac, the bomb box. */
void tb_SysError(int16_t code)
{
    wr16(LM_DSErrCode, (uint16_t)code);
    cpu_halt(g_cpu, "SysError %d", code);
}

/* The trap takes its code in D0 (the Pascal glue's MOVE.W (SP)+,D0 pops
 * it first), and SysBreak's codes enter the debugger. */
void raw_SysError(cpu68k *c, uint16_t tw)
{
    (void)tw;
    int16_t code = (int16_t)c->d[0];
    if (debugger_sys_break(c, code) || c->halted)
        return;
    tb_SysError(code);
}

void tb_InitAllPacks(void) {}
void tb_InitPack(int16_t id) {}

/* ---- KeyTranslate ----
 * keycode: the virtual key in bits 0-6, key up in bit 7, modifiers in the
 * high byte.  The result's low byte is the character. */

static const char key_plain[128] = {
    'a', 's', 'd', 'f', 'h', 'g', 'z', 'x', 'c', 'v', 0,   'b', 'q', 'w', 'e', 'r',  /* 0x00 */
    'y', 't', '1', '2', '3', '4', '6', '5', '=', '9', '7', '-', '8', '0', ']', 'o',  /* 0x10 */
    'u', '[', 'i', 'p', 13,  'l', 'j', '\'', 'k', ';', '\\', ',', '/', 'n', 'm', '.', /* 0x20 */
    9,   ' ', '`', 8,   0,   27,  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,    /* 0x30 */
    0,   '.', 29,  '*', 0,   '+', 28,  27,  31,  0,   0,   '/', 3,   30,  '-', 0,    /* 0x40 */
    0,   '=', '0', '1', '2', '3', '4', '5', '6', '7', 0,   '8', '9', 0,   0,   0,    /* 0x50 */
    16,  16,  16,  16,  16,  16,  0,   16,  0,   16,  0,   16,  0,   16,  0,   16,   /* 0x60: F keys */
    0,   16,  5,   1,   11,  127, 16,  4,   16,  12,  16,  28,  29,  31,  30,  0,    /* 0x70 */
};

static char shifted(char ch)
{
    static const char from[] = "1234567890-=[]\\;',./`", to[] = "!@#$%^&*()_+{}|:\"<>?~";
    if (ch >= 'a' && ch <= 'z')
        return (char)(ch - 32);
    const char *p = strchr(from, ch);
    return p && ch ? to[p - from] : ch;
}

/* Without a layout: the U.S. one's plain, Shift, Caps Lock and Control. */
static uint32_t key_translate_us(uint16_t keycode)
{
    char ch = key_plain[keycode & 0x7F];
    uint16_t mods = keycode & 0xFF00;
    bool letter = ch >= 'a' && ch <= 'z';
    if ((mods & 0x0200) || ((mods & 0x0400) && letter)) /* shift; caps lock for letters */
        ch = shifted(ch);
    if ((mods & 0x1000) && letter) /* control */
        ch = (char)(ch & 0x1F);
    return (uint8_t)ch;
}

/* With a 'KCHR': its version, the modifiers' table numbers (256 bytes),
 * the tables (128 bytes each), then the dead keys: each its table and key
 * code, its completers (count, then pairs of the character that follows
 * and what the two become) and the no-match pair (0, the accent alone).
 * A dead key leaves *state at its record (1 up) and gives nothing; the
 * key after it gives what the pair says, or the accent and itself (the
 * accent in the high word). */
static gaddr dead_key(gaddr kchr, int ntables, int table, int key, int index)
{
    gaddr p = kchr + 260 + (uint32_t)ntables * 128;
    int count = (int16_t)rd16(p);
    p += 2;
    for (int i = 0; i < count && i < 256; i++) {
        int n = (int16_t)rd16(p + 2);
        if (n < 0 || n > 512)
            return 0;
        if (index ? i + 1 == index : rd8(p) == table && rd8(p + 1) == key)
            return p;
        p += 4 + 2 * (uint32_t)n + 2;
    }
    return 0;
}

uint32_t tb_KeyTranslate(gaddr kchr, uint16_t keycode, gaddr state)
{
    if (!kchr) {
        if (state)
            wr32(state, 0);
        return key_translate_us(keycode);
    }
    int ntables = (int16_t)rd16(kchr + 258);
    int table = rd8(kchr + 2 + (keycode >> 8));
    int key = keycode & 0x7F;
    bool up = keycode & 0x80;
    if (ntables < 1 || ntables > 64 || table >= ntables)
        return key_translate_us(keycode);
    uint8_t ch = rd8(kchr + 260 + (uint32_t)table * 128 + (uint32_t)key);
    uint32_t pending = state ? rd32(state) : 0;
    /* the key with a dead key's record waiting */
    if (pending && !up) {
        wr32(state, 0);
        gaddr rec = dead_key(kchr, ntables, 0, 0, (int)pending);
        if (rec) {
            int n = (int16_t)rd16(rec + 2);
            for (int i = 0; i < n; i++)
                if (rd8(rec + 4 + 2 * (uint32_t)i) == ch)
                    return rd8(rec + 5 + 2 * (uint32_t)i);
            uint8_t alone = rd8(rec + 4 + 2 * (uint32_t)n + 1);
            /* a dead key twice, or one after another: the first alone */
            if (dead_key(kchr, ntables, table, key, 0)) {
                uint32_t r = alone;
                return r;
            }
            return (uint32_t)alone << 16 | ch;
        }
    }
    gaddr rec = dead_key(kchr, ntables, table, key, 0);
    if (rec) {
        if (up)
            return 0;
        /* its number among the records, 1 up */
        gaddr p = kchr + 260 + (uint32_t)ntables * 128 + 2;
        uint32_t i = 1;
        while (p < rec) {
            p += 4 + 2 * (uint32_t)(int16_t)rd16(p + 2) + 2;
            i++;
        }
        if (state)
            wr32(state, i);
        else
            return rd8(rec + 4 + 2 * (uint32_t)(int16_t)rd16(rec + 2) + 1); /* no state: the accent */
        return 0;
    }
    return ch;
}

/* Key1Trans and Key2Trans (low-memory vectors, called by JSR): the key
 * code in D2.W and the modifier flags' high byte in D1, the character
 * returned in D0. */
void key_trans_native(cpu68k *c, uint16_t tw)
{
    uint16_t keycode = (uint16_t)(((c->d[1] & 0xFF) << 8) | (c->d[2] & 0x7F));
    c->d[0] = tb_KeyTranslate(0, keycode, 0) & 0xFF;
}

/* DrvrInstall (A03D): A0 the driver, D0 its refnum.  A0 returns the
 * entry's handle, as the ROM leaves it: programs installing their own
 * drivers fill in the entry through it (SPAM puts its driver's handle in
 * dCtlDriver with MOVEA.L (A0),A4 and wrote over a master pointer). */
void raw_DrvrInstall(cpu68k *c, uint16_t tw)
{
    int16_t refnum = (int16_t)c->d[0];
    int16_t r = driver_install(c->a[0], refnum);
    c->d[0] = (uint32_t)(int32_t)r;
    gaddr h = r == noErr ? rd32(rd32(LM_UTableBase) + 4 * (uint32_t)(-1 - refnum)) : 0;
    if (h)
        c->a[0] = h;
}

/* The Cursor Device Manager: there are no cursor devices but the ones a
 * program makes (CursorDeviceNewDevice), which keep what is set in them
 * and move nothing.  args are the call's arguments, left to right. */
enum {
    cd_next = 0, cd_devID = 16, cd_resolution = 20, cd_devClass = 24, cd_cntButtons = 25, cd_buttons = 27,
    cd_buttonOp = 28, cd_buttonData = 68, cd_doubleClickTime = 100, cd_acceleration = 104, cd_size = 138,
};
static gaddr cursor_devices;

void cursor_devices_reset(void) { cursor_devices = 0; }

int16_t cursor_device(uint16_t sel, const uint32_t *args)
{
    gaddr dev = args[0];
    switch (sel) {
    case 0x0B: { /* CursorDeviceNextDevice(*ourDevice): the one after, the first after nil */
        gaddr at = dev ? rd32(dev) : 0;
        wr32(dev, at ? rd32(at + cd_next) : cursor_devices);
        return noErr;
    }
    case 0x0C: { /* CursorDeviceNewDevice(*ourDevice): a mouse of one button */
        gaddr d = tb_NewPtr(cd_size, true, true);
        if (!d)
            return memFullErr;
        wr32(d + cd_devID, fourcc("mous"));
        wr32(d + cd_resolution, 100u << 16);
        wr8(d + cd_devClass, 1); /* mouse */
        wr8(d + cd_cntButtons, 1);
        wr32(d + cd_doubleClickTime, rd32(LM_DoubleTime));
        wr32(d + cd_acceleration, 1u << 16);
        wr32(d + cd_next, cursor_devices);
        cursor_devices = d;
        wr32(dev, d);
        return noErr;
    }
    default:
        break;
    }
    if (!dev)
        return paramErr;
    switch (sel) {
    case 0x03: /* CursorDeviceButtons(dev, buttons) */
        wr8(dev + cd_buttons, (uint8_t)args[1]);
        break;
    case 0x04: /* CursorDeviceButtonDown */
        wr8(dev + cd_buttons, (uint8_t)(rd8(dev + cd_buttons) | 1));
        break;
    case 0x05: /* CursorDeviceButtonUp */
        wr8(dev + cd_buttons, (uint8_t)(rd8(dev + cd_buttons) & ~1));
        break;
    case 0x06: /* CursorDeviceButtonOp(dev, button, opcode, data) */
        if (args[1] >= 8)
            return paramErr;
        wr8(dev + cd_buttonOp + args[1], (uint8_t)args[2]);
        wr32(dev + cd_buttonData + 4 * args[1], args[3]);
        break;
    case 0x07: /* CursorDeviceSetButtons(dev, count) */
        wr8(dev + cd_cntButtons, (uint8_t)args[1]);
        break;
    case 0x08: /* CursorDeviceSetAcceleration(dev, acceleration) */
        wr32(dev + cd_acceleration, args[1]);
        break;
    case 0x09: /* CursorDeviceDoubleTime(dev, ticks) */
        wr32(dev + cd_doubleClickTime, args[1]);
        break;
    case 0x0A: /* CursorDeviceUnitsPerInch(dev, resolution) */
        wr32(dev + cd_resolution, args[1]);
        break;
    case 0x0D: /* CursorDeviceDisposeDevice */
        if (cursor_devices == dev)
            cursor_devices = rd32(dev + cd_next);
        for (gaddr at = cursor_devices; at; at = rd32(at + cd_next))
            if (rd32(at + cd_next) == dev)
                wr32(at + cd_next, rd32(dev + cd_next));
        tb_DisposePtr(dev);
        break;
    default: /* Move, MoveTo, Flush: the cursor is the host's */
        break;
    }
    return noErr;
}

/* CursorDeviceDispatch (AADB): the selector in D0, Pascal arguments. */
void raw_CursorDeviceDispatch(cpu68k *c, uint16_t tw)
{
    /* Each call's arguments, left to right: 4 a long or pointer, 2 a word. */
    static const char *const args[14] = { "444", "444", "4", "42", "4", "4", "4224", "42", "44", "44", "44", "4", "4", "4" };
    uint16_t sel = (uint16_t)c->d[0];
    const char *a = sel < 14 ? args[sel] : "4";
    uint32_t n = 0, v[4] = { 0 };
    for (const char *p = a; *p; p++)
        n += (uint32_t)(*p - '0');
    uint32_t ret = cpu_pop32(c);
    gaddr at = c->a[7] + n;
    for (int i = 0; a[i]; i++) {
        at -= (gaddr)(a[i] - '0');
        v[i] = a[i] == '4' ? rd32(at) : (uint32_t)(int32_t)(int16_t)rd16(at);
    }
    int16_t err = cursor_device(sel, v);
    c->a[7] += n;
    wr16(c->a[7], (uint16_t)err);
    cpu_push32(c, ret);
}

/* MemoryDispatch (A05C), virtual memory's calls, selector in D0: with all
 * memory real and resident, holding and locking (HoldMemory, UnholdMemory,
 * LockMemory, UnlockMemory, LockMemoryContiguous) have nothing to do, as
 * on a Mac with virtual memory off. */
void raw_MemoryDispatch(cpu68k *c, uint16_t tw)
{
    uint32_t a0 = c->a[0];
    c->d[0] = (uint32_t)(int32_t)memory_dispatch((uint16_t)c->d[0], c->a[0], c->a[1], &a0);
    c->a[0] = a0;
}

/* Operating System queues: a header of qFlags (word), qHead and qTail; each
 * element begins with its link to the next. */
enum { qErr = -1 };

void tb_Enqueue(gaddr e, gaddr h)
{
    if (!e || !h)
        return;
    wr32(e, 0);
    gaddr tail = rd32(h + 6);
    if (!rd32(h + 2) || !tail)
        wr32(h + 2, e);
    else
        wr32(tail, e);
    wr32(h + 6, e);
}

int16_t tb_Dequeue(gaddr e, gaddr h)
{
    if (!e || !h)
        return qErr;
    gaddr prev = 0;
    for (gaddr q = rd32(h + 2); q; prev = q, q = rd32(q)) {
        if (q != e)
            continue;
        gaddr next = rd32(q);
        if (prev)
            wr32(prev, next);
        else
            wr32(h + 2, next);
        if (rd32(h + 6) == q)
            wr32(h + 6, prev);
        return noErr;
    }
    return qErr;
}

/* ---- ADB Manager ----
 * Two devices, as on a desktop Mac: an extended keyboard at address 2 and
 * a mouse at address 3.  Input comes through the Event Manager; each device
 * also has a service routine of its own, which does nothing, so a program
 * that installs one in front of it (SetADBInfo) can pass the data on as it
 * should.  The mouse's movement goes to the installed routine as ADB's
 * auto-polling delivered it, register 0 at interrupt time (Apeiron steers
 * by it), and ADBOp answers Talk commands with the devices' registers. */

static const struct { int8_t type, addr, handler; } adb_devices[] = { { 2, 2, 2 }, { 1, 3, 1 } };
enum { adb_count = 2 };
static gaddr adb_service[adb_count], adb_data[adb_count];
static gaddr adb_own_service; /* the devices' own routine: it does nothing */
static gaddr adb_buffer;      /* a register's bytes for a service routine */
static bool adb_last_button;

static int adb_index(int addr)
{
    for (int k = 0; k < adb_count; k++)
        if (adb_devices[k].addr == (addr & 0xF))
            return k;
    return -1;
}

/* The keyboard driver's data area, as the Mac's ADB keyboard driver kept
 * it: the 'KMAP' it maps raw codes with (0), the keys down (4, 16 bytes),
 * the 'KCHR' it translates with (20), the dead-key state (24) and the
 * keyboard's type (28).  Programs with keyboards of their own put their
 * 'KCHR' at 20 (APL.run and the APL runtimes do, through GetADBInfo's
 * dbDataAreaAddr; with none there they wrote it into the vectors).  Made
 * when first asked for, in the system heap. */
enum { KBD_KMAP = 0, KBD_KEYS = 4, KBD_KCHR = 20, KBD_DEAD = 24, KBD_TYPE = 28, KBD_SIZE = 32 };

static gaddr adb_keyboard_data(void)
{
    gaddr d = mm_new_ptr_in(rd32(LM_SysZone), KBD_SIZE, true);
    if (!d)
        return 0;
    int16_t saved = tb_CurResFile(), err = (int16_t)rd16(LM_ResErr);
    tb_UseResFile((int16_t)rd16(LM_SysMap));
    gaddr kmap = tb_Get1Resource((int32_t)fourcc("KMAP"), (int16_t)rd8(LM_KbdType));
    if (!kmap)
        kmap = tb_Get1Resource((int32_t)fourcc("KMAP"), 0);
    tb_UseResFile(saved);
    wr16(LM_ResErr, (uint16_t)err);
    if (kmap && rd32(kmap)) {
        tb_HNoPurge(kmap);
        tb_HLock(kmap);
        wr32(d + KBD_KMAP, rd32(kmap));
    }
    wr32(d + KBD_KCHR, (uint32_t)tb_GetScriptManagerVariable(38)); /* smKCHRCache */
    wr8(d + KBD_TYPE, rd8(LM_KbdType));
    return d;
}

static void adb_fill(gaddr adbp, int k)
{
    if (!adbp)
        return;
    if (adb_devices[k].type == 2 && !adb_data[k] && adb_service[k] == adb_own_service)
        adb_data[k] = adb_keyboard_data();
    wr8(adbp, (uint8_t)adb_devices[k].type);
    wr8(adbp + 1, (uint8_t)adb_devices[k].addr);
    wr32(adbp + 2, adb_service[k]);
    wr32(adbp + 6, adb_data[k]);
}

int16_t tb_CountADBs(void) { return adb_count; }

/* The index'th device (from 1): its ADB address, or an error. */
int16_t tb_GetIndADB(gaddr adbp, int16_t index)
{
    if (index < 1 || index > adb_count)
        return -1;
    adb_fill(adbp, index - 1);
    return adb_devices[index - 1].addr;
}

int16_t tb_GetADBInfo(gaddr adbp, int16_t address)
{
    int k = adb_index(address);
    if (k < 0)
        return -1;
    adb_fill(adbp, k);
    return noErr;
}

/* ADBSetInfoBlock: siServiceRtPtr, siDataAreaAddr */
int16_t tb_SetADBInfo(gaddr adbp, int16_t address)
{
    int k = adb_index(address);
    if (k < 0)
        return -1;
    adb_service[k] = adbp ? rd32(adbp) : 0;
    adb_data[k] = adbp ? rd32(adbp + 4) : 0;
    if (adb_devices[k].type == 1) { /* movement from now on */
        int dh, dv;
        ev_take_motion(&dh, &dv, 0);
        adb_last_button = tb_Button();
    }
    return noErr;
}

void tb_ADBReInit(void) {}

/* A device register's bytes, as a Pascal string, into buf. */
static void adb_talk(int k, int reg, gaddr buf)
{
    uint8_t b[2] = { 0xFF, 0xFF };
    int n = 2;
    if (reg == 3) {
        b[0] = (uint8_t)(0x60 | adb_devices[k].addr);
        b[1] = (uint8_t)adb_devices[k].handler;
    } else if (reg == 0 && adb_devices[k].type == 1) {
        /* The mouse's motion since the last packet (not the cursor's: a
         * program moving the cursor is no motion), as much as a packet
         * holds; the rest goes in the next.  Halved, as an ADB mouse
         * counted far fewer steps an inch than the host's pointer moves
         * (Apeiron steered at the pointer's rate was touchy); the odd
         * step is kept for the next packet. */
        static int odd_h, odd_v;
        int dh, dv;
        ev_take_motion(&dh, &dv, 128);
        dh += odd_h, dv += odd_v;
        odd_h = dh % 2, odd_v = dv % 2;
        dh /= 2, dv /= 2;
        bool down = tb_Button();
        adb_last_button = down;
        b[0] = (uint8_t)((down ? 0 : 0x80) | (dv & 0x7F));
        b[1] = (uint8_t)(0x80 | (dh & 0x7F));
    }
    if (!buf)
        return;
    wr8(buf, (uint8_t)n);
    gput(buf + 1, b, (uint32_t)n);
}

/* A service or completion routine, as the ADB interrupt called it: A0 the
 * buffer, A1 the routine, A2 its data area, D0 the command; registers
 * preserved. */
static void adb_call(gaddr fn, gaddr buf, gaddr data, uint8_t cmd)
{
    cpu68k *c = g_cpu;
    uint32_t d[8], a[8];
    uint16_t sr = c->sr;
    memcpy(d, c->d, sizeof d);
    memcpy(a, c->a, sizeof a);
    c->a[0] = buf;
    c->a[1] = fn;
    c->a[2] = data;
    c->d[0] = cmd;
    guest_call_regs(fn);
    memcpy(c->d, d, sizeof d);
    memcpy(c->a, a, sizeof a);
    c->sr = sr;
}

/* _ADBOp: A0 = ADBOpBlock (dataBuffPtr, opServiceRtPtr, opDataAreaPtr),
 * D0.B = command (address << 4, then Talk 3 / Listen 2 / Flush, register). */
/* A command: Talk answered with the device's register into buffer, then
 * the completion routine called. */
int16_t adb_op(gaddr buf, gaddr fn, gaddr data, uint8_t cmd)
{
    int k = adb_index(cmd >> 4), kind = (cmd >> 2) & 3, reg = cmd & 3;
    if (k >= 0 && kind == 3)
        adb_talk(k, reg, buf);
    if (fn)
        adb_call(fn, buf, data, cmd);
    return noErr;
}

static void adbop_native(cpu68k *c, uint16_t tw)
{
    (void)tw;
    gaddr pb = c->a[0];
    uint8_t cmd = (uint8_t)c->d[0];
    gaddr buf = pb ? rd32(pb) : 0, fn = pb ? rd32(pb + 4) : 0, data = pb ? rd32(pb + 8) : 0;
    c->d[0] = noErr;
    adb_op(buf, fn, data, cmd);
}

static void adb_own_native(cpu68k *c, uint16_t tw) { (void)c; (void)tw; }

/* Interrupt time: the mouse's movement to the routine a program installed. */
void adb_pump(void)
{
    if (!adb_service[1] || adb_service[1] == adb_own_service)
        return;
    bool down = tb_Button();
    if (!ev_motion_pending() && down == adb_last_button)
        return;
    if (!adb_buffer)
        adb_buffer = tb_NewPtr(8, true, true); /* system heap */
    /* Talk register 0 from address 3, packet by packet until the movement
     * is all delivered (a few a time, as the mouse reported every tick). */
    for (int i = 0; i < 8 && (ev_motion_pending() || tb_Button() != adb_last_button); i++) {
        adb_talk(1, 0, adb_buffer);
        adb_call(adb_service[1], adb_buffer, adb_data[1], 0x3C);
    }
}

void adb_install(void)
{
    adb_own_service = native_register(adb_own_native, "ADBService", 0);
    for (int k = 0; k < adb_count; k++) {
        adb_service[k] = adb_own_service;
        adb_data[k] = 0;
    }
    adb_buffer = 0;
    { int dh, dv; ev_take_motion(&dh, &dv, 0); } /* motion from now on */
    adb_last_button = false;
    wr32(OS_TRAP_TABLE + 0x7Cu * 4, native_register(adbop_native, "ADBOp", 0xA07C));
}

/*
 * The hardware a classic Mac's programs touch directly (M22).
 *
 * Programs written before the Toolbox covered everything went to the chips:
 * the VIA for timers, the vertical retrace and the sound and screen page
 * bits, the SCC for the serial ports, the IWM for the floppy.  Here those
 * are memory-mapped devices at the addresses of the machine presented (a
 * profile: the Quadra every run has been, or a Plus, SE, Classic or Mac II
 * by --machine), answered in the 68k interpreter's data accesses (mem.h's
 * g_hw_read and g_hw_write).  Everything else is plain guest memory.
 *
 *   VIA 1    6522 timers 1 and 2 on the 783,360 Hz clock, the interrupt
 *            flag and enable registers, the 60 Hz vertical retrace (CA1)
 *            and the one-second interrupt (CA2), port A's screen and sound
 *            page and volume bits, port B's sound-off, mouse button and
 *            ADB lines, the shift register with the Plus's keyboard on it;
 *            its interrupts reach a program's own handler in the Lvl1DT
 *            table or at the level 1 vector.
 *   SCC      the 8530's two channels with its register-pointer protocol,
 *            polled or with receive and transmit interrupts to Lvl2DT or
 *            the level 2 vector; channel A is the modem port and B the
 *            printer port, each on Blue Box's serial port (serial.c).
 *   IWM      the floppy chip, with the machine's internal drive on it,
 *            empty or with the disk image sony.c has, read as the GCR
 *            nibbles of its tracks at the drive's speed.
 *
 * The 68k JIT's loads and stores reach them as the interpreter's do, a
 * device read inside a translated block seeing the instruction count the
 * interpreter would (m68k_jit.c), so a machine chosen by name runs
 * translated too.
 */
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "hw68k.h"
#include "legacy.h"
#include "m68k.h"
#include "tb_internal.h"

#define LM_ASC_BASE 0x0CC0 /* ASCBase */

/* ------------------------------------------------------------------ */
/* Machine profiles */

static const hw_profile profiles[] = {
    { "quadra", "Macintosh Quadra 800", 35, 68040, true, true, 4, 4, 0x3FFF, 0xFC00, 0x077D, 0x0710,
      0, 0, 0, false, false, true, 0x50F00000u, 0x50F04000u, 0x50F04000u, 0x50F16000u, true },
    { "macii", "Macintosh II", 6, 68020, true, true, 5, 5, 0x3FFF, 0xF400, 0x0178, 0x0608,
      640, 480, 8, false, false, true, 0x50F00000u, 0x50F04000u, 0x50F04000u, 0x50F16000u, false },
    { "plus", "Macintosh Plus", 4, 68000, false, false, 3, 3, 0x7FFF, 0xC000, 0x0075, 0x0608,
      512, 342, 1, true, true, false, 0x00EFE1FEu, 0x009FFFF8u, 0x00BFFFF9u, 0x00DFE1FFu, false },
    { "se", "Macintosh SE", 5, 68000, false, false, 5, 5, 0x7FFF, 0xC400, 0x0276, 0x0608,
      512, 342, 1, true, true, true, 0x00EFE1FEu, 0x009FFFF8u, 0x00BFFFF9u, 0x00DFE1FFu, false },
    { "classic", "Macintosh Classic", 17, 68000, false, false, 5, 5, 0x7FFF, 0xE400, 0x0376, 0x0608,
      512, 342, 1, true, true, true, 0x00EFE1FEu, 0x009FFFF8u, 0x00BFFFF9u, 0x00DFE1FFu, true },
};
enum { NPROFILES = sizeof profiles / sizeof profiles[0] };

static const hw_profile *machine = &profiles[0];
static bool chosen;

const hw_profile *hw_find_profile(const char *name)
{
    for (int i = 0; i < NPROFILES; i++)
        if (!strcasecmp(profiles[i].name, name))
            return &profiles[i];
    return NULL;
}
const hw_profile *hw_profile_at(int i) { return i >= 0 && i < NPROFILES ? &profiles[i] : NULL; }
const hw_profile *hw_machine(void) { return machine; }
bool hw_machine_chosen(void) { return chosen; }

bool hw_select_machine(const char *name)
{
    const hw_profile *p = name ? hw_find_profile(name) : &profiles[0];
    if (!p)
        return false;
    machine = p;
    chosen = p != &profiles[0];
    if (p->screen_w) {
        machine_set_screen(p->screen_w, p->screen_h);
        machine_set_screen_depth(p->screen_depth);
    }
    /* Its processor, FPU and addressing (the System 6 machines ran in
     * 24-bit mode); --cpu, --fpu and --addressing may change them after. */
    machine_set_cpu(p->cpu);
    machine_set_fpu(!p->fpu ? 0 : p->cpu == 68040 ? 68040 : 68881);
    machine_set_addressing(chosen ? 24 : 0);
    return true;
}

/* ------------------------------------------------------------------ */
/* Time: the VIA's clock is the 68000's divided by ten */

#define VIA_HZ 783360u
static uint64_t via_clock_at(uint64_t ns) { return ns * 306u / 390625u; }
static uint64_t via_clock(void) { return via_clock_at(machine_time_ns()); }

/* ------------------------------------------------------------------ */
/* VIA 1 */

enum { vBufB, vBufA_hs, vDirB, vDirA, vT1C, vT1CH, vT1L, vT1LH, vT2C, vT2CH, vSR, vACR, vPCR, vIFR, vIER, vBufA };
enum { ifCA2 = 1, ifCA1 = 2, ifSR = 4, ifCB2 = 8, ifCB1 = 16, ifT2 = 32, ifT1 = 64 };

static struct {
    uint8_t orb, ora, ddrb, ddra, acr, pcr, ier, ifr, sr;
    uint16_t t1l, t2l;
    uint64_t t1_start, t2_start;
    bool t1_on, t2_on;
    uint64_t last_ns;       /* machine time of the last update */
    uint64_t vbl_count, sec_count;
    /* polling: the same registers read again and again */
    uint64_t poll_icount;
    int polls;
} via;

static const double VBL_HZ = 60.15;

static uint16_t t1_counter(uint64_t now)
{
    uint64_t e = now - via.t1_start;
    if (via.acr & 0x40)
        e %= (uint64_t)via.t1l + 2;
    return (uint16_t)(via.t1l - e);
}

static void kbd_update(uint64_t ns);

static void via_update(void)
{
    uint64_t ns = machine_time_ns(), now = via_clock_at(ns); /* one read a pump */
    /* timer 1 */
    if (via.t1_on) {
        uint64_t e = now - via.t1_start, period = (uint64_t)via.t1l + 2;
        if (e >= period) {
            via.ifr |= ifT1;
            if (via.acr & 0x40)
                via.t1_start += e / period * period; /* free-running: reloaded */
            else
                via.t1_on = false; /* one-shot: once until reloaded */
        }
    }
    if (via.t2_on && !(via.acr & 0x20)) {
        uint64_t e = now - via.t2_start;
        if (e >= (uint64_t)via.t2l + 2) {
            via.ifr |= ifT2;
            via.t2_on = false;
        }
    }
    uint64_t vbl = (uint64_t)((double)ns * VBL_HZ / 1e9), sec = ns / 1000000000u;
    if (vbl > via.vbl_count) {
        via.vbl_count = vbl;
        via.ifr |= ifCA1;
    }
    if (sec > via.sec_count) {
        via.sec_count = sec;
        via.ifr |= ifCA2;
    }
    via.last_ns = ns;
    kbd_update(ns);
}

/* A program polling the VIA in a tight loop is waiting for time to pass:
 * headless, a few polls in a row let it, as machine_tick_polled does for
 * TickCount, rather than burning wall-clock time at emulation speed. */
static void via_polled(void)
{
    if (machine_wall_clock() || !g_cpu)
        return;
    uint64_t ic = g_cpu->icount;
    via.polls = ic - via.poll_icount < 100 ? via.polls + 1 : 0;
    via.poll_icount = ic;
    if (via.polls < 8)
        return;
    via.polls = 0;
    uint64_t ns = machine_time_ns();
    /* to the next event: the retrace, the second, or a timer */
    uint64_t next = (uint64_t)((double)(via.vbl_count + 1) * 1e9 / VBL_HZ) + 1;
    uint64_t sec = (via.sec_count + 1) * 1000000000u;
    if (sec < next)
        next = sec;
    uint64_t now = via_clock();
    if (via.t1_on) {
        uint64_t due = via.t1_start + (uint64_t)via.t1l + 2;
        if (due > now) {
            uint64_t t = ns + (due - now) * 390625u / 306u + 1;
            if (t < next)
                next = t;
        }
    }
    if (via.t2_on) {
        uint64_t due = via.t2_start + (uint64_t)via.t2l + 2;
        if (due > now) {
            uint64_t t = ns + (due - now) * 390625u / 306u + 1;
            if (t < next)
                next = t;
        }
    }
    if (next > ns)
        machine_skip_time(next - ns);
    machine_advance_ticks();
}

/* ------------------------------------------------------------------ */
/* The Plus's keyboard on the VIA's shift register */

/* The Macintosh Plus keyboard (M0110A) talks to the VIA's shift register,
 * clocked by the keyboard on CB1: the Mac writes a command with the
 * register shifting out (ACR's shift mode 7), the keyboard clocks it in
 * (the SR interrupt flag set), and its answer comes back with the
 * register shifting in (mode 3), the flag set again when it is there.
 * Inquiry ($10) waits up to a quarter of a second for a key; Instant
 * ($14) answers at once; Model Number ($16) gives the model; Test ($36)
 * an ACK.  A key's transition is its code shifted left with bit 0 set,
 * bit 7 set when it goes up; a keypad key comes as $79 and then (on the
 * next Instant) its own.  The keys are the ones KeyMap holds, as the
 * events left it; a transition is a difference from what was answered
 * last.  Only programs that talk to the keyboard themselves see this:
 * Blue Box's Toolbox doesn't use it.  (The SE's and later keyboards are
 * ADB's, not modelled here.) */
enum { kbInquiry = 0x10, kbInstant = 0x14, kbModel = 0x16, kbTest = 0x36,
       kbNull = 0x7B, kbACK = 0x7D, kbKeypad = 0x79, kbModelM0110A = 0x0B };
static struct {
    uint8_t told[16];   /* the keys as last answered */
    uint8_t cmd;
    bool waiting;       /* a command sent, its answer not yet in SR */
    uint64_t due_ns;    /* when the answer comes */
    int16_t second;     /* a keypad key's code, after its $79 (-1: none) */
    bool started;
} kbd = { .second = -1 };

static bool keypad_code(int k) { return k >= 0x41 && k <= 0x5C && k != 0x48 && k != 0x4A && k != 0x50; }

/* The next transition, or kbNull. */
static uint8_t kbd_transition(void)
{
    if (kbd.second >= 0) {
        uint8_t b = (uint8_t)kbd.second;
        kbd.second = -1;
        return b;
    }
    uint8_t now[16];
    gget(now, LM_KeyMap, sizeof now);
    for (int k = 0; k < 128; k++) {
        uint8_t bit = (uint8_t)(1u << (k & 7));
        if (((now[k >> 3] ^ kbd.told[k >> 3]) & bit) == 0)
            continue;
        kbd.told[k >> 3] ^= bit;
        uint8_t t = (uint8_t)((k & 0x3F) << 1 | 1 | (now[k >> 3] & bit ? 0 : 0x80));
        if (keypad_code(k)) {
            kbd.second = t;
            return kbKeypad;
        }
        return t;
    }
    return kbNull;
}

static bool kbd_has_key(void)
{
    if (kbd.second >= 0)
        return true;
    uint8_t now[16];
    gget(now, LM_KeyMap, sizeof now);
    return memcmp(now, kbd.told, sizeof now) != 0;
}

static bool sr_shifting_out(void) { return ((via.acr >> 2) & 7) == 7; }
static bool sr_shifting_in(void) { return ((via.acr >> 2) & 7) == 3; }

/* A command written to the shift register. */
static void kbd_command(uint8_t cmd)
{
    if (machine->adb || !sr_shifting_out())
        return;
    if (!kbd.started) { /* the keys down before the first command don't count */
        gget(kbd.told, LM_KeyMap, sizeof kbd.told);
        kbd.started = true;
    }
    kbd.cmd = cmd;
    kbd.waiting = true;
    uint64_t now = machine_time_ns();
    /* clocked out in a millisecond or so; the answer a little after */
    kbd.due_ns = now + 2000000u;
    if (cmd == kbInquiry && !kbd_has_key())
        kbd.due_ns = now + 250000000u;
    via.ifr |= ifSR; /* the eight bits gone */
}

/* The keyboard's answer, once due, with the register shifting in. */
static void kbd_update(uint64_t ns)
{
    if (!kbd.waiting || machine->adb || !sr_shifting_in())
        return;
    if (kbd.cmd == kbInquiry && ns < kbd.due_ns && kbd_has_key())
        kbd.due_ns = ns; /* a key pressed while it waited: at once */
    if (ns < kbd.due_ns)
        return;
    uint8_t r;
    switch (kbd.cmd) {
    case kbInquiry:
    case kbInstant: r = kbd_transition(); break;
    case kbModel: r = kbModelM0110A; break;
    case kbTest: r = kbACK; break;
    default: r = kbNull; break;
    }
    via.sr = r;
    via.ifr |= ifSR;
    kbd.waiting = false;
}

/* ------------------------------------------------------------------ */
/* ADB on the VIA's shift register (the SE, Classic and Mac II) */

/* From the SE on, the keyboard and mouse are on the Apple Desktop Bus,
 * reached through a transceiver on the VIA: its state is ST0 and ST1 (port
 * B bits 4 and 5, outputs), it clocks the shift register on CB1, and it
 * pulls /ADB.INT (port B bit 3) low to say something.  The states: 0
 * starts a command (the byte the Mac shifts out is the command: SendReset,
 * Flush, Listen or Talk to a device's register), 1 and 2 move a data byte
 * each in turn (shifted out for Listen, in for Talk), 3 is idle.  A Talk
 * whose device doesn't answer, or whose data is all given, gives $FF with
 * /ADB.INT low; in the idle state /ADB.INT low is a service request: a
 * device has data.  Each byte moved sets the SR interrupt flag.  On the
 * bus: an extended keyboard at address 2 (handler 2) and a mouse at 3
 * (handler 1), with registers 0 (key transitions, the mouse's motion and
 * button), 2 (the keyboard's modifiers) and 3 (address, service request
 * enable, handler), as the ROM's ADB Manager and a program of its own
 * drove them.  Their data is the keys KeyMap holds and the mouse's own
 * motion (the host's, not the cursor's), each told once.  Blue Box's own
 * ADB Manager (osutil.c) doesn't come this way. */
enum { ADB_KBD, ADB_MOUSE, ADB_NDEV };
static struct {
    int state;              /* ST1:ST0 as last written */
    uint8_t cmd;
    bool cmd_pending;       /* a byte shifted out while idle, the command when state 0 comes */
    bool cmd_taken;         /* this state 0's command is in: a byte more is data */
    uint8_t reply[8];       /* a Talk's data */
    int nreply, at;         /* its length; the next byte to give */
    uint8_t listen[8];      /* a Listen's data */
    int nlisten;
    bool interrupt;         /* /ADB.INT low */
    struct { uint8_t addr, handler; bool srq; } dev[ADB_NDEV];
    uint8_t keys_told[16];  /* the keyboard's keys as last told */
    int32_t mouse_h, mouse_v; /* the mouse's motion as last told */
    bool mouse_down;
    bool started;
} adb;

static void adb_reset_devices(void)
{
    adb.dev[ADB_KBD].addr = 2;
    adb.dev[ADB_KBD].handler = 2;
    adb.dev[ADB_MOUSE].addr = 3;
    adb.dev[ADB_MOUSE].handler = 1;
    for (int i = 0; i < ADB_NDEV; i++)
        adb.dev[i].srq = true;
}

static void adb_start(void)
{
    if (adb.started)
        return;
    adb.started = true;
    adb.state = 3;
    adb_reset_devices();
    gget(adb.keys_told, LM_KeyMap, sizeof adb.keys_told);
    ev_mouse_raw(&adb.mouse_h, &adb.mouse_v, &adb.mouse_down, false);
}

/* Register 0's data, if the device has any (told: taken as said). */
static int adb_reg0(int d, uint8_t out[2], bool take)
{
    if (d == ADB_KBD) {
        uint8_t now[16], told[16];
        gget(now, LM_KeyMap, sizeof now);
        memcpy(told, adb.keys_told, sizeof told);
        int n = 0;
        for (int k = 0; k < 128 && n < 2; k++) {
            uint8_t bit = (uint8_t)(1u << (k & 7));
            if (((now[k >> 3] ^ told[k >> 3]) & bit) == 0)
                continue;
            told[k >> 3] ^= bit;
            out[n++] = (uint8_t)(k | (now[k >> 3] & bit ? 0 : 0x80));
        }
        if (!n)
            return 0;
        if (n == 1)
            out[1] = 0xFF;
        if (take)
            memcpy(adb.keys_told, told, sizeof told);
        return 2;
    }
    int32_t h, v;
    bool down;
    ev_mouse_raw(&h, &v, &down, false);
    int32_t dh = h - adb.mouse_h, dv = v - adb.mouse_v;
    if (!dh && !dv && down == adb.mouse_down)
        return 0;
    dh = dh < -64 ? -64 : dh > 63 ? 63 : dh;
    dv = dv < -64 ? -64 : dv > 63 ? 63 : dv;
    out[0] = (uint8_t)((down ? 0 : 0x80) | (dv & 0x7F));
    out[1] = (uint8_t)(0x80 | (dh & 0x7F));
    if (take) {
        adb.mouse_h += dh;
        adb.mouse_v += dv;
        adb.mouse_down = down;
    }
    return 2;
}

static int adb_device_at(int addr)
{
    for (int i = 0; i < ADB_NDEV; i++)
        if (adb.dev[i].addr == addr)
            return i;
    return -1;
}

/* Whether a device with its service requests enabled has data. */
static bool adb_service_request(void)
{
    uint8_t b[2];
    for (int i = 0; i < ADB_NDEV; i++)
        if (adb.dev[i].srq && adb_reg0(i, b, false))
            return true;
    return false;
}

/* A command shifted out: a Talk's answer made ready. */
static void adb_command(uint8_t cmd)
{
    adb.cmd = cmd;
    adb.nreply = adb.at = adb.nlisten = 0;
    int d = adb_device_at(cmd >> 4), reg = cmd & 3;
    switch ((cmd >> 2) & 3) {
    case 0:
        if ((cmd & 0x0F) == 0) { /* SendReset: every device as it started */
            adb_reset_devices();
            gget(adb.keys_told, LM_KeyMap, sizeof adb.keys_told);
        } else if (d == ADB_KBD && (cmd & 0x0F) == 1) { /* Flush */
            gget(adb.keys_told, LM_KeyMap, sizeof adb.keys_told);
        }
        break;
    case 3: /* Talk */
        if (d < 0)
            break;
        if (reg == 0) {
            adb.nreply = adb_reg0(d, adb.reply, true);
        } else if (reg == 3) {
            adb.reply[0] = (uint8_t)(0x40 | (adb.dev[d].srq ? 0x20 : 0) | adb.dev[d].addr);
            adb.reply[1] = adb.dev[d].handler;
            adb.nreply = 2;
        } else if (reg == 2 && d == ADB_KBD) {
            /* the modifiers and keys of register 2, active low */
            uint8_t km[16];
            gget(km, LM_KeyMap, sizeof km);
            #define KEY(k) ((km[(k) >> 3] >> ((k) & 7)) & 1)
            adb.reply[0] = (uint8_t)~(KEY(0x33) << 6 | KEY(0x39) << 5 | KEY(0x3B) << 3 | KEY(0x38) << 2 |
                                      KEY(0x3A) << 1 | KEY(0x37));
            adb.reply[1] = 0xFF;
            #undef KEY
            adb.nreply = 2;
        }
        break;
    default: break; /* Listen: the data follows */
    }
    adb.interrupt = false;
}

/* A Listen's data, when the transaction ends. */
static void adb_listened(void)
{
    if (((adb.cmd >> 2) & 3) != 2 || adb.nlisten < 2 || (adb.cmd & 3) != 3)
        return;
    int d = adb_device_at(adb.cmd >> 4);
    if (d < 0)
        return;
    uint8_t h = adb.listen[1];
    if (h == 0x00 || h == 0xFE) { /* a new address (and, with 0, the SRQ enable) */
        adb.dev[d].addr = adb.listen[0] & 0x0F;
        if (h == 0x00)
            adb.dev[d].srq = (adb.listen[0] & 0x20) != 0;
    } else if (h != 0xFD && h != 0xFF) {
        if (d == ADB_KBD ? h == 1 || h == 2 || h == 3 : h == 1 || h == 2 || h == 4)
            adb.dev[d].handler = h;
    }
}

/* ST0 and ST1 changed, or a byte written to the shift register. */
static void adb_update(bool sr_written)
{
    if (!machine->adb)
        return;
    adb_start();
    /* ST0 is port B bit 4, ST1 bit 5: the state ST1 ST0, idle while the
     * lines aren't outputs */
    int newstate = (via.ddrb & 0x30) == 0x30 ? (via.orb >> 4) & 3 : 3;
    bool changed = newstate != adb.state;
    adb.state = newstate;
    if (sr_written && sr_shifting_out()) {
        if (newstate == 0 && !adb.cmd_taken) {
            adb_command(via.sr);
            adb.cmd_taken = true;
            via.ifr |= ifSR;
            return;
        }
        if (newstate != 3) { /* a Listen's data, before or in states 1 and 2 */
            if (adb.nlisten < (int)sizeof adb.listen)
                adb.listen[adb.nlisten++] = via.sr;
            via.ifr |= ifSR;
            return;
        }
        adb.cmd_pending = true;
        return;
    }
    if (!changed)
        return;
    switch (newstate) {
    case 0:
        adb.cmd_taken = false;
        if (adb.cmd_pending) {
            adb.cmd_pending = false;
            adb_command(via.sr);
            adb.cmd_taken = true;
            via.ifr |= ifSR;
        }
        break;
    case 1:
    case 2:
        if (((adb.cmd >> 2) & 3) == 3 || !sr_shifting_out()) {
            /* the next byte of a Talk, or $FF and /ADB.INT at its end */
            if (adb.at < adb.nreply) {
                via.sr = adb.reply[adb.at++];
                adb.interrupt = false;
            } else {
                via.sr = 0xFF;
                adb.interrupt = true;
            }
            via.ifr |= ifSR;
        }
        break;
    default:
        adb_listened();
        adb.interrupt = false;
        break;
    }
}

/* Port B's inputs on an ADB Mac: /ADB.INT. */
static uint8_t adb_in_b(void)
{
    if (!machine->adb)
        return 0x08;
    adb_start();
    bool low = adb.state == 3 ? adb_service_request() : adb.interrupt;
    return low ? 0 : 0x08;
}

/* ------------------------------------------------------------------ */
/* The Plus's mouse: quadrature on the SCC's DCD inputs and VIA port B */

/* Before ADB the mouse was two pairs of quadrature lines: X1 on the SCC's
 * DCDA and Y1 on DCDB, so each step of the mouse is a change of DCD (an
 * external/status interrupt, when WR15's DCD IE and WR1's Ext Int Enable
 * allow it), and X2 and Y2 on VIA port B bits 4 and 5, read then for the
 * direction.  As the ROM's interrupt handler took them (and MAME's Plus,
 * which runs that ROM, makes them): X2 equal to DCDA after the step is a
 * step right, different a step left; Y2 different from DCDB is a step
 * down, equal a step up.  The steps are the mouse's own motion (the
 * host's, as InputSprocket reads it: not the cursor's), one a pixel, at
 * most one every 40 us of the machine's time, and delivered whenever the
 * lines are read or the interrupts served.  Blue Box's Toolbox doesn't
 * read them: only a program that reads the mouse hardware itself does. */
enum { QUAD_STEP_NS = 40000 };
static struct {
    int32_t h, v;          /* the steps the lines have made */
    bool started;
    bool x1, x2, y1, y2;   /* the lines, as software reads them */
    uint64_t last_ns;      /* the last step's time */
    bool stepped;          /* since the lines started */
    bool ext[2];           /* an external/status change pending (0: B, 1: A) */
} quad;

static bool quad_mouse(void) { return machine->compact_io && !machine->adb; }

/* One step toward the mouse, if it has moved and a step is due (now, when
 * forced: the interrupts' own pace). */
static bool quad_step(bool force)
{
    int32_t th, tv;
    bool down;
    ev_mouse_raw(&th, &tv, &down, false);
    if (!quad.started) {
        quad.started = true;
        quad.h = th;
        quad.v = tv;
        return false;
    }
    if (th == quad.h && tv == quad.v)
        return false;
    uint64_t ns = machine_time_ns();
    if (!force && quad.stepped && ns - quad.last_ns < QUAD_STEP_NS)
        return false;
    quad.last_ns = ns;
    quad.stepped = true;
    if (th != quad.h) {
        bool right = th > quad.h;
        quad.h += right ? 1 : -1;
        quad.x1 = !quad.x1;
        quad.x2 = right ? quad.x1 : !quad.x1;
        quad.ext[1] = true;
    }
    if (tv != quad.v) {
        bool down_step = tv > quad.v;
        quad.v += down_step ? 1 : -1;
        quad.y1 = !quad.y1;
        quad.y2 = down_step ? !quad.y1 : quad.y1;
        quad.ext[0] = true;
    }
    return true;
}

/* The mouse button, for port B bit 3 (clear while pressed). */
static bool mouse_up(void) { return (rd8(LM_MBState) & 0x80) != 0; }

static uint8_t via_in_b(void)
{
    if (machine->adb)
        return adb_in_b();
    uint8_t v = mouse_up() ? 0x08 : 0;
    if (quad_mouse()) {
        quad_step(false);
        v |= (quad.x2 ? 0x10 : 0) | (quad.y2 ? 0x20 : 0);
    } else {
        v |= 0x30;
    }
    v |= (machine_time_ns() / 32600u) & 1 ? 0x40 : 0; /* H4: horizontal blanking */
    return v;
}

static uint8_t via_read(int reg)
{
    via_update();
    switch (reg) {
    case vBufB: {
        uint8_t in = via_in_b();
        return (uint8_t)((via.orb & via.ddrb) | (in & ~via.ddrb));
    }
    case vBufA:
    case vBufA_hs: {
        uint8_t in = 0x80 | 0x40 | 0x08; /* SCC wait/request idle; the pages as main */
        return (uint8_t)((via.ora & via.ddra) | (in & ~via.ddra));
    }
    case vDirB: return via.ddrb;
    case vDirA: return via.ddra;
    case vT1C:
        via.ifr &= (uint8_t)~ifT1;
        via_polled();
        return (uint8_t)t1_counter(via_clock());
    case vT1CH: return (uint8_t)(t1_counter(via_clock()) >> 8);
    case vT1L: return (uint8_t)via.t1l;
    case vT1LH: return (uint8_t)(via.t1l >> 8);
    case vT2C: {
        via.ifr &= (uint8_t)~ifT2;
        via_polled();
        uint64_t e = via_clock() - via.t2_start;
        return (uint8_t)(via.t2l - e);
    }
    case vT2CH: return (uint8_t)((uint16_t)(via.t2l - (via_clock() - via.t2_start)) >> 8);
    case vSR: via.ifr &= (uint8_t)~ifSR; return via.sr;
    case vACR: return via.acr;
    case vPCR: return via.pcr;
    case vIFR:
        via_polled();
        return (uint8_t)((via.ifr & 0x7F) | ((via.ifr & via.ier & 0x7F) ? 0x80 : 0));
    case vIER: return (uint8_t)(via.ier | 0x80);
    }
    return 0;
}

static void screen_page_changed(void);
static void sound_regs_changed(void);

static void via_write(int reg, uint8_t v)
{
    via_update();
    switch (reg) {
    case vBufB:
        via.orb = v;
        sound_regs_changed();
        adb_update(false);
        break;
    case vBufA:
    case vBufA_hs: {
        uint8_t old = via.ora;
        via.ora = v;
        if ((old ^ v) & via.ddra & 0x40)
            screen_page_changed();
        sound_regs_changed();
        break;
    }
    case vDirB:
        via.ddrb = v;
        adb_update(false);
        break;
    case vDirA: via.ddra = v; break;
    case vT1C:
    case vT1L: via.t1l = (uint16_t)((via.t1l & 0xFF00) | v); break;
    case vT1CH:
        via.t1l = (uint16_t)((via.t1l & 0x00FF) | (v << 8));
        via.ifr &= (uint8_t)~ifT1;
        via.t1_start = via_clock();
        via.t1_on = true;
        break;
    case vT1LH:
        via.t1l = (uint16_t)((via.t1l & 0x00FF) | (v << 8));
        via.ifr &= (uint8_t)~ifT1;
        break;
    case vT2C: via.t2l = (uint16_t)((via.t2l & 0xFF00) | v); break;
    case vT2CH:
        via.t2l = (uint16_t)((via.t2l & 0x00FF) | (v << 8));
        via.ifr &= (uint8_t)~ifT2;
        via.t2_start = via_clock();
        via.t2_on = true;
        break;
    case vSR:
        via.sr = v;
        via.ifr &= (uint8_t)~ifSR;
        kbd_command(v);
        adb_update(true);
        break;
    case vACR:
        via.acr = v;
        kbd_update(machine_time_ns());
        break;
    case vPCR: via.pcr = v; break;
    case vIFR: via.ifr &= (uint8_t)~(v & 0x7F); break;
    case vIER:
        if (v & 0x80)
            via.ier |= v & 0x7F;
        else
            via.ier &= (uint8_t)~(v & 0x7F);
        break;
    }
}

uint8_t hw_via_read(int reg) { return via_read(reg); }
void hw_via_write(int reg, uint8_t v) { via_write(reg, v); }

/* Port A as the compact Macs wire it: bit 6 the screen page (set: main),
 * bit 3 the sound page (set: main), bits 0 to 2 the volume.  Port B bit 7
 * turns the sound off. */
bool hw_screen_alternate(void) { return machine->via_sound && (via.ddra & 0x40) && !(via.ora & 0x40); }
bool hw_sound_alternate(void) { return machine->via_sound && (via.ddra & 0x08) && !(via.ora & 0x08); }
int hw_sound_volume(void) { return (via.ddra & 7) ? via.ora & 7 : rd8(LM_SdVolume) & 7; }
bool hw_sound_enabled(void) { return !((via.ddrb & 0x80) && (via.orb & 0x80)); }

/* ------------------------------------------------------------------ */
/* The SCC */

typedef struct {
    uint8_t wr[16];
    uint8_t ptr;
    bool opened;
    bool tx_pending_int;
    uint32_t baud;
} scc_chan;
static scc_chan scc[2]; /* 0: channel B (printer, serial port 1), 1: channel A (modem, port 0) */

static int chan_port(int ch) { return ch == 1 ? 0 : 1; }

static void scc_open(int ch)
{
    if (!scc[ch].opened) {
        scc[ch].opened = true;
        serial_port_open(chan_port(ch));
    }
}

static void scc_apply(int ch)
{
    scc_chan *c = &scc[ch];
    uint32_t tc = (uint32_t)c->wr[12] | ((uint32_t)c->wr[13] << 8);
    static const int mult[4] = { 1, 16, 32, 64 };
    int clk = mult[(c->wr[4] >> 6) & 3];
    uint32_t baud = 3686400u / (2u * (tc + 2u) * (uint32_t)clk);
    static const int bits[4] = { 5, 7, 6, 8 };
    int data = bits[(c->wr[5] >> 5) & 3];
    int parity = (c->wr[4] & 1) ? ((c->wr[4] & 2) ? 2 : 1) : 0;
    int stop = ((c->wr[4] >> 2) & 3) == 3 ? 2 : ((c->wr[4] >> 2) & 3) == 2 ? 15 : 1;
    if (baud < 50)
        baud = 9600;
    c->baud = baud;
    scc_open(ch);
    serial_port_setup(chan_port(ch), baud, data, parity, stop, 0);
}

static void scc_reset_channel(scc_chan *c)
{
    /* hardware reset values: WR3, WR5, WR9-WR15 cleared, WR4 x1 clock */
    memset(c->wr, 0, sizeof c->wr);
    c->ptr = 0;
    c->wr[4] = 0x04;
}

/* The SCC's interrupts: a channel's receiver with a character waiting
 * (WR1's receive interrupt mode not 0), its transmitter emptied after a
 * character was sent (WR1 bit 1, until WR0's Reset Tx Int Pending), with
 * WR9's master enable; RR3's bits as the 8530 sets them (B's ext/status,
 * transmit, receive in bits 0-2, A's in 3-5).  Ext/status changes don't
 * happen here: the lines don't move. */
static bool scc_ext_enabled(int ch) { return (scc[ch].wr[1] & 0x01) && (scc[ch].wr[15] & 0x08); }

static uint8_t scc_chan_pending(int ch)
{
    scc_chan *c = &scc[ch];
    uint8_t p = 0;
    if (scc_ext_enabled(ch) && quad.ext[ch]) /* DCD changed */
        p |= 1;
    if ((c->wr[1] & 0x02) && c->tx_pending_int)
        p |= 2;
    if ((c->wr[1] & 0x18) && c->opened && serial_port_available(chan_port(ch)) > 0)
        p |= 4;
    return p;
}

static uint8_t scc_pending(void)
{
    if (!(scc[0].wr[9] & 0x08)) /* MIE */
        return 0;
    return (uint8_t)(scc_chan_pending(0) | scc_chan_pending(1) << 3);
}

static uint8_t scc_read_reg(int ch, int r)
{
    scc_chan *c = &scc[ch];
    int port = chan_port(ch);
    switch (r) {
    case 0: {
        uint8_t v = 0x04 | 0x40; /* Tx buffer empty, Tx underrun/EOM */
        if (c->opened && serial_port_available(port) > 0)
            v |= 0x01;
        /* On the Plus DCD is the mouse's X1 (A) or Y1 (B) */
        if (quad_mouse()) {
            quad_step(false);
            return (uint8_t)(v | 0x20 | ((ch == 1 ? quad.x1 : quad.y1) ? 0x08 : 0));
        }
        /* DCD and CTS follow the line when something is on it */
        if (serial_port_online(port))
            v |= 0x08 | 0x20;
        else
            v |= 0x20; /* CTS asserted: nothing holds the Mac back */
        return v;
    }
    case 1: return 0x01 | 0x06; /* all sent, residue code */
    case 2: return c->wr[2];
    case 3: return ch == 1 ? scc_pending() : 0; /* interrupts pending (channel A's RR3 only) */
    case 8: {
        uint8_t b = 0;
        scc_open(ch);
        if (serial_port_available(port) > 0)
            serial_port_read(port, &b, 1);
        return b;
    }
    case 10: return 0;
    case 12: return c->wr[12];
    case 13: return c->wr[13];
    case 15: return c->wr[15];
    case 9:
    case 11:
    case 14: return c->wr[r]; /* RR9, RR11 and RR14 read back WR13, WR15, WR10 on the 85C30; plain here */
    }
    return 0;
}

static void scc_write_reg(int ch, int r, uint8_t v)
{
    scc_chan *c = &scc[ch];
    int port = chan_port(ch);
    uint8_t old = c->wr[r & 15];
    switch (r) {
    case 0: break;
    case 8: /* transmit data */
        scc_open(ch);
        if (c->wr[5] & 0x08) { /* Tx enabled */
            serial_port_write(port, &v, 1);
        }
        c->tx_pending_int = true; /* sent at once: the buffer empty again */
        return;
    case 9:
        if (v & 0xC0) { /* reset commands: channel B, channel A, or both */
            int cmd = v >> 6;
            if (cmd == 1 || cmd == 3)
                scc_reset_channel(&scc[0]);
            if (cmd == 2 || cmd == 3)
                scc_reset_channel(&scc[1]);
        }
        scc[0].wr[9] = scc[1].wr[9] = (uint8_t)(v & 0x3F);
        return;
    default: break;
    }
    c->wr[r & 15] = v;
    if (r == 4 || r == 12 || r == 13 || r == 14 || r == 3 || r == 5)
        if (v != old || !c->opened)
            scc_apply(ch);
    if (r == 5) {
        if ((old ^ v) & 0x80)
            serial_port_dtr(port, (v & 0x80) != 0);
        if ((old ^ v) & 0x10)
            serial_port_break(port, (v & 0x10) != 0);
    }
}

/* The SCC's addresses: bit 1 picks the channel (clear: B, set: A), bit 2
 * data rather than control. */
static uint32_t scc_access(gaddr a, bool write, uint8_t v)
{
    int ch = (a & 2) ? 1 : 0;
    bool data = (a & 4) != 0;
    scc_chan *c = &scc[ch];
    if (data) {
        if (write) {
            scc_write_reg(ch, 8, v);
            return 0;
        }
        return scc_read_reg(ch, 8);
    }
    int r = c->ptr;
    if (write) {
        if (r == 0) {
            int cmd = (v >> 3) & 7;
            c->ptr = (uint8_t)((v & 7) | (cmd == 1 ? 8 : 0));
            c->wr[0] = v & 0xC7;
            if (cmd == 5) /* Reset Tx Int Pending */
                c->tx_pending_int = false;
            if (cmd == 2) /* Reset Ext/Status Interrupts */
                quad.ext[ch] = false;
        } else {
            c->ptr = 0;
            scc_write_reg(ch, r, v);
        }
        return 0;
    }
    c->ptr = 0;
    return scc_read_reg(ch, r);
}

/* ------------------------------------------------------------------ */
/* The IWM and the machine's internal floppy drive */

/* The disk under the head, as the drive read it: GCR nibbles.  A program
 * with its own disk routine (or a key-disk check reading the floppy
 * through the IWM, timing it) reads the data register; the disk in the
 * drive (sony.c's image) is laid out on each track as a 400K or 800K disk
 * formatted by the Mac was: the zones of 12 down to 8 sectors a track,
 * 2:1 interleaved, each sector an address field (D5 AA 96, track, sector,
 * side, format, checksum, DE AA) and a data field (D5 AA AD, the sector
 * number, its 12 tag bytes and 512 data bytes in the 3-to-4 encoding with
 * its three running checksums, DE AA), sync bytes between.  The disk turns
 * at the zone's speed (394 to 590 rpm), a nibble every 16 us passing under
 * the head, so where a read lands follows the machine's clock, and the
 * tachometer pulses 60 times a revolution; the latch holds a nibble once,
 * a read before the next comes finding bit 7 clear. */
static const uint8_t gcr6[64] = {
    0x96, 0x97, 0x9A, 0x9B, 0x9D, 0x9E, 0x9F, 0xA6, 0xA7, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF, 0xB2, 0xB3,
    0xB4, 0xB5, 0xB6, 0xB7, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF, 0xCB, 0xCD, 0xCE, 0xCF, 0xD3,
    0xD6, 0xD7, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD, 0xDE, 0xDF, 0xE5, 0xE6, 0xE7, 0xE9, 0xEA, 0xEB, 0xEC,
    0xED, 0xEE, 0xEF, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF9, 0xFA, 0xFB, 0xFC, 0xFD, 0xFE, 0xFF,
};
static const int zone_rpm[5] = { 394, 429, 472, 525, 590 };
enum { NIBBLE_NS = 16000, TRACK_MAX = 12000 };

static int track_sectors(int track) { return 12 - track / 16; }

/* The 524 bytes of a sector (tags first) as 699 six-bit values and the 4
 * of its checksum, the Sony driver's encoding. */
static void nibblize(const uint8_t in[524], uint8_t out[699], uint8_t csum[4])
{
    uint8_t b1[175], b2[175], b3[175];
    uint32_t c1 = 0, c2 = 0, c3 = 0;
    int i = 0, j = 0;
    for (;;) {
        c1 = (c1 & 0xFF) << 1;
        if (c1 & 0x100)
            c1++;
        uint8_t v = in[i++];
        c3 += v;
        if (c1 & 0x100) {
            c3++;
            c1 &= 0xFF;
        }
        b1[j] = (uint8_t)(v ^ c1);
        v = in[i++];
        c2 += v;
        if (c3 > 0xFF) {
            c2++;
            c3 &= 0xFF;
        }
        b2[j] = (uint8_t)(v ^ c3);
        if (i == 524)
            break;
        v = in[i++];
        c1 += v;
        if (c2 > 0xFF) {
            c1++;
            c2 &= 0xFF;
        }
        b3[j] = (uint8_t)(v ^ c2);
        j++;
    }
    b3[174] = 0;
    uint32_t c4 = ((c1 & 0xC0) >> 6) | ((c2 & 0xC0) >> 4) | ((c3 & 0xC0) >> 2);
    int k = 0;
    for (i = 0; i < 175; i++) {
        out[k++] = (uint8_t)(((b1[i] & 0xC0) >> 2) | ((b2[i] & 0xC0) >> 4) | ((b3[i] & 0xC0) >> 6));
        out[k++] = b1[i] & 0x3F;
        out[k++] = b2[i] & 0x3F;
        if (i != 174)
            out[k++] = b3[i] & 0x3F;
    }
    csum[0] = (uint8_t)(c1 & 0x3F);
    csum[1] = (uint8_t)(c2 & 0x3F);
    csum[2] = (uint8_t)(c3 & 0x3F);
    csum[3] = (uint8_t)(c4 & 0x3F);
}

/* The track under the head, made when the head, the side or the disk
 * changes (a host cache, not machine state). */
BB_HOST static struct {
    uint8_t n[TRACK_MAX];
    int len;               /* nibbles a revolution */
    int track, side;
    uint32_t generation;
    bool valid;
    uint64_t last;         /* the nibble the latch gave last */
} head;

static int track_build(int track, int side)
{
    uint32_t gen = sony_disk_generation();
    if (head.valid && head.track == track && head.side == side && head.generation == gen)
        return head.len;
    head.valid = true;
    head.track = track;
    head.side = side;
    head.generation = gen;
    head.len = 0;
    uint32_t size = sony_disk_size();
    bool two = size > 409600;
    if (!size || (side && !two))
        return 0;
    int spt = track_sectors(track);
    /* the first logical sector of this track and side */
    uint32_t first = 0;
    for (int t = 0; t < track; t++)
        first += (uint32_t)track_sectors(t) * (two ? 2 : 1);
    first += (uint32_t)(side ? spt : 0);
    /* 2:1 interleave: the physical order of the logical sectors */
    int order[12], at = 0;
    bool used[12] = { false };
    for (int s = 0; s < spt; s++) {
        while (used[at])
            at = (at + 1) % spt;
        order[at] = s;
        used[at] = true;
        at = (at + 2) % spt;
    }
    uint8_t *p = head.n;
    int rev = (int)(60000000000ull / (uint64_t)zone_rpm[track / 16] / NIBBLE_NS);
    uint8_t format = two ? 0x22 : 0x02;
    for (int k = 0; k < spt; k++) {
        int sec = order[k];
        uint8_t tags[12];
        const uint8_t *data = sony_sector_data(first + (uint32_t)sec, tags);
        if (!data)
            return 0;
        for (int i = 0; i < 6; i++)
            *p++ = 0xFF;
        uint8_t t6 = (uint8_t)(track & 0x3F), sd = (uint8_t)((side ? 0x20 : 0) | (track >> 6));
        *p++ = 0xD5; *p++ = 0xAA; *p++ = 0x96;
        *p++ = gcr6[t6]; *p++ = gcr6[sec]; *p++ = gcr6[sd]; *p++ = gcr6[format & 0x3F];
        *p++ = gcr6[(t6 ^ sec ^ sd ^ format) & 0x3F];
        *p++ = 0xDE; *p++ = 0xAA;
        for (int i = 0; i < 6; i++)
            *p++ = 0xFF;
        uint8_t in[524], nib[699], cs[4];
        memcpy(in, tags, 12);
        memcpy(in + 12, data, 512);
        nibblize(in, nib, cs);
        *p++ = 0xD5; *p++ = 0xAA; *p++ = 0xAD;
        *p++ = gcr6[sec];
        for (int i = 0; i < 699; i++)
            *p++ = gcr6[nib[i]];
        for (int i = 3; i >= 0; i--)
            *p++ = gcr6[cs[i]];
        *p++ = 0xDE; *p++ = 0xAA; *p++ = 0xFF;
    }
    int used_len = (int)(p - head.n);
    while (used_len < rev && used_len < TRACK_MAX)
        head.n[used_len++] = 0xFF; /* the gap at the track's end */
    head.len = used_len;
    return head.len;
}

/* The nibble passing under the head now (bit 7 clear: none new since the
 * last read). */
static uint8_t disk_nibble(int track, int side)
{
    int len = track_build(track, side);
    if (!len)
        return 0;
    uint64_t at = machine_time_ns() / NIBBLE_NS;
    if (at == head.last)
        return head.n[at % (uint64_t)len] & 0x7F;
    head.last = at;
    return head.n[at % (uint64_t)len];
}

/* The 524 bytes of a sector back from its 699 six-bit values, if its
 * checksum (the 4 after them) agrees: the Sony driver's decoding. */
static bool denibblize(const uint8_t in[699], const uint8_t csum[4], uint8_t out[524])
{
    uint8_t b1[175], b2[175], b3[175];
    int k = 0;
    for (int i = 0; i < 175; i++) {
        uint8_t w4 = in[k], w1 = in[k + 1], w2 = in[k + 2], w3 = i != 174 ? in[k + 3] : 0;
        k += i != 174 ? 4 : 3;
        b1[i] = (uint8_t)((w1 & 0x3F) | ((w4 << 2) & 0xC0));
        b2[i] = (uint8_t)((w2 & 0x3F) | ((w4 << 4) & 0xC0));
        b3[i] = (uint8_t)((w3 & 0x3F) | ((w4 << 6) & 0xC0));
    }
    uint32_t c1 = 0, c2 = 0, c3 = 0;
    int n = 0, j = 0;
    for (;;) {
        c1 = (c1 & 0xFF) << 1;
        if (c1 & 0x100)
            c1++;
        uint8_t v = (uint8_t)(b1[j] ^ c1);
        c3 += v;
        if (c1 & 0x100) {
            c3++;
            c1 &= 0xFF;
        }
        out[n++] = v;
        v = (uint8_t)(b2[j] ^ c3);
        c2 += v;
        if (c3 > 0xFF) {
            c2++;
            c3 &= 0xFF;
        }
        out[n++] = v;
        if (n == 524)
            break;
        v = (uint8_t)(b3[j] ^ c2);
        c1 += v;
        if (c2 > 0xFF) {
            c1++;
            c2 &= 0xFF;
        }
        out[n++] = v;
        j++;
    }
    uint32_t c4 = ((c1 & 0xC0) >> 6) | ((c2 & 0xC0) >> 4) | ((c3 & 0xC0) >> 2);
    return csum[0] == (c4 & 0x3F) && csum[1] == (c3 & 0x3F) && csum[2] == (c2 & 0x3F) && csum[3] == (c1 & 0x3F);
}

static int gcr_value(uint8_t b)
{
    for (int i = 0; i < 64; i++)
        if (gcr6[i] == b)
            return i;
    return -1;
}

/* After a write: the sectors on the track under the head, as the Disk
 * Driver would read them back (an address field for this track and side,
 * then its data field with a good checksum), into the image.  What else
 * was written stays on the track while the head is there; the image keeps
 * sectors only. */
static int track_decode(int track, int side)
{
    int len = head.len, saved = 0;
    if (!len || !head.valid || head.track != track || head.side != side)
        return 0;
    bool two = sony_disk_size() > 409600;
    int spt = track_sectors(track);
    uint32_t first = 0;
    for (int t = 0; t < track; t++)
        first += (uint32_t)track_sectors(t) * (two ? 2 : 1);
    first += (uint32_t)(side ? spt : 0);
#define NIB(i) head.n[(i) % len]
    for (int i = 0; i < len; i++) {
        if (NIB(i) != 0xD5 || NIB(i + 1) != 0xAA || NIB(i + 2) != 0x96)
            continue;
        int f[5];
        for (int k = 0; k < 5; k++)
            f[k] = gcr_value(NIB(i + 3 + k));
        if (f[0] < 0 || f[1] < 0 || f[2] < 0 || f[3] < 0 || f[4] != ((f[0] ^ f[1] ^ f[2] ^ f[3]) & 0x3F))
            continue;
        int t = f[0] | (f[2] & 0x1F) << 6, sec = f[1], sd = (f[2] & 0x20) ? 1 : 0;
        if (t != track || sd != side || sec >= spt)
            continue;
        /* its data field, within a few dozen nibbles */
        for (int j = i + 10; j < i + 10 + 64; j++) {
            if (NIB(j) != 0xD5 || NIB(j + 1) != 0xAA || NIB(j + 2) != 0xAD)
                continue;
            if (gcr_value(NIB(j + 3)) != sec)
                break;
            uint8_t w[699], cs[4], out[524];
            bool ok = true;
            for (int k = 0; k < 699 && ok; k++) {
                int v = gcr_value(NIB(j + 4 + k));
                ok = v >= 0;
                w[k] = (uint8_t)v;
            }
            for (int k = 0; k < 4 && ok; k++) {
                int v = gcr_value(NIB(j + 4 + 699 + k));
                ok = v >= 0;
                cs[k] = (uint8_t)v;
            }
            if (ok && denibblize(w, cs, out) && sony_write_sector(first + (uint32_t)sec, out + 12, out))
                saved++;
            break;
        }
    }
#undef NIB
    head.generation = sony_disk_generation(); /* the track as written stays */
    return saved;
}

/* The tachometer: 60 pulses a revolution at the zone's speed. */
static bool tach(int track)
{
    uint64_t half = 60000000000ull / (uint64_t)zone_rpm[track / 16] / 120u;
    return (machine_time_ns() / half) & 1;
}

/* state: bit n of the 8 switch pairs (CA0-CA2, LSTRB, ENABLE, SELECT, Q6, Q7) */
static struct { uint8_t state; uint8_t mode; } iwm;
/* Writing: the nibble slot the next written nibble goes to (a nibble
 * every 16 us under the head, as reading), and whether the shift register
 * ran dry waiting for one. */
static struct { bool on, underrun; uint64_t pos; int track, side; } wr;
static struct { int track; bool dir_out, motor; } drive; /* the internal drive */

/* The drive's status line for the register CA2-CA0 and SEL (VIA port A
 * bit 5) choose, as a Sony drive answers: there, double-sided (and on a
 * SuperDrive, saying so and in GCR mode), with the disk sony.c has in it
 * or none.  Nothing else is plugged in: drive 2 and a drive not enabled
 * leave the line high. */
static bool disk_in(void) { return sony_disk_generation() && sony_sector_data(0, (uint8_t[12]){ 0 }) != NULL; }

static bool drive_sense(void)
{
    if (!(iwm.state & 0x10) || (iwm.state & 0x20))
        return true;
    int reg = (iwm.state & 7) | ((via.ora & 0x20) ? 8 : 0);
    bool in = disk_in(), turning = in && drive.motor;
    switch (reg) {
    case 0x0: return drive.dir_out;  /* DIRTN: stepping outward */
    case 0x1: return true;           /* /STEP: no step under way */
    case 0x2: return !drive.motor;   /* /MOTORON */
    case 0x3: return false;          /* EJECT: not ejecting */
    case 0x4: return true;           /* RDDATA0 */
    case 0x5: return machine->superdrive; /* a 1.44 MB SuperDrive */
    case 0x6: return machine->superdrive; /* it reads MFM */
    case 0x7: return true;           /* SIDES: double-sided */
    case 0x8: return false;          /* /DRVIN: the drive is there */
    case 0x9: return !in;            /* /CSTIN: a disk in place */
    case 0xA: return true;           /* /WRTPRT: not write-protected */
    case 0xB: return drive.track != 0; /* /TK0 */
    case 0xC: return turning ? tach(drive.track) : true; /* /TACH: pulses while it turns */
    case 0xD: return true;           /* RDDATA1 */
    case 0xE: return false;          /* MFM mode: off, in GCR */
    default: return !turning;        /* /READY: the disk turning */
    }
}

static void iwm_write_end(void);

/* LSTRB raised: the drive acts on the command CA0-CA2 and SEL select,
 * with CA2 the value. */
static void drive_command(void)
{
    if (!(iwm.state & 0x10) || (iwm.state & 0x20))
        return;
    bool ca2 = iwm.state & 4;
    switch ((iwm.state & 3) | ((via.ora & 0x20) ? 4 : 0)) {
    case 0: drive.dir_out = ca2; break;     /* direction */
    case 1:                                 /* step */
        iwm_write_end();
        if (!ca2)
            drive.track += drive.dir_out ? -1 : 1;
        if (drive.track < 0)
            drive.track = 0;
        if (drive.track > 79)
            drive.track = 79;
        break;
    case 2:                                 /* motor on, off */
        if (ca2)
            iwm_write_end();
        drive.motor = !ca2;
        break;
    case 3:                                 /* eject */
        if (ca2)
            sony_eject();
        break;
    default: break;
    }
}

static bool drive_turning(void)
{
    return (iwm.state & 0x10) && !(iwm.state & 0x20) && drive.motor && disk_in();
}

/* A nibble written to the data register while writing: onto the track at
 * the slot passing under the head, the next after the last unless the
 * program was late (an underrun: it goes where the head is then). */
static void iwm_write_nibble(uint8_t v)
{
    if (!drive_turning() || sony_disk_locked())
        return;
    int side = (via.ora & 0x20) ? 1 : 0;
    int len = track_build(drive.track, side);
    if (!len)
        return;
    uint64_t now = machine_time_ns() / NIBBLE_NS;
    if (!wr.on) {
        wr.on = true;
        wr.underrun = false;
        wr.pos = now;
        wr.track = drive.track;
        wr.side = side;
    } else if (now > wr.pos) {
        wr.underrun = true;
        wr.pos = now;
    }
    head.n[wr.pos % (uint64_t)len] = v;
    wr.pos++;
}

/* Q7 low again, the head moved or the drive stopped: what was written goes
 * into the image. */
static void iwm_write_end(void)
{
    if (!wr.on)
        return;
    wr.on = false;
    track_decode(wr.track, wr.side);
}

static uint32_t iwm_access(gaddr a, bool write, uint8_t v)
{
    int sw = (int)((a >> 9) & 15);
    if (sw == 14 || sw == 8)
        iwm_write_end(); /* Q7 low (read), or the drive disabled */
    bool strobe = sw == 7 && !(iwm.state & 0x08);
    if (sw & 1)
        iwm.state |= (uint8_t)(1 << (sw >> 1));
    else
        iwm.state &= (uint8_t)~(1 << (sw >> 1));
    if (strobe)
        drive_command();
    bool q6 = iwm.state & 0x40 ? 1 : 0, q7 = iwm.state & 0x80 ? 1 : 0;
    if (write) {
        if (q6 && q7) {
            if (iwm.state & 0x10)
                iwm_write_nibble(v); /* the drive enabled: the data register */
            else
                iwm.mode = v & 0x1F;
        }
        return 0;
    }
    if (!q7 && q6) /* status register: the sense line, mode, drive enabled */
        return (uint32_t)((drive_sense() ? 0x80 : 0) | (iwm.mode & 0x1F) | ((iwm.state & 0x10) ? 0x20 : 0));
    if (q7 && !q6) { /* write handshake: bit 7 the register empty, bit 6 clear after an underrun */
        uint64_t now = machine_time_ns() / NIBBLE_NS;
        bool ready = !wr.on || now + 1 >= wr.pos;
        bool under = wr.underrun || (wr.on && now > wr.pos);
        return (uint32_t)((ready ? 0x80 : 0) | (under ? 0 : 0x40) | 0x3F);
    }
    /* read data: the disk under the head, while the drive turns it */
    if ((iwm.state & 0x10) && !(iwm.state & 0x20) && drive.motor && disk_in())
        return disk_nibble(drive.track, (via.ora & 0x20) ? 1 : 0);
    return 0xFF;
}

/* ------------------------------------------------------------------ */
/* The Mac II's video card */

/* The Macintosh II Video Card (Toby, 630-0153) in slot 9, whose frame
 * buffer is the screen at the slot's base ($900000 in 24-bit mode).  Its
 * own registers, for programs that set colours or the depth without the
 * Color Manager or the card's driver: the TFB chip's control registers
 * at +$80000 (write-only, a long each; the data inverted on the bus; bits
 * 4 and 5 of the last, MISC2, the depth: 1, 2, 4 or 8 bits), the Bt453
 * RAMDAC at +$90000 (the address register at the second and fourth long,
 * the colour data at the third: red, green, blue in turn, inverted, the
 * address moving on after blue; read back the same way), the VBL control
 * at +$A0000 (a write with address bit 2 set disables the interrupt, one
 * with it clear enables and acknowledges it) and the VBL status at
 * +$D0000 (0 during the vertical blank, $FF otherwise).  The layout is
 * MAME's nubus_m2video's.  A colour set here is the screen's at once, as
 * SetEntries makes it, the device's colour table left alone; a depth set
 * here is taken as the card's driver would take cscSetMode, so QuickDraw
 * draws at the depth the screen shows.  The slot interrupt isn't raised. */
enum { TOBY_BASE = 0x00980000u, TOBY_LEN = 0x60000u };
static struct {
    uint32_t tfb[16];
    uint8_t addr, comp;     /* the RAMDAC's address, and which of r, g, b is next */
    uint8_t rgb[3];         /* a colour being written */
    uint8_t raddr, rcomp;   /* the read side */
    bool vbl_enabled;
    int pending_depth;      /* the depth a program set, for the pump (0: none) */
} toby;

static bool toby_in_blank(void)
{
    double frames = (double)machine_time_ns() * VBL_HZ / 1e9;
    return frames - (double)(uint64_t)frames >= 480.0 / 525.0;
}

static uint32_t toby_access(gaddr a, bool write, uint32_t v)
{
    gaddr off = a - (TOBY_BASE - 0x80000u);
    if (off < 0x90000u) { /* the TFB's registers */
        if (write) {
            int r = (int)((off >> 2) & 15);
            toby.tfb[r] = ~v;
            if (r == 15) {
                static const int depths[4] = { 1, 2, 4, 8 };
                toby.pending_depth = depths[(toby.tfb[15] >> 4) & 3];
            }
        }
        return 0xFFFFFFFFu;
    }
    if (off < 0xA0000u) { /* the RAMDAC */
        int r = (int)((off >> 2) & 3);
        uint8_t b = (uint8_t)(~v >> 24); /* the top byte lane */
        if (r == 2) {
            if (write) {
                toby.rgb[toby.comp++] = b;
                if (toby.comp == 3) {
                    uint16_t c[3] = { (uint16_t)(toby.rgb[0] * 0x101), (uint16_t)(toby.rgb[1] * 0x101),
                                      (uint16_t)(toby.rgb[2] * 0x101) };
                    qd_screen_set_hw_entry(toby.addr++, c);
                    toby.comp = 0;
                }
                return 0;
            }
            uint16_t c[3];
            qd_screen_get_hw_entry(toby.raddr, c);
            uint8_t out = (uint8_t)(c[toby.rcomp] >> 8);
            if (++toby.rcomp == 3) {
                toby.rcomp = 0;
                toby.raddr++;
            }
            return (uint32_t)(uint8_t)~out << 24;
        }
        if (r & 1) {
            if (write) {
                toby.addr = toby.raddr = b;
                toby.comp = toby.rcomp = 0;
                return 0;
            }
            return (uint32_t)(uint8_t)~toby.addr << 24;
        }
        return 0xFFFFFFFFu;
    }
    if (off < 0xD0000u) { /* VBL control */
        if (write)
            toby.vbl_enabled = !(off & 4);
        return 0xFFFFFFFFu;
    }
    if (off < 0xE0000u)   /* VBL status */
        return toby_in_blank() ? 0 : 0xFFFFFFFFu;
    return 0xFFFFFFFFu;
}

/* A depth the card was set to, taken outside the instruction. */
static void toby_pump(void)
{
    int d = toby.pending_depth;
    toby.pending_depth = 0;
    if (d && d != qd_screen_depth())
        qd_screen_set_depth(d);
}

/* ------------------------------------------------------------------ */
/* Other chips on the Mac II's bus: registers that hold what is written */

static uint8_t spare_regs[2][8192];

/* ------------------------------------------------------------------ */
/* The windows */

typedef struct {
    gaddr lo, len;
    int dev; /* 0 VIA, 1 SCC read, 2 SCC write (compact) or SCC (II), 3 IWM, 4 VIA 2, 5 ASC, 6 the video card */
} window;
static window windows[12];
static int nwindows;

static void map_window(gaddr lo, gaddr len, int dev)
{
    if (nwindows == 12)
        return;
    windows[nwindows++] = (window){ lo, len, dev };
    for (gaddr m = lo >> 20; m <= (lo + len - 1) >> 20; m++)
        g_hw_map[m] = 1;
}

static uint32_t dev_access(const window *w, gaddr a, bool write, uint8_t v)
{
    switch (w->dev) {
    case 0:
        if (write) {
            via_write((int)((a >> 9) & 15), v);
            return 0;
        }
        return via_read((int)((a >> 9) & 15));
    case 1:
    case 2: return scc_access(a, write, v);
    case 3: return iwm_access(a, write, v);
    case 4:
    case 5: {
        uint8_t *r = spare_regs[w->dev - 4];
        gaddr off = (a - w->lo) & 8191;
        if (write) {
            r[off] = v;
            return 0;
        }
        return r[off];
    }
    }
    return 0;
}

static const window *window_at(gaddr a)
{
    for (int i = 0; i < nwindows; i++)
        if (a - windows[i].lo < windows[i].len)
            return &windows[i];
    return NULL;
}

/* The processor's accesses to the I/O space, for idle.c: a loop polling
 * a chip is waiting on the hardware's time, not the tick's. */
static uint64_t accesses;
uint64_t hw_device_accesses(void) { return accesses; }

static uint32_t hw_read_cb(gaddr a, int size)
{
    accesses++;
    const window *w = window_at(a);
    if (!w)
        return size == 1 ? rd8(a) : size == 2 ? rd16(a) : rd32(a);
    if (w->dev == 6) { /* a NuBus card: all 32 bits, the lane the address names */
        uint32_t l = toby_access(a & ~3u, false, 0);
        int shift = (int)(8 * (4 - size - (int)(a & 3)));
        return shift < 0 ? l : size == 4 ? l : (l >> shift) & (size == 1 ? 0xFFu : 0xFFFFu);
    }
    /* A word or long access reaches the chip once, on the byte lane of
     * its even address; the other lanes float, here repeating it. */
    uint32_t b = dev_access(w, a, false, 0) & 0xFF;
    return size == 1 ? b : size == 2 ? (b << 8 | b) : (b << 24 | b << 16 | b << 8 | b);
}

static void hw_write_cb(gaddr a, int size, uint32_t v)
{
    accesses++;
    const window *w = window_at(a);
    if (!w) {
        if (size == 1) wr8(a, (uint8_t)v);
        else if (size == 2) wr16(a, (uint16_t)v);
        else wr32(a, v);
        return;
    }
    if (w->dev == 6) {
        /* a byte or word on its lanes of the long: the RAMDAC's on the top
         * byte, the TFB's anywhere */
        uint32_t l = size == 4 ? v : size == 2 ? (v & 0xFFFF) << (16 - 8 * (a & 2)) : (v & 0xFF) << (24 - 8 * (a & 3));
        toby_access(a & ~3u, true, l);
        return;
    }
    uint8_t b = size == 1 ? (uint8_t)v : size == 2 ? (uint8_t)(v >> 8) : (uint8_t)(v >> 24);
    dev_access(w, a, true, b);
}

/* ------------------------------------------------------------------ */
/* The screen pages and the sound buffers */

gaddr hw_screen_page(bool alternate) { return alternate ? GA_SCREEN - 0x8000u : GA_SCREEN; }
/* Below the top of memory: the sound buffer is $300 under it, the
 * alternate $5C00 further down, as in a 4 MB compact Mac (mem.h's
 * GAC_SOUND). */
static gaddr sound_main, sound_alt;
gaddr hw_sound_buffer(bool alternate) { return alternate ? sound_alt : sound_main; }

void qd_screen_set_display_base(gaddr base);
void sound_hw_play(const uint8_t *samples, int n, int volume);

static void screen_page_changed(void)
{
    if (!machine->via_sound)
        return;
    qd_screen_set_display_base(hw_screen_page(hw_screen_alternate()));
}

static void sound_regs_changed(void) {}

static uint64_t sound_ticks; /* retraces whose buffer has been played */
static uint8_t sound_last[370];
static bool sound_last_valid;
/* SoundBase on a Mac without the buffer (machine.c's memory): the Sound
 * Manager from the Mac II on watched the old buffer and, when a program
 * wrote it, played what it wrote through the Apple Sound Chip (Technical
 * Note PT 22: MacinTalk, and games that make their own sound, kept
 * working).  Played the same way, but beside the Sound Manager's own
 * sound, not instead of it; until a program writes it, it holds one
 * value, silence, and nothing is played. */
static gaddr compat_buffer;

static void hw_sound_pump(void)
{
    gaddr main = machine->via_sound ? sound_main : compat_buffer;
    if (!main)
        return;
    uint64_t v = via.vbl_count;
    if (v == sound_ticks)
        return;
    if (v - sound_ticks > 4)
        sound_ticks = v - 4;
    while (sound_ticks < v) {
        sound_ticks++;
        if (!hw_sound_enabled() || hw_sound_volume() == 0)
            continue;
        gaddr buf = machine->via_sound ? hw_sound_buffer(hw_sound_alternate()) : main;
        uint8_t s[370];
        for (int i = 0; i < 370; i++)
            s[i] = rd8(buf + (gaddr)i * 2);
        bool flat = true;
        for (int i = 1; i < 370 && flat; i++)
            flat = s[i] == s[0];
        /* a buffer of one value is silence (a constant level), played
         * once to bring the speaker back to rest and then not at all */
        if (flat && (!sound_last_valid || memcmp(sound_last, s, sizeof s) == 0)) {
            sound_last_valid = true;
            memcpy(sound_last, s, sizeof s);
            continue;
        }
        sound_last_valid = true;
        memcpy(sound_last, s, sizeof s);
        sound_hw_play(s, 370, hw_sound_volume());
    }
}

/* ------------------------------------------------------------------ */
/* Interrupts: the VIA's to a program's own handlers */

static gaddr tramp;

static gaddr default_level1; /* the vector as the boot left it: nobody's handler */
/* In 24-bit mode whatever the top byte (a handler in a locked handle's
 * block, its master pointer's flags in the vector). */
static bool program_code(gaddr a)
{
    a = mem_strip(a);
    return a >= 0x1000 && a < GA_ROM && a != mem_strip(default_level1);
}

/* Call a handler that ends in RTE (a level 1 interrupt handler) from
 * interrupt-time code: the frame of the exception, the handler's RTE
 * returning to the stub that ends the call. */
static void interrupt_to(gaddr handler, uint16_t vector_offset)
{
    cpu68k *c = g_cpu;
    if (!tramp) {
        tramp = mm_new_ptr_in(GA_SYSHEAP, 24, false);
        if (!tramp)
            return;
    }
    bool frame_word = c->model != 68000;
    gaddr p = tramp;
    wr16(p, 0x2E1F); p += 2;                    /* MOVE.L (SP)+,D7 */
    if (frame_word) {
        wr16(p, 0x3F3C); wr16(p + 2, vector_offset); p += 4; /* MOVE.W #offset,-(SP): format 0 */
    }
    wr16(p, 0x2F07); p += 2;                    /* MOVE.L D7,-(SP) */
    wr16(p, 0x40E7); p += 2;                    /* MOVE.W SR,-(SP) */
    wr16(p, 0x4EF9); wr32(p + 2, handler);      /* JMP handler */
    guest_call(tramp);
}

void time_interrupt_call(gaddr fn, gaddr a0, gaddr a1);

static bool in_hw_interrupt;

static void via_interrupts(void)
{
    uint8_t pend = (uint8_t)(via.ifr & via.ier & 0x7F);
    if (!pend || in_hw_interrupt)
        return;
    in_hw_interrupt = true;
    gaddr v1 = rd32(0x64);
    if (program_code(v1)) {
        /* a program that took the level 1 vector over handles all of it */
        interrupt_to(v1, 0x64); /* vector 25 */
    } else {
        for (int bit = 0; bit < 7; bit++) {
            if (!(pend & (1 << bit)))
                continue;
            gaddr h = rd32(LM_Lvl1DT + (gaddr)bit * 4);
            if (program_code(h))
                time_interrupt_call(h, 0, 0);
        }
    }
    in_hw_interrupt = false;
}

/* The SCC's: to a program's level 2 vector ($68), or its handlers in
 * Lvl2DT (channel B's transmit, ext/status, receive and special receive
 * entries, then channel A's), called as the ROM's dispatcher called them
 * with A0 the channel's control read address and A1 its write address.
 * Each pending source once a pump: a handler that leaves its condition
 * pending is called again next time, not in a loop. */
static void scc_interrupts(void)
{
    uint8_t pend = scc_pending();
    if (!pend || in_hw_interrupt)
        return;
    in_hw_interrupt = true;
    gaddr v2 = rd32(0x68);
    if (program_code(v2)) {
        interrupt_to(v2, 0x68); /* vector 26 */
    } else {
        static const int entry[3] = { 1, 0, 2 }; /* ext/status, transmit, receive */
        for (int ch = 1; ch >= 0; ch--) { /* A first, as the 8530's priority */
            for (int k = 0; k < 3; k++) {
                if (!(pend & (1 << (k + (ch == 1 ? 3 : 0)))))
                    continue;
                gaddr h = rd32(LM_Lvl2DT + (gaddr)((ch == 1 ? 4 : 0) + entry[k]) * 4);
                if (program_code(h)) {
                    gaddr off = ch == 1 ? 2 : 0;
                    time_interrupt_call(h, rd32(LM_SCCRd) + off, rd32(LM_SCCWr) + off);
                }
            }
        }
    }
    in_hw_interrupt = false;
}

/* Whether a VIA timer runs with its interrupt enabled: served every few
 * ms (the VBL and one-second interrupts come with the ticks). */
bool hw_in_flight(void)
{
    return nwindows && ((via.t1_on && (via.ier & ifT1)) || (via.t2_on && (via.ier & ifT2)));
}

void hw_pump(void)
{
    if (!nwindows)
        return;
    via_update();
    hw_sound_pump();
    toby_pump();
    via_interrupts();
    scc_interrupts();
    /* the mouse's steps, each an interrupt when the program takes them so
     * (a few dozen a pump: a quick move of the mouse) */
    if (quad_mouse() && (scc[0].wr[9] & 0x08) && (scc_ext_enabled(0) || scc_ext_enabled(1)))
        for (int i = 0; i < 48 && !(quad.ext[0] && scc_ext_enabled(0)) && !(quad.ext[1] && scc_ext_enabled(1)); i++) {
            if (!quad_step(true))
                break;
            scc_interrupts();
        }
}

/* ------------------------------------------------------------------ */
/* Boot */

void hw_boot(void)
{
    memset(g_hw_map, 0, sizeof g_hw_map);
    nwindows = 0;
    memset(&via, 0, sizeof via);
    memset(scc, 0, sizeof scc);
    memset(&iwm, 0, sizeof iwm);
    memset(&drive, 0, sizeof drive);
    memset(&wr, 0, sizeof wr);
    memset(spare_regs, 0, sizeof spare_regs);
    memset(&kbd, 0, sizeof kbd);
    kbd.second = -1;
    memset(&quad, 0, sizeof quad);
    memset(&adb, 0, sizeof adb);
    memset(&toby, 0, sizeof toby);
    scc_reset_channel(&scc[0]);
    scc_reset_channel(&scc[1]);
    via.ora = 0x7F;       /* main pages, full volume */
    via.orb = 0x80;       /* sound off */
    via.t1l = via.t2l = 0xFFFF;
    via.vbl_count = via.sec_count = 0;
    sound_ticks = 0;
    sound_last_valid = false;
    tramp = 0;
    in_hw_interrupt = false;
    default_level1 = rd32(0x64);
    g_hw_read = hw_read_cb;
    g_hw_write = hw_write_cb;

    const hw_profile *m = machine;
    if (m->compact_io) {
        map_window(0x00800000u, 0x00200000u, 1);                 /* SCC read: $800000-$9FFFFF */
        map_window(0x00A00000u, 0x00200000u, 2);                 /* SCC write: $A00000-$BFFFFF */
        map_window(0x00C00000u, 0x00200000u, 3);                 /* IWM: $C00000-$DFFFFF */
        map_window(0x00E80000u, 0x00080000u, 0);                 /* VIA: $E80000-$EFFFFF */
    } else {
        /* At $50Fxxxxx, and in 24-bit mode at $F0xxxx too, which the Mac
         * II's 24-bit map mirrored them at (a program switched to 32-bit
         * mode by SwapMMUMode reaches the first). */
        for (int pass = 0; pass < (g_mem_24bit ? 2 : 1); pass++) {
            gaddr io = (m->via & ~0x1FFFu) & (pass ? 0x00FFFFFFu : 0xFFFFFFFFu);
            map_window(io, 0x2000, 0);                           /* VIA 1 */
            map_window(io + 0x2000, 0x2000, 4);                  /* VIA 2 */
            map_window(io + ((m->scc_rd & ~0x1FFFu) - (m->via & ~0x1FFFu)), 0x2000, 2); /* SCC */
            map_window(io + ((m->iwm & ~0x1FFFu) - (m->via & ~0x1FFFu)), 0x2000, 3);    /* IWM */
            map_window(io + 0x14000, 0x2000, 5);                 /* the Apple Sound Chip */
        }
        /* the Mac II's video card's registers in slot 9, beside the screen */
        if (!strcmp(m->name, "macii") && g_mem_24bit && GA_SCREEN == 0x00900000u)
            map_window(TOBY_BASE, TOBY_LEN, 6);
    }
    wr32(LM_VIA, m->via);
    wr32(LM_SCCRd, m->scc_rd);
    wr32(LM_SCCWr, m->scc_wr);
    wr32(LM_IWM, m->iwm);
    /* ASCBase ($CC0): the Apple Sound Chip, as the ROM set it.  Programs
     * read its registers there: HyperCard 1.0.1 waits after a beep while
     * the chip's mode byte (+$801) says it is playing, and with ASCBase
     * left 0 read low memory there instead and waited for ever. */
    if (!m->compact_io)
        wr32(LM_ASC_BASE, (m->via & ~0x1FFFu) + 0x14000);
    wr16(LM_ROM85, m->rom85);
    /* HWCfgFlags and CPUFlag are machine.c's, from the processor run. */
    wr16(GA_ROM + 8, m->rom_version);
    if (chosen)
        wr16(LM_SysVersion, m->sys_version);
    wr8(LM_MBState, 0x80);
    if (m->via_sound) {
        /* The sound buffers at the top of RAM, the alternate $5C00 below
         * the main, as on a Plus. */
        sound_main = GAC_SOUND;
        sound_alt = GAC_SOUND - 0x5C00u;
        wr32(LM_SoundBase, sound_main);
        wr32(LM_ScrnBase, GA_SCREEN);
        compat_buffer = 0;
    } else {
        compat_buffer = rd32(LM_SoundBase);
    }
}

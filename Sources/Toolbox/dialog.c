/*
 * Dialog Manager.
 *
 * Alerts are shown by the host as native alerts, built from the ALRT and
 * DITL resources with ParamText substituted.  Without a host the default
 * button is chosen (and the message logged).
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "machine.h"
#include "tb_internal.h"

enum { itemButton = 4, itemStatText = 8, itemDisabled = 0x80 };

static gaddr resume_proc;
BB_HOST static machine_alert_fn alert_fn;
BB_HOST static void *alert_ctx;
static bool depth_alerts;
static int wanted_depth;
/* The last alert answered headless, and how often it came straight back. */
static bool have_answered;
static int16_t last_answered_id;
static char last_answered[sizeof ((machine_alert *)0)->message];
static unsigned repeats;
/* The alerts answered lately with no other wait between, each with how
 * often it came back: two alerts in turn (an installer's "disk error",
 * then "Reinstall or Quit?") are a cycle the same answers keep going. */
enum { NRECENT = 4 };
static struct {
    int16_t id;
    uint32_t hash;
    unsigned times;
} recent_alerts[NRECENT];
static int nrecent;

/* The option hint for the host (tb_option_hint): host-side, not saved. */
BB_HOST static struct {
    bool set;
    char option[32], value[32], why[256];
} hint;

void machine_set_depth_alerts(bool on) { depth_alerts = on; }

void tb_option_hint(const char *option, const char *value, const char *why)
{
    hint.set = true;
    snprintf(hint.option, sizeof hint.option, "%s", option);
    snprintf(hint.value, sizeof hint.value, "%s", value);
    snprintf(hint.why, sizeof hint.why, "%s", why);
    LOGF(LOG_UNIMPL, "%s: %s %s would do\n", why, option, value);
}

bool machine_option_hint(char *option, size_t optlen, char *value, size_t valuelen, char *why, size_t whylen)
{
    if (!hint.set)
        return false;
    snprintf(option, optlen, "%s", hint.option);
    snprintf(value, valuelen, "%s", hint.value);
    snprintf(why, whylen, "%s", hint.why);
    return true;
}
int machine_wanted_depth(void) { return wanted_depth; }

/* The depths an alert says a program runs at ("requires 256 colors", "set
 * your monitor to 16 colors (4 bit)", "only runs in Black and White, 4
 * color mode ..."), as a set of 1 << depth; 0 when it isn't about depth. */
uint64_t machine_alert_depths(const char *message)
{
    char m[1024];
    size_t n = 0;
    for (const char *p = message; *p && n < sizeof m - 1; p++)
        m[n++] = (char)tolower((unsigned char)*p);
    m[n] = 0;
    static const char *const asks[] = { "requir", "need", "must", "only", "set ", "switch", "at least", "find",
                                        "please", "greater than", "more than", "too ", "depth", NULL };
    bool asking = false;
    for (int i = 0; asks[i]; i++)
        asking |= strstr(m, asks[i]) != NULL;
    if (!asking)
        return 0;
    static const struct { const char *text; int depth; } words[] = {
        { "256", 8 }, { "8-bit", 8 }, { "8 bit", 8 },
        { "16 colo", 4 }, { "16-colo", 4 }, { "16 gr", 4 }, { "16 shade", 4 }, { "4-bit", 4 }, { "4 bit", 4 },
        { "4 colo", 2 }, { "4-colo", 2 }, { "4 gr", 2 }, { "2-bit", 2 }, { "2 bit", 2 },
        { "thousands", 16 }, { "16-bit", 16 }, { "16 bit", 16 },
        { "millions", 32 }, { "24-bit", 32 }, { "24 bit", 32 }, { "32-bit", 32 }, { "32 bit", 32 },
        { "black and white", 1 }, { "black & white", 1 }, { "b&w", 1 }, { "monochrome", 1 },
        { "2-colo", 1 }, { "2 colo", 1 }, { "1-bit", 1 }, { "1 bit", 1 },
        /* in words: Dark Castle's "set the main screen to two colors" */
        { "two colo", 1 }, { "four colo", 2 }, { "sixteen colo", 4 },
    };
    uint64_t set = 0;
    for (size_t i = 0; i < sizeof words / sizeof words[0]; i++) {
        for (const char *p = strstr(m, words[i].text); p; p = strstr(p + 1, words[i].text)) {
            const char *after = p + strlen(words[i].text);
            while (*after == ' ' || *after == '-')
                after++;
            /* "32 Bit QuickDraw", "32-bit addressing": not a depth. */
            if (!strncmp(after, "quickdraw", 9) || !strncmp(after, "address", 7) || !strncmp(after, "clean", 5))
                continue;
            /* "16 colors" is not "6 colors"; "256" not "56". */
            if (p > m && isdigit((unsigned char)p[-1]))
                continue;
            set |= 1ull << words[i].depth;
        }
    }
    return set;
}

/* A program that refuses the screen's depth before anyone has seen it
 * run: when the host allows, the run ends here, without the alert, and
 * the host starts it again at the depth it asked for (the highest of
 * those it names up to 256 colours, as games mostly mean).  Returns
 * whether it did. */
bool depth_alert(const char *message)
{
    uint64_t set = machine_alert_depths(message);
    if (!set || (set & (1ull << qd_screen_depth())))
        return false;
    int pick = 0;
    for (int d = 1; d <= 32; d <<= 1) {
        if ((set & (1ull << d)) && (d <= 8 || !(set & 0x1FF)))
            pick = d;
    }
    if (!depth_alerts) {
        /* The alert is shown (the depth was chosen, or the run can't start
         * again): the host says which depth to set when the run ends. */
        char depth[8], why[64];
        snprintf(depth, sizeof depth, "%d", pick);
        snprintf(why, sizeof why, "it asked for depth %d at %d", pick, qd_screen_depth());
        tb_option_hint("depth", depth, why);
        return false;
    }
    wanted_depth = pick;
    LOGF(LOG_UNIMPL, "alert asks for depth %d: %s\n", pick, message);
    /* The run ends here, to start again at that depth: the resource files
     * the program changed are written, as when it quits.  (ChordLab makes
     * its preferences file and adds the settings before the alert; left
     * empty, the second run read its settings through a nil handle.) */
    rm_update_all();
    cpu_halt(g_cpu, "asks for depth %d", pick);
    return true;
}

/* ---- Alerts that refuse the system or CarbonLib version ---- */

/* A version as Gestalt has it ("9.0.4" 0x0904) at p, its length in *len;
 * -1 when there is none. */
static int32_t version_at(const char *p, int *len)
{
    const char *q = p;
    int parts[3] = { 0 }, n = 0;
    while (n < 3 && isdigit((unsigned char)*q)) {
        int v = 0;
        while (isdigit((unsigned char)*q))
            v = v * 10 + (*q++ - '0');
        parts[n++] = v;
        if (*q != '.' || !isdigit((unsigned char)q[1]))
            break;
        q++;
    }
    if (!n || parts[0] > 15 || parts[1] > 9 || parts[2] > 9)
        return -1;
    *len = (int)(q - p);
    return parts[0] << 8 | parts[1] << 4 | parts[2];
}

static void version_text(int32_t v, char *out, size_t n)
{
    if (v & 0xF)
        snprintf(out, n, "%d.%d.%d", v >> 8, v >> 4 & 0xF, v & 0xF);
    else
        snprintf(out, n, "%d.%d", v >> 8, v >> 4 & 0xF);
}

/* What an alert asks of a kind of version after one of its names ("Mac OS
 * 9.0 or later", "CarbonLib version 1.2.5 or newer", "Mac OS version 9.0.4
 * to 9.2 required"): the least and the most it takes (-1: no bound).
 * Whether it asks at all. */
static bool asks_version(const char *m, const char *const *names, int32_t *least, int32_t *most)
{
    for (int k = 0; names[k]; k++) {
        for (const char *p = strstr(m, names[k]); p; p = strstr(p + 1, names[k])) {
            if (p > m && isalpha((unsigned char)p[-1])) /* "photos 3", not an OS */
                continue;
            const char *q = p + strlen(names[k]);
            while (*q == ' ' || *q == '>' || *q == '=')
                q++;
            if (!strncmp(q, "version", 7))
                q += 7;
            while (*q == ' ' || *q == 'v')
                q++;
            int len;
            int32_t v = version_at(q, &len);
            if (v < 0)
                continue;
            q += len;
            while (*q == ' ')
                q++;
            *least = v, *most = -1;
            int len2;
            int32_t v2;
            if ((!strncmp(q, "to ", 3) && (v2 = version_at(q + 3, &len2)) >= v) ||
                (*q == '-' && (v2 = version_at(q + 1, &len2)) >= v)) {
                /* "9.0.4 to 9.2": through every 9.2.x */
                *most = v2 & 0xF ? v2 : v2 | 0xF;
                return true;
            }
            /* "or earlier", "or older": that one at most */
            if (strstr(q, "or earlier") == q || strstr(q, "or older") == q || strstr(q, "or lower") == q)
                *least = -1, *most = v;
            return true;
        }
    }
    return false;
}

/* Whether a refusal asks for Mac OS X itself ("requires Mac OS X"), not
 * refusing to run on it ("cannot run under Mac OS X"). */
static bool wants_os_x(const char *m)
{
    static const char *const names[] = { "mac os x", "macos x", "mac osx", "macosx", NULL };
    for (int k = 0; names[k]; k++)
        for (const char *p = strstr(m, names[k]); p; p = strstr(p + 1, names[k])) {
            const char *q = p + strlen(names[k]);
            if (isalnum((unsigned char)*q) && !isdigit((unsigned char)*q))
                continue;
            size_t back = (size_t)(p - m) < 40 ? (size_t)(p - m) : 40;
            char before[48];
            memcpy(before, p - back, back);
            before[back] = 0;
            if (strstr(before, "not ") || strstr(before, "n't") || strstr(before, "classic"))
                continue;
            if (strstr(before, "requir") || strstr(before, "need") || strstr(before, "only") ||
                strstr(before, "must"))
                return true;
        }
    return false;
}

/* An alert that refuses the system or CarbonLib version the run says
 * (FontBook 3.9's "requires MacOS 9 or later", Live Channel's "Version 1.1
 * to 1.4 required"): the setting that gives a version it takes is the
 * option hint (tb_option_hint), said when the run ends.  A Carbon
 * program that "requires Mac OS X" is pointed at system 10.1, which
 * CarbonLib's calls can stand for. */
static void version_alert(const char *message)
{
    char m[1024];
    size_t n = 0;
    for (const char *p = message; *p && n < sizeof m - 1; p++)
        m[n++] = (char)tolower((unsigned char)*p);
    m[n] = 0;
    /* A refusal, not a note ("MacOS 8 to 9.1 users should use PhotoGrid 2"). */
    static const char *const refusing[] = { "requir", "need", "must", "cannot", "can't", "can not", "only",
                                            "sorry", "not supported", "have to", "won't run", "will not run" };
    bool refuses = false;
    for (size_t i = 0; i < sizeof refusing / sizeof refusing[0] && !refuses; i++)
        refuses = strstr(m, refusing[i]) != NULL;
    if (!refuses)
        return;
    uint32_t sys_now;
    if (g_ppc_mode && wants_os_x(m) && !tb_Gestalt(0x73797376 /* 'sysv' */, &sys_now) && sys_now < 0x1000) {
        tb_option_hint("system", "10.1", "an alert refused the system version: it wants Mac OS X");
        return;
    }
    static const char *const carbon[] = { "carbonlib", "carbon", NULL };
    static const char *const sys[] = { "mac os", "macos", "system software", "system", "os", NULL };
    struct { const char *const *names; uint32_t sel; const char *option, *what; int32_t lo, hi; } kinds[] = {
        { carbon, 0x63626F6E /* 'cbon' */, "carbonlib", "CarbonLib", 0x0100, 0x0160 },
        { sys, 0x73797376 /* 'sysv' */, "system", "system", 0x0600, 0x0922 },
    };
    for (size_t k = 0; k < sizeof kinds / sizeof kinds[0]; k++) {
        int32_t least, most;
        uint32_t now;
        if (!asks_version(m, kinds[k].names, &least, &most) || tb_Gestalt((int32_t)kinds[k].sel, &now))
            continue;
        int32_t want = least >= 0 && (int32_t)now < least ? least : most >= 0 && (int32_t)now > most ? most : -1;
        if (want < 0)
            continue;
        if (want > kinds[k].hi && least >= 0 && least <= kinds[k].hi && (most < 0 || most >= kinds[k].hi))
            want = kinds[k].hi;
        if (want == most && (want & 0xF) == 0xF) /* a range's end: its last release we can say */
            want = want > kinds[k].hi ? kinds[k].hi : want & ~0xF;
        if (want < kinds[k].lo || want > kinds[k].hi)
            continue; /* Mac OS X, or a CarbonLib that never was */
        char v[16], why[96];
        version_text(want, v, sizeof v);
        snprintf(why, sizeof why, "an alert refused the %s version: it wants %s %s", kinds[k].what, kinds[k].what, v);
        tb_option_hint(kinds[k].option, v, why);
        return;
    }
}

void machine_set_alert_handler(machine_alert_fn fn, void *ctx)
{
    alert_fn = fn;
    alert_ctx = ctx;
}

/* The standard alert sound procedure, pascal (sound: INTEGER): that many
 * beeps (0 to 3). ErrorSound replaces it in DABeeper. */
static void standard_beeper(cpu68k *c, uint16_t tw)
{
    uint32_t ret = cpu_pop32(c);
    int16_t n = (int16_t)cpu_pop16(c);
    cpu_push32(c, ret);
    for (int i = 0; i < n && i < 3; i++)
        tb_SysBeep(30);
}

void dialog_reset(void)
{
    have_answered = false;
    nrecent = 0;
    wanted_depth = 0; /* a new boot: nothing asked yet */
    hint.set = false;
    repeats = 0;
    wr32(LM_DABeeper, native_register(standard_beeper, "StandardBeeper", 0));
}

void tb_InitDialogs(gaddr rp)
{
    resume_proc = rp;
    wr32(LM_ResumeProc, rp);
    wr16(LM_ANumber, 0);
    wr16(LM_ACount, (uint16_t)-1);
    wr16(LM_DlgFont, 0);
}

/* SetDialogFont: the font new dialogs' text items take. */
void tb_SetDialogFont(int16_t i) { wr16(LM_DlgFont, (uint16_t)i); }

void tb_ParamText(gaddr p0, gaddr p1, gaddr p2, gaddr p3)
{
    gaddr params[4] = { p0, p1, p2, p3 };
    for (int i = 0; i < 4; i++) {
        gaddr slot = LM_DAStrings + (uint32_t)i * 4;
        gaddr h = rd32(slot);
        if (!params[i]) /* NIL leaves the string alone */
            continue;
        if (g_log_mask & LOG_TRAPS) {
            char text[256];
            pstr_to_c(params[i], text, sizeof text);
            log_printf("  ^%d = %s\n", i, text);
        }
        if (h)
            tb_SetString(h, params[i]);
        else
            wr32(slot, tb_NewString(params[i]));
    }
}

/* GetParamText: the ParamText strings, into those of the four not NIL. */
void tb_GetParamText(gaddr p0, gaddr p1, gaddr p2, gaddr p3)
{
    gaddr out[4] = { p0, p1, p2, p3 };
    for (int i = 0; i < 4; i++) {
        if (!out[i])
            continue;
        gaddr h = rd32(LM_DAStrings + (uint32_t)i * 4);
        if (h && rd32(h))
            gmemcpy(out[i], rd32(h), (uint32_t)rd8(rd32(h)) + 1);
        else
            wr8(out[i], 0);
    }
}

/* Append MacRoman text, replacing ^0..^3 with the ParamText strings. */
size_t append_text(char *out, size_t n, size_t cap, const uint8_t *s, size_t len)
{
    for (size_t i = 0; i < len && n + 1 < cap; i++) {
        if (s[i] == '^' && i + 1 < len && s[i + 1] >= '0' && s[i + 1] <= '3') {
            gaddr h = rd32(LM_DAStrings + (uint32_t)(s[i + 1] - '0') * 4);
            if (h && rd32(h)) {
                uint32_t pl = rd8(rd32(h));
                for (uint32_t j = 0; j < pl && n + 1 < cap; j++)
                    out[n++] = (char)rd8(rd32(h) + 1 + j);
            }
            i++;
        } else {
            out[n++] = (char)s[i];
        }
    }
    out[n] = 0;
    return n;
}

/* Fill an alert description from a DITL; returns false if there is none. */
static bool read_items(int16_t ditl_id, machine_alert *a)
{
    gaddr h = tb_GetResource((int32_t)fourcc("DITL"), ditl_id);
    if (!h || !rd32(h))
        return false;
    gaddr p = rd32(h);
    int count = (int16_t)rd16(p) + 1;
    uint32_t off = 2;
    size_t tn = 0;
    for (int item = 1; item <= count; item++) {
        uint8_t type = rd8(p + off + 12) & 0x7F;
        uint8_t len = rd8(p + off + 13);
        gaddr data = p + off + 14;
        uint8_t text[256];
        gget(text, data, len);
        if (type == itemStatText && len) {
            if (tn) {
                tn = append_text(a->message, tn, sizeof a->message, (const uint8_t *)"\r\r", 2);
            }
            tn = append_text(a->message, tn, sizeof a->message, text, len);
        } else if (type == itemButton && a->nbuttons < (int)(sizeof a->buttons / sizeof a->buttons[0])) {
            machine_alert_button *b = &a->buttons[a->nbuttons++];
            b->item = (int16_t)item;
            append_text(b->title, 0, sizeof b->title, text, len);
        }
        off += 14 + ((len + 1u) & ~1u);
    }
    return true;
}

static int16_t headless_answer(int16_t id, const machine_alert *a, int16_t default_item);

/* The alerts answered so far, by the host or headless (dialogs.c tells a
 * dialog that comes straight back from one shown since). */
BB_HOST static unsigned answered;

unsigned dialog_alerts_answered(void) { return answered; }

static int ask_host(const machine_alert *a)
{
    answered++;
    return alert_fn(a, alert_ctx);
}

bool dialog_host_alerts(void) { return alert_fn != NULL; }

/* A program's dialog the host is to show as an alert (dialogs.c): with a
 * host, or headless with BLUEBOX_NATIVE_DIALOGS=headless, answered as a
 * headless alert is (to see which dialogs would be shown so). */
bool dialog_native_host(void)
{
    if (alert_fn)
        return true;
    const char *e = getenv("BLUEBOX_NATIVE_DIALOGS");
    return e && !strcmp(e, "headless");
}

int dialog_native_answer(machine_alert *a)
{
    if (alert_fn)
        return ask_host(a);
    return headless_answer(0, a, a->default_item);
}

/* Ask the host to show an alert; false if there is no host to ask. */
bool dialog_host_alert(machine_alert *a, int *result)
{
    if (!alert_fn)
        return false;
    *result = ask_host(a);
    return true;
}

/* Headless, the user's answer to an alert: its default button, or the
 * first button when the default item is none (SpaceInvader's nag has a
 * hidden text first, and puts itself up again for anything but its OK).
 * A person seeing the same alert come straight back would not keep
 * giving the same answer: MidiPhone's "No response from the modem" asks
 * to Try Again for ever.  So the same alert again, with no other wait for
 * input between, gets the next answer in turn: Cancel, then the other
 * buttons in order, then the default again; so does one that comes back
 * after another alert or two. */
static int16_t headless_answer(int16_t id, const machine_alert *a, int16_t default_item)
{
    unsigned in_row = machine_idle_answered(); /* the user's answer is the wait for input */
    answered++;
    int order[8], n = 0, first = -1, cancel = -1;
    for (int i = 0; i < a->nbuttons; i++) {
        if (a->buttons[i].item == default_item)
            first = i;
        else if (cancel < 0 && strcasecmp(a->buttons[i].title, "Cancel") == 0)
            cancel = i;
    }
    if (first < 0 && a->nbuttons)
        first = 0;
    if (first < 0)
        return default_item;
    order[n++] = first;
    if (cancel >= 0)
        order[n++] = cancel;
    for (int i = 0; i < a->nbuttons; i++) {
        if (i != first && i != cancel)
            order[n++] = i;
    }
    /* Straight back, or back after another alert or two (a cycle of
     * them, IntelliBots' installer's "disk error" then "Reinstall?"),
     * with no other wait for input between. */
    uint32_t hash = 2166136261u;
    for (const char *t = a->message; *t; t++)
        hash = (hash ^ (uint8_t)*t) * 16777619u;
    if (in_row <= 1)
        nrecent = 0;
    int k = 0;
    while (k < nrecent && (recent_alerts[k].id != id || recent_alerts[k].hash != hash))
        k++;
    if (k == nrecent) {
        if (nrecent == NRECENT)
            memmove(&recent_alerts[0], &recent_alerts[1], (size_t)--nrecent * sizeof recent_alerts[0]);
        k = nrecent++;
        recent_alerts[k].id = id;
        recent_alerts[k].hash = hash;
        recent_alerts[k].times = 0;
    } else {
        recent_alerts[k].times++;
    }
    repeats = recent_alerts[k].times;
    have_answered = true;
    last_answered_id = id;
    memcpy(last_answered, a->message, sizeof last_answered);
    return a->buttons[order[repeats % (unsigned)n]].item;
}

static int16_t run_alert(int16_t id, int kind)
{
    gaddr alrt = tb_GetResource((int32_t)fourcc("ALRT"), id);
    if (!alrt || !rd32(alrt))
        return -1;
    int16_t ditl = (int16_t)rd16(rd32(alrt) + 8);
    uint16_t stages = rd16(rd32(alrt) + 10);

    /* Repeated alerts move through the stages (ACount 0..3). */
    int16_t count = (int16_t)rd16(LM_ACount);
    if ((int16_t)rd16(LM_ANumber) != id)
        count = 0;
    else if (count < 3)
        count++;
    wr16(LM_ANumber, (uint16_t)id);
    wr16(LM_ACount, (uint16_t)count);
    unsigned stage = (stages >> (count * 4)) & 0xF;
    int16_t default_item = (stage & 8) ? 2 : 1;
    if ((stage & 3) && rd32(LM_DABeeper)) { /* the stage's sound, through the sound procedure */
        gaddr sp0 = g_cpu->a[7];
        cpu_push16(g_cpu, (uint16_t)(stage & 3));
        guest_call(rd32(LM_DABeeper));
        guest_result(sp0, 0);
    }
    if (!(stage & 4)) /* no alert box at this stage */
        return -1;

    machine_alert a;
    memset(&a, 0, sizeof a);
    a.kind = kind;
    a.default_item = default_item;
    if (!read_items(ditl, &a))
        return -1;
    for (int i = 0; i < a.nbuttons; i++) {
        if (a.buttons[i].item == default_item)
            a.buttons[i].is_default = true;
    }
    int16_t result = default_item;
    if (depth_alert(a.message))
        return result;
    version_alert(a.message);
    if (alert_fn) {
        int r = ask_host(&a);
        if (r > 0)
            result = (int16_t)r;
        else if (drain_abandon()) /* the host closed it for a drain: shown again after resuming */
            return result;
    } else {
        LOGF(LOG_UNIMPL, "alert %d: %s\n", id, a.message);
        result = headless_answer(id, &a, default_item);
    }
    wm_modal_closed();
    return result;
}

/* StandardAlert (the Appearance Manager's): the error and its explanation,
 * with the buttons an AlertStdAlertParamRec (mac68k layout) asks for, or
 * just OK.  The item hit: 1 OK, 2 Cancel, 3 the other button. */
int16_t dialog_standard_alert(int16_t type, gaddr error, gaddr explanation, gaddr param, gaddr item_hit)
{
    static const int kinds[] = { MACHINE_ALERT_STOP, MACHINE_ALERT_NOTE, MACHINE_ALERT_CAUTION, MACHINE_ALERT_PLAIN };
    machine_alert a;
    memset(&a, 0, sizeof a);
    a.kind = type >= 0 && type <= 3 ? kinds[type] : MACHINE_ALERT_PLAIN;
    size_t n = 0;
    if (error && rd8(error)) {
        uint8_t t[256];
        gget(t, error + 1, rd8(error));
        n = append_text(a.message, n, sizeof a.message, t, rd8(error));
    }
    if (explanation && rd8(explanation)) {
        uint8_t t[256];
        gget(t, explanation + 1, rd8(explanation));
        if (n)
            n = append_text(a.message, n, sizeof a.message, (const uint8_t *)"\r\r", 2);
        n = append_text(a.message, n, sizeof a.message, t, rd8(explanation));
    }
    static const char *const standard[] = { "OK", "Cancel", "Don\xD5t Save" }; /* MacRoman apostrophe */
    int16_t default_item = 1;
    for (int k = 0; k < 3; k++) {
        gaddr title = k == 0 ? 0xFFFFFFFFu : 0;
        if (param)
            title = rd32(param + 6 + (uint32_t)k * 4); /* defaultText, cancelText, otherText */
        if (!title)
            continue;
        machine_alert_button *b = &a.buttons[a.nbuttons++];
        b->item = (int16_t)(k + 1);
        if (title == 0xFFFFFFFFu) {
            append_text(b->title, 0, sizeof b->title, (const uint8_t *)standard[k], strlen(standard[k]));
        } else {
            uint8_t t[256];
            gget(t, title + 1, rd8(title));
            append_text(b->title, 0, sizeof b->title, t, rd8(title));
        }
    }
    if (!a.nbuttons) { /* none asked for: OK */
        a.buttons[a.nbuttons].item = 1;
        append_text(a.buttons[a.nbuttons++].title, 0, sizeof a.buttons[0].title, (const uint8_t *)"OK", 2);
    }
    if (param && rd16(param + 18))
        default_item = (int16_t)rd16(param + 18);
    a.default_item = default_item;
    for (int i = 0; i < a.nbuttons; i++)
        a.buttons[i].is_default = a.buttons[i].item == default_item;
    int16_t result = default_item;
    version_alert(a.message);
    if (alert_fn) {
        int r = ask_host(&a);
        if (r > 0)
            result = (int16_t)r;
    } else {
        LOGF(LOG_UNIMPL, "alert standard: %s\n", a.message);
        result = headless_answer(0, &a, default_item);
    }
    wm_modal_closed();
    if (item_hit)
        wr16(item_hit, (uint16_t)result);
    return noErr;
}

/* An alert of Blue Box's own making: the message (MacRoman, CR between
 * paragraphs) and an OK button (MacDialogsLib's about box). */
void dialog_message_alert(int kind, const char *message)
{
    machine_alert a;
    memset(&a, 0, sizeof a);
    a.kind = kind;
    append_text(a.message, 0, sizeof a.message, (const uint8_t *)message, strlen(message));
    a.default_item = 1;
    a.nbuttons = 1;
    a.buttons[0].item = 1;
    a.buttons[0].is_default = true;
    append_text(a.buttons[0].title, 0, sizeof a.buttons[0].title, (const uint8_t *)"OK", 2);
    if (alert_fn) {
        ask_host(&a);
    } else {
        LOGF(LOG_UNIMPL, "alert: %s\n", a.message);
        headless_answer(0, &a, 1);
    }
    wm_modal_closed();
}

int16_t tb_StandardAlert(int16_t type, gaddr error, gaddr explanation, gaddr param, gaddr item_hit)
{
    return dialog_standard_alert(type, error, explanation, param, item_hit);
}

int16_t tb_Alert(int16_t id, gaddr fp) { return run_alert(id, MACHINE_ALERT_PLAIN); }
int16_t tb_StopAlert(int16_t id, gaddr fp) { return run_alert(id, MACHINE_ALERT_STOP); }
int16_t tb_NoteAlert(int16_t id, gaddr fp) { return run_alert(id, MACHINE_ALERT_NOTE); }
int16_t tb_CautionAlert(int16_t id, gaddr fp) { return run_alert(id, MACHINE_ALERT_CAUTION); }
void tb_ErrorSound(gaddr sp) { wr32(LM_DABeeper, sp); }
int16_t tb_GetAlertStage(void) { return (int16_t)rd16(LM_ACount); }
void tb_ResetAlertStage(void) { wr16(LM_ACount, (uint16_t)-1); }

/* Loading dialog and alert resources ahead of time: nothing to do now. */
void tb_CouldDialog(int16_t id) {}
void tb_FreeDialog(int16_t id) {}
void tb_CouldAlert(int16_t id) {}
void tb_FreeAlert(int16_t id) {}

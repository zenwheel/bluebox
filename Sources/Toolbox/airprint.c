/*
 * The Chooser's AirPrint device: printers on the local network that
 * advertise themselves by Bonjour as AirPrint (IPP Everywhere) printers,
 * printed to straight over IPP, without the host setting up a print queue
 * for them.  The host does the network's part (machine_set_airprint_host):
 * it browses, it asks a printer what it can do, and it sends the job; this
 * is the Chooser's side and what is kept.
 *
 * What each printer is set to (two-sided, black and white, which paper
 * when the job's own size is not one it has) is kept in "AirPrint Prefs"
 * in the Preferences folder, as LaserWriter 8 kept its printers in its
 * own: an 'APop' resource for each printer named by its service name
 * (MacRoman), holding the IPP attributes as "name=keyword" pairs joined
 * by ';', which go with each job as machine_print_job's options.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "chooser.h"
#include "lw.h"
#include "tb_internal.h"
#include "trap.h"

static const char PREFS[] = "AirPrint Prefs";
static const uint32_t TYPE_OPTS = 0x41506F70; /* 'APop' */

BB_HOST static machine_net_printers_fn list_fn;
BB_HOST static machine_net_printer_info_fn info_fn;
BB_HOST static void *host_ctx;

void machine_set_airprint_host(machine_net_printers_fn list, machine_net_printer_info_fn info, void *ctx)
{
    list_fn = list;
    info_fn = info;
    host_ctx = ctx;
}

bool airprint_available(void) { return list_fn != NULL; }

int airprint_list(machine_net_printer *out, int max)
{
    if (!list_fn || max <= 0)
        return 0;
    memset(out, 0, sizeof *out * (size_t)max);
    int n = list_fn(out, max, host_ctx);
    if (n < 0)
        n = 0;
    if (n > max)
        n = max;
    for (int i = 0; i < n; i++) {
        out[i].name[sizeof out[i].name - 1] = 0;
        out[i].make[sizeof out[i].make - 1] = 0;
        out[i].location[sizeof out[i].location - 1] = 0;
        out[i].uri[sizeof out[i].uri - 1] = 0;
    }
    return n;
}

int machine_airprint_printers(machine_net_printer *out, int max) { return airprint_list(out, max); }

bool airprint_info(const char *name, machine_net_printer_info *out)
{
    memset(out, 0, sizeof *out);
    if (!info_fn) {
        snprintf(out->error, sizeof out->error, "there is no network here");
        return false;
    }
    bool ok = info_fn(name, out, host_ctx);
    out->make_model[sizeof out->make_model - 1] = 0;
    out->state[sizeof out->state - 1] = 0;
    out->formats[sizeof out->formats - 1] = 0;
    out->error[sizeof out->error - 1] = 0;
    if (out->npapers < 0)
        out->npapers = 0;
    if (out->npapers > 32)
        out->npapers = 32;
    return ok;
}

/* ---- What each printer is set to ---- */

static void prefs_name(const char *utf8, char *out, size_t size)
{
    uint8_t m[256];
    size_t n = utf8_to_macroman(utf8, m, 255);
    if (n >= size)
        n = size - 1;
    memcpy(out, m, n);
    out[n] = 0;
}

void airprint_options(const char *name, char *out, size_t size)
{
    out[0] = 0;
    char key[256];
    prefs_name(name, key, sizeof key);
    size_t n = 0;
    uint8_t *b = kit_prefs_get(PREFS, TYPE_OPTS, 0, key, &n);
    if (b)
        snprintf(out, size, "%.*s", (int)n, (const char *)b);
    bb_free(b);
}

void airprint_set_options(const char *name, const char *opts)
{
    char key[256];
    prefs_name(name, key, sizeof key);
    kit_prefs_put(PREFS, TYPE_OPTS, 0, key, opts, strlen(opts));
    LOGF(LOG_TRAPS, "  Chooser: AirPrint \"%s\": %s\n", name, opts[0] ? opts : "(its defaults)");
}

/* One attribute of an options string ("" when it isn't there). */
void airprint_option(const char *opts, const char *attr, char *out, size_t size)
{
    out[0] = 0;
    size_t al = strlen(attr);
    for (const char *p = opts; p && *p;) {
        const char *end = strchr(p, ';');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        if (len > al && !strncmp(p, attr, al) && p[al] == '=') {
            snprintf(out, size, "%.*s", (int)(len - al - 1), p + al + 1);
            return;
        }
        p = end ? end + 1 : NULL;
    }
}

/* ---- Setup… ---- */

/* An IPP keyword as words: "two-sided-long-edge" "two sided long edge",
 * a PWG paper name "na_letter_8.5x11in" as "letter (8.5x11in)". */
static void paper_words(const char *pwg, char *out, size_t size)
{
    const char *u1 = strchr(pwg, '_'), *u2 = u1 ? strrchr(pwg, '_') : NULL;
    if (u1 && u2 && u2 > u1)
        snprintf(out, size, "%.*s (%s)", (int)(u2 - u1 - 1), u1 + 1, u2 + 1);
    else
        snprintf(out, size, "%s", pwg);
}

static void info_text(const char *name, const machine_net_printer_info *in, bool ok, char *out, size_t size)
{
    char utf8[1400];
    if (!ok) {
        snprintf(utf8, sizeof utf8, "The printer can\xE2\x80\x99t be asked: %s.", in->error[0] ? in->error : "no answer");
    } else {
        char def[120] = "";
        if (in->paper_default[0])
            paper_words(in->paper_default, def, sizeof def);
        snprintf(utf8, sizeof utf8,
                 "Name: %.100s\rMake and model: %s\rState: %s\rPrints: %s%s\rPapers: %d%s%s%s\rDocument formats: %s",
                 name, in->make_model[0] ? in->make_model : "(not said)", in->state[0] ? in->state : "(not said)",
                 in->color ? "colour" : "black and white", in->duplex ? ", on both sides" : ", on one side",
                 in->npapers, def[0] ? ", " : "", def, def[0] ? " at first" : "", in->formats);
    }
    uint8_t m[1400];
    size_t n = utf8_to_macroman(utf8, m, size - 1 < sizeof m - 1 ? size - 1 : sizeof m - 1);
    memcpy(out, m, n);
    out[n] = 0;
}

/* The dialog: what the printer says it can do, and what it is set to
 * (both sides, black and white).  True if OK changed them. */
bool airprint_setup_dialog(const char *name, const char *shown)
{
    char head[300];
    snprintf(head, sizeof head, "\xD2%s\xD3", shown);
    kit_item items[] = {
        { 236, 362, 256, 440, KIT_BUTTON, "OK" },
        { 236, 270, 256, 348, KIT_BUTTON, "Cancel" },
        { 13, 13, 45, 45, KIT_USER, "" },
        { 236, 13, 256, 129, KIT_BUTTON, "Update Info" },
        { 13, 58, 29, 389, KIT_STATIC, "AirPrint Printer:" },
        { 31, 58, 47, 437, KIT_STATIC, head },
        { 58, 13, 162, 437, KIT_STATIC, "" },
        { 172, 26, 190, 300, KIT_CHECK, "Print on both sides of the paper" },
        { 194, 26, 212, 300, KIT_CHECK, "Print in black and white" },
    };
    gaddr port = qd_port();
    kit_set_icon(chooser_airprint_icon());
    gaddr d = kit_dialog(items, 9, 454, 270);
    if (!d) {
        kit_set_icon(0);
        return false;
    }
    char opts[256], v[64];
    airprint_options(name, opts, sizeof opts);
    airprint_option(opts, "sides", v, sizeof v);
    kit_set_value(d, 8, v[0] && strcmp(v, "one-sided"));
    airprint_option(opts, "print-color-mode", v, sizeof v);
    kit_set_value(d, 9, !strcmp(v, "monochrome"));
    bool changed = false;
    for (bool ask = true;;) {
        if (ask) {
            machine_net_printer_info info;
            bool ok = airprint_info(name, &info);
            char text[1400];
            info_text(name, &info, ok, text, sizeof text);
            kit_set_text(d, 7, text);
            /* what it can't do isn't offered (left as it was when it couldn't be asked) */
            if (ok) {
                kit_enable(d, 8, info.duplex);
                kit_enable(d, 9, info.color);
                if (!info.duplex)
                    kit_set_value(d, 8, 0);
            }
            ask = false;
        }
        int hit = kit_run(d, 1, 2);
        if (hit == 1) {
            char out[256] = "";
            if (kit_value(d, 8))
                snprintf(out, sizeof out, "sides=two-sided-long-edge");
            if (kit_value(d, 9))
                snprintf(out + strlen(out), sizeof out - strlen(out), "%sprint-color-mode=monochrome",
                         out[0] ? ";" : "");
            if (strcmp(out, opts)) {
                airprint_set_options(name, out);
                changed = true;
            }
            break;
        }
        if (hit == 2 || g_cpu->halted)
            break;
        if (hit == 4)
            ask = true;
        if (hit == 8 || hit == 9)
            kit_set_value(d, hit, !kit_value(d, hit));
    }
    kit_close(d, port);
    kit_set_icon(0);
    return changed;
}

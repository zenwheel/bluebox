/*
 * QuickTime effects' parameters (QuickTime 3 and 4): their descriptions,
 * the standard parameter dialog that edits them, and their values as the
 * effects read them.
 *
 * An effect describes its parameters in an atom container: in its root,
 * 'name' (the parameters' name), 'what' (the effect's type), 'srcs' (its
 * sources), the '©nam'/'©cpy'/'©inf' information, 'enum' lists, then for
 * each parameter, by its ID: 'type' (ParameterAtomTypeAndID: the atom the
 * value goes in, its ID, flags and name), 'data' (its data type: long,
 * Fixed, RGB colour, double, 'text', 'enum', 'bool'), 'rang' (its range
 * record), 'ditl' (how it is edited: 'edit', 'long', 'fixd', 'doub',
 * 'popu', 'radi', 'chex', 'cntl', 'pick'...; 'divi' a group), 'dflt' (its
 * default: a value, or 'twnt' and 'data' atoms, a tween of it over the
 * effect).  Components keep it in an 'atms' resource
 * (ImageCodecGetParameterListHandle), which QuickTime turns into the
 * container (ImageCodecGetParameterList).  The resource's form, as Buena
 * Software's Effects Pack 3 (2000) has it: a count of atoms, then each
 * atom's type, ID, child count and item count, its items (a type, 'long',
 * 'shrt', 'osty', 'doub', 'str '..., and its value as a Pascal string of
 * text), then its children.  Our effects' descriptions are written in
 * that form too.
 *
 * A parameter's value is the atom of its type and ID in the parameters
 * (an effect track's sample, an effect sequence's frame): its data, or a
 * tween over the effect ('twnt' and 'data'), taken at the point the
 * effect has reached.
 *
 * The dialog: the effects to choose from (when more than one) on the
 * left, the chosen one's parameters on the right, edited as their
 * descriptions say (numbers in edit fields, a tweened number's start and
 * end, check boxes, a radio button for each of a short list's values, a
 * colour through the Color Picker).  OK keeps them in the parameters.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "qd_internal.h"
#include "qt_atoms.h"
#include "qt_codec.h"
#include "qt_comp.h"
#include "qt_errors.h"
#include "qt_tween.h"
#include "tb_internal.h"

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v; }
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8), p[1] = (uint8_t)v; }

/* ---- Growing byte buffers ---- */

typedef struct {
    uint8_t *b;
    size_t n, cap;
    bool bad;
} buf;

static void more(buf *w, const void *p, size_t n)
{
    if (w->bad)
        return;
    if (w->n + n > w->cap) {
        size_t cap = (w->cap ? w->cap * 2 : 256) + n;
        uint8_t *b = bb_realloc(w->b, cap, BB_BYTES);
        if (!b) {
            w->bad = true;
            return;
        }
        w->b = b, w->cap = cap;
    }
    memcpy(w->b + w->n, p, n);
    w->n += n;
}

static void more32(buf *w, uint32_t v)
{
    uint8_t b[4];
    put32(b, v);
    more(w, b, 4);
}

/* ---- 'atms' resources to atom containers ---- */

/* One item's value (its text) as the data it stands for. */
static void item_data(buf *w, uint32_t type, const uint8_t *text, uint8_t len)
{
    char s[256];
    memcpy(s, text, len);
    s[len] = 0;
    uint8_t b[8];
    switch (type) {
    case 0x6C6F6E67: /* 'long' */
    case 0x756C6E67: /* 'ulng' */
        put32(b, (uint32_t)strtoll(s, NULL, 0));
        more(w, b, 4);
        break;
    case 0x73687274: /* 'shrt' */
    case 0x75736872: /* 'ushr' */
        put16(b, (uint32_t)strtol(s, NULL, 0));
        more(w, b, 2);
        break;
    case 0x62797465: /* 'byte' */
    case 0x63686172: /* 'char' */
        b[0] = (uint8_t)strtol(s, NULL, 0);
        more(w, b, 1);
        break;
    case 0x6F737479: /* 'osty': four characters */
        memset(b, ' ', 4);
        memcpy(b, text, len < 4 ? len : 4);
        more(w, b, 4);
        break;
    case 0x66697864: /* 'fixd' */
        put32(b, (uint32_t)(int32_t)lround(strtod(s, NULL) * 65536));
        more(w, b, 4);
        break;
    case 0x666C6F74: { /* 'flot' */
        float f = (float)strtod(s, NULL);
        uint32_t u;
        memcpy(&u, &f, 4);
        put32(b, u);
        more(w, b, 4);
        break;
    }
    case 0x646F7562: { /* 'doub' */
        double d = strtod(s, NULL);
        uint64_t u;
        memcpy(&u, &d, 8);
        put32(b, (uint32_t)(u >> 32));
        put32(b + 4, (uint32_t)u);
        more(w, b, 8);
        break;
    }
    case 0x73747220: /* 'str ': a Pascal string, packed */
        more(w, &len, 1);
        more(w, text, len);
        break;
    case 0x63737472: /* 'cstr' */
        more(w, text, len);
        more(w, "", 1);
        break;
    default: /* the text as it is */
        more(w, text, len);
    }
}

/* count atoms of the resource from *at into w as QT atoms; false if damaged. */
static bool atms_atoms(const uint8_t *r, size_t n, size_t *at, uint32_t count, buf *w, int depth)
{
    for (uint32_t i = 0; i < count; i++) {
        if (*at + 16 > n || depth > 16)
            return false;
        uint32_t type = be32(r + *at), id = be32(r + *at + 4), kids = be32(r + *at + 8), items = be32(r + *at + 12);
        *at += 16;
        size_t head = w->n;
        uint8_t h[20] = { 0 };
        put32(h + 4, type);
        put32(h + 8, id);
        put16(h + 14, kids);
        more(w, h, 20);
        for (uint32_t k = 0; k < items; k++) {
            if (*at + 5 > n || *at + 5 + r[*at + 4] > n)
                return false;
            if (!kids)
                item_data(w, be32(r + *at), r + *at + 5, r[*at + 4]);
            *at += 5 + r[*at + 4];
        }
        if (kids && !atms_atoms(r, n, at, kids, w, depth + 1))
            return false;
        if (w->bad)
            return false;
        put32(w->b + head, (uint32_t)(w->n - head));
    }
    return true;
}

uint8_t *qt_atms_container(const uint8_t *r, size_t n, size_t *len)
{
    *len = 0;
    if (n < 4)
        return NULL;
    buf w = { 0 };
    uint8_t h[32] = { 0 };
    memcpy(h + 16, "sean", 4);
    h[23] = 1;
    uint32_t count = be32(r);
    if (count > 0xFFFF)
        return NULL;
    put16(h + 26, count);
    more(&w, h, 32);
    size_t at = 4;
    if (!atms_atoms(r, n, &at, count, &w, 0) || w.bad) {
        bb_free(w.b);
        return NULL;
    }
    put32(w.b + 12, (uint32_t)(w.n - 12));
    *len = w.n;
    return w.b;
}

/* ---- Our effects' descriptions, in the resource's form ----
 *
 * Each line an atom: its type, its ID, then items, '|' between them, each
 * a letter (s 'str ', o 'osty', l 'long', d 'doub', f 'fixd', h 'ushr')
 * and its text.  The
 * parameter atoms are those the effects read; where a movie in the corpus
 * shows QuickTime's own (Fire's and Clouds' 'sprd', 'decy', 'watr',
 * 'rset', 'fgdc', 'bckc', 'rotc'; HSL Balance's 'hmul', 'smul', 'vmul';
 * Color Tint's 'fore' and 'back'; Brightness and Contrast's 'brig' and
 * 'cont'; Alpha Gain's 'gain' and 'offs'), they are those. */

#define PARAM(n, t, name, data, rang, ditl, dflt)                                                                     \
    "type " #n "|o " t "|l " #n "|l 0|s " name "\ndata " #n "|l " data "\nrang " #n "|" rang "\nditl " #n "|" ditl  \
    "\ndflt " #n "|" dflt "\n"
#define LONG(n, t, name, lo, hi, d) PARAM(n, t, name, "2", "l " #lo "|l " #hi "|l 1|l 0", "o long|l 0", "l " #d)
#define FIXD(n, t, name, lo, hi, d) PARAM(n, t, name, "3", "f " #lo "|f " #hi "|f 1|l 2", "o fixd|l 0", "f " #d)
#define DOUB(n, t, name, lo, hi, d) PARAM(n, t, name, "11", "d " #lo "|d " #hi "|d 1|l 2", "o doub|l 0", "d " #d)
#define RGB(n, t, name, r, g, b) PARAM(n, t, name, "8", "l 0|l 0|l 0|l 0", "o pick|l 0", "h " #r "|h " #g "|h " #b)
#define ENUM(n, t, name, list, d) PARAM(n, t, name, "1701737837" /* 'enum' */, "l " #list, "o radi|l 0", "l " #d)

static const struct {
    uint32_t type;
    const char *params;
} descriptions[] = {
    { 0x736D7074, ENUM(1, "wpID", "Wipe", 100, 1) LONG(2, "bord", "Border Width", 0, 20, 0)
                      RGB(3, "bclr", "Border Color", 0, 0, 0) LONG(4, "soft", "Softness", 0, 100, 0)
                      "enum 100|l 8|l 1|s Left to Right|l 2|s Top to Bottom|l 3|s From Top Left|l 4|s From Top Right"
                      "|l 5|s From Bottom Right|l 6|s From Bottom Left|l 21|s Vertical Barn Door|l 22|s Horizontal Barn Door\n" },
    { 0x736D7032, ENUM(1, "wpID", "Iris", 100, 119) LONG(2, "bord", "Border Width", 0, 20, 0)
                      RGB(3, "bclr", "Border Color", 0, 0, 0) LONG(4, "soft", "Softness", 0, 100, 0)
                      "enum 100|l 3|l 101|s Box|l 102|s Diamond|l 119|s Circle\n" },
    { 0x736D7033, ENUM(1, "wpID", "Radial", 100, 201) LONG(2, "bord", "Border Width", 0, 20, 0)
                      RGB(3, "bclr", "Border Color", 0, 0, 0) LONG(4, "soft", "Softness", 0, 100, 0)
                      "enum 100|l 2|l 201|s Clockwise|l 202|s Counterclockwise\n" },
    { 0x736D7034, ENUM(1, "wpID", "Matrix", 100, 301) LONG(2, "bord", "Border Width", 0, 20, 0)
                      RGB(3, "bclr", "Border Color", 0, 0, 0) LONG(4, "soft", "Softness", 0, 100, 0)
                      "enum 100|l 2|l 301|s Rows|l 302|s Columns\n" },
    { 0x70757368, ENUM(1, "from", "From", 100, 1) "enum 100|l 4|l 0|s Left|l 1|s Right|l 2|s Top|l 3|s Bottom\n" },
    { 0x736C6964, ENUM(1, "from", "From", 100, 1) "enum 100|l 4|l 0|s Left|l 1|s Right|l 2|s Top|l 3|s Bottom\n" },
    { 0x626C7572, LONG(1, "blur", "Blur", 1, 10, 1) },
    { 0x73687270, LONG(1, "shrp", "Sharpen", 1, 10, 1) },
    { 0x736F6C72, LONG(1, "solr", "Threshold", 0, 255, 128) },
    { 0x74696E74, RGB(1, "fore", "Light Color", 65535, 60395, 55255) RGB(2, "back", "Dark Color", 10280, 5140, 0) },
    { 0x666D6E73, LONG(1, "dust", "Dust", 0, 100, 20) LONG(2, "hair", "Hairs", 0, 100, 0)
                      LONG(3, "fade", "Fading", 0, 100, 0) },
    { 0x6272636F, LONG(1, "brig", "Brightness", -127, 127, 0) LONG(2, "cont", "Contrast", -127, 127, 0) },
    { 0x6761696E, FIXD(1, "gain", "Gain", 0, 4, 1) FIXD(2, "offs", "Offset", -1, 1, 0) },
    { 0x72676262, LONG(1, "rbal", "Red", 0, 200, 100) LONG(2, "gbal", "Green", 0, 200, 100)
                      LONG(3, "bbal", "Blue", 0, 200, 100) },
    { 0x68736C62, LONG(1, "hmul", "Hue", -180, 180, 0) LONG(2, "smul", "Saturation", 0, 200, 100)
                      LONG(3, "vmul", "Lightness", 0, 200, 100) },
    { 0x7269706C, LONG(1, "ampl", "Amplitude", 0, 20, 4) },
    { 0x66697265, LONG(1, "sprd", "Spread Rate", 0, 255, 128) LONG(2, "decy", "Decay", 0, 64, 8)
                      LONG(3, "watr", "Water Rate", 0, 255, 0) LONG(4, "rset", "Restart Rate", 0, 255, 0)
                      DOUB(5, "rotc", "Direction", 0, 360, 90) },
    { 0x636C6F75, RGB(1, "fgdc", "Cloud Color", 65535, 65535, 65535) RGB(2, "bckc", "Sky Color", 17920, 30720, 56320)
                      DOUB(3, "rotc", "Direction", 0, 360, 0) },
    { 0x636B6579, RGB(1, "colr", "Key Color", 0, 0, 65535) },
    { 0x6D617474, LONG(1, "soft", "Softness", 0, 100, 10) },
};

/* The description of one of our effects, in the resource's form (malloc'd). */
static uint8_t *our_atms(uint32_t type, const char *name, int sources, size_t *len)
{
    char head[512];
    char t[5] = { (char)(type >> 24), (char)(type >> 16), (char)(type >> 8), (char)type, 0 };
    snprintf(head, sizeof head, "name 1|s %s Parameters\nwhat 1|o %s\nsrcs 1|l %d\n\xA9nam 1|s %s\n"
                                "\xA9" "cpy 1|s Blue Box\n\xA9inf 1|s The %s effect.\n",
             name, t, sources, name, name);
    const char *params = "";
    for (size_t i = 0; i < sizeof descriptions / sizeof descriptions[0]; i++)
        if (descriptions[i].type == type)
            params = descriptions[i].params;
    buf w = { 0 };
    more32(&w, 0);
    uint32_t count = 0;
    for (int part = 0; part < 2; part++)
        for (const char *line = part ? params : head; *line;) {
            const char *end = strchr(line, '\n');
            if (!end)
                end = line + strlen(line);
            /* the atom's type and ID, then its items */
            uint8_t h[16] = { 0 };
            memcpy(h, line, 4);
            put32(h + 4, (uint32_t)strtoul(line + 5, NULL, 10));
            uint32_t items = 0;
            for (const char *c = line; c < end; c++)
                items += *c == '|';
            put32(h + 12, items);
            more(&w, h, 16);
            for (const char *c = strchr(line, '|'); c && c < end;) {
                const char *next = memchr(c + 1, '|', (size_t)(end - c - 1));
                const char *stop = next ? next : end;
                char k = c[1];
                const char *v = c + 3;
                uint8_t n = (uint8_t)(stop > v ? stop - v : 0);
                const char *it = k == 's'   ? "str "
                                 : k == 'o' ? "osty"
                                 : k == 'd' ? "doub"
                                 : k == 'f' ? "fixd"
                                 : k == 'h' ? "ushr"
                                            : "long";
                more(&w, it, 4);
                more(&w, &n, 1);
                more(&w, v, n);
                c = next;
            }
            count++;
            line = *end ? end + 1 : end;
        }
    if (w.bad) {
        bb_free(w.b);
        return NULL;
    }
    put32(w.b, count);
    *len = w.n;
    return w.b;
}

uint8_t *qt_effect_atms(uint32_t type, size_t *len)
{
    char name[64];
    int sources = icm_effect_sources(type);
    if (sources < 0 || !icm_effect_name(type, name, sizeof name))
        return NULL;
    return our_atms(type, name, sources, len);
}

/* A description (atom container bytes, malloc'd) of an effect: ours, or
 * a component's own (its parameter list, else its 'atms' converted). */
static uint8_t *description(uint32_t type, size_t *len)
{
    size_t rn;
    uint8_t *r = qt_effect_atms(type, &rn);
    if (r) {
        uint8_t *c = qt_atms_container(r, rn, len);
        bb_free(r);
        return c;
    }
    uint32_t cid = components_find_next(0, 0x65666620 /* 'eff ' */, type, 0);
    if (!cid)
        cid = components_find_next(0, fourcc("imdc"), type, 0);
    int16_t err;
    uint32_t ci = cid ? components_open_component(cid, &err) : 0;
    if (!ci)
        return NULL;
    uint8_t *c = NULL;
    gaddr out = tb_NewPtr(4, false, true);
    uint32_t a[1] = { out };
    if (qtc_call_named(ci, "ImageCodecGetParameterList", a) == noErr && rd32(out) && rd32(rd32(out))) {
        gaddr h = rd32(out);
        *len = (size_t)tb_GetHandleSize(h);
        c = bb_malloc(*len ? *len : 1, BB_BYTES);
        if (c)
            gget(c, rd32(h), (uint32_t)*len);
        tb_DisposeHandle(h);
    } else {
        wr32(out, 0);
        if (qtc_call_named(ci, "ImageCodecGetParameterListHandle", a) == noErr && rd32(out) && rd32(rd32(out))) {
            gaddr h = rd32(out);
            size_t n = (size_t)tb_GetHandleSize(h);
            uint8_t *raw = bb_malloc(n ? n : 1, BB_BYTES);
            if (raw) {
                gget(raw, rd32(h), (uint32_t)n);
                c = qt_atms_container(raw, n, len);
                bb_free(raw);
            }
        }
    }
    tb_DisposePtr(out);
    components_close(ci);
    if (c && !qta_root(c, *len)) {
        bb_free(c);
        c = NULL;
    }
    return c;
}

/* A container in a new guest handle. */
static gaddr to_handle(const uint8_t *c, size_t n)
{
    gaddr h = tb_NewHandle((int32_t)n, false, false);
    if (h && rd32(h))
        gput(rd32(h), c, (uint32_t)n);
    return h;
}

int32_t qt_effect_parameter_list(uint32_t type, gaddr out, bool as_atms)
{
    if (!out)
        return paramErr;
    wr32(out, 0);
    size_t n;
    uint8_t *c = as_atms ? qt_effect_atms(type, &n) : description(type, &n);
    if (!c)
        return paramErr;
    gaddr h = to_handle(c, n);
    bb_free(c);
    if (!h)
        return memFullErr;
    wr32(out, h);
    return noErr;
}

/* ---- Values, as the effects read them ---- */

static double get_double(const uint8_t *p)
{
    uint64_t u = (uint64_t)be32(p) << 32 | be32(p + 4);
    double d;
    memcpy(&d, &u, 8);
    return d;
}

/* The atom of a type (its first, whatever its ID) in the parameters. */
static uint32_t param_atom(const uint8_t *c, size_t n, uint32_t type)
{
    return c && qta_root(c, n) ? qta_index(c, n, 0, type, 1, NULL) : 0;
}

/* A number from data: by its size (2 a short, 4 a long or Fixed, 8 a
 * double), or as a tween's type made it. */
static double number_of(const uint8_t *d, size_t n, uint32_t tween_type, bool fixed)
{
    switch (tween_type) {
    case 1: return n >= 2 ? (int16_t)be16(d) : 0;
    case 2: return n >= 4 ? (int32_t)be32(d) : 0;
    case 3: return n >= 4 ? (int32_t)be32(d) / 65536.0 : 0;
    case 10: { uint32_t u = n >= 4 ? be32(d) : 0; float f; memcpy(&f, &u, 4); return f; }
    case 11: return n >= 8 ? get_double(d) : 0;
    }
    if (n >= 8)
        return get_double(d);
    if (n >= 4)
        return fixed ? (int32_t)be32(d) / 65536.0 : (int32_t)be32(d);
    if (n >= 2)
        return (int16_t)be16(d);
    return n ? d[0] : 0;
}

double qt_effect_number(const uint8_t *c, size_t n, uint32_t type, double t, double dflt, bool fixed)
{
    uint32_t a = param_atom(c, n, type);
    if (!a)
        return dflt;
    uint32_t len;
    const uint8_t *d = qta_data(c, n, a, &len);
    if (d)
        return len ? number_of(d, len, 0, fixed) : dflt;
    uint8_t *v = NULL;
    size_t vl;
    uint32_t vt;
    double r = dflt;
    if (qt_tween_value(c, n, a, 0, t, &v, &vl, &vt) == noErr)
        r = number_of(v, vl, vt, fixed);
    bb_free(v);
    return r;
}

bool qt_effect_color(const uint8_t *c, size_t n, uint32_t type, double t, uint16_t rgb[3])
{
    uint32_t a = param_atom(c, n, type);
    if (!a)
        return false;
    uint32_t len;
    const uint8_t *d = qta_data(c, n, a, &len);
    uint8_t *v = NULL;
    size_t vl = 0;
    uint32_t vt;
    if (!d && qt_tween_value(c, n, a, 0, t, &v, &vl, &vt) == noErr)
        d = v, len = (uint32_t)vl;
    bool ok = d && len >= 6;
    for (int k = 0; ok && k < 3; k++)
        rgb[k] = be16(d + k * 2);
    bb_free(v);
    return ok;
}

/* ---- The standard parameter dialog ---- */

enum {
    featureUnsupportedErr = -2053, codecParameterDialogConfirm = -8986, userCanceled = -128,
    MAX_PD_EFFECTS = 24, MAX_PD_PARAMS = 12, MAX_PD_ENUM = 8, ROW = 24, LEFT = 15, RIGHT = 200, WIDTH = 470,
    editText = 16, statText = 8, ctrlButton = 4, ctrlCheck = 5, ctrlRadio = 6,
};

typedef struct {
    uint32_t atom, id;      /* where the value goes */
    uint32_t data;          /* its data type */
    uint32_t ditl;          /* how it is edited */
    char name[64];
    bool tweened;
    double v[2];            /* a number, a tween's start and end */
    uint16_t rgb[3];
    int nenum;
    int32_t enum_value[MAX_PD_ENUM];
    char enum_name[MAX_PD_ENUM][32];
    int first, items;       /* its dialog items */
} pd_param;

typedef struct {
    gaddr dialog;
    int32_t parameters;
    uint32_t types[MAX_PD_EFFECTS];
    int n, chosen;
    int base;               /* the items before the parameters' */
    pd_param p[MAX_PD_PARAMS];
    int np;
    int height;
} pdialog;

#define MAX_PDIALOGS 4
static pdialog pdialogs[MAX_PDIALOGS];

void qt_effect_dialogs_reset(void) { memset(pdialogs, 0, sizeof pdialogs); }

static pdialog *pdialog_of(int32_t id)
{
    for (int i = 0; i < MAX_PDIALOGS; i++)
        if (pdialogs[i].dialog && (int32_t)pdialogs[i].dialog == id)
            return &pdialogs[i];
    return NULL;
}

/* A dialog item list being made. */
typedef struct {
    uint8_t b[8192];
    size_t at;
    int count;
} ditl;

static void item(ditl *l, int t, int left, int b, int r, int kind, const char *text)
{
    size_t len = strlen(text);
    if (len > 200)
        len = 200;
    if (l->at + 14 + len + 1 > sizeof l->b)
        return;
    uint8_t *p = l->b + 2 + l->at;
    memset(p, 0, 4);
    put16(p + 4, (uint32_t)t);
    put16(p + 6, (uint32_t)left);
    put16(p + 8, (uint32_t)b);
    put16(p + 10, (uint32_t)r);
    p[12] = (uint8_t)kind;
    p[13] = (uint8_t)len;
    memcpy(p + 14, text, len);
    l->at += 14 + len + (len & 1);
    l->count++;
}

static gaddr ditl_handle(ditl *l)
{
    put16(l->b, (uint32_t)(l->count - 1));
    gaddr h = tb_NewHandle((int32_t)(l->at + 2), false, false);
    if (h && rd32(h))
        gput(rd32(h), l->b, (uint32_t)(l->at + 2));
    return h;
}

static void pstr(uint8_t *out, const uint8_t *p, uint32_t max)
{
    uint32_t n = p[0] < max ? p[0] : max - 1;
    memcpy(out, p + 1, n);
    out[n] = 0;
}

/* The parameters a description has, with their values from the
 * parameters container (else their defaults). */
static int read_params(const uint8_t *c, size_t n, const uint8_t *vals, size_t vn, pd_param *out)
{
    int np = 0;
    int count = qta_count(c, n, 0, fourcc("type"));
    for (int i = 1; i <= count && np < MAX_PD_PARAMS; i++) {
        uint32_t id, len;
        uint32_t ta = qta_index(c, n, 0, fourcc("type"), i, &id);
        const uint8_t *t = qta_data(c, n, ta, &len);
        if (!t || len < 13 || be32(t) == fourcc("none"))
            continue;
        pd_param *p = &out[np];
        memset(p, 0, sizeof *p);
        p->atom = be32(t);
        p->id = be32(t + 4);
        pstr((uint8_t *)p->name, t + 12, sizeof p->name);
        const uint8_t *d = qta_data(c, n, qta_find(c, n, 0, fourcc("data"), id), &len);
        p->data = d && len >= 4 ? be32(d) : 2;
        d = qta_data(c, n, qta_find(c, n, 0, fourcc("ditl"), id), &len);
        p->ditl = d && len >= 4 ? be32(d) : 0;
        if (p->data == fourcc("imag") || p->ditl == fourcc("imag") || p->data == fourcc("text"))
            continue; /* pictures and text aren't edited here */
        if (p->data == fourcc("enum")) {
            const uint8_t *r = qta_data(c, n, qta_find(c, n, 0, fourcc("rang"), id), &len);
            uint32_t el;
            const uint8_t *e = r && len >= 4 ? qta_data(c, n, qta_find(c, n, 0, fourcc("enum"), be32(r)), &el) : NULL;
            uint32_t k = 0, at = 4, total = e && el >= 4 ? be32(e) : 0;
            for (; k < total && (int)k < MAX_PD_ENUM && at + 5 <= el; k++) {
                p->enum_value[k] = (int32_t)be32(e + at);
                pstr((uint8_t *)p->enum_name[k], e + at + 4, sizeof p->enum_name[k]);
                at += 5 + e[at + 4];
            }
            p->nenum = (int)k;
        }
        /* the value: given, else the default */
        uint32_t va = vals ? qta_find(vals, vn, 0, p->atom, p->id) : 0;
        const uint8_t *src = va ? vals : c;
        size_t sn = va ? vn : n;
        uint32_t a = va ? va : qta_find(c, n, 0, fourcc("dflt"), id);
        bool fixed = p->data == 3;
        if (a && qta_count(src, sn, a, fourcc("twnt"))) { /* a tween's start and end */
            uint32_t tl, dl;
            const uint8_t *tt = qta_data(src, sn, qta_index(src, sn, a, fourcc("twnt"), 1, NULL), &tl);
            const uint8_t *dd = qta_data(src, sn, qta_index(src, sn, a, fourcc("data"), 1, NULL), &dl);
            uint32_t ty = tt && tl >= 4 ? be32(tt) : 2;
            if (dd && dl >= 2 && (ty == 2 || ty == 3 || ty == 11 || ty == 1)) {
                p->tweened = true;
                p->v[0] = number_of(dd, dl / 2, ty, fixed);
                p->v[1] = number_of(dd + dl / 2, dl / 2, ty, fixed);
            }
        } else if (a) {
            uint32_t dl;
            const uint8_t *dd = qta_data(src, sn, a, &dl);
            if (dd && p->data == 8 && dl >= 6)
                for (int k = 0; k < 3; k++)
                    p->rgb[k] = be16(dd + k * 2);
            else if (dd && dl)
                p->v[0] = p->v[1] = number_of(dd, dl, p->data == 11 ? 11 : 0, fixed);
        }
        np++;
    }
    return np;
}

static int rows_of(const pd_param *p) { return p->data == fourcc("enum") && p->nenum ? 1 + (p->nenum + 1) / 2 : 1; }

static void number_text(char *s, size_t n, const pd_param *p, double v)
{
    if (p->data == 2 || p->data == fourcc("enum") || p->data == fourcc("bool"))
        snprintf(s, n, "%ld", (long)lround(v));
    else
        snprintf(s, n, "%.4g", v);
}

/* The chosen effect's parameter items, after the dialog's own. */
static void pd_show_params(pdialog *d)
{
    int have = tb_CountDITL(d->dialog);
    if (have > d->base)
        tb_ShortenDITL(d->dialog, (int16_t)(have - d->base));
    d->np = 0;
    if (d->chosen < 0)
        return;
    size_t n;
    uint8_t *c = description(d->types[d->chosen], &n);
    if (!c)
        return;
    uint8_t *vals = NULL;
    size_t vn = 0;
    if (d->parameters && rd32((gaddr)d->parameters)) {
        vn = (size_t)tb_GetHandleSize((gaddr)d->parameters);
        vals = bb_malloc(vn ? vn : 1, BB_BYTES);
        if (vals)
            gget(vals, rd32((gaddr)d->parameters), (uint32_t)vn);
        /* another effect's values aren't these */
        uint32_t w = vals ? qta_find(vals, vn, 0, fourcc("what"), 1) : 0, wl;
        const uint8_t *wd = w ? qta_data(vals, vn, w, &wl) : NULL;
        if (!wd || wl < 4 || be32(wd) != d->types[d->chosen]) {
            bb_free(vals);
            vals = NULL;
        }
    }
    d->np = read_params(c, n, vals, vn, d->p);
    bb_free(vals);
    bb_free(c);
    ditl l = { .at = 0 };
    int y = 40, item_no = d->base + 1;
    if (!d->np) {
        item(&l, y, RIGHT, y + 16, WIDTH - 15, statText, "No options.");
        y += ROW;
    }
    for (int i = 0; i < d->np; i++) {
        pd_param *p = &d->p[i];
        char s[64];
        p->first = item_no;
        int before = l.count;
        if (p->data == fourcc("bool") || p->ditl == fourcc("chex")) {
            item(&l, y, RIGHT, y + 18, WIDTH - 15, ctrlCheck, p->name);
        } else if (p->data == 8) {
            item(&l, y + 2, RIGHT, y + 18, RIGHT + 120, statText, p->name);
            item(&l, y, RIGHT + 125, y + 20, WIDTH - 15, ctrlButton, "Color\xC9");
        } else {
            item(&l, y + 2, RIGHT, y + 18, RIGHT + 120, statText, p->name);
            if (p->data == fourcc("enum") && p->nenum) {
                for (int k = 0; k < p->nenum; k++)
                    item(&l, y + ROW * (1 + k / 2) - 4, RIGHT + 10 + (k % 2) * 125, y + ROW * (1 + k / 2) + 14,
                         RIGHT + 130 + (k % 2) * 125, ctrlRadio, p->enum_name[k]);
            } else if (p->tweened) {
                number_text(s, sizeof s, p, p->v[0]);
                item(&l, y + 2, RIGHT + 128, y + 18, RIGHT + 190, editText, s);
                number_text(s, sizeof s, p, p->v[1]);
                item(&l, y + 2, RIGHT + 200, y + 18, WIDTH - 15, editText, s);
            } else {
                number_text(s, sizeof s, p, p->v[0]);
                item(&l, y + 2, RIGHT + 128, y + 18, WIDTH - 15, editText, s);
            }
        }
        p->items = l.count - before;
        item_no += p->items;
        y += ROW * rows_of(p);
    }
    gaddr h = ditl_handle(&l);
    if (h) {
        tb_AppendDITL(d->dialog, h, 0);
        tb_DisposeHandle(h);
    }
    /* the controls' states */
    gaddr t = mm_scratch_ptr(16, true);
    for (int i = 0; i < d->np; i++) {
        pd_param *p = &d->p[i];
        if (p->data == fourcc("bool") || p->ditl == fourcc("chex")) {
            tb_GetDialogItem(d->dialog, (int16_t)p->first, t, t + 4, t + 8);
            if (rd32(t + 4))
                tb_SetControlValue(rd32(t + 4), p->v[0] != 0);
        } else if (p->data == fourcc("enum")) {
            for (int k = 0; k < p->nenum; k++) {
                tb_GetDialogItem(d->dialog, (int16_t)(p->first + 1 + k), t, t + 4, t + 8);
                if (rd32(t + 4))
                    tb_SetControlValue(rd32(t + 4), lround(p->v[0]) == p->enum_value[k]);
            }
        }
    }
    tb_DisposePtr(t);
}

/* The edit fields' numbers back into the parameters' values. */
static void pd_read_fields(pdialog *d)
{
    gaddr t = mm_scratch_ptr(16, true), s = mm_scratch_ptr(256, true);
    for (int i = 0; i < d->np; i++) {
        pd_param *p = &d->p[i];
        if (p->data == 8 || p->data == fourcc("bool") || p->ditl == fourcc("chex") ||
            (p->data == fourcc("enum") && p->nenum))
            continue;
        for (int k = 0; k < (p->tweened ? 2 : 1); k++) {
            tb_GetDialogItem(d->dialog, (int16_t)(p->first + 1 + k), t, t + 4, t + 8);
            if (!rd32(t + 4))
                continue;
            tb_GetDialogItemText(rd32(t + 4), s);
            uint8_t raw[256];
            char text[256];
            gget(raw, s, 256);
            pstr((uint8_t *)text, raw, sizeof text);
            char *end;
            double v = strtod(text, &end);
            if (end != text)
                p->v[k] = v;
        }
        if (!p->tweened)
            p->v[1] = p->v[0];
    }
    tb_DisposePtr(t);
    tb_DisposePtr(s);
}

static void put_number(uint8_t *b, uint32_t data, double v, uint32_t *len)
{
    if (data == 11) {
        uint64_t u;
        memcpy(&u, &v, 8);
        put32(b, (uint32_t)(u >> 32));
        put32(b + 4, (uint32_t)u);
        *len = 8;
    } else if (data == 1) {
        put16(b, (uint32_t)(int16_t)lround(v));
        *len = 2;
    } else {
        put32(b, (uint32_t)(int32_t)lround(data == 3 ? v * 65536 : v));
        *len = 4;
    }
}

/* A leaf or a parent, replacing any of the type and ID in the root. */
static int32_t fresh_atom(int32_t container, uint32_t type, uint32_t id, const uint8_t *data, uint32_t len)
{
    int32_t old = tb_QTFindChildByID(container, 0, (int32_t)type, (int32_t)id, 0);
    if (old)
        tb_QTRemoveAtom(container, old);
    gaddr v = tb_NewPtr((int32_t)(len ? len : 1), false, true);
    if (len)
        gput(v, data, len);
    gaddr out = tb_NewPtr(4, false, true);
    tb_QTInsertChild(container, 0, (int32_t)type, (int32_t)id, 0, (int32_t)len, data ? v : 0, out);
    int32_t a = (int32_t)rd32(out);
    tb_DisposePtr(out);
    tb_DisposePtr(v);
    return a;
}

/* The chosen effect and its parameters' values into a container. */
static int16_t pd_store(pdialog *d, int32_t container)
{
    if (!container || d->chosen < 0)
        return noErr;
    pd_read_fields(d);
    uint8_t w[4];
    put32(w, d->types[d->chosen]);
    fresh_atom(container, fourcc("what"), 1, w, 4);
    for (int i = 0; i < d->np; i++) {
        pd_param *p = &d->p[i];
        uint8_t b[16];
        uint32_t len;
        if (p->data == 8) {
            for (int k = 0; k < 3; k++)
                put16(b + k * 2, p->rgb[k]);
            fresh_atom(container, p->atom, p->id, b, 6);
        } else if (p->tweened) {
            int32_t a = fresh_atom(container, p->atom, p->id, NULL, 0);
            uint32_t ty = p->data == 11 ? 11 : p->data == 3 ? 3 : 2, l2;
            uint8_t t4[4];
            put32(t4, ty);
            put_number(b, ty, p->v[0], &len);
            put_number(b + len, ty, p->v[1], &l2);
            gaddr v = tb_NewPtr(16, false, true);
            gput(v, t4, 4);
            tb_QTInsertChild(container, a, (int32_t)fourcc("twnt"), 1, 0, 4, v, 0);
            gput(v, b, len + l2);
            tb_QTInsertChild(container, a, (int32_t)fourcc("data"), 1, 0, (int32_t)(len + l2), v, 0);
            tb_DisposePtr(v);
        } else {
            put_number(b, p->data == fourcc("enum") || p->data == fourcc("bool") ? 2 : p->data, p->v[0], &len);
            fresh_atom(container, p->atom, p->id, b, len);
        }
    }
    return noErr;
}

static void pd_select(pdialog *d, int k)
{
    if (k == d->chosen)
        return;
    if (d->chosen >= 0 && d->parameters) /* what was set for the one before stays */
        pd_store(d, d->parameters);
    d->chosen = k;
    gaddr t = mm_scratch_ptr(16, true);
    for (int i = 0; i < (d->n > 1 ? d->n : 0); i++) {
        tb_GetDialogItem(d->dialog, (int16_t)(4 + i), t, t + 4, t + 8);
        if (rd32(t + 4))
            tb_SetControlValue(rd32(t + 4), i == k);
    }
    tb_DisposePtr(t);
    pd_show_params(d);
}

/* The effects of a list (an atom container of 'name' and 'type' atoms). */
static int list_effects(gaddr list, uint32_t *types, char names[][32])
{
    int n = tb_QTCountChildrenOfType((int32_t)list, 0, (int32_t)fourcc("type")), got = 0;
    gaddr tmp = mm_scratch_ptr(40, true);
    for (int i = 0; i < n && got < MAX_PD_EFFECTS; i++) {
        int32_t ta = tb_QTFindChildByIndex((int32_t)list, 0, (int32_t)fourcc("type"), (int16_t)(i + 1), tmp);
        uint32_t id = rd32(tmp);
        int32_t na = tb_QTFindChildByID((int32_t)list, 0, (int32_t)fourcc("name"), (int32_t)id, 0);
        if (!ta || tb_QTCopyAtomDataToPtr((int32_t)list, ta, 1, 4, tmp, tmp + 36))
            continue;
        types[got] = rd32(tmp);
        memset(names[got], 0, 32);
        gmemset(tmp, 0, 32);
        if (na)
            tb_QTCopyAtomDataToPtr((int32_t)list, na, 1, 31, tmp, tmp + 36);
        gget(names[got], tmp, 31);
        if (!names[got][0]) {
            uint32_t t = types[got];
            char c[5] = { (char)(t >> 24), (char)(t >> 16), (char)(t >> 8), (char)t, 0 };
            strcpy(names[got], c);
        }
        got++;
    }
    tb_DisposePtr(tmp);
    return got;
}

int16_t tb_QTCreateStandardParameterDialog(int32_t effectList, int32_t parameters, int32_t dialogOptions,
                                           gaddr createdDialog)
{
    (void)dialogOptions;
    if (!createdDialog)
        return paramErr;
    wr32(createdDialog, 0);
    pdialog *d = NULL;
    for (int i = 0; i < MAX_PDIALOGS && !d; i++)
        if (!pdialogs[i].dialog)
            d = &pdialogs[i];
    if (!d)
        return memFullErr;
    memset(d, 0, sizeof *d);
    gaddr list = (gaddr)effectList, own = 0;
    if (!list) { /* every effect */
        gaddr out = tb_NewPtr(4, false, true);
        tb_QTGetEffectsList(out, 0, 3, 0);
        own = list = rd32(out);
        tb_DisposePtr(out);
    }
    char names[MAX_PD_EFFECTS][32];
    d->n = list ? list_effects(list, d->types, names) : 0;
    if (own)
        tb_DisposeHandle(own);
    if (!d->n)
        return paramErr;
    /* tall enough for the longest list of parameters */
    int px = d->n > 1 ? d->n * 18 : 0;
    for (int i = 0; i < d->n; i++) {
        size_t cn;
        uint8_t *c = description(d->types[i], &cn);
        pd_param ps[MAX_PD_PARAMS];
        int np = c ? read_params(c, cn, NULL, 0, ps) : 0, r = 0;
        for (int k = 0; k < np; k++)
            r += rows_of(&ps[k]);
        bb_free(c);
        px = r * ROW > px ? r * ROW : px;
    }
    d->height = 50 + (px > 40 ? px : 40) + 45;
    ditl l = { .at = 0 };
    item(&l, d->height - 30, WIDTH - 85, d->height - 10, WIDTH - 15, ctrlButton, "OK");
    item(&l, d->height - 30, WIDTH - 175, d->height - 10, WIDTH - 105, ctrlButton, "Cancel");
    item(&l, 10, LEFT, 30, WIDTH - 15, statText, d->n > 1 ? "Choose an effect:" : names[0]);
    for (int i = 0; d->n > 1 && i < d->n; i++)
        item(&l, 40 + i * 18, LEFT + 5, 56 + i * 18, RIGHT - 10, ctrlRadio, names[i]);
    gaddr items = ditl_handle(&l);
    gaddr r = mm_scratch_ptr(8, true), title = mm_scratch_ptr(32, true);
    qrect_put(r, (qrect){ 60, 60, (int16_t)(60 + d->height), 60 + WIDTH });
    gput(title, "\x07" "Effects", 8);
    d->dialog = items ? tb_NewDialog(0, r, title, 1, 5 /* movableDBoxProc */, (gaddr)-1, 0, 0, items) : 0;
    tb_DisposePtr(r);
    tb_DisposePtr(title);
    if (!d->dialog)
        return memFullErr;
    d->base = tb_CountDITL(d->dialog);
    d->parameters = parameters;
    d->chosen = -1;
    /* the parameters' effect, chosen already, else the first */
    int start = 0;
    int32_t what = parameters ? tb_QTFindChildByID(parameters, 0, (int32_t)fourcc("what"), 1, 0) : 0;
    if (what) {
        gaddr v = tb_NewPtr(8, false, true);
        if (!tb_QTCopyAtomDataToPtr(parameters, what, 1, 4, v, v + 4))
            for (int i = 0; i < d->n; i++)
                if (d->types[i] == rd32(v))
                    start = i;
        tb_DisposePtr(v);
    }
    pd_select(d, start);
    wr32(createdDialog, d->dialog);
    return noErr;
}

/* A click in a parameter's items. */
static void pd_param_click(pdialog *d, int item_no)
{
    gaddr t = mm_scratch_ptr(16, true);
    for (int i = 0; i < d->np; i++) {
        pd_param *p = &d->p[i];
        if (item_no < p->first || item_no >= p->first + p->items)
            continue;
        if (p->data == fourcc("bool") || p->ditl == fourcc("chex")) {
            p->v[0] = p->v[1] = p->v[0] ? 0 : 1;
            tb_GetDialogItem(d->dialog, (int16_t)p->first, t, t + 4, t + 8);
            if (rd32(t + 4))
                tb_SetControlValue(rd32(t + 4), p->v[0] != 0);
        } else if (p->data == fourcc("enum") && item_no > p->first) {
            int k = item_no - p->first - 1;
            p->v[0] = p->v[1] = p->enum_value[k];
            for (int j = 0; j < p->nenum; j++) {
                tb_GetDialogItem(d->dialog, (int16_t)(p->first + 1 + j), t, t + 4, t + 8);
                if (rd32(t + 4))
                    tb_SetControlValue(rd32(t + 4), j == k);
            }
        } else if (p->data == 8 && item_no == p->first + 1) { /* the Color Picker */
            gaddr in = tb_NewPtr(16, false, true), prompt = tb_NewPtr(64, false, true);
            for (int k = 0; k < 3; k++)
                wr16(in + (uint32_t)k * 2, p->rgb[k]);
            size_t n = strlen(p->name);
            wr8(prompt, (uint8_t)n);
            gput(prompt + 1, p->name, (uint32_t)n);
            if (tb_GetColor(0, prompt, in, in + 6))
                for (int k = 0; k < 3; k++)
                    p->rgb[k] = rd16(in + 6 + (uint32_t)k * 2);
            tb_DisposePtr(in);
            tb_DisposePtr(prompt);
        }
    }
    tb_DisposePtr(t);
}

int16_t tb_QTIsStandardParameterDialogEvent(gaddr pEvent, int32_t createdDialog)
{
    pdialog *d = pdialog_of(createdDialog);
    if (!d || !pEvent)
        return paramErr;
    if (!tb_IsDialogEvent(pEvent))
        return featureUnsupportedErr;
    gaddr out = mm_scratch_ptr(8, true);
    int16_t r = featureUnsupportedErr;
    if (tb_DialogSelect(pEvent, out, out + 4) && rd32(out) == d->dialog) {
        int16_t it = (int16_t)rd16(out + 4);
        if (it == 1)
            r = pd_store(d, d->parameters) ? paramErr : codecParameterDialogConfirm;
        else if (it == 2)
            r = userCanceled;
        else {
            if (d->n > 1 && it >= 4 && it < 4 + d->n)
                pd_select(d, it - 4);
            else if (it > d->base)
                pd_param_click(d, it);
            r = noErr;
        }
    } else if (rd32(out) == d->dialog || rd32(out) == 0) {
        r = noErr; /* the dialog's own (an update, a drag, typing) */
    }
    tb_DisposePtr(out);
    return r;
}

int16_t tb_QTDismissStandardParameterDialog(int32_t createdDialog)
{
    pdialog *d = pdialog_of(createdDialog);
    if (!d)
        return paramErr;
    tb_DisposeDialog(d->dialog);
    memset(d, 0, sizeof *d);
    return noErr;
}

int16_t tb_QTStandardParameterDialogDoAction(int32_t createdDialog, int32_t action, gaddr params)
{
    pdialog *d = pdialog_of(createdDialog);
    if (!d)
        return paramErr;
    switch (action) {
    case 1: /* pdActionConfirmDialog */
        return pd_store(d, d->parameters);
    case 4: /* pdActionGetDialogValues: into the container given */
        return pd_store(d, (int32_t)params);
    case 8: /* pdActionSetDialogTitle */
        if (params)
            tb_SetWTitle(d->dialog, params);
        return noErr;
    case 9: /* pdActionGetSubPanelMenu: none */
        if (params)
            wr32(params, 0);
        return noErr;
    }
    return noErr; /* menus, previews, the preview's pictures: nothing of ours needs them */
}

/* An effect component's own dialog calls: the standard dialog for its
 * description (ImageCodecCreateStandardParameterDialog's), which is ours. */
int32_t qt_effect_codec_dialog(uint32_t type, uint32_t what, const uint32_t *a)
{
    switch (what) {
    case 0x001D: { /* CreateStandardParameterDialog(desc, params, options, existingDialog, userItem, *created) */
        gaddr list = qt_atoms_new();
        int16_t err = noErr;
        uint8_t t[4];
        put32(t, type);
        qt_atoms_insert(list, 0, fourcc("type"), 1, 0, t, 4, &err);
        int16_t r = err ? err : tb_QTCreateStandardParameterDialog((int32_t)list, (int32_t)a[1], (int32_t)a[2], a[5]);
        tb_DisposeHandle(list);
        return r;
    }
    case 0x001E: /* IsStandardParameterDialogEvent(event, dialog) */
        return tb_QTIsStandardParameterDialogEvent(a[0], (int32_t)a[1]);
    case 0x001F: /* DismissStandardParameterDialog(dialog) */
        return tb_QTDismissStandardParameterDialog((int32_t)a[0]);
    case 0x0020: /* StandardParameterDialogDoAction(dialog, action, params) */
        return tb_QTStandardParameterDialogDoAction((int32_t)a[0], (int32_t)a[1], a[2]);
    }
    return qtcBadSelector;
}

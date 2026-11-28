/*
 * AppleScript's terminology (M14): the names the compiler reads and the
 * decompiler writes for Apple Event codes.  A dictionary is read from the
 * 'aete' format (Inside Macintosh: Interapplication Communication, chapter
 * 8): AppleScript's own terms and the Standard Additions our AppleScript
 * has built in (stdterms_gen.c), the system's standard suites, the
 * scripting additions in the guest's Scripting Additions folder, and an
 * application's own 'aete' for the statements inside a tell block.
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "as_terms.h"
#include "stdterms.h"
#include "tb_internal.h"

#define T(s) fourcc(s)

/* ---------------------------------------------------------------------- */
/* Reading the 'aete' format */

typedef struct {
    const uint8_t *p;
    size_t n, pos;
    bool bad;
} rd;

static uint32_t r8(rd *r)
{
    if (r->pos + 1 > r->n) {
        r->bad = true;
        return 0;
    }
    return r->p[r->pos++];
}

static uint32_t r16(rd *r)
{
    uint32_t hi = r8(r);
    return hi << 8 | r8(r);
}

static uint32_t r32(rd *r)
{
    uint32_t hi = r16(r);
    return hi << 16 | r16(r);
}

/* A Pascal string, folded to lower case with its spaces kept single. */
static void rstr(rd *r, char *out, size_t cap)
{
    uint32_t len = r8(r);
    size_t o = 0;
    for (uint32_t i = 0; i < len; i++) {
        uint32_t c = r8(r);
        if (o + 1 < cap)
            out[o++] = (char)c;
    }
    out[o] = 0;
}

static void ralign(rd *r)
{
    if (r->pos & 1)
        r->pos++;
}

static void add(as_terms *t, const as_term *e)
{
    if (!e->name[0])
        return;
    as_term c = *e;
    if (!c.shown[0])
        snprintf(c.shown, sizeof c.shown, "%s", c.name);
    e = &c;
    if (t->n == t->cap) {
        t->cap = t->cap ? t->cap * 2 : 256;
        t->t = bb_host_realloc(t->t, t->cap * sizeof *t->t);
    }
    t->t[t->n++] = *e;
}

/* Lowered for matching, the dictionary's own spelling kept for writing
 * (the term is the one the name belongs to: the shown field follows the
 * name in as_term). */
static void lower_name(char *s)
{
    char *shown = s + sizeof(((as_term *)0)->name);
    snprintf(shown, sizeof(((as_term *)0)->shown), "%s", s);
    for (; *s; s++)
        if ((unsigned char)*s < 128)
            *s = (char)tolower((unsigned char)*s);
}

bool as_terms_add_aete(as_terms *t, const uint8_t *data, size_t n)
{
    rd r = { .p = data, .n = n };
    r16(&r); /* version */
    r16(&r); /* language */
    r16(&r); /* script */
    uint32_t nsuites = r16(&r);
    char name[256], skip[256];
    for (uint32_t s = 0; s < nsuites && !r.bad; s++) {
        rstr(&r, skip, sizeof skip);
        rstr(&r, skip, sizeof skip);
        ralign(&r);
        r32(&r);
        r16(&r);
        r16(&r);
        uint32_t nev = r16(&r);
        for (uint32_t i = 0; i < nev && !r.bad; i++) {
            as_term e = { .kind = TK_EVENT };
            rstr(&r, name, sizeof name);
            rstr(&r, skip, sizeof skip);
            ralign(&r);
            e.code = r32(&r);
            e.code2 = r32(&r);
            e.ev[0] = r32(&r); /* reply type */
            rstr(&r, skip, sizeof skip);
            ralign(&r);
            e.ev[1] = (uint32_t)(int32_t)(int16_t)r16(&r);
            e.ev[3] = r32(&r); /* direct type */
            rstr(&r, skip, sizeof skip);
            ralign(&r);
            e.ev[2] = (uint32_t)(int32_t)(int16_t)r16(&r);
            snprintf(e.name, sizeof e.name, "%s", name);
            lower_name(e.name);
            uint32_t event = t->n;
            add(t, &e);
            uint32_t np = r16(&r);
            for (uint32_t k = 0; k < np && !r.bad; k++) {
                as_term p = { .kind = TK_PARAM, .event = (int32_t)event };
                rstr(&r, p.name, sizeof p.name);
                ralign(&r);
                p.code = r32(&r);
                p.code2 = r32(&r); /* its type */
                rstr(&r, skip, sizeof skip);
                ralign(&r);
                p.ev[1] = r16(&r);
                lower_name(p.name);
                p.code3 = e.code;
                p.code4 = e.code2;
                add(t, &p);
            }
        }
        uint32_t ncls = r16(&r);
        for (uint32_t i = 0; i < ncls && !r.bad; i++) {
            as_term c = { .kind = TK_CLASS };
            rstr(&r, c.name, sizeof c.name);
            ralign(&r);
            c.code = r32(&r);
            rstr(&r, skip, sizeof skip);
            ralign(&r);
            lower_name(c.name);
            uint32_t np = r16(&r);
            bool plural = false;
            for (uint32_t k = 0; k < np && !r.bad; k++) {
                as_term p = { .kind = TK_PROP };
                rstr(&r, p.name, sizeof p.name);
                ralign(&r);
                p.code = r32(&r);
                p.code2 = r32(&r);
                rstr(&r, skip, sizeof skip);
                ralign(&r);
                uint32_t flags = r16(&r);
                if (p.code == T("c@#!")) {
                    plural = (flags & 1) != 0;
                    continue;
                }
                lower_name(p.name);
                p.code3 = c.code;
                add(t, &p);
            }
            if (plural)
                c.kind = TK_PLURAL;
            add(t, &c);
            uint32_t nel = r16(&r);
            for (uint32_t k = 0; k < nel && !r.bad; k++) {
                r32(&r);
                uint32_t nf = r16(&r);
                for (uint32_t f = 0; f < nf; f++)
                    r32(&r);
            }
        }
        uint32_t ncmp = r16(&r);
        for (uint32_t i = 0; i < ncmp && !r.bad; i++) {
            rstr(&r, skip, sizeof skip);
            ralign(&r);
            r32(&r);
            rstr(&r, skip, sizeof skip);
            ralign(&r);
        }
        uint32_t nen = r16(&r);
        for (uint32_t i = 0; i < nen && !r.bad; i++) {
            uint32_t type = r32(&r);
            uint32_t ni = r16(&r);
            for (uint32_t k = 0; k < ni && !r.bad; k++) {
                as_term e = { .kind = TK_ENUM };
                rstr(&r, e.name, sizeof e.name);
                ralign(&r);
                e.code = r32(&r);
                e.code2 = type;
                rstr(&r, skip, sizeof skip);
                ralign(&r);
                lower_name(e.name);
                add(t, &e);
            }
        }
    }
    return !r.bad;
}

void as_terms_free(as_terms *t)
{
    if (!t)
        return;
    bb_host_free(t->t);
    bb_host_free(t);
}

/* ---------------------------------------------------------------------- */
/* Lookups */

/* The name of a code: a property or class (kinds as asked), an
 * enumerator, an event, or an event's parameter. */
const as_term *as_terms_by_code(const as_terms *t, int kinds, uint32_t code, uint32_t code2)
{
    for (; t; t = t->next)
        for (uint32_t i = 0; i < t->n; i++) {
            const as_term *e = &t->t[i];
            if (!(kinds & (1 << e->kind)) || e->code != code)
                continue;
            if (e->kind == TK_EVENT && e->code2 != code2)
                continue;
            if (e->kind == TK_ENUM && code2 && code2 != T("enum") && e->code2 != code2)
                continue;
            if (e->kind == TK_PARAM && code2 && e->code4 != code2)
                continue;
            return e;
        }
    return NULL;
}

/* A parameter of an event by its key (the event's class and ID). */
const as_term *as_terms_param(const as_terms *t, uint32_t cls, uint32_t id, uint32_t key)
{
    for (; t; t = t->next)
        for (uint32_t i = 0; i < t->n; i++) {
            const as_term *e = &t->t[i];
            if (e->kind == TK_PARAM && e->code == key && e->code3 == cls && e->code4 == id)
                return e;
        }
    return NULL;
}

/* Whether words (lower case, separated by single spaces) start with a
 * term's name at a word boundary. */
static size_t name_match(const char *name, const char *text)
{
    size_t n = strlen(name);
    if (strncmp(name, text, n) != 0)
        return 0;
    unsigned char c = (unsigned char)text[n];
    if (c && (isalnum(c) || c == '_' || c >= 0x80) && (isalnum((unsigned char)name[n - 1]) || (unsigned char)name[n - 1] >= 0x80))
        return 0;
    return n;
}

/* The longest term of the kinds asked whose name starts text; *len its
 * length.  For a parameter, only those of the event given. */
const as_term *as_terms_by_name(const as_terms *t, int kinds, const char *text, size_t *len, const as_term *event)
{
    const as_term *best = NULL;
    size_t bl = 0;
    for (; t; t = t->next)
        for (uint32_t i = 0; i < t->n; i++) {
            const as_term *e = &t->t[i];
            if (!(kinds & (1 << e->kind)))
                continue;
            if (e->kind == TK_PARAM && (!event || e->code3 != event->code || e->code4 != event->code2))
                continue;
            size_t m = name_match(e->name, text);
            if (m > bl) {
                best = e;
                bl = m;
            }
        }
    if (len)
        *len = bl;
    return best;
}

/* ---------------------------------------------------------------------- */
/* The dictionaries */

/* AppleScript's own terms, the Standard Additions and the standard
 * suites, read once (host memory, not the guest's). */
BB_HOST static as_terms *builtin;

static void add_aetes(as_terms *t, gaddr spec);
static void add_osax_folder(as_terms *t);

const as_terms *as_terms_builtin(void)
{
    if (!builtin) {
        as_terms *t = bb_host_calloc(1, sizeof *t);
        as_terms_add_aete(t, bb_applescript_terminology, bb_applescript_terminology_size);
        as_terms_add_aete(t, bb_additions_terminology, bb_additions_terminology_size);
        as_terms_add_aete(t, bb_standard_terminology, bb_standard_terminology_size);
        /* the scripting additions installed in the System Folder's
         * Scripting Additions folder (Jon's Commands and the like): their
         * terms, after our own */
        add_osax_folder(t);
        builtin = t;
    }
    return builtin;
}

as_terms *as_terms_new(void) { return bb_host_calloc(1, sizeof(as_terms)); }

/* ---------------------------------------------------------------------- */
/* Applications: found by name on the guest's disks, their 'aete' read */

#include "as_parse.h"

static gaddr pstr_of(const as_obj *name)
{
    gaddr p = tb_NewPtr(256, false, true);
    uint32_t n = name->n > 255 ? 255 : name->n;
    wr8(p, (uint8_t)n);
    gput(p + 1, name->bytes, n);
    return p;
}

static uint32_t file_type(gaddr spec, uint32_t *creator)
{
    gaddr fi = tb_NewPtr(16, false, true);
    uint32_t type = 0;
    if (tb_FSpGetFInfo(spec, fi) == noErr) {
        type = rd32(fi + FInfo_fdType_off);
        *creator = rd32(fi + FInfo_fdCreator_off);
    }
    tb_DisposePtr(fi);
    return type;
}

/* An application by name: in the program's own folder, else anywhere on
 * the mounted disks (a catalog search for an application of that name). */
static bool find_app(const as_obj *name, gaddr spec, uint32_t *creator)
{
    gaddr pn = pstr_of(name);
    bool ok = tb_FSMakeFSSpec(0, 0, pn, spec) == noErr && file_type(spec, creator) == T("APPL");
    gaddr pb = tb_NewPtr(HParamBlockRec_SIZEOF, false, true), i1 = tb_NewPtr(CInfoPBRec_SIZEOF, false, true),
          i2 = tb_NewPtr(CInfoPBRec_SIZEOF, false, true), vp = tb_NewPtr(HParamBlockRec_SIZEOF, false, true);
    for (int16_t k = 1; !ok && k < 64; k++) {
        for (uint32_t b = 0; b < HParamBlockRec_SIZEOF; b++)
            wr8(vp + b, 0);
        wr16(vp + HVolumeParam_ioVolIndex_off, (uint16_t)k);
        if (tb_PBHGetVInfo(vp, false) != noErr)
            break;
        for (uint32_t b = 0; b < HParamBlockRec_SIZEOF; b++)
            wr8(pb + b, 0);
        for (uint32_t b = 0; b < CInfoPBRec_SIZEOF; b++) {
            wr8(i1 + b, 0);
            wr8(i2 + b, 0);
        }
        wr16(pb + IOParam_ioVRefNum_off, rd16(vp + IOParam_ioVRefNum_off));
        wr32(pb + 24, spec);   /* ioMatchPtr */
        wr32(pb + 28, 1);      /* ioReqMatchCount */
        wr32(pb + 36, 2 | 8);  /* ioSearchBits: full name, Finder info */
        wr32(pb + 40, i1);
        wr32(pb + 44, i2);
        wr32(i1 + IOParam_ioNamePtr_off, pn);
        wr32(i1 + HFileInfo_ioFlFndrInfo_off + FInfo_fdType_off, T("APPL"));
        wr32(i2 + HFileInfo_ioFlFndrInfo_off + FInfo_fdType_off, 0xFFFFFFFF);
        int16_t err = tb_PBCatSearch(pb, false);
        if ((err == noErr || err == -39) && rd32(pb + 32) > 0)
            ok = file_type(spec, creator) == T("APPL");
    }
    tb_DisposePtr(pb);
    tb_DisposePtr(i1);
    tb_DisposePtr(i2);
    tb_DisposePtr(vp);
    tb_DisposePtr(pn);
    return ok;
}

/* An application as AppleScript keeps it: a header of 94 bytes (the
 * 'null' target, its FSSpec, its signature, 'alis') and its alias. */
as_obj *as_application_named(as_obj *name)
{
    as_obj *app = as_new(V_APP);
    app->a = name ? as_text(name->bytes, name->n) : as_cstr("");
    if (!name || !g_cpu)
        return app;
    gaddr spec = tb_NewPtr(FSSpec_SIZEOF, false, true);
    uint32_t creator = 0;
    if (find_app(name, spec, &creator)) {
        gaddr hp = tb_NewPtr(4, false, true);
        int16_t err = tb_NewAlias(0, spec, hp);
        gaddr h = rd32(hp);
        tb_DisposePtr(hp);
        if (!err && h && rd32(h)) {
            int32_t n = tb_GetHandleSize(h);
            uint8_t *d = bb_malloc(94 + (size_t)n, BB_BYTES);
            memset(d, 0, 94);
            memcpy(d, "null", 4);
            d[8] = 0x00, d[9] = 0x01, d[10] = 0xDF, d[11] = 0x80;
            uint8_t s[FSSpec_SIZEOF];
            gget(s, spec, FSSpec_SIZEOF);
            memcpy(d + 12, s, 2 + 4);          /* vRefNum, parID */
            memcpy(d + 18, s + 6, 64);         /* name */
            d[82] = (uint8_t)(creator >> 24), d[83] = (uint8_t)(creator >> 16);
            d[84] = (uint8_t)(creator >> 8), d[85] = (uint8_t)creator;
            d[88] = 0x11;
            memcpy(d + 90, "alis", 4);
            gget(d + 94, rd32(h), (uint32_t)n);
            app->b = as_text(d, 94 + (size_t)n);
            app->b->kind = V_BYTES;
            app->bytes = bb_malloc((size_t)n + 1, BB_BYTES);
            memcpy(app->bytes, d + 94, (size_t)n);
            app->n = (uint32_t)n;
            app->code = creator;
            bb_free(d);
            tb_DisposeHandle(h);
        }
    }
    tb_DisposePtr(spec);
    /* The Finder is there with no file of its own on the disk: Blue Box's
     * stand-in answers its suite (finder_suite.c) */
    if (!app->code && name->n == 6 && !strncasecmp((const char *)name->bytes, "Finder", 6))
        app->code = 0x4D414353; /* 'MACS' */
    return app;
}

/* Application dictionaries read, by signature (host memory; rebuilt as
 * needed). */
typedef struct {
    uint32_t sig;
    char name[64];
    as_terms *t;
} app_terms;
BB_HOST static app_terms *apps;
BB_HOST static uint32_t napps;

static void add_aetes(as_terms *t, gaddr spec)
{
    int16_t before = tb_CurResFile();
    int16_t rn = tb_FSpOpenResFile(spec, 1);
    if (rn < 0)
        return;
    int16_t n = tb_Count1Resources((int32_t)T("aete"));
    for (int16_t i = 1; i <= n; i++) {
        gaddr h = tb_Get1IndResource((int32_t)T("aete"), i);
        if (!h || !rd32(h))
            continue;
        int32_t len = tb_GetHandleSize(h);
        uint8_t *d = bb_host_malloc((size_t)len + 1);
        gget(d, rd32(h), (uint32_t)len);
        as_terms_add_aete(t, d, (size_t)len);
        bb_host_free(d);
    }
    tb_CloseResFile(rn);
    if (before)
        tb_UseResFile(before);
}

const as_terms *as_terms_for_app(as_obj *app)
{
    const as_terms *base = as_terms_builtin();
    if (!app || app->kind != V_APP || !g_cpu)
        return base;
    char name[64] = "";
    if (app->a)
        snprintf(name, sizeof name, "%.*s", (int)app->a->n, (const char *)app->a->bytes);
    for (uint32_t i = 0; i < napps; i++)
        if ((app->code && apps[i].sig == app->code) || (!app->code && !strcasecmp(apps[i].name, name)))
            return apps[i].t;
    as_terms *t = as_terms_new();
    t->next = base;
    gaddr spec = tb_NewPtr(FSSpec_SIZEOF, false, true);
    uint32_t creator = 0;
    as_obj *path = app->bytes && app->n ? as_file_path(&(as_obj){ .kind = V_DESC, .code = T("alis"),
                                                                     .bytes = app->bytes, .n = app->n })
                                        : NULL;
    bool found = false;
    if (path) {
        gaddr pn = pstr_of(path);
        found = tb_FSMakeFSSpec(0, 0, pn, spec) == noErr;
        tb_DisposePtr(pn);
    }
    if (!found && app->a && app->a->n)
        found = find_app(app->a, spec, &creator);
    as_clear_error();
    if (found)
        add_aetes(t, spec);
    else if (app->code == T("MACS")) /* the Finder Blue Box stands in for */
        as_terms_add_aete(t, bb_finder_terminology, bb_finder_terminology_size);
    tb_DisposePtr(spec);
    apps = bb_host_realloc(apps, (napps + 1) * sizeof *apps);
    apps[napps].sig = (uint32_t)app->code;
    snprintf(apps[napps].name, sizeof apps[napps].name, "%s", name);
    apps[napps].t = t;
    napps++;
    return t;
}

/* The 'aete' of each file in the Scripting Additions folder (in the
 * Extensions folder before System 7.5's own). */
static void add_osax_folder(as_terms *t)
{
    if (!g_cpu)
        return;
    static const char *const folders[] = { "\xC4scr", "extn" };
    gaddr vp = tb_NewPtr(8, false, true), pb = tb_NewPtr(CInfoPBRec_SIZEOF, false, true),
          name = tb_NewPtr(256, false, true), spec = tb_NewPtr(FSSpec_SIZEOF, false, true);
    for (int f = 0; f < 2; f++) {
        if (tb_FindFolder(-1, (int32_t)T(folders[f]), 0, vp, vp + 2) != noErr)
            continue;
        int16_t vref = (int16_t)rd16(vp);
        int32_t dir = (int32_t)rd32(vp + 2);
        if (f == 1) {
            /* Extensions:Scripting Additions */
            static const char sub[] = "\x13Scripting Additions";
            gput(name, sub, sizeof sub - 1);
            if (tb_FSMakeFSSpec(vref, dir, name, spec) != noErr)
                continue;
            for (uint32_t b = 0; b < CInfoPBRec_SIZEOF; b++)
                wr8(pb + b, 0);
            wr32(pb + DirInfo_ioNamePtr_off, spec + FSSpec_name_off);
            wr16(pb + DirInfo_ioVRefNum_off, (uint16_t)vref);
            wr32(pb + DirInfo_ioDrDirID_off, (uint32_t)dir);
            if (tb_PBGetCatInfo(pb, false) != noErr)
                continue;
            dir = (int32_t)rd32(pb + DirInfo_ioDrDirID_off);
        }
        for (int16_t i = 1; i < 512; i++) {
            for (uint32_t b = 0; b < CInfoPBRec_SIZEOF; b++)
                wr8(pb + b, 0);
            wr8(name, 0);
            wr32(pb + DirInfo_ioNamePtr_off, name);
            wr16(pb + DirInfo_ioVRefNum_off, (uint16_t)vref);
            wr32(pb + DirInfo_ioDrDirID_off, (uint32_t)dir);
            wr16(pb + DirInfo_ioFDirIndex_off, (uint16_t)i);
            if (tb_PBGetCatInfo(pb, false) != noErr)
                break;
            if (rd8(pb + 30) & 0x10) /* a folder */
                continue;
            if (tb_FSMakeFSSpec(vref, dir, name, spec) == noErr)
                add_aetes(t, spec);
        }
        break;
    }
    tb_DisposePtr(vp);
    tb_DisposePtr(pb);
    tb_DisposePtr(name);
    tb_DisposePtr(spec);
}

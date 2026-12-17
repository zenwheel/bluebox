/*
 * AppleScript's commands (M14): the scripting additions, written here
 * rather than loaded from Apple's 'osax' files, and the Apple Events a
 * script sends to applications.
 *
 * Everything stays inside Blue Box.  Dialogs are shown by the host as
 * native ones (as classic alerts are), only to show text and take the
 * answer; files are the guest's (its File Manager), the clipboard is the
 * guest's scrap, speech the guest's Speech Manager.  Commands that would
 * reach outside (do shell script, open location, mount volume ...) are
 * refused, and `tell application` reaches only the program itself and
 * other Blue Box runs (aem_script_send), never the host's applications.
 */
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "as_internal.h"
#include "tb_internal.h"

#define T(s) fourcc(s)

int16_t aem_script_send(gaddr evt, gaddr reply); /* aem.c */
void machine_pass_tick(void);                    /* trap.c */

/* ---------------------------------------------------------------------- */
/* Dialogs, shown by the host */

BB_HOST static machine_script_dialog_fn dialog_fn;
BB_HOST static void *dialog_ctx;

void machine_set_script_dialog_handler(machine_script_dialog_fn fn, void *ctx)
{
    dialog_fn = fn;
    dialog_ctx = ctx;
}

static void copy_text(char *out, size_t cap, as_obj *t)
{
    size_t n = t && t->kind == V_TEXT ? (t->n < cap - 1 ? t->n : cap - 1) : 0;
    if (n)
        memcpy(out, t->bytes, n);
    out[n] = 0;
}

static as_obj *param(as_obj *params, const char *code)
{
    return params ? as_record_get_code(params, T(code)) : NULL;
}

static as_obj *text_param(as_obj *v)
{
    if (!v)
        return NULL;
    v = as_deref(v);
    return v ? as_to_text(v) : NULL;
}

/* Ask the host, or answer as the user would at once when there is none
 * (headless runs): the default button, the default answer. */
/* BLUEBOX_SCRIPT_ANSWERS: a headless run's answers to the dialogs, in
 * order, separated by "|": a button's title chooses it, anything else is
 * typed into the dialog's text field (or picks a list's item) and the
 * default button chosen.  Once they run out, the defaults again.  The
 * classic Standard File dialog takes its answers from them too. */
bool as_script_answer(char *out, size_t size)
{
    BB_HOST static const char *next; /* the run's environment */
    BB_HOST static bool started;
    if (!started) {
        started = true;
        next = getenv("BLUEBOX_SCRIPT_ANSWERS");
    }
    if (!next || !*next)
        return false;
    const char *end = strchr(next, '|');
    size_t n = end ? (size_t)(end - next) : strlen(next);
    snprintf(out, size, "%.*s", (int)(n < size - 1 ? n : size - 1), next);
    next = end ? end + 1 : next + n;
    return true;
}

static bool scripted_answer(machine_script_dialog *d, int *button)
{
    char answer[256];
    if (!as_script_answer(answer, sizeof answer))
        return false;
    for (int i = 0; i < d->nbuttons; i++)
        if (!strcmp(d->buttons[i], answer)) {
            *button = i + 1;
            return true;
        }
    if (d->kind == MACHINE_SCRIPT_LIST) {
        for (int i = 0; i < d->nitems; i++)
            if (!strcmp(d->items[i], answer))
                d->selected = i;
    } else if (d->has_answer) {
        snprintf(d->answer, sizeof d->answer, "%s", answer);
    }
    *button = d->default_button ? d->default_button : 1;
    return true;
}

int as_ask(machine_script_dialog *d)
{
    if (dialog_fn)
        return dialog_fn(d, dialog_ctx);
    int b = d->default_button;
    if (!b && d->kind == MACHINE_SCRIPT_DIALOG) {
        /* No default: the rightmost button that isn't Cancel, as a hurried user would. */
        for (int i = d->nbuttons; i >= 1 && !b; i--)
            if (i != d->cancel_button)
                b = i;
        if (!b)
            b = d->nbuttons;
        if (d->giving_up)
            b = 0;
    }
    if (d->kind == MACHINE_SCRIPT_LIST) {
        b = 1;
        if (d->selected < 0)
            d->selected = 0;
    }
    scripted_answer(d, &b);
    char msg[160];
    snprintf(msg, sizeof msg, "%s", d->message);
    for (char *p = msg; *p; p++)
        if (*p == '\r' || *p == '\n')
            *p = ' ';
    if (d->kind == MACHINE_SCRIPT_DIALOG)
        LOGF(LOG_UNIMPL | LOG_TRAPS, "AppleScript: display dialog \"%s\" -> %s%s%s\n", msg,
             b ? d->buttons[b - 1] : "(gave up)", d->has_answer ? ", answer " : "", d->has_answer ? d->answer : "");
    else
        LOGF(LOG_UNIMPL | LOG_TRAPS, "AppleScript: choose from list \"%s\" -> item %d\n", msg, d->selected + 1);
    machine_idle_answered(); /* the user's answer takes time */
    return b;
}

/* Whether the host shows dialogs (not a headless run's). */
bool as_dialogs_native(void) { return dialog_fn != NULL; }

static as_obj *display_dialog(as_obj *direct, as_obj *params)
{
    machine_script_dialog d;
    memset(&d, 0, sizeof d);
    d.kind = MACHINE_SCRIPT_DIALOG;
    d.icon = MACHINE_ALERT_PLAIN;
    as_obj *msg = text_param(direct ? direct : as_cstr(""));
    if (!msg)
        return NULL;
    copy_text(d.message, sizeof d.message, msg);
    as_obj *btns = param(params, "btns");
    if (btns) {
        btns = as_deref(btns);
        if (btns && btns->kind != V_LIST)
            btns = as_coerce(btns, T("list"));
        if (!btns)
            return NULL;
        if (btns->n > 3)
            return as_raise(-50, btns, "A dialog can have at most three buttons.");
        for (uint32_t i = 0; i < btns->n; i++) {
            as_obj *t = as_to_text(btns->items[i]);
            if (!t)
                return NULL;
            copy_text(d.buttons[i], sizeof d.buttons[i], t);
        }
        d.nbuttons = (int)btns->n;
    } else {
        strcpy(d.buttons[0], "Cancel");
        strcpy(d.buttons[1], "OK");
        d.nbuttons = 2;
        d.default_button = 2;
    }
    for (int i = 0; i < d.nbuttons; i++)
        if (!strcasecmp(d.buttons[i], "Cancel"))
            d.cancel_button = i + 1;
    as_obj *dflt = param(params, "dflt");
    if (dflt) {
        dflt = as_deref(dflt);
        double n;
        bool is_int;
        if (dflt && dflt->kind == V_TEXT) {
            for (int i = 0; i < d.nbuttons; i++)
                if (strlen(d.buttons[i]) == dflt->n && !strncasecmp(d.buttons[i], (const char *)dflt->bytes, dflt->n))
                    d.default_button = i + 1;
        } else if (dflt && as_to_number(dflt, &n, &is_int) && n >= 1 && n <= d.nbuttons) {
            d.default_button = (int)n;
        } else if (!dflt) {
            return NULL;
        }
        if (!d.default_button)
            return as_raise(-50, dflt, "The default button isn't one of the dialog's buttons.");
    }
    as_obj *icon = param(params, "disp");
    if (icon) {
        double n;
        bool is_int;
        int k = -1;
        if (icon->kind == V_CONST)
            k = (int)(icon->code & 0xFF);
        else if (as_to_number(icon, &n, &is_int))
            k = (int)n;
        d.icon = k == 0 ? MACHINE_ALERT_STOP : k == 1 ? MACHINE_ALERT_NOTE : k == 2 ? MACHINE_ALERT_CAUTION
                                                                             : MACHINE_ALERT_PLAIN;
    }
    as_obj *answer = param(params, "dtxt");
    if (answer) {
        as_obj *t = text_param(answer);
        if (!t)
            return NULL;
        d.has_answer = true;
        copy_text(d.answer, sizeof d.answer, t);
    }
    as_obj *givu = param(params, "givu");
    if (givu) {
        double n;
        bool is_int;
        givu = as_deref(givu);
        if (!givu || !as_to_number(givu, &n, &is_int))
            return givu ? as_raise(asErrCantCoerce, givu, "Can't make the giving up time a number.") : NULL;
        d.giving_up = n < 1 ? 1 : (int)n;
    }
    int b = as_ask(&d);
    if (b < 0 || b > d.nbuttons)
        b = d.default_button;
    if (b && b == d.cancel_button)
        return as_raise(asErrUserCanceled, NULL, "User canceled.");
    as_obj *r = as_record();
    as_record_set(r, as_const(T("bhit")), as_cstr(b ? d.buttons[b - 1] : ""));
    if (d.has_answer)
        as_record_set(r, as_const(T("ttxt")), as_cstr(d.answer));
    if (d.giving_up)
        as_record_set(r, as_const(T("gavu")), as_bool(b == 0));
    return r;
}

static as_obj *choose_from_list(as_obj *direct, as_obj *params)
{
    as_obj *l = direct ? as_deref(direct) : NULL;
    if (!l)
        return direct ? NULL : as_raise(-50, NULL, "choose from list needs a list.");
    if (l->kind != V_LIST)
        l = as_coerce(l, T("list"));
    if (!l)
        return NULL;
    machine_script_dialog d;
    memset(&d, 0, sizeof d);
    d.kind = MACHINE_SCRIPT_LIST;
    as_obj *prompt = text_param(param(params, "prmp"));
    copy_text(d.message, sizeof d.message, prompt ? prompt : as_cstr("Please make your selection:"));
    as_obj *ok = text_param(param(params, "okbt")), *cancel = text_param(param(params, "cnbt"));
    copy_text(d.buttons[0], sizeof d.buttons[0], ok ? ok : as_cstr("OK"));
    copy_text(d.buttons[1], sizeof d.buttons[1], cancel ? cancel : as_cstr("Cancel"));
    d.nbuttons = 2;
    d.default_button = 1;
    d.cancel_button = 2;
    char **items = bb_calloc(l->n ? l->n : 1, sizeof *items, BB_TAG(char *));
    for (uint32_t i = 0; i < l->n; i++) {
        as_obj *t = as_to_text(l->items[i]);
        if (!t) {
            for (uint32_t k = 0; k < i; k++)
                bb_free(items[k]);
            bb_free(items);
            return NULL;
        }
        items[i] = bb_strndup((const char *)t->bytes, t->n);
    }
    d.items = (const char *const *)items;
    d.nitems = (int)l->n;
    d.selected = -1;
    as_obj *initial = param(params, "inSL");
    if (initial) {
        initial = as_deref(initial);
        if (initial && initial->kind == V_LIST && initial->n)
            initial = initial->items[0];
        for (uint32_t i = 0; initial && i < l->n && d.selected < 0; i++)
            if (as_equal(l->items[i], initial))
                d.selected = (int)i;
    }
    int b = l->n ? as_ask(&d) : 2;
    for (uint32_t i = 0; i < l->n; i++)
        bb_free(items[i]);
    bb_free(items);
    if (b != 1 || d.selected < 0 || d.selected >= (int)l->n)
        return as_bool(false);
    as_obj *r = as_list(1);
    as_list_push(r, l->items[d.selected]);
    return r;
}

/* ---------------------------------------------------------------------- */
/* The guest's files, by alias or path */

/* A guest Pascal string of text, in a pointer the caller disposes of. */
static gaddr guest_pstr(as_obj *t)
{
    gaddr p = tb_NewPtr(256, false, true);
    uint32_t n = t->n > 255 ? 255 : t->n;
    wr8(p, (uint8_t)n);
    gput(p + 1, t->bytes, n);
    return p;
}

/* A file as a script names it (an alias, or a path) as an FSSpec in spec. */
static bool file_spec(as_obj *v, gaddr spec)
{
    v = as_deref(v);
    if (!v)
        return false;
    if (v->kind == V_DESC && v->code == T("alis")) {
        gaddr h = tb_NewHandle((int32_t)v->n, false, false);
        if (!h || !rd32(h)) {
            as_raise(memFullErr, v, "Out of memory.");
            return false;
        }
        gput(rd32(h), v->bytes, v->n);
        gaddr changed = tb_NewPtr(2, false, true);
        int16_t err = tb_ResolveAlias(0, h, spec, changed);
        tb_DisposePtr(changed);
        tb_DisposeHandle(h);
        if (err) {
            as_raise(err, v, "Can't find the file of an alias (error %d).", err);
            return false;
        }
        return true;
    }
    if (v->kind == V_DESC && v->code == T("fss ") && v->n >= FSSpec_SIZEOF) {
        gput(spec, v->bytes, FSSpec_SIZEOF);
        return true;
    }
    if (v->kind == V_DESC && (v->code == T("fss ") || v->code == T("alis"))) {
        /* a file specification too short to be one (its text would be
         * this again) */
        as_raise(-43, v, "A file that can't be found.");
        return false;
    }
    as_obj *t = as_to_text(v);
    if (!t)
        return false;
    gaddr name = guest_pstr(t);
    int16_t err = tb_FSMakeFSSpec(0, 0, name, spec);
    tb_DisposePtr(name);
    if (err) {
        char s[128];
        as_show(v, s, sizeof s);
        as_raise(err, v, "Can't find the file %s (error %d).", s, err);
        return false;
    }
    return true;
}

static as_obj *alias_of_spec(gaddr spec)
{
    gaddr hp = tb_NewPtr(4, false, true);
    int16_t err = tb_NewAlias(0, spec, hp);
    gaddr h = rd32(hp);
    tb_DisposePtr(hp);
    if (err || !h || !rd32(h))
        return as_raise(err ? err : memFullErr, NULL, "Can't make an alias (error %d).", err);
    int32_t n = tb_GetHandleSize(h);
    uint8_t *buf = bb_malloc((size_t)n, BB_BYTES);
    gget(buf, rd32(h), (uint32_t)n);
    as_obj *a = as_desc(T("alis"), buf, (size_t)n);
    bb_free(buf);
    tb_DisposeHandle(h);
    return a;
}

/* An FSSpec's full path ("Disk:Folder:File"), through the catalog. */
static as_obj *spec_path(gaddr spec)
{
    char parts[16][64];
    int np = 0;
    gaddr pb = tb_NewPtr(CInfoPBRec_SIZEOF, false, true), name = tb_NewPtr(256, false, true);
    int16_t vref = (int16_t)rd16(spec + FSSpec_vRefNum_off);
    int32_t dir = (int32_t)rd32(spec + FSSpec_parID_off);
    uint8_t len = rd8(spec + FSSpec_name_off);
    /* a folder's path ends with a colon, as AppleScript writes one */
    for (uint32_t i = 0; i < CInfoPBRec_SIZEOF; i++)
        wr8(pb + i, 0);
    wr32(pb + DirInfo_ioNamePtr_off, spec + FSSpec_name_off);
    wr16(pb + DirInfo_ioVRefNum_off, (uint16_t)vref);
    wr32(pb + DirInfo_ioDrDirID_off, (uint32_t)dir);
    bool folder = len && !tb_PBGetCatInfo(pb, false) && (rd8(pb + DirInfo_ioFlAttrib_off) & 0x10);
    gget(parts[np], spec + FSSpec_name_off + 1, len > 63 ? 63 : len);
    parts[np++][len > 63 ? 63 : len] = 0;
    while (dir > 1 && np < 16) {
        for (uint32_t i = 0; i < CInfoPBRec_SIZEOF; i++)
            wr8(pb + i, 0);
        wr32(pb + DirInfo_ioNamePtr_off, name);
        wr16(pb + DirInfo_ioVRefNum_off, (uint16_t)vref);
        wr16(pb + DirInfo_ioFDirIndex_off, (uint16_t)-1);
        wr32(pb + DirInfo_ioDrDirID_off, (uint32_t)dir);
        if (tb_PBGetCatInfo(pb, false))
            break;
        uint8_t l = rd8(name);
        gget(parts[np], name + 1, l > 63 ? 63 : l);
        parts[np++][l > 63 ? 63 : l] = 0;
        dir = (int32_t)rd32(pb + DirInfo_ioDrParID_off);
    }
    tb_DisposePtr(pb);
    tb_DisposePtr(name);
    as_obj *t = as_text("", 0);
    for (int i = np; i-- > 0;) {
        as_text_append(t, parts[i], strlen(parts[i]));
        if (i || folder)
            as_text_append(t, ":", 1);
    }
    return t;
}

/* The path an alias record keeps (its full path, tag 2), when the file
 * isn't there to resolve it. */
static as_obj *recorded_path(as_obj *a)
{
    const uint8_t *p = a->bytes;
    uint32_t n = a->n, off = 150;
    while (off + 4 <= n) {
        int16_t tag = (int16_t)(p[off] << 8 | p[off + 1]);
        uint32_t len = (uint32_t)(p[off + 2] << 8 | p[off + 3]);
        if (tag == -1 || off + 4 + len > n)
            break;
        if (tag == 2)
            return as_text(p + off + 4, len);
        off += 4 + ((len + 1) & ~1u);
    }
    if (n >= 114 && p[10] < 28 && p[50] < 64) {
        as_obj *t = as_text(p + 11, p[10]);
        as_text_append(t, ":", 1);
        as_text_append(t, p + 51, p[50]);
        return t;
    }
    return NULL;
}

as_obj *as_file_path(as_obj *file)
{
    if (file->kind != V_DESC || (file->code != T("alis") && file->code != T("fss ")))
        return NULL;
    gaddr spec = tb_NewPtr(FSSpec_SIZEOF, false, true);
    bool ok = file_spec(file, spec);
    as_obj *r = ok ? spec_path(spec) : NULL;
    tb_DisposePtr(spec);
    if (!ok)
        as_clear_error();
    if (!r && file->code == T("alis"))
        r = recorded_path(file);
    return r;
}

static int32_t pb_call(int16_t (*fn)(gaddr, bool), int16_t refnum, gaddr buf, int32_t count, int32_t *actual);

/* new file: a file the user names (Standard File's save panel), as a
 * file specification; with a prompt and a default name. */
static as_obj *new_file(as_obj *params)
{
    gaddr reply = tb_NewPtr(StandardFileReply_SIZEOF, false, true);
    gaddr prompt = 0, name = 0;
    as_obj *p = param(params, "prmt"), *d = param(params, "dfnm");
    as_obj *pt = p ? as_to_text(as_deref(p)) : as_cstr("New file name:");
    as_obj *dt = d ? as_to_text(as_deref(d)) : as_cstr("untitled");
    if (!pt || !dt) {
        tb_DisposePtr(reply);
        return NULL;
    }
    prompt = guest_pstr(pt);
    name = guest_pstr(dt);
    tb_StandardPutFile(prompt, name, reply);
    as_obj *r;
    if (rd8(reply + StandardFileReply_sfGood_off)) {
        uint8_t b[FSSpec_SIZEOF];
        gget(b, reply + StandardFileReply_sfFile_off, FSSpec_SIZEOF);
        r = as_desc(T("fss "), b, FSSpec_SIZEOF);
    } else {
        r = as_raise(asErrUserCanceled, NULL, "User canceled.");
    }
    tb_DisposePtr(prompt);
    tb_DisposePtr(name);
    tb_DisposePtr(reply);
    return r;
}


/* A file a script names: file "Disk:Folder:Name" is a file specification
 * (the file need not be there), alias "..." an alias to one that is. */
as_obj *as_file_value(uint32_t cls, as_obj *path)
{
    as_obj *t = as_to_text(path);
    if (!t)
        return NULL;
    gaddr spec = tb_NewPtr(FSSpec_SIZEOF, false, true), name = guest_pstr(t);
    int16_t err = tb_FSMakeFSSpec(0, 0, name, spec);
    tb_DisposePtr(name);
    as_obj *r = NULL;
    if (err && !(err == fnfErr && cls != T("alis"))) {
        char sh[300];
        as_show(t, sh, sizeof sh);
        r = as_raise(err == fnfErr || err == -120 || err == -35 ? -43 : err, path, "File %s wasn't found.", sh);
    } else if (cls == T("alis")) {
        r = alias_of_spec(spec);
    } else {
        uint8_t b[FSSpec_SIZEOF];
        gget(b, spec, FSSpec_SIZEOF);
        r = as_desc(T("fss "), b, FSSpec_SIZEOF);
    }
    tb_DisposePtr(spec);
    return r;
}

/* A fork of a file, read whole (bb_malloc'd); NULL with *err. */
static uint8_t *read_fork(gaddr spec, bool rsrc, size_t *len, int16_t *err)
{
    gaddr rp = tb_NewPtr(2, false, true);
    *err = rsrc ? tb_FSpOpenRF(spec, 1, rp) : tb_FSpOpenDF(spec, 1, rp);
    int16_t refnum = (int16_t)rd16(rp);
    tb_DisposePtr(rp);
    if (*err)
        return NULL;
    int32_t eof = 0, got = 0;
    pb_call(tb_PBGetEOF, refnum, 0, 0, &eof);
    uint8_t *out = NULL;
    gaddr buf = eof > 0 ? tb_NewPtr(eof, false, false) : 0;
    if (eof > 0 && !buf) {
        *err = memFullErr;
    } else if (eof > 0) {
        *err = (int16_t)pb_call(tb_PBRead, refnum, buf, eof, &got);
        if (!*err || *err == -39) {
            *err = 0;
            out = bb_malloc((size_t)got + 1, BB_BYTES);
            gget(out, buf, (uint32_t)got);
            *len = (size_t)got;
        }
        tb_DisposePtr(buf);
    } else {
        out = bb_malloc(1, BB_BYTES);
        *len = 0;
    }
    pb_call(tb_PBClose, refnum, 0, 0, NULL);
    return out;
}

static uint32_t be32_at(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static void be32_put(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

/* A resource in a resource fork's bytes, by type and ID: where its data is. */
static const uint8_t *fork_resource(const uint8_t *f, size_t n, uint32_t type, int16_t id, size_t *len)
{
    if (n < 16)
        return NULL;
    uint32_t doff = be32_at(f), moff = be32_at(f + 4);
    if (moff > n || n - moff < 30 || doff > n)
        return NULL;
    const uint8_t *m = f + moff;
    size_t mlen = n - moff;
    uint32_t tl = (uint32_t)(m[24] << 8 | m[25]);
    if (tl + 2 > mlen)
        return NULL;
    uint32_t ntypes = (uint32_t)((m[tl] << 8 | m[tl + 1]) + 1) & 0xFFFF;
    for (uint32_t t = 0; t < ntypes; t++) {
        uint32_t e = tl + 2 + 8 * t;
        if (e + 8 > mlen)
            return NULL;
        if (be32_at(m + e) != type)
            continue;
        uint32_t count = (uint32_t)((m[e + 4] << 8 | m[e + 5]) + 1) & 0xFFFF, rl = tl + (uint32_t)(m[e + 6] << 8 | m[e + 7]);
        for (uint32_t k = 0; k < count; k++) {
            uint32_t r = rl + 12 * k;
            if (r + 12 > mlen)
                return NULL;
            if ((int16_t)(m[r] << 8 | m[r + 1]) != id)
                continue;
            uint32_t off = doff + (be32_at(m + r + 4) & 0xFFFFFF);
            if (off + 4 > n || be32_at(f + off) > n - off - 4)
                return NULL;
            *len = be32_at(f + off);
            return f + off + 4;
        }
    }
    return NULL;
}

/* load script: a compiled script file's 'scpt' 128 (AppleScript 1.x
 * keeps it in the resource fork), else its data fork. */
as_obj *as_load_script_file(as_obj *file)
{
    gaddr spec = tb_NewPtr(FSSpec_SIZEOF, false, true);
    if (!file_spec(file, spec)) {
        tb_DisposePtr(spec);
        return NULL;
    }
    size_t n = 0, len = 0;
    int16_t err;
    as_obj *r = NULL;
    uint8_t *fork = read_fork(spec, true, &n, &err);
    const uint8_t *d = fork ? fork_resource(fork, n, T("scpt"), 128, &len) : NULL;
    if (d) {
        r = as_script_from_data(d, len);
    } else {
        bb_free(fork);
        fork = read_fork(spec, false, &n, &err);
        if (fork && n >= 12 && (!memcmp(fork, "FasdUAS ", 8) || (fork[0] == '#' && fork[1] == '!')))
            r = as_script_from_data(fork, n);
        else if (err)
            r = as_raise(err, file, "Can't read the script file (error %d).", err);
        else
            r = as_raise(-192 /* resNotFound */, file, "The file isn't a compiled script.");
    }
    bb_free(fork);
    tb_DisposePtr(spec);
    return r;
}

/* store script: a compiled script file ('osas', Script Editor's), its
 * script in 'scpt' 128 of an otherwise empty resource fork. */
static as_obj *store_script(as_obj *direct, as_obj *params)
{
    if (!direct)
        return as_raise(-50, NULL, "store script needs a script.");
    as_obj *file = param(params, "fpth");
    if (!file)
        return as_raise(-50, direct, "store script needs a file to store the script in.");
    as_obj *repl = param(params, "savo");
    uint32_t mode = repl && repl->kind == V_CONST ? (uint32_t)repl->code : T("ask ");
    if (repl && repl->kind == V_BOOL)
        mode = repl->i ? T("yes ") : T("no  ");
    if (file->kind == V_REF && !as_app_rooted(file))
        file = as_deref(file);
    if (!file)
        return NULL;
    gaddr spec = tb_NewPtr(FSSpec_SIZEOF, false, true), finfo = tb_NewPtr(16, false, true);
    as_obj *result = NULL;
    size_t len = 0;
    uint8_t *data = NULL;
    if (file->kind == V_DESC && file->code == T("fss ") && file->n >= FSSpec_SIZEOF) {
        gput(spec, file->bytes, FSSpec_SIZEOF);
    } else if (!file_spec(file, spec)) {
        as_obj *t = as_to_text(file);
        if (!t)
            goto done;
        as_clear_error();
        as_obj *f = as_file_value(T("file"), t);
        if (!f)
            goto done;
        gput(spec, f->bytes, FSSpec_SIZEOF);
    }
    if (tb_FSpGetFInfo(spec, finfo) == noErr) {
        if (mode == T("no  ")) {
            result = as_raise(-48 /* dupFNErr */, file, "Duplicate file name.");
            goto done;
        }
        if (mode == T("ask ")) {
            machine_script_dialog dlg = { .kind = MACHINE_SCRIPT_DIALOG, .icon = MACHINE_ALERT_CAUTION };
            snprintf(dlg.message, sizeof dlg.message, "A file of that name already exists. Replace it?");
            snprintf(dlg.buttons[0], sizeof dlg.buttons[0], "Cancel");
            snprintf(dlg.buttons[1], sizeof dlg.buttons[1], "Replace");
            dlg.nbuttons = 2;
            dlg.default_button = 2;
            dlg.cancel_button = 1;
            if (as_ask(&dlg) != 2) {
                result = as_raise(asErrUserCanceled, NULL, "User canceled.");
                goto done;
            }
        }
        int16_t err = tb_FSpDelete(spec);
        if (err) {
            result = as_raise(err, file, "Can't replace the file (error %d).", err);
            goto done;
        }
    }
    as_obj *v = direct->kind == V_REF && !as_app_rooted(direct) ? as_deref(direct) : direct;
    if (!v || !(data = as_script_to_data(v, &len)))
        goto done;
    int16_t err = tb_FSpCreate(spec, (int32_t)T("ToyS"), (int32_t)T("osas"), 0);
    if (!err) {
        /* the fork: its header, the script's data, the map with one type */
        size_t n = 256 + 4 + len + 50;
        uint8_t *fork = bb_calloc(1, n, BB_BYTES);
        uint32_t doff = 256, moff = (uint32_t)(256 + 4 + len), dlen = (uint32_t)(4 + len);
        uint32_t hdr[4] = { doff, moff, dlen, 50 };
        for (int i = 0; i < 4; i++) {
            be32_put(fork + 4 * i, hdr[i]);
            be32_put(fork + moff + 4 * i, hdr[i]);
        }
        be32_put(fork + doff, (uint32_t)len);
        memcpy(fork + doff + 4, data, len);
        uint8_t *m = fork + moff;
        m[24] = 0, m[25] = 28;      /* the type list */
        m[26] = 0, m[27] = 50;      /* the name list (empty) */
        m[28] = 0, m[29] = 0;       /* one type */
        be32_put(m + 30, T("scpt"));
        m[34] = 0, m[35] = 0;       /* one of it */
        m[36] = 0, m[37] = 10;      /* its reference list */
        m[38] = 0, m[39] = 128;     /* ID 128 */
        m[40] = 0xFF, m[41] = 0xFF; /* no name */
        gaddr rp = tb_NewPtr(2, false, true);
        err = tb_FSpOpenRF(spec, 2, rp);
        int16_t refnum = (int16_t)rd16(rp);
        tb_DisposePtr(rp);
        if (!err) {
            gaddr buf = tb_NewPtr((int32_t)n, false, false);
            if (!buf) {
                err = memFullErr;
            } else {
                gput(buf, fork, (uint32_t)n);
                err = (int16_t)pb_call(tb_PBWrite, refnum, buf, (int32_t)n, NULL);
                tb_DisposePtr(buf);
            }
            pb_call(tb_PBClose, refnum, 0, 0, NULL);
        }
        bb_free(fork);
    }
    if (err)
        result = as_raise(err, file, "Can't store the script (error %d).", err);
    else
        result = as_undef();
done:
    bb_free(data);
    tb_DisposePtr(spec);
    tb_DisposePtr(finfo);
    return result;
}

/* list folder: the names of what a folder holds, invisible ones too
 * unless `without invisibles`. */
static as_obj *list_folder(as_obj *direct, as_obj *params)
{
    gaddr spec = tb_NewPtr(FSSpec_SIZEOF, false, true);
    if (!direct || !file_spec(direct, spec)) {
        tb_DisposePtr(spec);
        return direct ? NULL : as_raise(-50, NULL, "list folder needs a folder.");
    }
    bool invisibles = true;
    as_obj *inv = param(params, "lfiv");
    if (inv)
        as_truth(as_deref(inv), &invisibles);
    gaddr pb = tb_NewPtr(CInfoPBRec_SIZEOF, false, true), name = tb_NewPtr(256, false, true);
    int16_t vref = (int16_t)rd16(spec + FSSpec_vRefNum_off);
    /* the folder's own ID */
    wr32(pb + DirInfo_ioNamePtr_off, spec + FSSpec_name_off);
    wr16(pb + DirInfo_ioVRefNum_off, (uint16_t)vref);
    wr32(pb + DirInfo_ioDrDirID_off, rd32(spec + FSSpec_parID_off));
    int16_t err = tb_PBGetCatInfo(pb, false);
    as_obj *r;
    if (err || !(rd8(pb + DirInfo_ioFlAttrib_off) & 0x10)) {
        r = as_raise(err ? err : -120, direct, "That isn't a folder (error %d).", err ? err : -120);
    } else {
        int32_t dir = (int32_t)rd32(pb + DirInfo_ioDrDirID_off);
        r = as_list(0);
        for (int16_t i = 1; i < 32000; i++) {
            for (uint32_t k = 0; k < CInfoPBRec_SIZEOF; k++)
                wr8(pb + k, 0);
            wr32(pb + DirInfo_ioNamePtr_off, name);
            wr16(pb + DirInfo_ioVRefNum_off, (uint16_t)vref);
            wr16(pb + DirInfo_ioFDirIndex_off, (uint16_t)i);
            wr32(pb + DirInfo_ioDrDirID_off, (uint32_t)dir);
            if (tb_PBGetCatInfo(pb, false))
                break;
            /* Finder flags: 0x4000 invisible (files' and folders' alike) */
            bool hidden = (rd16(pb + HFileInfo_ioFlFndrInfo_off + 8) & 0x4000) != 0;
            if (hidden && !invisibles)
                continue;
            uint8_t len = rd8(name);
            char buf[256];
            gget(buf, name + 1, len);
            as_list_push(r, as_text(buf, len));
        }
    }
    tb_DisposePtr(pb);
    tb_DisposePtr(name);
    tb_DisposePtr(spec);
    return r;
}

/* A folder's size: what it holds, data and resource forks, folders
 * within it too (as AppleScript 1.3's info for added them up). */
static uint32_t folder_size(int16_t vref, int32_t dir, int depth)
{
    if (depth > 32)
        return 0;
    gaddr pb = tb_NewPtr(CInfoPBRec_SIZEOF, false, true), name = tb_NewPtr(256, false, true);
    uint32_t total = 0;
    for (int16_t i = 1; i < 32000; i++) {
        for (uint32_t k = 0; k < CInfoPBRec_SIZEOF; k++)
            wr8(pb + k, 0);
        wr32(pb + DirInfo_ioNamePtr_off, name);
        wr16(pb + DirInfo_ioVRefNum_off, (uint16_t)vref);
        wr16(pb + DirInfo_ioFDirIndex_off, (uint16_t)i);
        wr32(pb + DirInfo_ioDrDirID_off, (uint32_t)dir);
        if (tb_PBGetCatInfo(pb, false))
            break;
        if (rd8(pb + DirInfo_ioFlAttrib_off) & 0x10)
            total += folder_size(vref, (int32_t)rd32(pb + DirInfo_ioDrDirID_off), depth + 1);
        else
            total += rd32(pb + HFileInfo_ioFlLgLen_off) + rd32(pb + HFileInfo_ioFlRLgLen_off);
    }
    tb_DisposePtr(pb);
    tb_DisposePtr(name);
    return total;
}

/* A file's 'vers' 1: its short and long version strings. */
static void file_versions(gaddr spec, as_obj *r)
{
    int16_t saved = tb_CurResFile();
    int16_t rn = tb_FSpOpenResFile(spec, 1); /* fsRdPerm */
    if (rn == -1)
        return;
    tb_UseResFile(rn);
    gaddr h = tb_Get1Resource((int32_t)T("vers"), 1);
    if (h && rd32(h) && tb_GetHandleSize(h) >= 8) {
        gaddr p = rd32(h);
        int32_t size = tb_GetHandleSize(h);
        uint8_t n = rd8(p + 6);
        char buf[256];
        if (7 + n <= size) {
            gget(buf, p + 7, n);
            as_record_set(r, as_const(T("assv")), as_text(buf, n));
            uint8_t m = 7 + n < size ? rd8(p + 7 + n) : 0;
            if (8 + n + m <= size) {
                gget(buf, p + 8 + n, m);
                as_record_set(r, as_const(T("aslv")), as_text(buf, m));
            }
        }
    }
    tb_CloseResFile(rn);
    tb_UseResFile(saved);
}

/* info for: a file's or folder's name, dates, icon position, size, kind
 * and version, as a file information record ('asfe'). */
static as_obj *info_for(as_obj *direct)
{
    gaddr spec = tb_NewPtr(FSSpec_SIZEOF, false, true);
    if (!direct || !file_spec(direct, spec)) {
        tb_DisposePtr(spec);
        return direct ? NULL : as_raise(-50, NULL, "info for needs a file.");
    }
    gaddr pb = tb_NewPtr(CInfoPBRec_SIZEOF, false, true);
    int16_t vref = (int16_t)rd16(spec + FSSpec_vRefNum_off);
    wr32(pb + DirInfo_ioNamePtr_off, spec + FSSpec_name_off);
    wr16(pb + DirInfo_ioVRefNum_off, (uint16_t)vref);
    wr32(pb + DirInfo_ioDrDirID_off, rd32(spec + FSSpec_parID_off));
    if (rd32(spec + FSSpec_parID_off) == 1) { /* a disk: its root folder, by its ID */
        wr32(pb + DirInfo_ioNamePtr_off, 0);
        wr16(pb + DirInfo_ioFDirIndex_off, (uint16_t)-1);
        wr32(pb + DirInfo_ioDrDirID_off, 2);
    }
    int16_t err = tb_PBGetCatInfo(pb, false);
    as_obj *r;
    if (err) {
        r = as_raise(err, direct, "Can't get information about the file (error %d).", err);
    } else {
        bool folder = (rd8(pb + DirInfo_ioFlAttrib_off) & 0x10) != 0;
        r = as_record();
        uint8_t len = rd8(spec + FSSpec_name_off);
        char buf[64];
        gget(buf, spec + FSSpec_name_off + 1, len);
        as_record_set(r, as_const(T("pnam")), as_text(buf, len));
        as_obj *cd = as_new(V_DATE), *md = as_new(V_DATE);
        cd->r = (double)rd32(pb + (folder ? DirInfo_ioDrCrDat_off : HFileInfo_ioFlCrDat_off));
        md->r = (double)rd32(pb + (folder ? DirInfo_ioDrMdDat_off : HFileInfo_ioFlMdDat_off));
        as_record_set(r, as_const(T("ascd")), cd);
        as_record_set(r, as_const(T("asmo")), md);
        /* Finder information: the flags at 8, the icon's place at 10
         * (a file's FInfo and a folder's DInfo alike) */
        gaddr fi = pb + (folder ? DirInfo_ioDrUsrWds_off : HFileInfo_ioFlFndrInfo_off);
        uint16_t flags = rd16(fi + 8);
        uint8_t pt[4] = { rd8(fi + 10), rd8(fi + 11), rd8(fi + 12), rd8(fi + 13) };
        as_record_set(r, as_const(T("iloc")), as_desc(T("QDpt"), pt, 4));
        as_record_set(r, as_const(T("pvis")), as_bool(!(flags & 0x4000)));
        uint32_t size = folder ? folder_size(vref, (int32_t)rd32(pb + DirInfo_ioDrDirID_off), 0)
                               : rd32(pb + HFileInfo_ioFlLgLen_off) + rd32(pb + HFileInfo_ioFlRLgLen_off);
        as_record_set(r, as_const(T("ptsz")), as_number((double)size));
        as_record_set(r, as_const(T("asdr")), as_bool(folder));
        as_record_set(r, as_const(T("alis")), as_bool(!folder && (flags & 0x8000)));
        as_record_set(r, as_const(T("aslk")), as_bool((rd8(pb + DirInfo_ioFlAttrib_off) & 0x01) != 0));
        if (!folder) {
            char code[4];
            gget(code, fi, 4);
            as_record_set(r, as_const(T("asty")), as_text(code, 4));
            gget(code, fi + 4, 4);
            as_record_set(r, as_const(T("asct")), as_text(code, 4));
            file_versions(spec, r);
        }
    }
    tb_DisposePtr(pb);
    tb_DisposePtr(spec);
    return r;
}

/* path to: the applet's own file (me, the current application), the
 * startup disk, or one of the System's folders (FindFolder's types);
 * as text when `as string` asks. */
static as_obj *path_to(as_obj *direct, as_obj *params)
{
    gaddr spec = tb_NewPtr(FSSpec_SIZEOF, false, true);
    as_obj *r = NULL;
    /* in a tell, a folder's name reads as a property of the application */
    if (direct && direct->kind == V_REF && direct->btype == REF_PROPERTY && direct->b && direct->b->kind == V_CONST)
        direct = direct->b;
    uint32_t what = direct && direct->kind == V_CONST ? (uint32_t)direct->code : 0;
    if (!direct || direct->kind == V_SCRIPT || what == T("cura") || what == T("ascr")) {
        gaddr pb = tb_NewPtr(FCBPBRec_SIZEOF, false, true), name = tb_NewPtr(256, false, true);
        wr32(pb + FCBPBRec_ioNamePtr_off, name);
        wr16(pb + FCBPBRec_ioRefNum_off, rd16(LM_CurApRefNum));
        int16_t err = tb_PBGetFCBInfo(pb, false);
        if (!err) {
            wr16(spec + FSSpec_vRefNum_off, rd16(pb + FCBPBRec_ioFCBVRefNum_off));
            wr32(spec + FSSpec_parID_off, rd32(pb + FCBPBRec_ioFCBParID_off));
            for (uint32_t i = 0; i < 64; i++)
                wr8(spec + FSSpec_name_off + i, rd8(name + i));
            r = alias_of_spec(spec);
        } else {
            r = as_raise(err, direct, "Can't find the application's file (error %d).", err);
        }
        tb_DisposePtr(pb);
        tb_DisposePtr(name);
    } else if (what) {
        gaddr vp = tb_NewPtr(2, false, true), dp = tb_NewPtr(4, false, true);
        int16_t err = what == T("boot") ? tb_FindFolder(-32768, (int32_t)T("macs"), false, vp, dp)
                                        : tb_FindFolder(-32768, (int32_t)what, false, vp, dp);
        if (!err) {
            gaddr empty = tb_NewPtr(2, false, true);
            int16_t vref = (int16_t)rd16(vp);
            int32_t dir = what == T("boot") ? 1 : (int32_t)rd32(dp);
            if (what == T("boot")) {
                /* the volume itself: its root's name, in its parent */
                gaddr pb = tb_NewPtr(CInfoPBRec_SIZEOF, false, true), name = tb_NewPtr(256, false, true);
                wr32(pb + DirInfo_ioNamePtr_off, name);
                wr16(pb + DirInfo_ioVRefNum_off, (uint16_t)vref);
                wr16(pb + DirInfo_ioFDirIndex_off, (uint16_t)-1);
                wr32(pb + DirInfo_ioDrDirID_off, 2);
                err = tb_PBGetCatInfo(pb, false);
                if (!err)
                    err = tb_FSMakeFSSpec(vref, 1, name, spec);
                tb_DisposePtr(pb);
                tb_DisposePtr(name);
            } else {
                err = tb_FSMakeFSSpec(vref, dir, empty, spec);
            }
            tb_DisposePtr(empty);
        }
        tb_DisposePtr(vp);
        tb_DisposePtr(dp);
        r = err ? as_raise(err == fnfErr ? -43 : err, direct, "Can't find that folder (error %d).", err) : alias_of_spec(spec);
    } else {
        r = as_raise(-1700, direct, "path to needs a folder or the application.");
    }
    tb_DisposePtr(spec);
    as_obj *as = param(params, "rtyp");
    if (r && as && as->kind == V_CONST) {
        as_obj *p = as_file_path(r);
        if ((uint32_t)as->code == T("TEXT") || (uint32_t)as->code == T("ctxt") || (uint32_t)as->code == T("utxt"))
            r = p ? p : as_raise(-1700, r, "Can't make the path into text.");
    }
    return r;
}

/* choose folder: a folder the user picks (Navigation Services' folder
 * chooser), as an alias; with a prompt. */
static as_obj *choose_folder(as_obj *direct, as_obj *params)
{
    gaddr reply = tb_NewPtr(NavReplyRecord_SIZEOF, false, true);
    int16_t err = tb_NavChooseFolder(0, reply, 0, 0, 0, 0);
    as_obj *r = NULL;
    if (!err && rd8(reply + NavReplyRecord_validRecord_off)) {
        gaddr spec = tb_NewPtr(FSSpec_SIZEOF, false, true), type = tb_NewPtr(4, false, true),
              size = tb_NewPtr(4, false, true), key = tb_NewPtr(4, false, true);
        if (tb_AEGetNthPtr(reply + NavReplyRecord_selection_off, 1, (int32_t)T("fss "), key, type, spec, FSSpec_SIZEOF,
                           size) == noErr)
            r = alias_of_spec(spec);
        tb_DisposePtr(spec);
        tb_DisposePtr(type);
        tb_DisposePtr(size);
        tb_DisposePtr(key);
        tb_NavDisposeReply(reply);
    }
    if (!r && !as_error_pending())
        r = as_raise(asErrUserCanceled, NULL, "User canceled.");
    tb_DisposePtr(reply);
    (void)direct;
    (void)params;
    return r;
}

static as_obj *choose_file(as_obj *params)
{
    gaddr reply = tb_NewPtr(StandardFileReply_SIZEOF, false, true);
    gaddr types = tb_NewPtr(16, false, true);
    int16_t ntypes = -1;
    as_obj *ft = param(params, "ftyp"); /* of type */
    if (!ft)
        ft = param(params, "fltp");
    if (ft) {
        ft = as_deref(ft);
        if (ft && ft->kind != V_LIST)
            ft = as_coerce(ft, T("list"));
        if (!ft) {
            tb_DisposePtr(reply);
            tb_DisposePtr(types);
            return NULL;
        }
        ntypes = 0;
        for (uint32_t i = 0; i < ft->n && ntypes < 4; i++) {
            as_obj *t = as_to_text(ft->items[i]);
            if (t && t->n == 4)
                wr32(types + 4u * (uint32_t)ntypes++, (uint32_t)t->bytes[0] << 24 | (uint32_t)t->bytes[1] << 16 |
                                                          (uint32_t)t->bytes[2] << 8 | t->bytes[3]);
        }
        as_clear_error();
    }
    tb_StandardGetFile(0, ntypes, ntypes > 0 ? types : 0, reply);
    as_obj *r = rd8(reply + StandardFileReply_sfGood_off) ? alias_of_spec(reply + StandardFileReply_sfFile_off)
                                                           : as_raise(asErrUserCanceled, NULL, "User canceled.");
    tb_DisposePtr(reply);
    tb_DisposePtr(types);
    return r;
}

static int32_t pb_call(int16_t (*fn)(gaddr, bool), int16_t refnum, gaddr buf, int32_t count, int32_t *actual)
{
    gaddr pb = tb_NewPtr(IOParam_SIZEOF + 16, false, true);
    wr16(pb + IOParam_ioRefNum_off, (uint16_t)refnum);
    wr32(pb + IOParam_ioBuffer_off, buf);
    wr32(pb + IOParam_ioReqCount_off, (uint32_t)count);
    int16_t err = fn(pb, false);
    if (actual)
        *actual = (int32_t)rd32(pb + (fn == tb_PBGetEOF ? IOParam_ioMisc_off : IOParam_ioActCount_off));
    tb_DisposePtr(pb);
    return err;
}

static int16_t open_file(as_obj *file, bool write, int16_t *refnum)
{
    gaddr spec = tb_NewPtr(FSSpec_SIZEOF, false, true), rp = tb_NewPtr(2, false, true);
    int16_t err = file_spec(file, spec) ? tb_FSpOpenDF(spec, write ? 3 : 1, rp) : 1;
    /* With write permission a file that isn't there is made, as the
     * Standard Additions did: a text file SimpleText opens. */
    if (err == fnfErr && write && !tb_FSpCreate(spec, (int32_t)T("ttxt"), (int32_t)T("TEXT"), 0))
        err = tb_FSpOpenDF(spec, 3, rp);
    *refnum = (int16_t)rd16(rp);
    tb_DisposePtr(spec);
    tb_DisposePtr(rp);
    return err;
}

/* read: a file opened for access (its reference number) or a file, all of
 * it or `for` so many bytes. */
static as_obj *read_file(as_obj *direct, as_obj *params)
{
    direct = direct ? as_deref(direct) : NULL;
    if (!direct)
        return as_raise(-50, NULL, "read needs a file.");
    int16_t refnum;
    bool opened = false;
    double d;
    bool is_int;
    if (is_int = false, as_to_number(direct, &d, &is_int) && is_int) {
        refnum = (int16_t)d;
    } else {
        int16_t err = open_file(direct, false, &refnum);
        if (err == 1)
            return NULL;
        if (err)
            return as_raise(err, direct, "Can't open the file (error %d).", err);
        opened = true;
    }
    int32_t eof = 0;
    pb_call(tb_PBGetEOF, refnum, 0, 0, &eof);
    int32_t want = eof;
    as_obj *count = param(params, "for ");
    if (count && as_to_number(as_deref(count), &d, &is_int) && d >= 0 && d < want)
        want = (int32_t)d;
    gaddr buf = tb_NewPtr(want ? want : 1, false, false);
    if (!buf) {
        if (opened)
            pb_call(tb_PBClose, refnum, 0, 0, NULL);
        return as_raise(memFullErr, NULL, "Out of memory.");
    }
    int32_t got = 0;
    int32_t err = pb_call(tb_PBRead, refnum, buf, want, &got);
    if (opened)
        pb_call(tb_PBClose, refnum, 0, 0, NULL);
    if (err && err != -39 /* eofErr */) {
        tb_DisposePtr(buf);
        return as_raise(err, direct, "Can't read the file (error %d).", err);
    }
    if (err == -39 && got == 0) {
        tb_DisposePtr(buf);
        return as_raise(-39, direct, "End of file error.");
    }
    uint8_t *host = bb_malloc((size_t)got + 1, BB_BYTES);
    gget(host, buf, (uint32_t)got);
    tb_DisposePtr(buf);
    as_obj *t = as_text(host, (size_t)got);
    bb_free(host);
    return t;
}

/* write: text (or data) to a file opened for access (its reference
 * number) or to a file, at its mark, `starting at` a byte (1 the first;
 * eof the end) and `for` so many bytes; set eof: a file's length. */
static as_obj *write_file(as_obj *direct, as_obj *params)
{
    as_obj *to = param(params, "refn");
    if (!direct || !to)
        return as_raise(-50, NULL, "write needs something to write and a file.");
    to = as_deref(to);
    if (!to)
        return NULL;
    const uint8_t *bytes;
    uint32_t n;
    as_obj *d = direct;
    if (d->kind == V_DESC && d->code != T("TEXT")) {
        bytes = d->bytes;
        n = d->n;
    } else {
        d = as_to_text(d);
        if (!d)
            return NULL;
        bytes = d->bytes;
        n = d->n;
    }
    as_obj *count = param(params, "for ");
    double x;
    bool is_int;
    if (count && as_to_number(as_deref(count), &x, &is_int) && x >= 0 && x < n)
        n = (uint32_t)x;
    int16_t refnum;
    bool opened = false;
    if (as_to_number(to, &x, &is_int) && is_int) {
        refnum = (int16_t)x;
    } else {
        int16_t err = open_file(to, true, &refnum);
        if (err == 1)
            return NULL;
        if (err)
            return as_raise(err, to, "Can't open the file for writing (error %d).", err);
        opened = true;
    }
    gaddr pb = tb_NewPtr(IOParam_SIZEOF + 16, false, true), buf = tb_NewPtr(n ? (int32_t)n : 1, false, false);
    int16_t err = buf ? noErr : memFullErr;
    if (buf) {
        gput(buf, bytes, n);
        wr16(pb + IOParam_ioRefNum_off, (uint16_t)refnum);
        wr32(pb + IOParam_ioBuffer_off, buf);
        wr32(pb + IOParam_ioReqCount_off, n);
        wr16(pb + IOParam_ioPosMode_off, 0); /* fsAtMark */
        as_obj *at = param(params, "wrat");
        if (at) {
            at = as_deref(at);
            if (at && at->kind == V_CONST && (uint32_t)at->code == T("eof ")) {
                wr16(pb + IOParam_ioPosMode_off, 2); /* fsFromLEOF */
                wr32(pb + IOParam_ioPosOffset_off, 0);
            } else if (at && as_to_number(at, &x, &is_int) && x >= 1) {
                wr16(pb + IOParam_ioPosMode_off, 1); /* fsFromStart */
                wr32(pb + IOParam_ioPosOffset_off, (uint32_t)(x - 1));
            } else if (at && as_to_number(at, &x, &is_int) && x < 0) {
                wr16(pb + IOParam_ioPosMode_off, 2); /* from the end: -1 the last byte */
                wr32(pb + IOParam_ioPosOffset_off, (uint32_t)(int32_t)(x + 1));
            }
        } else if (opened) {
            wr16(pb + IOParam_ioPosMode_off, 1);
            wr32(pb + IOParam_ioPosOffset_off, 0);
        }
        err = tb_PBWrite(pb, false);
        tb_DisposePtr(buf);
    }
    tb_DisposePtr(pb);
    if (opened)
        pb_call(tb_PBClose, refnum, 0, 0, NULL);
    return err ? as_raise(err, to, "Can't write to the file (error %d).", err) : as_undef();
}

static as_obj *set_eof(as_obj *direct, as_obj *params)
{
    as_obj *to = param(params, "set2");
    double x, len;
    bool is_int;
    if (!direct || !to || !as_to_number(as_deref(to), &len, &is_int) || len < 0)
        return as_raise(-50, direct, "set eof needs a file and a length.");
    int16_t refnum;
    bool opened = false;
    if (as_to_number(direct, &x, &is_int) && is_int) {
        refnum = (int16_t)x;
    } else {
        int16_t err = open_file(direct, true, &refnum);
        if (err == 1)
            return NULL;
        if (err)
            return as_raise(err, direct, "Can't open the file (error %d).", err);
        opened = true;
    }
    gaddr pb = tb_NewPtr(IOParam_SIZEOF + 16, false, true);
    wr16(pb + IOParam_ioRefNum_off, (uint16_t)refnum);
    wr32(pb + IOParam_ioMisc_off, (uint32_t)len);
    int16_t err = tb_PBSetEOF(pb, false);
    tb_DisposePtr(pb);
    if (opened)
        pb_call(tb_PBClose, refnum, 0, 0, NULL);
    return err ? as_raise(err, direct, "Can't set the file's length (error %d).", err) : as_undef();
}

/* ---------------------------------------------------------------------- */
/* Values as Apple Event descriptors (in the guest) and back */

static gaddr new_desc(void) { return tb_NewPtr(AEDesc_SIZEOF, false, true); }

static void free_desc(gaddr d)
{
    if (d) {
        tb_AEDisposeDesc(d);
        tb_DisposePtr(d);
    }
}

static bool make_desc(uint32_t type, const void *data, uint32_t n, gaddr out)
{
    gaddr p = tb_NewPtr(n ? (int32_t)n : 1, false, false);
    if (n)
        gput(p, data, n);
    int16_t err = tb_AECreateDesc((int32_t)type, p, (int32_t)n, out);
    tb_DisposePtr(p);
    return err == noErr;
}

static bool be32_desc(uint32_t type, uint32_t v, gaddr out)
{
    uint8_t b[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    return make_desc(type, b, 4, out);
}

static bool to_desc(as_obj *v, gaddr out);

static bool put_key(gaddr rec, uint32_t key, gaddr d)
{
    int16_t err = tb_AEPutParamDesc(rec, (int32_t)key, d);
    return err == noErr;
}

/* A filter's test as a comparison ('cmpd') or logical ('logi') record. */
static bool test_desc(as_obj *t, gaddr out)
{
    if (t->btype == REF_LOGICAL) {
        gaddr op = new_desc(), terms = new_desc(), d = new_desc();
        bool ok = be32_desc(T("enum"), t->i == 0x41 ? T("AND ") : t->i == 0x42 ? T("OR  ") : T("NOT "), op) &&
                  tb_AECreateList(0, 0, 0, terms) == noErr;
        for (int k = 0; ok && k < (t->i == 0x43 ? 1 : 2); k++) {
            ok = to_desc(k ? t->b : t->a, d) && tb_AEPutDesc(terms, 0, d) == noErr;
            free_desc(d);
            d = new_desc();
        }
        ok = ok && tb_AECreateList(0, 0, 1, out) == noErr && put_key(out, T("logc"), op) && put_key(out, T("term"), terms);
        if (ok)
            wr32(out, T("logi"));
        free_desc(op);
        free_desc(terms);
        free_desc(d);
        return ok;
    }
    if (t->i == 0x39) { /* not equal: not (a = b) */
        as_obj eq = *t, nt = { .kind = V_REF, .btype = REF_LOGICAL, .i = 0x43, .a = &eq };
        eq.i = 0x38;
        return test_desc(&nt, out);
    }
    static const char *const ops[] = { "=   ", "", ">   ", ">=  ", "<   ", "<=  ", "bgwt", "ends", "cont" };
    bool in = t->i == 0x44; /* is in: contains, the other way round */
    const char *rel = in ? "cont" : t->i >= 0x38 && t->i <= 0x40 ? ops[t->i - 0x38] : "=   ";
    gaddr op = new_desc(), o1 = new_desc(), o2 = new_desc();
    bool ok = be32_desc(T("enum"), T(rel), op) && to_desc(in ? t->b : t->a, o1) && to_desc(in ? t->a : t->b, o2) &&
              tb_AECreateList(0, 0, 1, out) == noErr && put_key(out, T("relo"), op) && put_key(out, T("obj1"), o1) &&
              put_key(out, T("obj2"), o2);
    if (ok)
        wr32(out, T("cmpd"));
    free_desc(op);
    free_desc(o1);
    free_desc(o2);
    return ok;
}

static bool obj_spec(as_obj *ref, gaddr out)
{
    static const char *const forms[] = { "prop", "indx", "indx", "indx", "ID  ", "name", "rang", "rele", "test" };
    if (ref->btype == REF_COMPARE || ref->btype == REF_LOGICAL)
        return test_desc(ref, out);
    if (ref->btype == REF_BEGINNING || ref->btype == REF_END ||
        (ref->btype == REF_RELATIVE && ref->b && ref->b->kind == V_CONST && ref->b->code == T("insl"))) {
        /* an insertion location */
        gaddr from = new_desc(), pos = new_desc();
        uint32_t where = ref->btype == REF_END ? T("end ") : ref->btype == REF_BEGINNING ? T("bgng")
                         : ref->c && ref->c->kind == V_CONST && ref->c->code == T("prev") ? T("befo") : T("aftr");
        bool ok = to_desc(ref->a, from) && be32_desc(T("enum"), where, pos) &&
                  tb_AECreateList(0, 0, 1, out) == noErr && put_key(out, T("kobj"), from) && put_key(out, T("kpos"), pos);
        free_desc(from);
        free_desc(pos);
        if (ok)
            wr32(out, T("insl"));
        return ok;
    }
    if (ref->btype == REF_FILTER) {
        /* every x of c whose t: the elements of c, by test */
        as_obj *of = ref->a;
        uint32_t cls = T("cobj");
        if (of && of->kind == V_REF && of->btype == REF_EVERY) {
            if (of->b && of->b->kind == V_CONST)
                cls = (uint32_t)of->b->code;
            of = of->a;
        }
        gaddr want = new_desc(), form = new_desc(), seld = new_desc(), from = new_desc();
        bool ok = be32_desc(T("type"), cls, want) && be32_desc(T("enum"), T("test"), form) && to_desc(ref->c, seld) &&
                  to_desc(of, from) && tb_AECreateList(0, 0, 1, out) == noErr && put_key(out, T("want"), want) &&
                  put_key(out, T("form"), form) && put_key(out, T("seld"), seld) && put_key(out, T("from"), from);
        if (ok)
            wr32(out, T("obj "));
        free_desc(want);
        free_desc(form);
        free_desc(seld);
        free_desc(from);
        return ok;
    }
    if (ref->btype > REF_FILTER && ref->btype != REF_MIDDLE)
        return false;
    gaddr want = new_desc(), form = new_desc(), seld = new_desc(), from = new_desc();
    uint32_t cls = ref->btype == REF_PROPERTY ? T("prop") : ref->b && ref->b->kind == V_CONST ? (uint32_t)ref->b->code
                                                                                              : T("cobj");
    bool ok = be32_desc(T("type"), cls, want) &&
              be32_desc(T("enum"), T(ref->btype == REF_MIDDLE ? "indx" : forms[ref->btype]), form);
    if (ok) {
        switch (ref->btype) {
        case REF_PROPERTY:
            ok = ref->b && ref->b->kind == V_CONST && be32_desc(T("type"), (uint32_t)ref->b->code, seld);
            break;
        case REF_EVERY:
            ok = be32_desc(T("abso"), T("all "), seld);
            break;
        case REF_SOME:
            ok = be32_desc(T("abso"), T("any "), seld);
            break;
        case REF_MIDDLE:
            ok = be32_desc(T("abso"), T("midd"), seld);
            break;
        case REF_RELATIVE:
            ok = be32_desc(T("enum"), ref->c && ref->c->kind == V_CONST ? (uint32_t)ref->c->code : T("next"), seld);
            break;
        case REF_RANGE: {
            /* a range record of two specifiers in the current container
             * (typeCurrentContainer, as Inside Macintosh: Interapplication
             * Communication has formRange's boundaries): elements by
             * index or name, or an element of its own (from word 2 to
             * paragraph 3) */
            as_obj ccnt = { .kind = V_DESC, .code = T("ccnt") };
            as_obj s1 = { .kind = V_REF, .btype = ref->c && ref->c->kind == V_TEXT ? REF_NAME : REF_INDEX, .a = &ccnt,
                          .b = ref->b, .c = ref->c };
            as_obj s2 = { .kind = V_REF, .btype = ref->d && ref->d->kind == V_TEXT ? REF_NAME : REF_INDEX, .a = &ccnt,
                          .b = ref->b, .c = ref->d };
            gaddr d1 = new_desc(), d2 = new_desc();
            ok = (ref->c && ref->c->kind == V_REF ? to_desc(ref->c, d1) : to_desc(&s1, d1)) &&
                 (ref->d && ref->d->kind == V_REF ? to_desc(ref->d, d2) : to_desc(&s2, d2)) &&
                 tb_AECreateList(0, 0, 1, seld) == noErr &&
                 put_key(seld, T("star"), d1) && put_key(seld, T("stop"), d2);
            if (ok)
                wr32(seld, T("rang"));
            free_desc(d1);
            free_desc(d2);
            break;
        }
        default:
            ok = to_desc(ref->c, seld);
            break;
        }
    }
    ok = ok && to_desc(ref->a, from) && tb_AECreateList(0, 0, 1, out) == noErr && put_key(out, T("want"), want) &&
         put_key(out, T("form"), form) && put_key(out, T("seld"), seld) && put_key(out, T("from"), from);
    if (ok)
        wr32(out, T("obj "));
    free_desc(want);
    free_desc(form);
    free_desc(seld);
    free_desc(from);
    return ok;
}

static bool to_desc(as_obj *v, gaddr out)
{
    uint8_t b[8];
    switch (v->kind) {
    case V_TEXT:
        return make_desc(T("TEXT"), v->bytes, v->n, out);
    case V_INT:
        return be32_desc(T("long"), (uint32_t)v->i, out);
    case V_REAL: {
        uint64_t bits;
        memcpy(&bits, &v->r, 8);
        for (int i = 0; i < 8; i++)
            b[i] = (uint8_t)(bits >> (56 - 8 * i));
        return make_desc(T("doub"), b, 8, out);
    }
    case V_BOOL:
        b[0] = v->i ? 1 : 0;
        return make_desc(T("bool"), b, 1, out);
    case V_DATE: { /* a long date time: seconds since 1904 */
        int64_t secs = (int64_t)floor(v->r);
        for (int i = 0; i < 8; i++)
            b[i] = (uint8_t)((uint64_t)secs >> (56 - 8 * i));
        return make_desc(T("ldt "), b, 8, out);
    }
    case V_CONST:
        if (v->code >> 32)
            return be32_desc(T("enum"), (uint32_t)v->code, out);
        return be32_desc(T("type"), (uint32_t)v->code, out);
    case V_LIST: {
        if (tb_AECreateList(0, 0, 0, out) != noErr)
            return false;
        for (uint32_t i = 0; i < v->n; i++) {
            gaddr d = new_desc();
            bool ok = to_desc(v->items[i], d) && tb_AEPutDesc(out, 0, d) == noErr;
            free_desc(d);
            if (!ok)
                return false;
        }
        return true;
    }
    case V_RECORD: {
        if (tb_AECreateList(0, 0, 1, out) != noErr)
            return false;
        for (uint32_t i = 0; i < v->n; i++) {
            if (v->keys[i]->kind != V_CONST)
                continue; /* user labels ('usrf') aren't kept */
            gaddr d = new_desc();
            bool ok = to_desc(v->items[i], d) && put_key(out, (uint32_t)v->keys[i]->code, d);
            free_desc(d);
            if (!ok)
                return false;
        }
        return true;
    }
    case V_DESC:
        return make_desc((uint32_t)v->code, v->bytes, v->n, out);
    case V_REF:
        return obj_spec(v, out);
    case V_APP:
    case V_NULL:
    case V_UNDEF:
    case V_MISSING:
        return make_desc(T("null"), NULL, 0, out);
    case V_VECTOR:
        if (as_is_examined(v)) /* a filter's examined object */
            return make_desc(T("exmn"), NULL, 0, out);
        return false;
    default:
        return false;
    }
}

bool as_to_desc(as_obj *v, gaddr out) { return v && to_desc(v, out); }

static as_obj *record_get(as_obj *rec, uint32_t key)
{
    for (uint32_t i = 0; rec && rec->kind == V_RECORD && i < rec->n; i++)
        if (rec->keys[i]->kind == V_CONST && rec->keys[i]->code == key)
            return rec->items[i];
    return NULL;
}

static bool is_current_container(as_obj *v)
{
    return !v || v->kind == V_NULL || v->kind == V_MISSING || (v->kind == V_DESC && v->code == T("ccnt"));
}

/* A range's boundary read back: an element of the range's class in the
 * current container is its key, another element stays a reference. */
static as_obj *range_boundary(as_obj *b, as_obj *cls)
{
    if (b && b->kind == V_REF && (b->btype == REF_INDEX || b->btype == REF_NAME) && is_current_container(b->a) &&
        b->b && cls && b->b->kind == V_CONST && cls->kind == V_CONST && b->b->code == cls->code)
        return b->c;
    if (b && b->kind == V_REF && is_current_container(b->a))
        b->a = NULL;
    return b;
}

/* Whether a value is the examined object or one of its elements or
 * properties (name of it). */
static bool of_examined(as_obj *v)
{
    for (int depth = 0; v && depth < 64; depth++, v = v->a) {
        if (as_is_examined(v))
            return true;
        if (v->kind != V_REF)
            return false;
    }
    return false;
}

/* A comparison or logical descriptor (read as a record of its class) as
 * a filter's test: REF_COMPARE and REF_LOGICAL as the writer makes them. */
static as_obj *test_from(as_obj *v, int depth)
{
    if (!v || v->kind != V_RECORD || depth > 32)
        return NULL;
    as_obj *cls = record_get(v, T("pcls"));
    uint32_t c = cls && cls->kind == V_CONST ? (uint32_t)cls->code : 0;
    as_obj *t = as_new(V_REF);
    if (c == T("logi")) {
        as_obj *op = record_get(v, T("logc")), *terms = record_get(v, T("term"));
        uint32_t o = op && op->kind == V_CONST ? (uint32_t)op->code : 0;
        if (!terms || terms->kind != V_LIST || !terms->n)
            return NULL;
        t->btype = REF_LOGICAL;
        t->i = o == T("AND ") ? 0x41 : o == T("OR  ") ? 0x42 : o == T("NOT ") ? 0x43 : 0;
        if (!t->i)
            return NULL;
        t->a = test_from(terms->items[0], depth + 1);
        /* and, or of more than two terms: nested, as AppleScript reads them */
        as_obj *rest = NULL;
        for (uint32_t i = terms->n; t->i != 0x43 && i-- > 1;) {
            as_obj *term = test_from(terms->items[i], depth + 1);
            if (!term)
                return NULL;
            if (!rest) {
                rest = term;
            } else {
                as_obj *n = as_new(V_REF);
                n->btype = REF_LOGICAL;
                n->i = t->i;
                n->a = term;
                n->b = rest;
                rest = n;
            }
        }
        t->b = rest;
        if (!t->a || (t->i != 0x43 && !t->b))
            return NULL;
        /* not (a = b) is a ≠ b */
        if (t->i == 0x43 && t->a->btype == REF_COMPARE && t->a->i == 0x38) {
            t->a->i = 0x39;
            return t->a;
        }
        return t;
    }
    if (c != T("cmpd"))
        return NULL;
    static const char *const ops[] = { "=   ", "", ">   ", ">=  ", "<   ", "<=  ", "bgwt", "ends", "cont" };
    as_obj *op = record_get(v, T("relo"));
    uint32_t o = op && op->kind == V_CONST ? (uint32_t)op->code : 0;
    t->btype = REF_COMPARE;
    for (int k = 0; k < 9; k++)
        if (ops[k][0] && o == T(ops[k]))
            t->i = 0x38 + k;
    if (!t->i)
        return NULL;
    t->a = record_get(v, T("obj1"));
    t->b = record_get(v, T("obj2"));
    /* "abc" contains name of it: name of it is in "abc", as written */
    if (t->i == 0x40 && of_examined(t->b) && !of_examined(t->a)) {
        as_obj *x = t->a;
        t->a = t->b;
        t->b = x;
        t->i = 0x44;
    }
    return t->a && t->b ? t : NULL;
}

/* An object specifier or insertion location descriptor as a reference
 * (rooted at the application that sent it: no container); NULL when it
 * isn't one we read. */
static as_obj *spec_from_desc(gaddr desc, int depth)
{
    if (depth > 32)
        return NULL;
    gaddr rec = new_desc();
    if (tb_AECoerceDesc(desc, (int32_t)T("reco"), rec) != noErr) {
        free_desc(rec);
        return NULL;
    }
    uint32_t type = (uint32_t)rd32(desc + AEDesc_descriptorType_off);
    gaddr d = new_desc();
    as_obj *r = as_new(V_REF), *from = NULL;
    bool ok = true;
    if (type == T("insl")) {
        if (tb_AEGetParamDesc(rec, (int32_t)T("kobj"), (int32_t)T("****"), d) == noErr) {
            from = (uint32_t)rd32(d + AEDesc_descriptorType_off) == T("null") ? NULL : as_from_desc(d);
            tb_AEDisposeDesc(d);
        }
        as_obj *pos = NULL;
        if (tb_AEGetParamDesc(rec, (int32_t)T("kpos"), (int32_t)T("****"), d) == noErr) {
            pos = as_from_desc(d);
            tb_AEDisposeDesc(d);
        }
        uint32_t where = pos && pos->kind == V_CONST ? (uint32_t)pos->code : 0;
        if (where == T("bgng") || where == T("end ")) {
            r->btype = where == T("end ") ? REF_END : REF_BEGINNING;
        } else {
            r->btype = REF_RELATIVE;
            r->b = as_const(T("insl"));
            r->c = as_const(where == T("befo") ? T("prev") : T("next"));
        }
        r->a = from;
    } else {
        as_obj *want = NULL, *form = NULL, *seld = NULL;
        if (tb_AEGetParamDesc(rec, (int32_t)T("want"), (int32_t)T("****"), d) == noErr)
            want = as_from_desc(d), tb_AEDisposeDesc(d);
        if (tb_AEGetParamDesc(rec, (int32_t)T("form"), (int32_t)T("****"), d) == noErr)
            form = as_from_desc(d), tb_AEDisposeDesc(d);
        if (tb_AEGetParamDesc(rec, (int32_t)T("seld"), (int32_t)T("****"), d) == noErr)
            seld = as_from_desc(d), tb_AEDisposeDesc(d);
        if (tb_AEGetParamDesc(rec, (int32_t)T("from"), (int32_t)T("****"), d) == noErr) {
            from = (uint32_t)rd32(d + AEDesc_descriptorType_off) == T("null") ? NULL : as_from_desc(d);
            tb_AEDisposeDesc(d);
        }
        uint32_t f = form && form->kind == V_CONST ? (uint32_t)form->code : 0;
        r->a = from;
        r->b = want && want->kind == V_CONST ? as_const((uint32_t)want->code) : as_const(T("cobj"));
        if (f == T("prop")) {
            r->btype = REF_PROPERTY;
            r->b = seld && seld->kind == V_CONST ? as_const((uint32_t)seld->code) : NULL;
            ok = r->b != NULL;
        } else if (f == T("indx") && seld && seld->kind == V_CONST) {
            uint32_t a = (uint32_t)seld->code;
            r->btype = a == T("all ") ? REF_EVERY : a == T("any ") ? REF_SOME : a == T("midd") ? REF_MIDDLE : REF_INDEX;
            if (r->btype == REF_INDEX)
                r->c = as_int(a == T("last") ? -1 : 1);
        } else if (f == T("indx") || f == T("name") || f == T("ID  ")) {
            r->btype = f == T("indx") ? REF_INDEX : f == T("name") ? REF_NAME : REF_KEY;
            r->c = seld;
            ok = seld != NULL;
        } else if (f == T("rele")) {
            r->btype = REF_RELATIVE;
            r->c = seld && seld->kind == V_CONST ? as_const((uint32_t)seld->code) : seld; /* prev, next */
        } else if (f == T("rang") && seld && seld->kind == V_RECORD) {
            /* formRange: its boundaries, a key when one is an element of the
             * class in the current container */
            r->btype = REF_RANGE;
            r->c = range_boundary(record_get(seld, T("star")), r->b);
            r->d = range_boundary(record_get(seld, T("stop")), r->b);
            ok = r->c && r->d;
        } else if (f == T("test") && seld) {
            /* formTest: every element of the class that passes */
            as_obj *t = test_from(seld, 0);
            as_obj *every = as_new(V_REF);
            every->btype = REF_EVERY;
            every->b = r->b;
            every->a = from;
            r->btype = REF_FILTER;
            r->a = every;
            r->b = NULL;
            r->c = t;
            from = every;
            ok = t != NULL;
        } else {
            ok = false;
        }
    }
    free_desc(d);
    tb_AEDisposeDesc(rec);
    free_desc(rec);
    return ok ? r : NULL;
}

as_obj *as_from_desc(gaddr desc)
{
    uint32_t type = (uint32_t)rd32(desc + AEDesc_descriptorType_off);
    gaddr h = rd32(desc + AEDesc_dataHandle_off);
    gaddr cnt = tb_NewPtr(8, false, true);
    /* a record of a class of its own (Regular Expressions' match is an
     * 'MRpl'): the record, with its class as AppleScript shows one */
    bool classed = type != T("list") && type != T("reco") && type != T("aevt") && type != T("obj ") && type != T("insl") && h && tb_AECountItems(desc, cnt) == noErr;
    if (type == T("list") || type == T("reco") || classed) {
        tb_AECountItems(desc, cnt);
        int32_t n = (int32_t)rd32(cnt);
        as_obj *r = type == T("list") ? as_list((uint32_t)n) : as_record();
        gaddr d = new_desc();
        for (int32_t i = 1; i <= n; i++) {
            if (tb_AEGetNthDesc(desc, i, (int32_t)T("****"), cnt + 4, d) != noErr)
                break;
            as_obj *v = as_from_desc(d);
            tb_AEDisposeDesc(d);
            if (type == T("list"))
                as_list_push(r, v);
            else
                as_record_set(r, as_const(rd32(cnt + 4)), v);
        }
        tb_DisposePtr(d);
        tb_DisposePtr(cnt);
        if (classed)
            as_record_set(r, as_const(T("pcls")), as_const(type));
        return r;
    }
    tb_DisposePtr(cnt);
    uint32_t n = h && rd32(h) ? (uint32_t)tb_GetHandleSize(h) : 0;
    uint8_t *b = bb_malloc(n + 1, BB_BYTES);
    if (n)
        gget(b, rd32(h), n);
    as_obj *v;
    uint32_t be = n >= 4 ? (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3] : 0;
    switch (type) {
    case 0x54455854: /* 'TEXT' */
    case 0x63747874: /* 'ctxt' */
        v = as_text(b, n);
        break;
    case 0x6C6F6E67: /* 'long' */
        v = as_int((int32_t)be);
        break;
    case 0x73686F72: /* 'shor' */
        v = as_int(n >= 2 ? (int16_t)(b[0] << 8 | b[1]) : 0);
        break;
    case 0x646F7562: { /* 'doub' */
        uint64_t bits = 0;
        for (uint32_t i = 0; i < 8 && i < n; i++)
            bits = bits << 8 | b[i];
        double d;
        memcpy(&d, &bits, 8);
        v = as_real(d);
        break;
    }
    case 0x626F6F6C: /* 'bool' */
        v = as_bool(n && b[0]);
        break;
    case 0x74727565: /* 'true' */
        v = as_bool(true);
        break;
    case 0x66616C73: /* 'fals' */
        v = as_bool(false);
        break;
    case 0x74797065: /* 'type' */
    case 0x6162736F: /* 'abso': an absolute ordinal (first, last, middle, any, all) */
        v = as_const(be);
        break;
    case 0x65786D6E: { /* 'exmn': a filter's examined object */
        v = as_new(V_VECTOR);
        v->btype = 19;
        break;
    }
    case 0x656E756D: /* 'enum' */
        v = as_const((uint64_t)T("enum") << 32 | be);
        break;
    case 0x6E756C6C: /* 'null' */
        v = as_missing();
        break;
    case 0x73696E67: { /* 'sing' */
        float f;
        memcpy(&f, &be, 4);
        v = as_real(f);
        break;
    }
    case 0x6C647420: { /* 'ldt ': a long date time */
        uint64_t secs = 0;
        for (uint32_t i = 0; i < 8 && i < n; i++)
            secs = secs << 8 | b[i];
        v = as_new(V_DATE);
        v->r = (double)(int64_t)secs;
        break;
    }
    case 0x51447074: /* 'QDpt': a point, {h, v} as AppleScript shows one */
        if (n < 4)
            goto raw;
        v = as_list(2);
        as_list_push(v, as_int((int16_t)(b[2] << 8 | b[3])));
        as_list_push(v, as_int((int16_t)(b[0] << 8 | b[1])));
        break;
    case 0x71647274: /* 'qdrt': a rectangle, {left, top, right, bottom} */
        if (n < 8)
            goto raw;
        v = as_list(4);
        as_list_push(v, as_int((int16_t)(b[2] << 8 | b[3])));
        as_list_push(v, as_int((int16_t)(b[0] << 8 | b[1])));
        as_list_push(v, as_int((int16_t)(b[6] << 8 | b[7])));
        as_list_push(v, as_int((int16_t)(b[4] << 8 | b[5])));
        break;
    case 0x69747874: /* 'itxt': international text, its script and language first */
        v = as_text(n >= 4 ? b + 4 : b, n >= 4 ? n - 4 : 0);
        break;
    case 0x6F626A20: /* 'obj ' */
    case 0x696E736C: /* 'insl' */
        v = spec_from_desc(desc, 0);
        if (!v)
            v = as_desc(type, b, n);
        break;
    default:
    raw:
        v = as_desc(type, b, n);
        break;
    }
    bb_free(b);
    return v;
}

/* ---------------------------------------------------------------------- */
/* Apple Events to applications: Blue Box runs only */

static as_obj *root_app(as_obj *v)
{
    while (v && v->kind == V_REF)
        v = v->a;
    return v && v->kind == V_APP ? v : NULL;
}

static as_obj *app_error(as_obj *app, int16_t err, const char *what)
{
    char name[96] = "The application";
    if (app && app->a)
        snprintf(name, sizeof name, "%.*s", (int)app->a->n, (const char *)app->a->bytes);
    if (err == asErrProcNotFound)
        return as_raise(err, app, "%s isn't running in Blue Box.", name);
    return as_raise(err, app, "%s got an error: %s (%d).", name, what, err);
}

/* What an application answered: its specifiers are its own (file "a" of
 * folder "b" of application "Finder"), so their outermost container is
 * the application. */
static as_obj *reroot(as_obj *v, as_obj *app, int depth)
{
    if (!v || depth > 32)
        return v;
    if (v->kind == V_LIST) {
        for (uint32_t i = 0; i < v->n; i++)
            v->items[i] = reroot(v->items[i], app, depth + 1);
        return v;
    }
    if (v->kind != V_REF || v->btype == REF_COMPARE || v->btype == REF_LOGICAL)
        return v;
    as_obj *r = v;
    for (int k = 0; r->a && r->a->kind == V_REF && k < 64; k++)
        r = r->a;
    if (!r->a)
        r->a = app;
    return v;
}

/* Send an event to an application (its signature), with a direct
 * parameter and others; the reply's direct parameter. */
static as_obj *send_to_app(as_obj *app, uint32_t cls, uint32_t id, as_obj *direct, as_obj *params)
{
    gaddr addr = new_desc(), evt = new_desc(), reply = new_desc(), d = new_desc();
    as_obj *result = NULL;
    if (!be32_desc(T("sign"), (uint32_t)app->code, addr) ||
        tb_AECreateAppleEvent((int32_t)cls, (int32_t)id, addr, -1, 0, evt) != noErr) {
        result = as_raise(asErrUnsupported, app, "Can't make the Apple Event.");
        goto done;
    }
    if (direct) {
        if (!to_desc(direct, d) || !put_key(evt, T("----"), d)) {
            result = as_raise(asErrCantCoerce, direct, "Can't send that in an Apple Event.");
            goto done;
        }
        tb_AEDisposeDesc(d);
    }
    for (uint32_t i = 0; params && i < params->n; i++) {
        if (params->keys[i]->kind != V_CONST)
            continue;
        if (!to_desc(params->items[i], d) || !put_key(evt, (uint32_t)params->keys[i]->code, d)) {
            result = as_raise(asErrCantCoerce, params->items[i], "Can't send that in an Apple Event.");
            goto done;
        }
        tb_AEDisposeDesc(d);
    }
    int16_t err = aem_script_send(evt, reply);
    if (err) {
        result = app_error(app, err, "the event wasn't handled");
        goto done;
    }
    if (rd32(reply + AEDesc_descriptorType_off) == T("aevt")) {
        if (tb_AEGetParamDesc(reply, (int32_t)T("errn"), (int32_t)T("long"), d) == noErr) {
            as_obj *n = as_from_desc(d);
            tb_AEDisposeDesc(d);
            if (n->kind == V_INT && n->i) {
                as_obj *msg = NULL;
                if (tb_AEGetParamDesc(reply, (int32_t)T("errs"), (int32_t)T("TEXT"), d) == noErr) {
                    msg = as_from_desc(d);
                    tb_AEDisposeDesc(d);
                }
                result = msg && msg->kind == V_TEXT ? as_raise(n->i, app, "%.*s", (int)msg->n, (const char *)msg->bytes)
                                                    : app_error(app, (int16_t)n->i, "an error");
                goto done;
            }
        }
        if (tb_AEGetParamDesc(reply, (int32_t)T("----"), (int32_t)T("****"), d) == noErr) {
            result = reroot(as_from_desc(d), app, 0);
            tb_AEDisposeDesc(d);
            goto done;
        }
    }
    result = as_undef();
done:
    free_desc(addr);
    free_desc(evt);
    free_desc(reply);
    tb_DisposePtr(d);
    return result;
}

/* The Finder: a run of Apple's Finder takes its events, or Blue Box's
 * stand-in carries out its suite on the guest's files (finder_suite.c);
 * `computer` (Gestalt) is answered here, from the guest's Gestalt. */
static bool is_finder(as_obj *app) { return app && app->code == T("MACS"); }

static as_obj *gestalt(as_obj *direct)
{
    as_obj *t = text_param(direct);
    if (!t)
        return NULL;
    if (t->n != 4)
        return as_raise(-50, t, "computer needs a Gestalt selector of four characters.");
    uint32_t sel = (uint32_t)t->bytes[0] << 24 | (uint32_t)t->bytes[1] << 16 | (uint32_t)t->bytes[2] << 8 | t->bytes[3];
    uint32_t resp = 0;
    int16_t err = tb_Gestalt((int32_t)sel, &resp);
    if (err)
        return as_raise(err, t, "Gestalt selector %.4s is unknown.", (const char *)t->bytes);
    return as_number((int32_t)resp);
}

as_obj *as_app_get(as_obj *ref)
{
    as_obj *app = root_app(ref);
    if (!app)
        return as_raise(asErrCantGet, ref, "Can't get that.");
    if (ref == app)
        return app;
    return send_to_app(app, T("core"), T("getd"), ref, NULL);
}

as_obj *as_app_set(as_obj *ref, as_obj *value)
{
    as_obj *app = root_app(ref);
    if (!app)
        return app_error(app, asErrProcNotFound, "");
    as_obj *params = as_record();
    as_record_set(params, as_const(T("data")), value);
    if (!send_to_app(app, T("core"), T("setd"), ref, params))
        return NULL;
    return value;
}

/* ---------------------------------------------------------------------- */
/* Commands */

static as_obj *say(as_obj *direct)
{
    as_obj *t = text_param(direct ? direct : as_cstr(""));
    if (!t)
        return NULL;
    gaddr s = guest_pstr(t);
    int16_t err = tb_SpeakString(s);
    /* say waits until it has been said */
    for (int i = 0; !err && tb_SpeechBusy() && i < 6000 && !(g_cpu && g_cpu->halted); i++) {
        speech_pump();
        if (machine_wall_clock())
            machine_sleep_ns(10000000);
        else
            machine_pass_tick();
    }
    tb_DisposePtr(s);
    return err ? as_raise(err, t, "Can't speak (error %d).", err) : as_undef();
}

static as_obj *random_number(as_obj *direct, as_obj *params)
{
    double lo = 0, hi = 1, d;
    bool is_int = false, any_int = false, ranged = false, x;
    as_obj *from = param(params, "from"), *to = param(params, "to  ");
    if (direct) {
        direct = as_deref(direct);
        if (!direct || !as_to_number(direct, &hi, &x))
            return direct ? as_raise(asErrCantCoerce, direct, "random number needs a number.") : NULL;
        ranged = true;
        any_int = x;
    }
    if (from) {
        from = as_deref(from);
        if (!from || !as_to_number(from, &lo, &is_int))
            return from ? as_raise(asErrCantCoerce, from, "random number needs a number.") : NULL;
        ranged = true;
        any_int = is_int;
    }
    if (to) {
        to = as_deref(to);
        if (!to || !as_to_number(to, &d, &is_int))
            return to ? as_raise(asErrCantCoerce, to, "random number needs a number.") : NULL;
        hi = d;
        ranged = true;
        any_int = (from ? any_int : true) && is_int;
    }
    double u = (as_random() & 0xFFFFFF) / 16777216.0;
    if (!ranged)
        return as_real(u);
    if (hi < lo) {
        double t = hi;
        hi = lo;
        lo = t;
    }
    if (any_int) {
        int64_t span = (int64_t)hi - (int64_t)lo + 1;
        return as_number((double)((int64_t)lo + (int64_t)(as_random() % (uint64_t)(span > 0 ? span : 1))));
    }
    return as_real(lo + u * (hi - lo));
}

static as_obj *offset_of(as_obj *params)
{
    as_obj *of = text_param(param(params, "psof")), *in = text_param(param(params, "psin"));
    if (!of || !in)
        return as_error_pending() ? NULL : as_raise(-50, NULL, "offset needs of and in.");
    if (!of->n)
        return as_int(0);
    for (uint32_t i = 0; i + of->n <= in->n; i++) {
        uint32_t k = 0;
        while (k < of->n && tolower(in->bytes[i + k]) == tolower(of->bytes[k]))
            k++;
        if (k == of->n)
            return as_int((int32_t)i + 1);
    }
    return as_int(0);
}

static as_obj *count_of(as_obj *direct, as_obj *params)
{
    as_obj *v = direct ? as_deref(direct) : NULL;
    if (!v)
        return direct ? NULL : as_raise(-50, NULL, "count needs something to count.");
    as_obj *each = param(params, "kocl");
    uint32_t cls = each && each->kind == V_CONST ? (uint32_t)each->code : T("cobj");
    if (v->kind == V_TEXT) {
        if (cls == T("cobj") || cls == T("cha ") || cls == T("TEXT") || cls == T("ctxt"))
            return as_int((int32_t)v->n);
        as_obj ref = { .kind = V_REF, .btype = REF_EVERY, .a = v, .b = as_const(cls) };
        as_obj *l = as_deref(&ref);
        return l ? as_int(l->kind == V_LIST ? (int32_t)l->n : 1) : NULL;
    }
    if (v->kind == V_LIST || v->kind == V_RECORD) {
        if (cls == T("cobj") || v->kind == V_RECORD)
            return as_int((int32_t)v->n);
        as_obj ref = { .kind = V_REF, .btype = REF_EVERY, .a = v, .b = as_const(cls) };
        as_obj *l = as_deref(&ref);
        return l ? as_int((int32_t)l->n) : NULL;
    }
    return as_int(1);
}

static as_obj *clipboard_get(void)
{
    gaddr h = tb_NewHandle(0, false, false), off = tb_NewPtr(4, false, true);
    int32_t n = tb_GetScrap(h, (int32_t)T("TEXT"), off);
    as_obj *r;
    if (n < 0) {
        r = as_cstr("");
    } else {
        uint8_t *b = bb_malloc((size_t)n + 1, BB_BYTES);
        gget(b, rd32(h), (uint32_t)n);
        r = as_text(b, (size_t)n);
        bb_free(b);
    }
    tb_DisposeHandle(h);
    tb_DisposePtr(off);
    return r;
}

static as_obj *clipboard_set(as_obj *direct)
{
    as_obj *t = text_param(direct ? direct : as_cstr(""));
    if (!t)
        return NULL;
    gaddr p = tb_NewPtr(t->n ? (int32_t)t->n : 1, false, false);
    gput(p, t->bytes, t->n);
    tb_ZeroScrap();
    tb_PutScrap((int32_t)t->n, (int32_t)T("TEXT"), p);
    tb_DisposePtr(p);
    return as_undef();
}

static as_obj *current_date(void)
{
    as_obj *d = as_new(V_DATE);
    machine_advance_ticks();
    d->r = (double)rd32(LM_Time);
    return d;
}

/* ---------------------------------------------------------------------- */
/* Third-party scripting additions: their code, called as AppleScript
 * 1.x called it.  A file of type 'osax' in the Scripting Additions folder
 * (in the System Folder from System 7.5, the Extensions folder before)
 * has an 'osax' resource for each handler, named for what it handles:
 * "AEVT" and an event's class and ID ("AEVTJonsgClp"; "****" for any ID
 * of the class), an Apple Event handler, pascal OSErr (const AppleEvent *,
 * AppleEvent *reply, long refcon); "CSDS" or "CSPT" and two types, a
 * coercion handler from a descriptor or from data ("CSDSrecoldt ").  Each
 * is 68k code or a routine descriptor (a fat one's PowerPC code a PEF
 * container in the resource, prepared by Mixed Mode), its refcon the
 * resource's handle.  The handlers aren't installed: as the AppleScript
 * extension made the Apple Event Manager do, a command a script sends, an
 * event a program gets that nothing handles, or a coercion nothing does
 * is looked for in the additions and handed to the one that has it.  The
 * file's 'osiz' resource (ID 0, or one named as the handler, AppleScript
 * 1.1's addition info) holds flags in its high word: don't open the
 * resource file (bit 15; else it is open and current while the code runs,
 * with write permission unless bit 13 asks for read only), don't accept
 * remote events (14; nothing remote reaches them here) and code in shared
 * libraries (11).  A native addition of Mac OS 8.5's kind (a fragment in
 * the data fork, its 'cfrg', 'osiz' resources naming its events) is
 * loaded once by CFM, its initialization installing its handlers in the
 * system dispatch table, and called from there: on a PowerPC machine when
 * the 'osiz' says its code is in shared libraries, else when it has no
 * 'osax' resource for the event. */

enum { errAECoercionFail = -1700, errAEEventNotHandled = -1708 };

enum {
    kOSIZDontOpenResourceFile = 0x8000,
    kOSIZdontAcceptRemoteEvents = 0x4000,
    kOSIZOpenWithReadPermission = 0x2000,
    kOSIZCodeInSharedLibraries = 0x0800,
};

typedef struct {
    gaddr spec;          /* the file */
    bool native;         /* its fragment's handler, not an 'osax' resource */
    uint16_t flags;      /* its 'osiz' flags */
    uint8_t name[16];    /* the resource's name (Pascal) */
} osax_found;

/* Each file in the Scripting Additions folders, f called with its spec
 * until it says it is done. */
static bool each_osax_file(bool (*f)(gaddr spec, gaddr pb, void *ctx), void *ctx)
{
    static const char *const folders[] = { "\xC4scr", "extn" };
    gaddr vp = tb_NewPtr(8, false, true), pb = tb_NewPtr(CInfoPBRec_SIZEOF, false, true),
          name = tb_NewPtr(256, false, true), spec = tb_NewPtr(FSSpec_SIZEOF, false, true);
    bool done = false;
    for (int k = 0; k < 2 && !done; k++) {
        if (tb_FindFolder(-1, (int32_t)T(folders[k]), 0, vp, vp + 2) != noErr)
            continue;
        int16_t vref = (int16_t)rd16(vp);
        int32_t dir = (int32_t)rd32(vp + 2);
        if (k == 1) { /* Extensions:Scripting Additions */
            static const char sub[] = "\x13Scripting Additions";
            gput(name, sub, sizeof sub - 1);
            if (tb_FSMakeFSSpec(vref, dir, name, spec) != noErr)
                continue;
            gmemset(pb, 0, CInfoPBRec_SIZEOF);
            wr32(pb + DirInfo_ioNamePtr_off, spec + FSSpec_name_off);
            wr16(pb + DirInfo_ioVRefNum_off, (uint16_t)vref);
            wr32(pb + DirInfo_ioDrDirID_off, (uint32_t)dir);
            if (tb_PBGetCatInfo(pb, false) != noErr)
                continue;
            dir = (int32_t)rd32(pb + DirInfo_ioDrDirID_off);
        }
        for (int16_t i = 1; i < 512 && !done; i++) {
            gmemset(pb, 0, CInfoPBRec_SIZEOF);
            wr8(name, 0);
            wr32(pb + DirInfo_ioNamePtr_off, name);
            wr16(pb + DirInfo_ioVRefNum_off, (uint16_t)vref);
            wr32(pb + DirInfo_ioDrDirID_off, (uint32_t)dir);
            wr16(pb + DirInfo_ioFDirIndex_off, (uint16_t)i);
            if (tb_PBGetCatInfo(pb, false) != noErr)
                break;
            if (rd8(pb + 30) & 0x10) /* a folder */
                continue;
            if (rd32(pb + HFileInfo_ioFlFndrInfo_off) != T("osax"))
                continue;
            if (tb_FSMakeFSSpec(vref, dir, name, spec) == noErr)
                done = f(spec, pb, ctx);
        }
    }
    tb_DisposePtr(vp);
    tb_DisposePtr(pb);
    tb_DisposePtr(name);
    tb_DisposePtr(spec);
    return done;
}

typedef struct {
    uint32_t kind, a, b; /* 'AEVT' class ID, 'CSDS'/'CSPT' from to */
    osax_found *out;
} osax_want;

static void osax_name(uint8_t out[16], uint32_t kind, uint32_t a, uint32_t b)
{
    out[0] = 12;
    for (int i = 0; i < 4; i++) {
        out[1 + i] = (uint8_t)(kind >> (24 - 8 * i));
        out[5 + i] = (uint8_t)(a >> (24 - 8 * i));
        out[9 + i] = (uint8_t)(b >> (24 - 8 * i));
    }
}

static bool has_named(uint32_t type, const uint8_t *pname)
{
    gaddr n = tb_NewPtr(16, false, true);
    gput(n, pname, 13);
    tb_SetResLoad(0);
    gaddr h = tb_Get1NamedResource((int32_t)type, n);
    tb_SetResLoad(1);
    tb_DisposePtr(n);
    return h != 0;
}

/* An 'osiz' resource's flags (its first word), by name or ID 0. */
static uint16_t osiz_flags(const uint8_t *pname)
{
    gaddr h = 0;
    if (pname) {
        gaddr n = tb_NewPtr(16, false, true);
        gput(n, pname, 13);
        h = tb_Get1NamedResource((int32_t)T("osiz"), n);
        tb_DisposePtr(n);
    }
    if (!h)
        h = tb_Get1Resource((int32_t)T("osiz"), 0);
    if (!h || !rd32(h) || tb_GetHandleSize(h) < 2)
        return 0;
    return rd16(rd32(h));
}

static bool osax_has(gaddr spec, gaddr pb, void *ctx)
{
    (void)pb;
    osax_want *w = ctx;
    int16_t saved = tb_CurResFile();
    int16_t ref = tb_FSpOpenResFile(spec, 1 /* fsRdPerm */);
    if (ref == -1)
        return false;
    bool found = false;
    uint8_t names[2][16];
    osax_name(names[0], w->kind, w->a, w->b);
    osax_name(names[1], w->kind, w->a, T("****"));
    int nnames = w->kind == T("AEVT") ? 2 : 1;
    for (int k = 0; k < nnames && !found; k++)
        if (has_named(T("osax"), names[k])) {
            memcpy(w->out->name, names[k], 16);
            found = true;
        }
    /* a native one: its 'osiz' names the event, its 'cfrg' (ID 0) the
     * fragment; taken over the 'osax' resource on a PowerPC machine when
     * the 'osiz' says the code is in shared libraries */
    if (w->kind == T("AEVT") && has_named(T("osiz"), names[0])) {
        bool shared = (osiz_flags(names[0]) & kOSIZCodeInSharedLibraries) && g_ppc_mode;
        if (!found || shared) {
            tb_SetResLoad(0);
            bool frag = tb_Get1Resource((int32_t)T("cfrg"), 0) != 0;
            tb_SetResLoad(1);
            if (frag) {
                memcpy(w->out->name, names[0], 16);
                w->out->native = true;
                found = true;
            }
        }
    }
    if (found)
        w->out->flags = osiz_flags(w->out->name);
    tb_CloseResFile(ref);
    tb_UseResFile(saved);
    if (found)
        gmemcpy(w->out->spec, spec, FSSpec_SIZEOF);
    return found;
}

enum { uppAEEventHandlerProcInfo = 0x00000FE0 };

/* Call the additions' handler for (kind, a, b) with args (args[refarg]
 * set to its refcon): its result, or *found false when none has one. */
static int16_t osax_call(uint32_t kind, uint32_t a, uint32_t b, uint32_t procinfo, uint32_t *args, int nargs, int refarg,
                         bool *found_out)
{
    *found_out = false;
    if (!g_cpu)
        return errAEEventNotHandled;
    osax_found found;
    memset(&found, 0, sizeof found);
    found.spec = tb_NewPtr(FSSpec_SIZEOF, false, true);
    osax_want want = { kind, a, b, &found };
    if (!found.spec || !each_osax_file(osax_has, &want)) {
        if (found.spec)
            tb_DisposePtr(found.spec);
        return errAEEventNotHandled;
    }
    *found_out = true;
    int16_t saved = tb_CurResFile();
    /* read and write unless it asks for read only, as AppleScript opened it */
    int16_t ref = -1;
    if (!(found.flags & kOSIZOpenWithReadPermission))
        ref = tb_FSpOpenResFile(found.spec, 3 /* fsRdWrPerm */);
    if (ref == -1)
        ref = tb_FSpOpenResFile(found.spec, 1);
    if (ref == -1) {
        tb_DisposePtr(found.spec);
        return -43;
    }
    int16_t err = errAEEventNotHandled;
    gaddr upp = 0, h = 0;
    uint32_t refcon = 0;
    if (found.native) {
        /* its fragment, loaded once: its handlers go into the system table */
        gaddr out = tb_NewPtr(8, false, true);
        char path[1024], why[160] = "";
        if (fm_host_path((int16_t)rd16(found.spec + FSSpec_vRefNum_off), (int32_t)rd32(found.spec + FSSpec_parID_off),
                         found.spec + FSSpec_name_off, false, path, sizeof path) &&
            tb_AEGetEventHandler((int32_t)a, (int32_t)b, out, out + 4, 1) != noErr)
            cfm_load_library_file(path, why, sizeof why);
        if (tb_AEGetEventHandler((int32_t)a, (int32_t)b, out, out + 4, 1) == noErr) {
            upp = rd32(out);
            refcon = rd32(out + 4);
        }
        tb_DisposePtr(out);
    } else {
        gaddr n = tb_NewPtr(16, false, true);
        gput(n, found.name, 13);
        h = tb_Get1NamedResource((int32_t)T("osax"), n);
        tb_DisposePtr(n);
        if (h && rd32(h)) {
            tb_HLock(h);
            tb_HNoPurge(h);
            upp = rd32(h);
            refcon = h;
        }
    }
    /* the code loaded, the file closed first when the 'osiz' says so */
    bool closed = false;
    if (upp && h && (found.flags & kOSIZDontOpenResourceFile)) {
        tb_DetachResource(h);
        tb_CloseResFile(ref);
        tb_UseResFile(saved);
        closed = true;
    }
    if (upp) {
        args[refarg] = refcon;
        err = (int16_t)mm_call(upp, procinfo, args, nargs);
    }
    if (closed) {
        tb_DisposeHandle(h);
    } else {
        if (h)
            tb_HUnlock(h);
        tb_CloseResFile(ref);
        tb_UseResFile(saved);
    }
    tb_DisposePtr(found.spec);
    return err;
}

/* An Apple Event no handler took, given to the additions (aem.c's
 * dispatch, for events a program gets or sends itself). */
int16_t osax_dispatch_event(gaddr evt, gaddr reply, uint32_t cls, uint32_t id, bool *found)
{
    uint32_t args[3] = { evt, reply, 0 };
    return osax_call(T("AEVT"), cls, id, uppAEEventHandlerProcInfo, args, 3, 2, found);
}

/* A coercion no handler did: the additions' from a descriptor, else from
 * its data (aem.c's coerce_desc). */
int16_t osax_coerce_desc(gaddr desc, uint32_t to, gaddr out, bool *found)
{
    uint32_t from = rd32(desc + AEDesc_descriptorType_off);
    uint32_t args[6] = { desc, to, 0, out };
    int16_t err = osax_call(T("CSDS"), from, to, 0x00003FE0, args, 4, 2, found);
    if (*found)
        return err;
    gaddr h = rd32(desc + AEDesc_dataHandle_off);
    if (!h || !rd32(h))
        return errAECoercionFail;
    int8_t state = tb_HGetState(h);
    tb_HLock(h);
    uint32_t pargs[6] = { from, rd32(h), (uint32_t)tb_GetHandleSize(h), to, 0, out };
    err = osax_call(T("CSPT"), from, to, 0x0003FFE0, pargs, 6, 4, found);
    tb_HSetState(h, state);
    return *found ? err : errAECoercionFail;
}

/* The command handed to a scripting addition's code: its answer, or
 * NULL with *handled false when no addition has it. */
static as_obj *osax_command(uint32_t cls, uint32_t id, as_obj *direct, as_obj *params, bool *handled)
{
    *handled = false;
    if (!g_cpu)
        return NULL;
    as_obj *result = NULL;
    gaddr addr = new_desc(), evt = new_desc(), reply = new_desc(), d = new_desc();
    static const uint32_t self[2] = { 0, 0x02000000 }; /* kCurrentProcess, as stored */
    if (!make_desc(T("psn "), self, 8, addr) ||
        tb_AECreateAppleEvent((int32_t)cls, (int32_t)id, addr, -1, 0, evt) != noErr ||
        tb_AECreateAppleEvent((int32_t)T("aevt"), (int32_t)T("ansr"), addr, -1, 0, reply) != noErr) {
        result = as_raise(asErrUnsupported, NULL, "Can't make the Apple Event.");
        *handled = true;
        goto done;
    }
    if (direct) {
        if (!to_desc(direct, d) || !put_key(evt, T("----"), d)) {
            result = as_raise(asErrCantCoerce, direct, "Can't send that in an Apple Event.");
            *handled = true;
            goto done;
        }
        tb_AEDisposeDesc(d);
    }
    for (uint32_t i = 0; params && i < params->n; i++) {
        if (params->keys[i]->kind != V_CONST)
            continue;
        if (!to_desc(params->items[i], d) || !put_key(evt, (uint32_t)params->keys[i]->code, d)) {
            result = as_raise(asErrCantCoerce, params->items[i], "Can't send that in an Apple Event.");
            *handled = true;
            goto done;
        }
        tb_AEDisposeDesc(d);
    }
    bool found;
    int16_t err = osax_dispatch_event(evt, reply, cls, id, &found);
    if (!found)
        goto done;
    *handled = true;
    if (err == -43) {
        result = as_raise(-43, NULL, "The scripting addition couldn't be opened.");
        goto done;
    }
    /* the answer: errn (and errs) or the reply's direct parameter */
    int32_t errn = err;
    if (tb_AEGetParamDesc(reply, (int32_t)T("errn"), (int32_t)T("long"), d) == noErr) {
        as_obj *e = as_from_desc(d);
        tb_AEDisposeDesc(d);
        if (e && e->kind == V_INT && e->i)
            errn = (int32_t)e->i;
    }
    if (errn) {
        as_obj *msg = NULL;
        if (tb_AEGetParamDesc(reply, (int32_t)T("errs"), (int32_t)T("TEXT"), d) == noErr) {
            msg = as_from_desc(d);
            tb_AEDisposeDesc(d);
        }
        result = msg && msg->kind == V_TEXT ? as_raise(errn, NULL, "%.*s", (int)msg->n, (const char *)msg->bytes)
                                            : as_raise(errn, NULL, "A scripting addition's command got an error (%d).", (int)errn);
    } else if (tb_AEGetParamDesc(reply, (int32_t)T("----"), (int32_t)T("****"), d) == noErr) {
        result = as_from_desc(d);
        tb_AEDisposeDesc(d);
    } else {
        result = as_undef();
    }
done:
    free_desc(addr);
    free_desc(evt);
    free_desc(reply);
    tb_DisposePtr(d);
    return result;
}

static as_obj *not_understood(as_obj *event, as_obj *target)
{
    char e[64], t[128];
    as_show(event, e, sizeof e);
    as_show(target, t, sizeof t);
    return as_raise(asErrNotHandled, target, "%s doesn't understand the %s message.", t, e);
}

/* Commands that would reach outside the guest: refused. */
static bool outside(uint32_t cls, uint32_t id)
{
    static const char *const refused[][2] = {
        { "syso", "exec" }, /* do shell script */
        { "GURL", "GURL" }, /* open location */
        { "aevt", "mvol" }, /* mount volume */
        { "syso", "dosc" },
        { "ascr", "gdut" },
    };
    for (size_t i = 0; i < sizeof refused / sizeof refused[0]; i++)
        if (cls == T(refused[i][0]) && id == T(refused[i][1]))
            return true;
    return false;
}

as_obj *as_command(as_obj *event, as_obj *direct, as_obj *params, as_obj *target)
{
    uint32_t cls = event->ev[0], id = event->ev[1];
    if (outside(cls, id))
        return as_raise(-1708, event, "Blue Box's AppleScript doesn't let scripts reach outside the classic Mac.");
    /* The direct parameter may name an application (quit application "X"). */
    as_obj *app = root_app(direct);
    /* A list, record or text of the script's own, or a reference into one
     * (every item of a list it holds), is AppleScript's to count, get or
     * test even in a tell block: Mac OS 8's Automated Tasks count the
     * items of the Finder's selection so, and `repeat with x in` a list
     * counts it. */
    as_obj *root = direct;
    while (root && root->kind == V_REF)
        root = root->a;
    bool own = root && (root->kind == V_LIST || root->kind == V_RECORD || root->kind == V_TEXT) &&
               cls == T("core") && (id == T("cnte") || id == T("getd") || id == T("doex"));
    if (!app && !own && target && target->kind == V_APP)
        app = target;
    if (direct && direct->kind == V_REF && !as_app_rooted(direct) && cls != T("core")) {
        direct = as_deref(direct);
        if (!direct)
            return NULL;
    }
    switch (cls) {
    case 0x7379736F: /* 'syso': Standard Additions */
        switch (id) {
        case 0x646C6F67: /* 'dlog' */
            return display_dialog(direct, params);
        case 0x72616E64: /* 'rand' */
            return random_number(direct, params);
        case 0x62656570: { /* 'beep' */
            double n = 1;
            bool is_int;
            if (direct && !as_to_number(direct, &n, &is_int))
                n = 1;
            for (int i = 0; i < (int)n && i < 10; i++)
                tb_SysBeep(30);
            return as_undef();
        }
        case 0x6F666673: /* 'offs' */
            return offset_of(params);
        case 0x6E666F34: /* 'nfo4' */
            return info_for(direct);
        case 0x74746F73: /* 'ttos' */
            return say(direct);
        case 0x63757264: /* 'curd' */
            return current_date();
        case 0x73746466: /* 'stdf' */
            return choose_file(params);
        case 0x7374666C: /* 'stfl': choose folder */
            return choose_folder(direct, params);
        case 0x63686C74: /* 'chlt' */
            return choose_from_list(direct, params);
        case 0x6C6F6164: /* 'load': load script */
            return direct ? as_load_script_file(direct) : as_raise(-50, NULL, "load script needs a file.");
        case 0x73746F72: /* 'stor': store script */
            return store_script(direct, params);
        case 0x6E77666C: /* 'nwfl': new file */
            return new_file(params);
        case 0x64656C61: { /* 'dela' */
            double n = 0;
            bool is_int;
            if (!direct || !as_to_number(direct, &n, &is_int) || n <= 0)
                return as_undef();
            uint64_t ns = (uint64_t)(n * 1e9);
            if (!machine_wall_clock()) {
                machine_skip_time(ns); /* headless, the clock follows instructions */
                return as_undef();
            }
            /* On the wall clock the time really passes, interrupt-time
             * work going on: skipped, the clock stayed that far ahead of
             * the host's for the rest of the run.  A drain cuts it short. */
            uint64_t end = machine_time_ns() + ns;
            while (machine_time_ns() < end && !(g_cpu && g_cpu->halted) && !drain_wanted()) {
                machine_sleep_ns(5000000);
                machine_advance_ticks();
                sound_pump();
                time_pump();
            }
            return as_undef();
        }
        }
        break;
    case 0x4A6F6E73: /* 'Jons': Jon's Commands, the clipboard */
        if (id == T("gClp"))
            return clipboard_get();
        if (id == T("pClp"))
            return clipboard_set(direct);
        if (id == T("gKey")) /* keys pressed: none, as nobody holds one down */
            return as_list(0);
        break;
    case 0x65617273: /* 'ears': path to */
        if (id == T("ffdr"))
            return path_to(direct, params);
        if (id == T("lfdr"))
            return list_folder(direct, params);
        break;
    case 0x67747170: /* 'gtqp' */
        if (id == T("chlt"))
            return choose_from_list(direct, params);
        break;
    case 0x72647772: /* 'rdwr': file commands, on the guest's files */
        if (id == T("read"))
            return read_file(direct, params);
        if (id == T("writ"))
            return write_file(direct, params);
        if (id == T("seof"))
            return set_eof(direct, params);
        if (id == T("open")) {
            as_obj *perm = param(params, "perm");
            bool w = false;
            if (perm)
                as_truth(as_deref(perm), &w);
            int16_t refnum;
            int16_t err = open_file(direct ? direct : as_undef(), w, &refnum);
            if (err == 1)
                return NULL;
            if (err)
                return as_raise(err, direct, "Can't open the file for access (error %d).", err);
            return as_int(refnum);
        }
        if (id == T("clos")) {
            double n;
            bool is_int;
            if (!direct || !as_to_number(direct, &n, &is_int))
                return as_raise(-50, direct, "close access needs a file's reference number.");
            int32_t err = pb_call(tb_PBClose, (int16_t)n, 0, 0, NULL);
            return err ? as_raise(err, direct, "Can't close the file (error %d).", err) : as_undef();
        }
        if (id == T("geof")) {
            double n;
            bool is_int;
            int16_t refnum;
            bool opened = false;
            if (direct && as_to_number(direct, &n, &is_int) && is_int)
                refnum = (int16_t)n;
            else {
                int16_t err = open_file(direct ? direct : as_undef(), false, &refnum);
                if (err)
                    return err == 1 ? NULL : as_raise(err, direct, "Can't open the file (error %d).", err);
                opened = true;
            }
            int32_t eof = 0;
            pb_call(tb_PBGetEOF, refnum, 0, 0, &eof);
            if (opened)
                pb_call(tb_PBClose, refnum, 0, 0, NULL);
            return as_int(eof);
        }
        break;
    case 0x666E6472: /* 'fndr' */
        if (id == T("gstl") && (!app || is_finder(app)))
            return gestalt(direct);
        break;
    case 0x636F7265: /* 'core' */
        if (!app && id == T("cnte"))
            return count_of(direct, params);
        if (!app && id == T("getd") && direct)
            return as_deref(direct);
        if (!app && id == T("doex") && direct) { /* exists: whether it can be got */
            as_obj *v = direct->kind == V_REF ? as_deref(direct) : direct;
            if (v && v->kind == V_DESC && v->code == T("fss ") && v->n >= FSSpec_SIZEOF) {
                gaddr spec = tb_NewPtr(FSSpec_SIZEOF, false, true), info = tb_NewPtr(CInfoPBRec_SIZEOF, false, true);
                gput(spec, v->bytes, FSSpec_SIZEOF);
                wr32(info + DirInfo_ioNamePtr_off, spec + FSSpec_name_off);
                wr16(info + DirInfo_ioVRefNum_off, rd16(spec + FSSpec_vRefNum_off));
                wr32(info + DirInfo_ioDrDirID_off, rd32(spec + FSSpec_parID_off));
                bool there = tb_PBGetCatInfo(info, false) == noErr; /* a file or a folder */
                tb_DisposePtr(spec);
                tb_DisposePtr(info);
                return as_bool(there);
            }
            if (!v)
                as_clear_error();
            return as_bool(v != NULL);
        }
        break;
    case 0x6D697363: /* 'misc' */
        if (!app && id == T("actv"))
            return as_undef();
        if (!app && id == T("curd")) /* AppleScript 1.1's current date */
            return current_date();
        break;
    case 0x61657674: /* 'aevt' */
        if (!app && id == T("quit")) {
            as_quit_requested = true;
            return as_undef();
        }
        break;
    }
    if (app)
        return send_to_app(app, cls, id, direct, params);
    bool handled;
    as_obj *r = osax_command(cls, id, direct, params, &handled);
    if (handled)
        return r;
    LOGF(LOG_UNIMPL, "AppleScript: command %.4s/%.4s isn't one we have\n", (const char *)&(uint32_t){ __builtin_bswap32(cls) },
         (const char *)&(uint32_t){ __builtin_bswap32(id) });
    return not_understood(event, target ? target : as_undef());
}

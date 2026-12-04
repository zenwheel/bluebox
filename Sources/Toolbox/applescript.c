/*
 * AppleScript, our own runtime (M14): the loader for compiled scripts and
 * the bytecode interpreter that runs them.
 *
 * Compiled scripts ('scpt' 128 in applets, "FasdUAS 1.101.10" from
 * AppleScript 1.1) are AppleScript's FasLoad serialization: a header, then
 * objects (an index byte, a reference number, a size) that refer to each
 * other through a reference table; the root is a script object whose
 * property vector holds the properties' values and the handlers, each with
 * its literals and its bytecode for a stack machine.  The format and the
 * instruction set follow n0kovo's applescript-decompiler (MIT, built on
 * Jinmo's applescript-disassembler), read as a reference; the code here is
 * our own, and what the decompiler only guessed (how loops, try blocks and
 * commands keep the stack) was worked out from the corpus's applets.
 *
 * Nothing a script does reaches the host: its commands are the scripting
 * additions in as_osax.c and Apple Events to other Blue Box runs.
 */
#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "as_internal.h"
#include "as_parse.h"
#include "as_terms.h"
#include "tb_internal.h"

#define T(s) fourcc(s)

/* ---------------------------------------------------------------------- */
/* Values and the collector */

static as_obj *heap;
static uint64_t heap_count, allocated_since;
static as_obj *s_undef, *s_null, *s_missing, *s_true, *s_false;

as_obj *as_new(as_kind k)
{
    as_obj *o = bb_calloc(1, sizeof *o, BB_TAG(as_obj));
    o->kind = (uint8_t)k;
    o->gc_next = heap;
    heap = o;
    heap_count++;
    allocated_since++;
    return o;
}

static as_obj *singleton(as_obj **slot, as_kind k, int32_t i)
{
    if (!*slot) {
        *slot = as_new(k);
        (*slot)->i = i;
    }
    return *slot;
}

as_obj *as_undef(void) { return singleton(&s_undef, V_UNDEF, 0); }
as_obj *as_null(void) { return singleton(&s_null, V_NULL, 0); }
as_obj *as_missing(void) { return singleton(&s_missing, V_MISSING, 0); }
as_obj *as_bool(bool b) { return b ? singleton(&s_true, V_BOOL, 1) : singleton(&s_false, V_BOOL, 0); }

as_obj *as_int(int32_t v)
{
    as_obj *o = as_new(V_INT);
    o->i = v;
    return o;
}

as_obj *as_real(double v)
{
    as_obj *o = as_new(V_REAL);
    o->r = v;
    return o;
}

/* AppleScript's integers are 30 bits wide; past that, arithmetic gives reals. */
#define AS_INT_MAX 536870911

as_obj *as_number(double v)
{
    if (v == floor(v) && fabs(v) <= AS_INT_MAX)
        return as_int((int32_t)v);
    return as_real(v);
}

static void set_bytes(as_obj *o, const void *s, size_t n)
{
    o->bytes = bb_malloc(n + 1, BB_BYTES);
    if (n)
        memcpy(o->bytes, s, n);
    o->bytes[n] = 0;
    o->n = (uint32_t)n;
    o->cap = (uint32_t)n + 1;
}

as_obj *as_text(const void *s, size_t n)
{
    as_obj *o = as_new(V_TEXT);
    set_bytes(o, s, n);
    return o;
}

as_obj *as_cstr(const char *s) { return as_text(s, strlen(s)); }

as_obj *as_ident(const char *s)
{
    as_obj *o = as_new(V_IDENT);
    set_bytes(o, s, strlen(s));
    return o;
}

as_obj *as_const(uint64_t code)
{
    as_obj *o = as_new(V_CONST);
    o->code = code;
    return o;
}

as_obj *as_desc(uint32_t type, const void *data, size_t n)
{
    as_obj *o = as_new(V_DESC);
    o->code = type;
    set_bytes(o, data, n);
    return o;
}

static void reserve(as_obj *l, uint32_t need, bool keys)
{
    if (need <= l->cap)
        return;
    uint32_t cap = l->cap ? l->cap : 4;
    while (cap < need)
        cap *= 2;
    l->items = bb_realloc(l->items, cap * sizeof *l->items, BB_TAG(as_obj *));
    if (keys)
        l->keys = bb_realloc(l->keys, cap * sizeof *l->keys, BB_TAG(as_obj *));
    l->cap = cap;
}

as_obj *as_list(uint32_t n)
{
    as_obj *o = as_new(V_LIST);
    reserve(o, n, false);
    return o;
}

as_obj *as_record(void) { return as_new(V_RECORD); }

void as_list_push(as_obj *l, as_obj *v)
{
    reserve(l, l->n + 1, false);
    l->items[l->n++] = v;
}

void as_list_insert(as_obj *l, uint32_t at, as_obj *v)
{
    if (at > l->n)
        at = l->n;
    reserve(l, l->n + 1, false);
    memmove(l->items + at + 1, l->items + at, (l->n - at) * sizeof *l->items);
    l->items[at] = v;
    l->n++;
}

void as_text_append(as_obj *t, const void *s, size_t n)
{
    if (t->n + n + 1 > t->cap) {
        uint32_t cap = t->cap ? t->cap : 16;
        while (cap < t->n + n + 1)
            cap *= 2;
        t->bytes = bb_realloc(t->bytes, cap, BB_BYTES);
        t->cap = cap;
    }
    memcpy(t->bytes + t->n, s, n);
    t->n += (uint32_t)n;
    t->bytes[t->n] = 0;
}

static bool ident_eq(const as_obj *a, const as_obj *b)
{
    if (a->n != b->n)
        return false;
    for (uint32_t i = 0; i < a->n; i++)
        if (tolower(a->bytes[i]) != tolower(b->bytes[i]))
            return false;
    return true;
}

static bool key_eq(const as_obj *a, const as_obj *b)
{
    if (a->kind != b->kind)
        return false;
    if (a->kind == V_CONST)
        return a->code == b->code;
    if (a->kind == V_IDENT || a->kind == V_TEXT)
        return ident_eq(a, b);
    return a == b;
}

static int record_find(as_obj *r, as_obj *key)
{
    for (uint32_t i = 0; i < r->n; i++)
        if (key_eq(r->keys[i], key))
            return (int)i;
    return -1;
}

as_obj *as_record_get(as_obj *r, as_obj *key)
{
    int i = record_find(r, key);
    return i < 0 ? NULL : r->items[i];
}

as_obj *as_record_get_code(as_obj *r, uint32_t code)
{
    for (uint32_t i = 0; i < r->n; i++)
        if (r->keys[i]->kind == V_CONST && r->keys[i]->code == code)
            return r->items[i];
    return NULL;
}

void as_record_set(as_obj *r, as_obj *key, as_obj *v)
{
    int i = record_find(r, key);
    if (i >= 0) {
        r->items[i] = v;
        return;
    }
    reserve(r, r->n + 1, true);
    r->keys[r->n] = key;
    r->items[r->n++] = v;
}

static bool is_parent_name(const as_obj *n) { return n && n->kind == V_CONST && n->code == 0x70617265; /* 'pare' */ }

/* A copy as `copy` makes: lists, records and script objects copied all
 * the way down (a script object's handlers and its parent are shared). */
static as_obj *clone_depth(as_obj *v, int depth);

as_obj *as_clone(as_obj *v) { return clone_depth(v, 0); }

static as_obj *clone_depth(as_obj *v, int depth)
{
    if (!v || depth > 64)
        return v;
    if (v->kind == V_SCRIPT) {
        as_obj *n = as_new(V_SCRIPT);
        n->a = as_new(V_VECTOR);
        n->a->btype = v->a->btype;
        for (uint32_t i = 0; i < v->a->n; i++)
            as_list_push(n->a, v->a->items[i]);
        n->b = as_list(v->b->n);
        for (uint32_t i = 0; i < v->b->n; i++) {
            as_obj *x = v->b->items[i];
            as_list_push(n->b, i < v->a->n && is_parent_name(v->a->items[i]) ? x : clone_depth(x, depth + 1));
        }
        n->c = clone_depth(v->c, depth + 1);
        n->d = v->d;
        n->e = v->e;
        n->i = v->i;
        n->nm = v->nm;
        return n;
    }
    if (v->kind == V_LIST) {
        as_obj *l = as_list(v->n);
        for (uint32_t i = 0; i < v->n; i++)
            as_list_push(l, clone_depth(v->items[i], depth + 1));
        return l;
    }
    if (v->kind == V_RECORD) {
        as_obj *r = as_record();
        for (uint32_t i = 0; i < v->n; i++)
            as_record_set(r, v->keys[i], clone_depth(v->items[i], depth + 1));
        return r;
    }
    return v;
}

/* ---- Interpreter state (the collector's roots) ---- */

typedef struct {
    as_obj *handler, *script; /* script: the one whose handler runs (its properties) */
    as_obj **locals;
    uint32_t nlocals;
    const uint8_t *code;
    uint32_t len, pc;
    uint32_t sp, blk;   /* the value and block stacks' depths at entry */
    as_obj *result;
    as_obj *lits;
    as_obj *me;         /* `me`: the script the command went to (one inheriting the handler) */
    bool init;          /* a script object's definition: the frame's locals are its properties */
} frame;

enum { BLK_LOOP, BLK_TRY, BLK_TELL, BLK_CONSIDER, BLK_TIMEOUT, BLK_TRANSACTION };

typedef struct {
    int kind;
    uint32_t sp;        /* the value stack's depth at the block's start */
    uint32_t target;    /* a loop's exit, a try's handler */
    int state;          /* a loop: 0 until its repeat instruction has run */
    int var;            /* a loop's variable */
    double cur, end, step;
    as_obj *v;          /* a tell's target, a loop's collection, a consider's attributes */
    bool case_sensitive;
} block;

static as_obj **stack;
static uint32_t sp, stack_cap;
static frame *frames;
static uint32_t nframes, frames_cap;
static block *blocks;
static uint32_t nblocks, blocks_cap;
static as_obj **pinned;
static uint32_t npinned, pinned_cap;
static as_obj *delimiters; /* AppleScript's text item delimiters (a list) */
static uint64_t instructions;

/* The error being raised, and the one a try block caught. */
static bool error_pending, error_abort;
static as_obj *caught_offending, *caught_partial;
as_error_info as_last_error;
bool as_quit_requested;

void as_pin(as_obj *v)
{
    if (!v)
        return;
    if (npinned == pinned_cap) {
        pinned_cap = pinned_cap ? pinned_cap * 2 : 32;
        pinned = bb_realloc(pinned, pinned_cap * sizeof *pinned, BB_TAG(as_obj *));
    }
    pinned[npinned++] = v;
}

void as_unpin(as_obj *v)
{
    for (uint32_t i = npinned; i-- > 0;)
        if (pinned[i] == v) {
            pinned[i] = pinned[--npinned];
            return;
        }
}

static void mark(as_obj *o)
{
    while (o && !o->mark) {
        o->mark = 1;
        if (o->items)
            for (uint32_t i = 0; i < o->n; i++)
                mark(o->items[i]);
        if (o->keys)
            for (uint32_t i = 0; i < o->n; i++)
                mark(o->keys[i]);
        mark(o->a);
        mark(o->b);
        mark(o->c);
        mark(o->e);
        mark(o->nm);
        o = o->d;
    }
}

static void free_obj(as_obj *o)
{
    bb_free(o->bytes);
    bb_free(o->items);
    bb_free(o->keys);
    bb_free(o);
}

void as_collect(void)
{
    as_obj *roots[] = { s_undef, s_null, s_missing, s_true, s_false, delimiters, caught_offending,
                        caught_partial, as_last_error.offending, as_last_error.partial };
    for (size_t i = 0; i < sizeof roots / sizeof roots[0]; i++)
        mark(roots[i]);
    for (uint32_t i = 0; i < sp; i++)
        mark(stack[i]);
    for (uint32_t i = 0; i < nframes; i++) {
        frame *f = &frames[i];
        mark(f->handler);
        mark(f->script);
        mark(f->result);
        mark(f->lits);
        mark(f->me);
        for (uint32_t k = 0; k < f->nlocals; k++)
            mark(f->locals[k]);
    }
    for (uint32_t i = 0; i < nblocks; i++)
        mark(blocks[i].v);
    for (uint32_t i = 0; i < npinned; i++)
        mark(pinned[i]);
    as_obj **link = &heap;
    while (*link) {
        as_obj *o = *link;
        if (o->mark) {
            o->mark = 0;
            link = &o->gc_next;
        } else {
            *link = o->gc_next;
            free_obj(o);
            heap_count--;
        }
    }
    allocated_since = 0;
}

/* ---------------------------------------------------------------------- */
/* Errors */

static const char *error_text(int32_t n)
{
    switch (n) {
    case -128: return "User canceled.";
    case -600: return "Application isn't running.";
    case -1700: return "Can't make some data into the expected type.";
    case -1708: return "Event wasn't handled.";
    case -1728: return "Can't get the object.";
    case -2700: return "Unknown error.";
    case -2701: return "Can't divide by zero.";
    case -2753: return "The variable is not defined.";
    }
    return "An error has occurred.";
}

as_obj *as_raise(int32_t num, as_obj *offending, const char *fmt, ...)
{
    error_pending = true;
    as_last_error.number = num;
    as_last_error.offending = offending;
    as_last_error.partial = NULL;
    if (fmt) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(as_last_error.message, sizeof as_last_error.message, fmt, ap);
        va_end(ap);
    } else {
        snprintf(as_last_error.message, sizeof as_last_error.message, "%s", error_text(num));
    }
    return NULL;
}

bool as_error_pending(void) { return error_pending; }

void as_clear_error(void)
{
    error_pending = error_abort = false;
    memset(&as_last_error, 0, sizeof as_last_error);
}

/* ---------------------------------------------------------------------- */
/* Names of codes, for display and messages */

static const struct {
    uint32_t code;
    const char *name;
} code_names[] = {
    { 0x6C6F6E67, "integer" },  { 0x646F7562, "real" },          { 0x6E6D6272, "number" },
    { 0x54455854, "string" },   { 0x63747874, "text" },          { 0x6C697374, "list" },
    { 0x7265636F, "record" },   { 0x626F6F6C, "boolean" },       { 0x74797065, "class" },
    { 0x636F626A, "item" },     { 0x63686120, "character" },     { 0x63776F72, "word" },
    { 0x63706172, "paragraph" }, { 0x636C696E, "line" },         { 0x6369746D, "text item" },
    { 0x6C656E67, "length" },   { 0x70636C73, "class" },         { 0x70636E74, "contents" },
    { 0x706E616D, "name" },     { 0x62686974, "button returned" }, { 0x74747874, "text returned" },
    { 0x67617675, "gave up" },  { 0x7478646C, "text item delimiters" }, { 0x61736372, "AppleScript" },
    { 0x72736C74, "result" },   { 0x616C6973, "alias" },         { 0x66696C65, "file" },
    { 0x6C647420, "date" },     { 0x73637074, "script" },        { 0x68616E64, "handler" },
    { 0x63617070, "application" }, { 0x72657374, "rest" },       { 0x72767365, "reverse" },
    { 0x65727273, "error" },    { 0x6D736E67, "missing value" }, { 0x6E756C6C, "null" },
    { 0x70692020, "pi" },       { 0x72657420, "return" },        { 0x73706163, "space" },
    { 0x74616220, "tab" },      { 0x76657273, "version" },       { 0x74696D65, "time" },
    { 0x776B6479, "weekday" }, { 0x6D6E7468, "month" },        { 0x64617920, "day" },
    { 0x79656172, "year" },
};

const char *as_code_name(uint32_t code)
{
    for (size_t i = 0; i < sizeof code_names / sizeof code_names[0]; i++)
        if (code_names[i].code == code)
            return code_names[i].name;
    return NULL;
}

static void code_chars(uint32_t code, char out[5])
{
    for (int i = 0; i < 4; i++) {
        uint8_t ch = (uint8_t)(code >> (24 - 8 * i));
        out[i] = (char)(ch >= ' ' ? ch : '?');
    }
    out[4] = 0;
}

/* ---------------------------------------------------------------------- */
/* The loader (FasLoad) */

typedef struct {
    const uint8_t *p;
    size_t len, pos;
    bool bad;
    char why[128];
    as_obj **table;
    uint32_t ntable;
    bool reuse;
    int index, ref, size;
    int mismatches, depth;
} fas;

static void fas_fail(fas *f, const char *why)
{
    if (!f->bad)
        snprintf(f->why, sizeof f->why, "%s at offset %zu", why, f->pos);
    f->bad = true;
}

static bool fas_need(fas *f, size_t n)
{
    if (f->bad || f->pos + n > f->len) {
        fas_fail(f, "truncated data");
        return false;
    }
    return true;
}

static uint32_t fas_u8(fas *f)
{
    if (!fas_need(f, 1))
        return 0;
    return f->p[f->pos++];
}

static uint32_t fas_u16(fas *f)
{
    if (!fas_need(f, 2))
        return 0;
    uint32_t v = (uint32_t)f->p[f->pos] << 8 | f->p[f->pos + 1];
    f->pos += 2;
    return v;
}

static int32_t fas_s16(fas *f) { return (int16_t)fas_u16(f); }

static uint32_t fas_u32(fas *f)
{
    uint32_t hi = fas_u16(f);
    return hi << 16 | fas_u16(f);
}

static const uint8_t *fas_bytes(fas *f, size_t n)
{
    if (!fas_need(f, n))
        return NULL;
    const uint8_t *b = f->p + f->pos;
    f->pos += n;
    return b;
}

static void fas_register(fas *f, int ref, as_obj *v)
{
    if (ref < 0)
        return;
    if ((uint32_t)ref >= f->ntable) {
        uint32_t n = (uint32_t)ref + 32;
        f->table = bb_realloc(f->table, n * sizeof *f->table, BB_TAG(as_obj *));
        memset(f->table + f->ntable, 0, (n - f->ntable) * sizeof *f->table);
        f->ntable = n;
    }
    f->table[ref] = v;
}

static as_obj *fas_lookup(fas *f, int ref)
{
    return ref >= 0 && (uint32_t)ref < f->ntable ? f->table[ref] : NULL;
}

static void fas_header(fas *f, int *index, int *ref, int *size)
{
    size_t at = f->pos;
    *index = (int)fas_u8(f);
    *ref = fas_s16(f);
    *size = (int)fas_u16(f);
    if (getenv("BLUEBOX_FAS_TRACE"))
        fprintf(stderr, "FAS %zu: index %d ref %d size %d\n", at, *index, *ref, *size);
}

static as_obj *fas_body(fas *f, int ref, int index, int size);

/* AppleScript 1.0 kept its own terms as numbers into its table of them
 * (eight apart): the classes, properties, constants, commands and labels
 * its scripts use, worked out from the System 7 Pro sample scripts and the
 * corpus's 1.0 scripts (393 is item, not character: `character 2 of r`
 * of a list of numbers; 769 contents, FinderLib's `contents of fileIn`;
 * 497 and 505 the Core suite's count and make).  One we don't know stays
 * a number (decompiled as «symbol n», which compiles back to it). */
static as_obj *as10_symbol(uint32_t n)
{
    static const struct {
        uint16_t n;
        char code[5];
    } map[] = {
        { 17, "list" },  { 25, "long" },  { 65, "capp" },  { 73, "bool" },  { 81, "pcls" },  { 113, "TEXT" },
        { 121, "scpt" }, { 161, "obj " }, { 393, "cobj" }, { 401, "citm" }, { 409, "file" }, { 417, "alis" },
        { 425, "cins" }, { 433, "nmbr" }, { 713, "rtyp" }, { 729, "insh" }, { 737, "kocl" }, { 753, "pnam" },
        { 761, "leng" }, { 769, "pcnt" }, { 825, "errn" }, { 857, "rslt" }, { 865, "spac" }, { 873, "ret " },
        { 929, "rvse" }, { 1057, "ctxt" }, { 1065, "txdl" }, { 1081, "ascr" },
    };
    /* the Core suite's commands, called by their symbols: count, make */
    if (n == 497 || n == 505) {
        uint32_t id = n == 497 ? T("cnte") : T("crel");
        const as_term *t = as_terms_by_code(as_terms_builtin(), TKM(TK_EVENT), T("core"), id);
        as_obj *e = as_new(V_EVENT);
        e->ev[0] = T("core");
        e->ev[1] = id;
        for (int i = 0; t && i < 4; i++)
            e->ev[2 + i] = t->ev[i];
        return e;
    }
    if (n == 969 || n == 977) /* false, true */
        return as_bool(n == 977);
    if (n == 1097) /* no (saving no) */
        return as_const((uint64_t)T("savo") << 32 | T("no  "));
    if (n == 945) /* the key form name (Eudora's message named "": the
                   * same PGP script compiled by 1.1 has it so) */
        return as_const((uint64_t)T("kfrm") << 32 | T("name"));
    if (n == 985) /* me (path to me) */
        return as_const(T("me  "));
    if (n == 465 || n == 1017) { /* run and open, handlers' names */
        as_obj *e = as_new(V_EVENT);
        e->ev[0] = T("aevt");
        e->ev[1] = n == 465 ? T("oapp") : T("odoc");
        e->ev[2] = T("null");
        e->ev[3] = 0x8000;
        e->ev[4] = n == 465 ? 0x9000 : 0x1000;
        e->ev[5] = n == 465 ? T("****") : T("alis");
        return e;
    }
    for (size_t i = 0; i < sizeof map / sizeof map[0]; i++)
        if (map[i].n == n)
            return as_const(T(map[i].code));
    return as_const(n);
}

static as_obj *fas_load(fas *f, int num)
{
    if (f->bad)
        return as_null();
    if (f->reuse)
        f->reuse = false;
    else
        fas_header(f, &f->index, &f->ref, &f->size);
    if (f->ref != num) {
        /* As AppleScript does: the object is missing; this header is the next one's. */
        f->reuse = true;
        if (++f->mismatches > 200)
            fas_fail(f, "too many reference mismatches");
        return as_null();
    }
    if (++f->depth > 200) {
        fas_fail(f, "objects nested too deeply");
        return as_null();
    }
    int index = f->index;
    as_obj *v = fas_body(f, num, index, f->size);
    f->depth--;
    /* Objects are known by their reference from then on (a string the
     * source's statements and a handler's literals share; a list too:
     * `ignoring application responses` keeps its {application responses}
     * in both, and the handler's literals after it were lost), except the
     * kinds whose reference AppleScript doesn't use. */
    if (v && num > 0 && index != 7 && index != 10 && index != 11 && !fas_lookup(f, num))
        fas_register(f, num, v);
    return v ? v : as_null();
}

static as_obj *fas_find(fas *f, int num)
{
    if (num == 0)
        return as_null();
    as_obj *v = fas_lookup(f, num);
    return v ? v : fas_load(f, num);
}

/* Resolve n references read first, then loaded in order. */
static as_obj *fas_vector(fas *f, int btype, int n)
{
    int16_t *refs = bb_malloc((size_t)(n ? n : 1) * sizeof *refs, BB_BYTES);
    for (int i = 0; i < n; i++)
        refs[i] = (int16_t)fas_s16(f);
    as_obj *v = as_new(V_VECTOR);
    v->btype = (int16_t)btype;
    reserve(v, (uint32_t)n, false);
    for (int i = 0; i < n && !f->bad; i++)
        v->items[v->n++] = fas_find(f, refs[i]);
    bb_free(refs);
    return v;
}

/* An application named in a script (tell application "X"): its alias as
 * AppleScript keeps it, after a header of its own. */
static as_obj *fas_application(const uint8_t *d, size_t n)
{
    as_obj *app = as_new(V_APP);
    /* the data as it was, for writing it again */
    app->b = as_new(V_BYTES);
    set_bytes(app->b, d, n);
    if (n >= 94) {
        const uint8_t *alias = d + 94;
        size_t alen = n - 94;
        set_bytes(app, alias, alen);
        if (alen >= 130) {
            uint8_t nl = alias[50] > 63 ? 63 : alias[50];
            app->a = as_text(alias + 51, nl);
            app->code = (uint32_t)alias[126] << 24 | (uint32_t)alias[127] << 16 | (uint32_t)alias[128] << 8 | alias[129];
            app->i = (int32_t)((uint32_t)alias[122] << 24 | (uint32_t)alias[123] << 16 | (uint32_t)alias[124] << 8 | alias[125]);
        }
    }
    /* the header's own signature (after its FSSpec), where the alias
     * has none */
    if (n >= 86) {
        uint32_t sig = (uint32_t)d[82] << 24 | (uint32_t)d[83] << 16 | (uint32_t)d[84] << 8 | d[85];
        if (sig && (!app->code || app->code == 0x3F3F3F3F))
            app->code = sig;
        if (!app->a && d[18] && d[18] < 64)
            app->a = as_text(d + 19, d[18]);
    }
    if (!app->a)
        app->a = as_cstr("");
    return app;
}

static as_obj *fas_body(fas *f, int ref, int index, int size)
{
    switch (index) {
    case 1: /* a symbol */
        if (size == 4) /* AppleScript 1.0's: one of its own symbols, by number */
            return as10_symbol(fas_u32(f));
        if (size) {
            uint64_t hi = fas_u32(f);
            return as_const(hi << 32 | fas_u32(f));
        }
        /* nil: each its own (the compiler's literals share none) */
        return as_new(V_NULL);
    case 2: { /* a list, as a chain of pairs */
        as_obj *l = as_list(0);
        if (size != 2)
            return l;
        for (;;) {
            int a = fas_s16(f), b = fas_s16(f);
            as_list_push(l, fas_find(f, a));
            /* the rest: none (AppleScript 1.0 ends a list with nil), one read
             * already, or the next cell */
            if (f->bad || b == 0 || fas_lookup(f, b))
                break;
            int idx, r, sz;
            fas_header(f, &idx, &r, &sz);
            if (idx != 2)
                fas_body(f, r, idx, sz);
            if (sz != 2) {
                if (sz)
                    fas_fail(f, "bad list");
                break;
            }
        }
        return l;
    }
    case 3: /* a small integer, in the header */
        return as_int((int16_t)size);
    case 4:
    case 14: { /* a value block */
        int btype = (int)fas_u8(f);
        if (size == 0 && btype == 15) {
            as_obj *v = as_new(V_VECTOR);
            v->btype = 15;
            fas_register(f, ref, v);
            return v;
        }
        as_obj *v = fas_vector(f, btype, size);
        fas_register(f, ref, v);
        return v;
    }
    case 6: { /* a record, as a chain of bindings */
        as_obj *r = as_record();
        fas_register(f, ref, r);
        if (size == 0 || size == 1) /* the empty record */
            return r;
        if (size != 3) {
            fas_fail(f, "bad record");
            return r;
        }
        for (;;) {
            int a = fas_s16(f), b = fas_s16(f), c = fas_s16(f);
            as_obj *key = fas_find(f, a), *val = fas_find(f, b);
            reserve(r, r->n + 1, true);
            r->keys[r->n] = key;
            r->items[r->n++] = val;
            if (f->bad || fas_lookup(f, c))
                break;
            int idx, rr, sz;
            fas_header(f, &idx, &rr, &sz);
            if (idx != 6) {
                fas_body(f, rr, idx, sz);
                break;
            }
            if (sz != 3)
                break;
        }
        return r;
    }
    case 7: /* a long integer */
        if (size != 4) {
            fas_fail(f, "bad long integer");
            return NULL;
        }
        return as_number((int32_t)fas_u32(f));
    case 8: { /* a real */
        if (size != 8) {
            fas_fail(f, "bad real");
            return NULL;
        }
        uint64_t bits = (uint64_t)fas_u32(f) << 32;
        bits |= fas_u32(f);
        double d;
        memcpy(&d, &bits, sizeof d);
        return as_real(d);
    }
    case 9:
        return as_bool(size != 0);
    case 10: { /* a class, property, constant or event identifier */
        int kind = (int)fas_u8(f);
        if (kind == 11 && size == 8) {
            uint64_t hi = fas_u32(f), lo = fas_u32(f);
            /* true and false as a property's value: the boolean */
            if (hi == T("boov") && (lo == T("true") || lo == T("fals")))
                return as_bool(lo == T("true"));
            return as_const(hi << 32 | lo);
        }
        if ((kind == 10 || kind == 47) && size == 4) {
            uint32_t code = fas_u32(f);
            return kind == 10 && code == T("msng") ? as_missing() : as_const(code);
        }
        if (kind == 46 && size == 24) {
            as_obj *e = as_new(V_EVENT);
            for (int i = 0; i < 6; i++)
                e->ev[i] = fas_u32(f);
            return e;
        }
        fas_fail(f, "bad identifier");
        return NULL;
    }
    case 11: { /* a user identifier: the name folded, then as written */
        fas_u8(f);
        uint32_t al = fas_u16(f);
        const uint8_t *a = fas_bytes(f, al);
        uint32_t bl = fas_u16(f);
        const uint8_t *b = fas_bytes(f, bl);
        as_obj *id = as_new(V_IDENT);
        if (bl && b)
            set_bytes(id, b, bl);
        else if (a)
            set_bytes(id, a, al);
        else
            set_bytes(id, "", 0);
        return id;
    }
    case 12: { /* a string, with its style */
        uint32_t n = fas_u16(f);
        const uint8_t *s = fas_bytes(f, n);
        uint32_t sn = fas_u16(f);
        fas_bytes(f, sn);
        return s ? as_text(s, n) : NULL;
    }
    case 13: { /* a statement (the source's structure): read and dropped */
        fas_u8(f);
        fas_u16(f);
        fas_u16(f);
        fas_u16(f);
        /* a nothing of its own, so the compiler's literals tell it from nil */
        as_obj *st = as_new(V_NULL);
        st->btype = 13;
        fas_register(f, ref, st);
        fas_vector(f, 0, size);
        return st;
    }
    case 15: { /* a typed data block */
        int type = (int)fas_u8(f);
        const uint8_t *d = fas_bytes(f, (size_t)size);
        if (!d)
            return NULL;
        as_obj *v;
        if (type == 8)
            v = fas_application(d, (size_t)size);
        else if (type == 13 && size >= 8)
            v = as_desc((uint32_t)d[0] << 24 | (uint32_t)d[1] << 16 | (uint32_t)d[2] << 8 | d[3], d + 8,
                        (size_t)size - 8);
        else {
            v = as_new(V_BYTES);
            set_bytes(v, d, (size_t)size);
        }
        fas_register(f, ref, v);
        return v;
    }
    case 16: { /* a pointer block */
        as_obj *v = fas_vector(f, -1, size);
        fas_register(f, ref, v);
        return v;
    }
    case 17: { /* untyped data (bytecode) */
        const uint8_t *d = fas_bytes(f, (size_t)size);
        as_obj *v = as_new(V_BYTES);
        set_bytes(v, d ? d : (const uint8_t *)"", d ? (size_t)size : 0);
        return v;
    }
    case 18:
    case 19: { /* long data blocks */
        if (index == 18)
            fas_u8(f);
        uint32_t n = fas_u32(f);
        const uint8_t *d = fas_bytes(f, n);
        as_obj *v = as_new(V_BYTES);
        set_bytes(v, d ? d : (const uint8_t *)"", d ? n : 0);
        return v;
    }
    }
    fas_fail(f, "unknown object type");
    return NULL;
}

static as_obj *item_at(as_obj *v, uint32_t i)
{
    return v && (v->kind == V_VECTOR || v->kind == V_LIST) && i < v->n ? v->items[i] : NULL;
}

static as_obj *make_handler(as_obj *blk);
static as_obj *make_script(as_obj *root);

static bool is_handler_block(const as_obj *v)
{
    return v && v->kind == V_VECTOR && (v->btype == 16 || v->btype == 17) && v->n == 7;
}

/* An object specifier as a script keeps it (a property's value, a literal
 * the compiler made of a constant reference): block 21 is a property of
 * its container, 24 an element by name (text) or index, 25 an element by
 * a key form (its ID), 20 the reference itself.  The other forms' blocks
 * aren't in the corpus; they are taken to follow the MakeObjectAlias
 * instructions as those do (0x2C a property, block 21 ... 0x37 middle,
 * 32; MakeComp's 0x38 to 0x44 the tests, 33 to 45), each holding the
 * instruction's operands in the order they were pushed, as 21, 24 and 25
 * do.  NULL if it isn't one. */
static as_obj *ref_value(as_obj *v, int depth);

static as_obj *script_value(as_obj *v);

static as_obj *ref_part(as_obj *v, int depth)
{
    as_obj *r = ref_value(v, depth + 1);
    if (r)
        return r;
    if (v && v->kind == V_VECTOR && v->btype == 15 && v->n == 4)
        return make_script(v);
    /* a list as a container (every item of {1, 2}): a value block */
    if (v && v->kind == V_VECTOR && v->btype == 4 && v->n == 2 && v->items[0]->kind == V_INT)
        return script_value(v);
    return v;
}

static as_obj *ref_value(as_obj *v, int depth)
{
    if (!v || v->kind != V_VECTOR || depth > 64)
        return NULL;
    if (v->btype == 20 && v->n == 1)
        return ref_part(v->items[0], depth);
    as_obj *r = NULL;
    if (v->btype == 21 && v->n == 2 && v->items[1]->kind == V_CONST) {
        r = as_new(V_REF);
        r->btype = REF_PROPERTY;
        r->b = v->items[1];
    } else if (v->btype == 24 && v->n == 3 && v->items[1]->kind == V_CONST) {
        r = as_new(V_REF);
        r->btype = v->items[2]->kind == V_TEXT ? REF_NAME : REF_INDEX;
        r->b = v->items[1];
        r->c = v->items[2];
    } else if (v->btype == 25 && v->n == 4 && v->items[1]->kind == V_CONST) {
        uint64_t form = v->items[3]->kind == V_CONST ? v->items[3]->code : 0;
        r = as_new(V_REF);
        r->btype = form == ((uint64_t)T("kfrm") << 32 | T("name"))   ? REF_NAME
                   : form == ((uint64_t)T("kfrm") << 32 | T("indx")) ? REF_INDEX
                                                                      : REF_KEY;
        r->b = v->items[1];
        r->c = v->items[2];
    } else if ((v->btype == 22 || v->btype == 23 || v->btype == 28 || v->btype == 29 || v->btype == 32) && v->n == 2 &&
               v->items[1]->kind == V_CONST) {
        /* every, some, before, after, middle: the container and the class */
        r = as_new(V_REF);
        r->btype = v->btype == 22 ? REF_EVERY : v->btype == 23 ? REF_SOME : v->btype == 32 ? REF_MIDDLE : REF_RELATIVE;
        r->b = v->items[1];
        if (r->btype == REF_RELATIVE)
            r->c = as_const(v->btype == 28 ? T("prev") : T("next"));
    } else if ((v->btype == 30 || v->btype == 31) && v->n == 1) {
        r = as_new(V_REF);
        r->btype = v->btype == 30 ? REF_BEGINNING : REF_END;
    } else if (v->btype == 27 && v->n == 4 && v->items[1]->kind == V_CONST) {
        r = as_new(V_REF);
        r->btype = REF_RANGE;
        r->b = v->items[1];
        r->c = ref_part(v->items[2], depth);
        r->d = ref_part(v->items[3], depth);
    } else if (v->btype == 26 && v->n == 2) {
        r = as_new(V_REF);
        r->btype = REF_FILTER;
        r->c = ref_part(v->items[1], depth);
    } else if (v->btype >= 33 && v->btype <= 45 && (v->n == 2 || (v->btype == 0x43 - 0x2C + 21 && v->n == 1))) {
        /* a filter's test term: its instruction, its sides */
        as_obj *t = as_new(V_REF);
        t->i = v->btype - 21 + 0x2C;
        t->btype = t->i == 0x41 || t->i == 0x42 || t->i == 0x43 ? REF_LOGICAL : REF_COMPARE;
        t->a = ref_part(v->items[0], depth);
        t->b = v->n > 1 ? ref_part(v->items[1], depth) : NULL;
        return t;
    }
    if (r) {
        as_obj *c = v->items[0];
        r->a = c->kind == V_NULL ? NULL : ref_part(c, depth);
    }
    return r;
}

/* A value as a script keeps it: lists (a property's {}) are value blocks
 * of type 4 holding the count and a vector of the items; a script object
 * (block 15) and a handler (16, 17) are themselves; so are references. */
static as_obj *script_value(as_obj *v)
{
    if (v && v->kind == V_VECTOR && v->btype == 4 && v->n == 2 && v->items[0]->kind == V_INT) {
        as_obj *items = v->items[1];
        int32_t n = v->items[0]->i;
        as_obj *l = as_list(0);
        for (int32_t i = 0; items && (items->kind == V_VECTOR || items->kind == V_LIST) && i < n && (uint32_t)i < items->n; i++)
            as_list_push(l, script_value(items->items[i]));
        return l;
    }
    if (v && v->kind == V_VECTOR && v->btype == 15 && v->n == 4) {
        as_obj *s = make_script(v);
        return s ? s : v;
    }
    if (is_handler_block(v)) {
        as_obj *h = make_handler(v);
        return h ? h : v;
    }
    as_obj *r = ref_value(v, 0);
    if (r)
        return r;
    if (v && (v->kind == V_LIST || v->kind == V_RECORD))
        for (uint32_t i = 0; i < v->n; i++)
            v->items[i] = script_value(v->items[i]);
    return v;
}

/* A handler's value block: name, statement, parameters, labelled
 * parameters, local names, literals, bytecode.  Its literals hold the
 * handlers that make the script objects it defines (block 17's). */
static as_obj *make_handler(as_obj *blk)
{
    as_obj *name = item_at(blk, 0), *args = item_at(blk, 2), *labelled = item_at(blk, 3), *locals = item_at(blk, 4);
    as_obj *lits = item_at(blk, 5), *code = item_at(blk, 6);
    if (!name || !lits || !code || code->kind != V_BYTES || (lits->kind != V_VECTOR && lits->kind != V_LIST))
        return NULL;
    /* Made once: a handler shared between places is the same value. */
    if (blk->a && blk->a->kind == V_HANDLER)
        return blk->a;
    as_obj *h = as_new(V_HANDLER);
    blk->a = h;
    h->a = name;
    h->c = lits;
    h->d = code;
    for (uint32_t k = 0; k < lits->n; k++)
        lits->items[k] = script_value(lits->items[k]);
    if (args && args->kind == V_IDENT) {
        h->i = 2; /* an event handler's direct parameter */
        h->b = as_list(1);
        as_list_push(h->b, args);
    } else if (args && args->kind == V_VECTOR && args->n >= 2) {
        h->i = 1;
        as_obj *names = args->items[1];
        h->b = as_list(0);
        for (uint32_t k = 0; names && k < names->n; k++)
            as_list_push(h->b, names->items[k]);
    } else if (args && args->kind == V_LIST) {
        /* positional parameters as a list of names (AppleScript 1.0), or none */
        h->i = 1;
        h->b = as_list(0);
        for (uint32_t k = 0; k < args->n; k++)
            if (args->items[k]->kind == V_IDENT)
                as_list_push(h->b, args->items[k]);
    }
    /* labelled parameters: their keys (prepositions, an event's
     * parameters, `given` labels) and the names they take */
    if (labelled && labelled->kind == V_RECORD && labelled->n)
        h->e = labelled;
    uint32_t nl = locals && (locals->kind == V_VECTOR || locals->kind == V_LIST) ? locals->n : 0;
    h->items = bb_calloc(nl ? nl : 1, sizeof *h->items, BB_TAG(as_obj *));
    for (uint32_t k = 0; k < nl; k++)
        h->items[k] = locals->items[k];
    h->n = nl;
    return h;
}

/* The script objects a script holds that were defined in it (a `script`
 * block's) are its own: it is their parent. */
static void adopt(as_obj *owner, as_obj *v, int depth)
{
    if (!v || depth > 8)
        return;
    if (v->kind == V_SCRIPT && v != owner && !v->e && !v->i)
        v->e = owner;
    else if (v->kind == V_LIST)
        for (uint32_t i = 0; i < v->n; i++)
            adopt(owner, v->items[i], depth + 1);
}

/* A script object (block type 15): its name, its statement, its parent
 * (an empty script object for AppleScript's, a script of its own; none
 * for the script it is in) and its property vector: something, the
 * names, then each one's value. */
static as_obj *make_script(as_obj *root)
{
    if (!root || root->kind != V_VECTOR)
        return NULL;
    if (root->a && root->a->kind == V_SCRIPT)
        return root->a;
    as_obj *props = NULL;
    for (uint32_t i = root->n; i-- > 0 && !props;) {
        as_obj *p = root->items[i];
        if (p && p->kind == V_VECTOR && p->n >= 2 && p->items[1] && p->items[1]->kind == V_VECTOR)
            props = p;
    }
    if (!props)
        return NULL;
    as_obj *s = as_new(V_SCRIPT);
    root->a = s;
    as_obj *names = props->items[1];
    s->a = names;
    s->b = as_list(names->n);
    s->c = as_record();
    as_obj *name = item_at(root, 0), *parent = item_at(root, 2);
    if (name && name->kind == V_IDENT)
        s->nm = name;
    s->i = parent && parent->kind == V_VECTOR && parent->btype == 15 && parent->n == 0;
    for (uint32_t i = 0; i < names->n; i++) {
        as_obj *v = i + 2 < props->n ? props->items[i + 2] : as_undef();
        v = script_value(v);
        as_list_push(s->b, v ? v : as_undef());
    }
    for (uint32_t i = 0; i < s->b->n; i++)
        adopt(s, s->b->items[i], 0);
    return s;
}

as_obj *as_fasload(const uint8_t *data, size_t len, char *err, size_t errlen)
{
    fas f = { .p = data, .len = len };
    if (len >= 2 && data[0] == '#' && data[1] == '!')
        while (f.pos < len && data[f.pos++] != '\n')
            ;
    const uint8_t *magic = fas_bytes(&f, 8);
    if (!magic || memcmp(magic, "FasdUAS ", 8) != 0) {
        snprintf(err, errlen, "not a compiled script");
        return NULL;
    }
    const uint8_t *version = fas_bytes(&f, 4);
    if (version && memcmp(version, "1.10", 4) >= 0)
        version = fas_bytes(&f, 4);
    if (!version || memcmp(version, "0.97", 4) <= 0 || memcmp(version, "1.11", 4) >= 0) {
        snprintf(err, errlen, "a compiled script of a version we don't read");
        return NULL;
    }
    as_obj *root = fas_load(&f, 0);
    bb_free(f.table);
    if (f.bad) {
        snprintf(err, errlen, "%s", f.why);
        return NULL;
    }
    /* A script that is a run handler alone: a script object with it. */
    if (is_handler_block(root)) {
        as_obj *h = make_handler(root);
        if (h && h->a->kind == V_EVENT) {
            as_obj *s = as_new(V_SCRIPT);
            s->a = as_new(V_VECTOR);
            s->a->btype = -1;
            as_list_push(s->a, h->a);
            s->b = as_list(1);
            as_list_push(s->b, h);
            s->c = as_record();
            s->i = 1;
            return s;
        }
    }
    /* A value stored on its own (OSAStore of a result): the value. */
    if ((root->kind != V_VECTOR && root->kind != V_NULL) || (root->kind == V_VECTOR && root->btype != 15))
        return script_value(root);
    as_obj *s = make_script(root);
    if (!s)
        snprintf(err, errlen, "no script object");
    else
        s->i = 1; /* a script of its own */
    return s;
}

/* ---------------------------------------------------------------------- */
/* Text and numbers */

static bool is_number(const as_obj *v) { return v->kind == V_INT || v->kind == V_REAL; }
static double num_of(const as_obj *v) { return v->kind == V_INT ? v->i : v->r; }

/* Reals as AppleScript writes them: "2.5", and E notation from 10000 up
 * and below 0.0001 ("1.0E+4"). */
static void format_real(double r, char *out, size_t cap)
{
    double a = fabs(r);
    if (r == 0) {
        snprintf(out, cap, "0.0");
        return;
    }
    if (a >= 1e-4 && a < 1e4) {
        snprintf(out, cap, "%.12g", r);
        if (!strpbrk(out, ".en"))
            strncat(out, ".0", cap - strlen(out) - 1);
        return;
    }
    int e = (int)floor(log10(a));
    double m = r / pow(10, e);
    if (fabs(m) >= 10 - 5e-12) {
        m /= 10;
        e++;
    }
    char ms[32];
    snprintf(ms, sizeof ms, "%.12g", m);
    if (!strchr(ms, '.'))
        strcat(ms, ".0");
    snprintf(out, cap, "%sE%s%d", ms, e >= 0 ? "+" : "-", abs(e));
}

static bool parse_number(const uint8_t *s, uint32_t n, double *out, bool *is_int)
{
    char buf[64];
    uint32_t a = 0, b = n;
    while (a < b && isspace(s[a]))
        a++;
    while (b > a && isspace(s[b - 1]))
        b--;
    if (a == b || b - a >= sizeof buf)
        return false;
    memcpy(buf, s + a, b - a);
    buf[b - a] = 0;
    char *end;
    double d = strtod(buf, &end);
    if (*end || isnan(d) || isinf(d) || !strpbrk(buf, "0123456789"))
        return false;
    *out = d;
    *is_int = !strpbrk(buf, ".eE") && d == floor(d) && fabs(d) <= AS_INT_MAX;
    return true;
}

bool as_to_number(as_obj *v, double *out, bool *is_int)
{
    if (!v)
        return false;
    switch (v->kind) {
    case V_INT:
        *out = v->i;
        *is_int = true;
        return true;
    case V_REAL:
        *out = v->r;
        *is_int = false;
        return true;
    case V_TEXT:
        return parse_number(v->bytes, v->n, out, is_int);
    case V_LIST:
        return v->n == 1 && as_to_number(v->items[0], out, is_int);
    default:
        return false;
    }
}

bool as_truth(as_obj *v, bool *out)
{
    if (!v)
        return false;
    if (v->kind == V_BOOL) {
        *out = v->i != 0;
        return true;
    }
    if (v->kind == V_TEXT) {
        if (v->n == 4 && !strncasecmp((const char *)v->bytes, "true", 4)) {
            *out = true;
            return true;
        }
        if (v->n == 5 && !strncasecmp((const char *)v->bytes, "false", 5)) {
            *out = false;
            return true;
        }
    }
    if (v->kind == V_LIST && v->n == 1)
        return as_truth(v->items[0], out);
    return false;
}

as_obj *as_delimiters(void)
{
    if (!delimiters) {
        delimiters = as_list(1);
        as_list_push(delimiters, as_cstr(""));
    }
    return delimiters;
}

static bool text_into(as_obj *t, as_obj *v);

static bool text_into(as_obj *t, as_obj *v)
{
    char buf[64];
    switch (v->kind) {
    case V_TEXT:
        as_text_append(t, v->bytes, v->n);
        return true;
    case V_INT:
        snprintf(buf, sizeof buf, "%d", v->i);
        as_text_append(t, buf, strlen(buf));
        return true;
    case V_REAL:
        format_real(v->r, buf, sizeof buf);
        as_text_append(t, buf, strlen(buf));
        return true;
    case V_BOOL:
        as_text_append(t, v->i ? "true" : "false", v->i ? 4 : 5);
        return true;
    case V_LIST: {
        as_obj *d = as_delimiters();
        as_obj *delim = d->n && d->items[0]->kind == V_TEXT ? d->items[0] : NULL;
        for (uint32_t i = 0; i < v->n; i++) {
            if (i && delim)
                as_text_append(t, delim->bytes, delim->n);
            if (!text_into(t, v->items[i]))
                return false;
        }
        return true;
    }
    case V_CONST: {
        const char *n = v->code >> 32 ? NULL : as_code_name((uint32_t)v->code);
        if (!n)
            return false;
        as_text_append(t, n, strlen(n));
        return true;
    }
    case V_DATE: {
        char s[128];
        as_show(v, s, sizeof s);
        /* without the word "date" and its quotes */
        size_t l = strlen(s);
        if (l > 7)
            as_text_append(t, s + 6, l - 7);
        return true;
    }
    case V_DESC:
        if (v->code == T("TEXT") || v->code == T("ctxt") || v->code == T("itxt")) {
            as_text_append(t, v->bytes, v->n);
            return true;
        }
        if (v->code == T("alis") || v->code == T("fss ")) {
            as_obj *p = as_file_path(v);
            if (!p)
                return false;
            as_text_append(t, p->bytes, p->n);
            return true;
        }
        return false;
    default:
        return false;
    }
}

static as_obj *cant_make(as_obj *v, uint32_t type)
{
    char shown[256], tn[8];
    as_show(v, shown, sizeof shown);
    const char *name = as_code_name(type);
    if (!name) {
        code_chars(type, tn);
        name = tn;
    }
    return as_raise(asErrCantCoerce, v, "Can't make %s into a %s.", shown, name);
}

as_obj *as_to_text(as_obj *v)
{
    if (v && v->kind == V_TEXT)
        return v;
    as_obj *t = as_text("", 0);
    if (!v || !text_into(t, v))
        return cant_make(v ? v : as_undef(), T("TEXT"));
    return t;
}

/* ---------------------------------------------------------------------- */
/* Display (OSADisplay and messages) */

typedef struct {
    char *p;
    size_t n, cap;
} sbuf;

static void sb_put(sbuf *b, const char *s, size_t n)
{
    for (size_t i = 0; i < n && b->n + 1 < b->cap; i++)
        b->p[b->n++] = s[i];
    b->p[b->n] = 0;
}

static void sb_str(sbuf *b, const char *s) { sb_put(b, s, strlen(s)); }

static void show_code(sbuf *b, uint64_t code, bool constant)
{
    const char *n = code >> 32 ? NULL : as_code_name((uint32_t)code);
    if (n && !constant) {
        sb_str(b, n);
        return;
    }
    char c[16];
    if (code >> 32) {
        code_chars((uint32_t)(code >> 32), c);
        code_chars((uint32_t)code, c + 4);
        sb_str(b, "\xC7" "constant ");
    } else {
        code_chars((uint32_t)code, c);
        sb_str(b, "\xC7" "class ");
    }
    sb_str(b, c);
    sb_str(b, "\xC8");
}

static void show_into(sbuf *b, as_obj *v, int depth)
{
    char buf[64];
    if (!v) {
        sb_str(b, "missing value");
        return;
    }
    if (depth > 8) {
        sb_str(b, "...");
        return;
    }
    switch (v->kind) {
    case V_UNDEF:
    case V_NULL:
        sb_str(b, v->kind == V_NULL ? "null" : "");
        return;
    case V_MISSING:
        sb_str(b, "missing value");
        return;
    case V_BOOL:
        sb_str(b, v->i ? "true" : "false");
        return;
    case V_INT:
        snprintf(buf, sizeof buf, "%d", v->i);
        sb_str(b, buf);
        return;
    case V_REAL:
        format_real(v->r, buf, sizeof buf);
        sb_str(b, buf);
        return;
    case V_TEXT:
        sb_str(b, "\"");
        for (uint32_t i = 0; i < v->n; i++) {
            if (v->bytes[i] == '"' || v->bytes[i] == '\\')
                sb_str(b, "\\");
            sb_put(b, (const char *)v->bytes + i, 1);
        }
        sb_str(b, "\"");
        return;
    case V_IDENT:
        sb_put(b, (const char *)v->bytes, v->n);
        return;
    case V_LIST:
        sb_str(b, "{");
        for (uint32_t i = 0; i < v->n; i++) {
            if (i)
                sb_str(b, ", ");
            show_into(b, v->items[i], depth + 1);
        }
        sb_str(b, "}");
        return;
    case V_RECORD:
        sb_str(b, "{");
        for (uint32_t i = 0; i < v->n; i++) {
            if (i)
                sb_str(b, ", ");
            if (v->keys[i]->kind == V_CONST)
                show_code(b, v->keys[i]->code, false);
            else
                show_into(b, v->keys[i], depth + 1);
            sb_str(b, ":");
            show_into(b, v->items[i], depth + 1);
        }
        sb_str(b, "}");
        return;
    case V_CONST:
        show_code(b, v->code, (v->code >> 32) != 0);
        return;
    case V_APP:
        sb_str(b, "application \"");
        if (v->a)
            sb_put(b, (const char *)v->a->bytes, v->a->n);
        sb_str(b, "\"");
        return;
    case V_SCRIPT:
        sb_str(b, "\xC7script");
        if (v->nm) {
            sb_str(b, " ");
            sb_put(b, (const char *)v->nm->bytes, v->nm->n);
        }
        sb_str(b, "\xC8");
        return;
    case V_HANDLER:
        sb_str(b, "\xC7handler ");
        if (v->a && v->a->kind == V_IDENT)
            sb_put(b, (const char *)v->a->bytes, v->a->n);
        sb_str(b, "\xC8");
        return;
    case V_DATE: {
        time_t t = (time_t)(v->r - 2082844800.0);
        struct tm tm;
        gmtime_r(&t, &tm);
        static const char *days[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
        static const char *months[] = { "January", "February", "March", "April", "May", "June", "July",
                                        "August", "September", "October", "November", "December" };
        char s[96];
        snprintf(s, sizeof s, "date \"%s, %s %d, %d %d:%02d:%02d %s\"", days[tm.tm_wday], months[tm.tm_mon], tm.tm_mday,
                 tm.tm_year + 1900, tm.tm_hour % 12 ? tm.tm_hour % 12 : 12, tm.tm_min, tm.tm_sec,
                 tm.tm_hour < 12 ? "AM" : "PM");
        sb_str(b, s);
        return;
    }
    case V_REF: {
        static const char *forms[] = { "", "every ", "some ", "", "", "", "", "", "", "beginning", "end", "middle " };
        if (v->btype == REF_FILTER) { /* every file of x whose t */
            show_into(b, v->a, depth + 1);
            sb_str(b, " whose ");
            show_into(b, v->c, depth + 1);
            return;
        }
        if (v->btype == REF_COMPARE) {
            static const char *const ops[] = { "=", "\xAD", ">", "\xB3", "<", "\xB2", "starts with", "ends with",
                                               "contains", "", "", "", "is in" };
            show_into(b, v->a, depth + 1);
            sb_str(b, " ");
            sb_str(b, v->i >= 0x38 && v->i <= 0x44 ? ops[v->i - 0x38] : "?");
            sb_str(b, " ");
            show_into(b, v->b, depth + 1);
            return;
        }
        if (v->btype == REF_LOGICAL) {
            sb_str(b, v->i == 0x43 ? "not (" : "(");
            show_into(b, v->a, depth + 1);
            if (v->i != 0x43) {
                sb_str(b, v->i == 0x41 ? ") and (" : ") or (");
                show_into(b, v->b, depth + 1);
            }
            sb_str(b, ")");
            return;
        }
        if (v->btype == REF_RELATIVE && !(v->b && v->b->kind == V_CONST && v->b->code == T("insl"))) {
            /* file after file 1 of x */
            if (v->b && v->b->kind == V_CONST)
                show_code(b, v->b->code, false);
            sb_str(b, v->c && v->c->kind == V_CONST && v->c->code == T("prev") ? " before " : " after ");
            show_into(b, v->a, depth + 1);
            return;
        }
        if (v->btype == REF_PROPERTY) {
            if (v->b && v->b->kind == V_CONST)
                show_code(b, v->b->code, false);
            else
                show_into(b, v->b, depth + 1);
        } else if (v->btype == REF_BEGINNING || v->btype == REF_END) {
            sb_str(b, forms[v->btype]);
        } else {
            if (v->btype < (int)(sizeof forms / sizeof forms[0]))
                sb_str(b, forms[v->btype]);
            if (v->b && v->b->kind == V_CONST)
                show_code(b, v->b->code, false);
            if (v->btype == REF_INDEX || v->btype == REF_NAME || v->btype == REF_KEY) {
                sb_str(b, v->btype == REF_KEY ? " id " : " ");
                show_into(b, v->c, depth + 1);
            } else if (v->btype == REF_RANGE) {
                sb_str(b, " ");
                show_into(b, v->c, depth + 1);
                sb_str(b, " thru ");
                show_into(b, v->d, depth + 1);
            }
        }
        if (v->a && v->a->kind != V_SCRIPT) {
            sb_str(b, " of ");
            show_into(b, v->a, depth + 1);
        }
        return;
    }
    case V_VECTOR:
        if (as_is_examined(v)) { /* a filter's examined object */
            sb_str(b, "it");
            return;
        }
        sb_str(b, "\xC7" "data\xC8");
        return;
    case V_DESC: {
        char c[8];
        if (v->code == T("alis") || v->code == T("fss ")) {
            as_obj *p = as_file_path(v);
            if (p) {
                sb_str(b, v->code == T("alis") ? "alias \"" : "file \"");
                sb_put(b, (const char *)p->bytes, p->n);
                sb_str(b, "\"");
                return;
            }
        }
        code_chars((uint32_t)v->code, c);
        sb_str(b, "\xC7" "data ");
        sb_str(b, c);
        sb_str(b, "\xC8");
        return;
    }
    case V_EVENT: {
        char c[16];
        code_chars(v->ev[0], c);
        code_chars(v->ev[1], c + 4);
        sb_str(b, "\xC7" "event ");
        sb_str(b, c);
        sb_str(b, "\xC8");
        return;
    }
    default:
        sb_str(b, "\xC7" "data\xC8");
        return;
    }
}

void as_show(as_obj *v, char *out, size_t cap)
{
    sbuf b = { out, 0, cap };
    if (cap)
        out[0] = 0;
    show_into(&b, v, 0);
    /* Long values are cut short in messages, as AppleScript's are. */
    if (b.n + 1 >= cap && cap > 4)
        memcpy(out + cap - 4, "...", 4);
}

/* ---------------------------------------------------------------------- */
/* Coercions */

static uint32_t class_of(as_obj *v)
{
    switch (v->kind) {
    case V_INT: return T("long");
    case V_REAL: return T("doub");
    case V_TEXT: return T("TEXT");
    case V_LIST: return T("list");
    case V_RECORD: return T("reco");
    case V_BOOL: return T("bool");
    case V_CONST: return T("type");
    case V_SCRIPT: return T("scpt");
    case V_HANDLER: return T("hand");
    case V_APP: return T("capp");
    case V_DATE: return T("ldt ");
    case V_DESC: return (uint32_t)v->code;
    case V_MISSING: return T("msng");
    default: return T("null");
    }
}

as_obj *as_coerce(as_obj *v, uint32_t type)
{
    v = as_deref(v);
    if (!v)
        return NULL;
    double d;
    bool is_int, b;
    switch (type) {
    case 0x54455854: /* 'TEXT' */
    case 0x63747874: /* 'ctxt' */
    case 0x69747874: /* 'itxt' */
    case 0x75747874: /* 'utxt' */
        return as_to_text(v);
    case 0x6C6F6E67: /* 'long' */
    case 0x73686F72: /* 'shor' */
        if (!as_to_number(v, &d, &is_int))
            return cant_make(v, T("long"));
        /* Reals round to the nearest integer, halves away from zero. */
        d = d < 0 ? -floor(-d + 0.5) : floor(d + 0.5);
        if (fabs(d) > 2147483647.0)
            return cant_make(v, T("long"));
        return as_int((int32_t)d);
    case 0x6E6D6272: /* 'nmbr' */
        if (!as_to_number(v, &d, &is_int))
            return cant_make(v, type);
        return is_int ? as_int((int32_t)d) : as_real(d);
    case 0x646F7562: /* 'doub' */
    case 0x73696E67: /* 'sing' */
    case 0x6C64626C: /* 'ldbl' */
        if (!as_to_number(v, &d, &is_int))
            return cant_make(v, T("doub"));
        return as_real(d);
    case 0x626F6F6C: /* 'bool' */
        if (!as_truth(v, &b))
            return cant_make(v, type);
        return as_bool(b);
    case 0x6C697374: /* 'list' */
        if (v->kind == V_LIST)
            return v;
        if (v->kind == V_RECORD) {
            as_obj *l = as_list(v->n);
            for (uint32_t i = 0; i < v->n; i++)
                as_list_push(l, v->items[i]);
            return l;
        }
        {
            as_obj *l = as_list(1);
            as_list_push(l, v);
            return l;
        }
    case 0x7265636F: /* 'reco' */
        if (v->kind == V_RECORD)
            return v;
        return cant_make(v, type);
    case 0x2A2A2A2A: /* '****' */
    case 0x636F626A: /* 'cobj' */
        return v;
    case 0x74797065: /* 'type' */
        if (v->kind == V_CONST)
            return v;
        return cant_make(v, type);
    case 0x616C6973: /* 'alis' */
    case 0x66696C65: /* 'file' */
    case 0x66737320: /* 'fss ' */
        /* a path as a file, an alias as a file specification and back */
        if (v->kind == V_TEXT)
            return as_file_value(type, v);
        if (v->kind == V_DESC && (v->code == T("alis") || v->code == T("fss "))) {
            if ((type == T("alis")) == (v->code == T("alis")))
                return v;
            as_obj *p = as_file_path(v);
            return p ? as_file_value(type, p) : cant_make(v, type);
        }
        return cant_make(v, type);
    case 0x73637074: /* 'scpt' */
        if (v->kind == V_SCRIPT)
            return v;
        return cant_make(v, type);
    }
    if (v->kind == V_LIST && v->n == 1)
        return as_coerce(v->items[0], type);
    if (class_of(v) == type)
        return v;
    return cant_make(v, type);
}

/* ---------------------------------------------------------------------- */
/* Comparison and arithmetic */

static bool considering_case(void);

static int text_cmp(const as_obj *a, const as_obj *b, bool cs)
{
    uint32_t n = a->n < b->n ? a->n : b->n;
    for (uint32_t i = 0; i < n; i++) {
        int x = a->bytes[i], y = b->bytes[i];
        if (!cs && x < 128 && y < 128) {
            x = tolower(x);
            y = tolower(y);
        }
        if (x != y)
            return x - y;
    }
    return (int)a->n - (int)b->n;
}

static bool equal_cs(as_obj *a, as_obj *b, bool cs)
{
    if (a == b)
        return true;
    if (is_number(a) && is_number(b))
        return num_of(a) == num_of(b);
    if (a->kind != b->kind) {
        /* A text and a one-item list of it, as AppleScript compares them. */
        if (a->kind == V_LIST && a->n == 1)
            return equal_cs(a->items[0], b, cs);
        if (b->kind == V_LIST && b->n == 1)
            return equal_cs(a, b->items[0], cs);
        return false;
    }
    switch (a->kind) {
    case V_TEXT:
        return text_cmp(a, b, cs) == 0;
    case V_IDENT:
        return ident_eq(a, b);
    case V_BOOL:
        return a->i == b->i;
    case V_CONST:
        return a->code == b->code;
    case V_DATE:
        return a->r == b->r;
    case V_LIST:
        if (a->n != b->n)
            return false;
        for (uint32_t i = 0; i < a->n; i++)
            if (!equal_cs(a->items[i], b->items[i], cs))
                return false;
        return true;
    case V_RECORD:
        if (a->n != b->n)
            return false;
        for (uint32_t i = 0; i < a->n; i++) {
            as_obj *o = as_record_get(b, a->keys[i]);
            if (!o || !equal_cs(a->items[i], o, cs))
                return false;
        }
        return true;
    case V_APP:
        return a->code == b->code;
    case V_UNDEF:
    case V_NULL:
    case V_MISSING:
        return true;
    case V_DESC:
        return a->code == b->code && a->n == b->n && !memcmp(a->bytes, b->bytes, a->n);
    default:
        return false;
    }
}

bool as_equal(as_obj *a, as_obj *b) { return equal_cs(a, b, considering_case()); }

/* a < b and the like: the right operand made into the left's class. */
static bool compare(as_obj *a, as_obj *b, int *out)
{
    double x, y;
    bool ix;
    if (is_number(a)) {
        if (!as_to_number(b, &y, &ix)) {
            cant_make(b, T("nmbr"));
            return false;
        }
        x = num_of(a);
        *out = x < y ? -1 : x > y;
        return true;
    }
    if (a->kind == V_TEXT) {
        as_obj *t = as_to_text(b);
        if (!t)
            return false;
        int c = text_cmp(a, t, considering_case());
        *out = c < 0 ? -1 : c > 0;
        return true;
    }
    if (a->kind == V_DATE && b->kind == V_DATE) {
        *out = a->r < b->r ? -1 : a->r > b->r;
        return true;
    }
    if (a->kind == V_LIST && a->n == 1)
        return compare(a->items[0], b, out);
    char sa[128], sb[128];
    as_show(a, sa, sizeof sa);
    as_show(b, sb, sizeof sb);
    as_raise(asErrCantCoerce, a, "Can't compare %s to %s.", sa, sb);
    return false;
}

static bool text_find(const as_obj *hay, const as_obj *needle, bool cs, uint32_t *at)
{
    if (needle->n == 0) {
        *at = 0;
        return true;
    }
    for (uint32_t i = 0; i + needle->n <= hay->n; i++) {
        uint32_t k = 0;
        for (; k < needle->n; k++) {
            int x = hay->bytes[i + k], y = needle->bytes[k];
            if (!cs && x < 128 && y < 128) {
                x = tolower(x);
                y = tolower(y);
            }
            if (x != y)
                break;
        }
        if (k == needle->n) {
            *at = i;
            return true;
        }
    }
    return false;
}

/* contains, starts with, ends with (op 0, 1, 2) */
static as_obj *containment(as_obj *a, as_obj *b, int op)
{
    bool cs = considering_case();
    if (a->kind == V_TEXT) {
        as_obj *t = as_to_text(b);
        if (!t)
            return NULL;
        if (t->n > a->n)
            return as_bool(false);
        if (op == 1)
            return as_bool(text_cmp(&(as_obj){ .bytes = a->bytes, .n = t->n }, t, cs) == 0);
        if (op == 2)
            return as_bool(text_cmp(&(as_obj){ .bytes = a->bytes + a->n - t->n, .n = t->n }, t, cs) == 0);
        uint32_t at;
        return as_bool(text_find(a, t, cs, &at));
    }
    if (a->kind == V_LIST) {
        as_obj *l = b->kind == V_LIST ? b : NULL;
        uint32_t m = l ? l->n : 1;
        if (m > a->n)
            return as_bool(false);
        if (m == 0)
            return as_bool(true);
        uint32_t from = op == 2 ? a->n - m : 0, to = op == 0 ? a->n - m : from;
        for (uint32_t i = from; i <= to; i++) {
            uint32_t k = 0;
            for (; k < m; k++)
                if (!equal_cs(a->items[i + k], l ? l->items[k] : b, cs))
                    break;
            if (k == m)
                return as_bool(true);
        }
        return as_bool(false);
    }
    if (a->kind == V_RECORD && b->kind == V_RECORD && op == 0) {
        for (uint32_t i = 0; i < b->n; i++) {
            as_obj *v = as_record_get(a, b->keys[i]);
            if (!v || !equal_cs(v, b->items[i], cs))
                return as_bool(false);
        }
        return as_bool(true);
    }
    if (op == 0) {
        as_obj *l = as_list(1);
        as_list_push(l, a);
        return containment(l, b, op);
    }
    char sa[128];
    as_show(a, sa, sizeof sa);
    return as_raise(asErrCantCoerce, a, "Can't make %s into a list.", sa);
}

static as_obj *arith(int op, as_obj *a, as_obj *b)
{
    double x, y;
    bool ix, iy;
    if (a->kind == V_DATE || b->kind == V_DATE) {
        /* date + seconds, date - date */
        if (a->kind == V_DATE && b->kind == V_DATE && op == 1)
            return as_number(a->r - b->r);
        as_obj *d = a->kind == V_DATE ? a : b, *n = a->kind == V_DATE ? b : a;
        if (!as_to_number(n, &y, &iy) || (op != 0 && op != 1) || (op == 1 && d != a))
            return as_raise(asErrCantCoerce, n, "Can't add a date and that.");
        as_obj *r = as_new(V_DATE);
        r->r = op == 0 ? d->r + y : d->r - y;
        return r;
    }
    if (!as_to_number(a, &x, &ix))
        return cant_make(a, T("nmbr"));
    if (!as_to_number(b, &y, &iy))
        return cant_make(b, T("nmbr"));
    bool ints = ix && iy;
    double r;
    switch (op) {
    case 0: r = x + y; break;
    case 1: r = x - y; break;
    case 2: r = x * y; break;
    case 3:
        if (y == 0)
            return as_raise(asErrDivideByZero, a, "Can't divide %g by zero.", x);
        return as_real(x / y);
    case 4: /* div */
        if (y == 0)
            return as_raise(asErrDivideByZero, a, "Can't divide %g by zero.", x);
        r = trunc(x / y);
        return ints ? as_number(r) : as_number(r);
    case 5: /* mod */
        if (y == 0)
            return as_raise(asErrDivideByZero, a, "Can't divide %g by zero.", x);
        r = fmod(x, y);
        return ints ? as_number(r) : as_real(r);
    case 6:
        return as_real(pow(x, y));
    default:
        return as_raise(asErrUnsupported, NULL, NULL);
    }
    return ints && fabs(r) <= AS_INT_MAX ? as_int((int32_t)r) : as_real(r);
}

static as_obj *concat(as_obj *a, as_obj *b)
{
    if (a->kind == V_TEXT) {
        as_obj *t = as_to_text(b);
        if (!t)
            return NULL;
        as_obj *r = as_text(a->bytes, a->n);
        as_text_append(r, t->bytes, t->n);
        return r;
    }
    if (a->kind == V_RECORD && b->kind == V_RECORD) {
        as_obj *r = as_record();
        for (uint32_t i = 0; i < a->n; i++)
            as_record_set(r, a->keys[i], a->items[i]);
        for (uint32_t i = 0; i < b->n; i++)
            if (!as_record_get(r, b->keys[i]))
                as_record_set(r, b->keys[i], b->items[i]);
        return r;
    }
    as_obj *l = as_list(0);
    if (a->kind == V_LIST)
        for (uint32_t i = 0; i < a->n; i++)
            as_list_push(l, a->items[i]);
    else
        as_list_push(l, a);
    if (b->kind == V_LIST)
        for (uint32_t i = 0; i < b->n; i++)
            as_list_push(l, b->items[i]);
    else if (b->kind == V_RECORD)
        for (uint32_t i = 0; i < b->n; i++)
            as_list_push(l, b->items[i]);
    else
        as_list_push(l, b);
    return l;
}

/* ---------------------------------------------------------------------- */
/* Object specifiers on values of the script's own */

static bool word_char(uint8_t c) { return isalnum(c) || c >= 0x80; }

/* The elements of a text of a class: characters, words, paragraphs, text
 * items; each one's start and length. */
static uint32_t text_elements(as_obj *t, uint32_t cls, uint32_t **starts, uint32_t **lens)
{
    uint32_t n = 0, cap = 16;
    *starts = bb_malloc(cap * sizeof **starts, BB_BYTES);
    *lens = bb_malloc(cap * sizeof **lens, BB_BYTES);
#define ADD(s, l)                                                     \
    do {                                                              \
        if (n == cap) {                                               \
            cap *= 2;                                                 \
            *starts = bb_realloc(*starts, cap * sizeof **starts, BB_BYTES); \
            *lens = bb_realloc(*lens, cap * sizeof **lens, BB_BYTES);       \
        }                                                             \
        (*starts)[n] = (s);                                           \
        (*lens)[n++] = (l);                                           \
    } while (0)
    const uint8_t *s = t->bytes;
    if (cls == T("cwor")) {
        for (uint32_t i = 0; i < t->n;) {
            while (i < t->n && !word_char(s[i]))
                i++;
            uint32_t a = i;
            while (i < t->n && (word_char(s[i]) || (s[i] == '\'' && i + 1 < t->n && word_char(s[i + 1]) && i > a)))
                i++;
            if (i > a)
                ADD(a, i - a);
        }
    } else if (cls == T("cpar") || cls == T("clin")) {
        uint32_t a = 0;
        for (uint32_t i = 0; i <= t->n; i++) {
            if (i == t->n || s[i] == '\r' || s[i] == '\n') {
                if (i < t->n || i > a)
                    ADD(a, i - a);
                if (i + 1 < t->n && s[i] == '\r' && s[i + 1] == '\n')
                    i++;
                a = i + 1;
            }
        }
    } else if (cls == T("citm")) {
        as_obj *d = as_delimiters();
        as_obj *delim = d->n && d->items[0]->kind == V_TEXT ? d->items[0] : NULL;
        if (!delim || !delim->n) {
            for (uint32_t i = 0; i < t->n; i++)
                ADD(i, 1);
            if (!t->n)
                ADD(0, 0);
        } else {
            uint32_t a = 0;
            bool cs = considering_case();
            for (uint32_t i = 0; i + delim->n <= t->n;) {
                if (text_cmp(&(as_obj){ .bytes = t->bytes + i, .n = delim->n }, delim, cs) == 0) {
                    ADD(a, i - a);
                    i += delim->n;
                    a = i;
                } else
                    i++;
            }
            ADD(a, t->n - a);
        }
    } else {
        for (uint32_t i = 0; i < t->n; i++)
            ADD(i, 1);
    }
#undef ADD
    return n;
}

static bool is_text_class(uint32_t c) { return c == T("ctxt") || c == T("TEXT") || c == T("itxt") || c == T("utxt"); }

/* The items of a list that are of a class (item: all of them). */
static as_obj *list_of_class(as_obj *l, uint32_t cls)
{
    if (cls == T("cobj") || cls == 0)
        return l;
    as_obj *r = as_list(0);
    for (uint32_t i = 0; i < l->n; i++) {
        uint32_t c = class_of(l->items[i]);
        if (c == cls || (is_text_class(cls) && c == T("TEXT")) || (cls == T("nmbr") && is_number(l->items[i])) ||
            (cls == T("doub") && c == T("doub")))
            as_list_push(r, l->items[i]);
    }
    return r;
}

static as_obj *cant_get(as_obj *ref)
{
    char s[256];
    as_show(ref, s, sizeof s);
    return as_raise(asErrCantGet, ref, "Can't get %s.", s);
}

static bool index_of(as_obj *k, uint32_t n, uint32_t *out)
{
    double d;
    bool is_int;
    if (!as_to_number(k, &d, &is_int))
        return false;
    int64_t i = (int64_t)d;
    if (i < 0)
        i += (int64_t)n + 1;
    if (i < 1 || i > (int64_t)n)
        return false;
    *out = (uint32_t)i - 1;
    return true;
}

/* The elements of a container value (a list or a text) of a class, as a
 * list; texts give texts. */
static as_obj *elements(as_obj *container, uint32_t cls)
{
    if (container->kind == V_LIST)
        return list_of_class(container, cls);
    if (container->kind == V_RECORD) {
        as_obj *l = as_list(container->n);
        for (uint32_t i = 0; i < container->n; i++)
            as_list_push(l, container->items[i]);
        return list_of_class(l, cls);
    }
    if (container->kind == V_TEXT) {
        uint32_t *st, *ln;
        uint32_t n = text_elements(container, cls, &st, &ln);
        as_obj *l = as_list(n);
        for (uint32_t i = 0; i < n; i++)
            as_list_push(l, as_text(container->bytes + st[i], ln[i]));
        bb_free(st);
        bb_free(ln);
        return l;
    }
    return NULL;
}

static as_obj *owner_of(as_obj *s, const as_obj *key, int *slot);

/* A text range's boundary as a character's index: a character number, or
 * an element of another class (word 2: its first character, or its last
 * at the range's end). */
static bool text_boundary(as_obj *t, as_obj *k, bool end, uint32_t *out)
{
    if (k && k->kind == V_REF && k->btype == REF_INDEX && k->b && k->b->kind == V_CONST) {
        as_obj *ix = as_deref(k->c);
        if (!ix)
            return false;
        uint32_t cls = (uint32_t)k->b->code, *st, *ln, i;
        uint32_t n = text_elements(t, cls, &st, &ln);
        bool ok = index_of(ix, n, &i);
        if (ok)
            *out = end ? st[i] + (ln[i] ? ln[i] - 1 : 0) : st[i];
        bb_free(st);
        bb_free(ln);
        return ok;
    }
    as_obj *v = as_deref(k);
    return v && index_of(v, t->n, out);
}

static as_obj *get_property(as_obj *ref, as_obj *c, as_obj *key)
{
    uint32_t code = key->kind == V_CONST && !(key->code >> 32) ? (uint32_t)key->code : 0;
    if (c->kind == V_CONST && c->code == T("ascr")) {
        if (code == T("txdl")) {
            as_obj *d = as_delimiters();
            return d->n == 1 ? d->items[0] : d;
        }
        if (code == T("vers"))
            return as_cstr("1.1");
        if (code == T("pnam"))
            return as_cstr("AppleScript");
        return cant_get(ref);
    }
    if (c->kind == V_RECORD) {
        as_obj *v = as_record_get(c, key);
        if (v)
            return v;
        if (code == T("leng"))
            return as_int((int32_t)c->n);
        if (code == T("pcls"))
            return as_const(T("reco"));
        return cant_get(ref);
    }
    if (c->kind == V_SCRIPT) {
        /* a script object's property, or one it inherits */
        int i;
        as_obj *o = owner_of(c, key, &i);
        if (o)
            return o->b->items[i];
        as_obj *g = key->kind == V_IDENT && c->c ? as_record_get(c->c, key) : NULL;
        if (g)
            return g;
        if (code == T("pare"))
            return as_script_parent(c);
        if (code == T("pnam") && c->nm)
            return as_text(c->nm->bytes, c->nm->n);
        if (code == T("pcls"))
            return as_const(T("scpt"));
        /* what the script doesn't have, AppleScript (its last parent) may */
        if (code == T("vers") || code == T("txdl"))
            return get_property(ref, as_const(T("ascr")), key);
        return cant_get(ref);
    }
    switch (code) {
    case 0x6C656E67: /* 'leng' */
        if (c->kind == V_TEXT || c->kind == V_LIST)
            return as_int((int32_t)c->n);
        break;
    case 0x70636C73: /* 'pcls' */
        return as_const(class_of(c));
    case 0x70636E74: /* 'pcnt' */
        return c;
    case 0x72657374: /* 'rest' */
        if (c->kind == V_LIST) {
            as_obj *l = as_list(c->n);
            for (uint32_t i = 1; i < c->n; i++)
                as_list_push(l, c->items[i]);
            return l;
        }
        break;
    case 0x72767365: /* 'rvse' */
        if (c->kind == V_LIST) {
            as_obj *l = as_list(c->n);
            for (uint32_t i = c->n; i-- > 0;)
                as_list_push(l, c->items[i]);
            return l;
        }
        break;
    }
    if (c->kind == V_DATE) {
        time_t t = (time_t)(c->r - 2082844800.0);
        struct tm tm;
        gmtime_r(&t, &tm);
        if (code == T("year"))
            return as_int(tm.tm_year + 1900);
        if (code == T("day "))
            return as_int(tm.tm_mday);
        if (code == T("time"))
            return as_int(tm.tm_hour * 3600 + tm.tm_min * 60 + tm.tm_sec);
        if (code == T("mnth"))
            return as_int(tm.tm_mon + 1);
        if (code == T("wkdy"))
            return as_int(tm.tm_wday + 1);
    }
    /* an element class as a property (count text items of x): every one */
    if (code && (c->kind == V_TEXT || c->kind == V_LIST)) {
        as_obj *els = elements(c, code == T("TEXT") || code == T("ctxt") ? T("cha ") : code);
        if (els)
            return els;
    }
    return cant_get(ref);
}

/* A filter's term with the examined object put in. */
static as_obj *examine(as_obj *v, as_obj *x, int depth)
{
    if (as_is_examined(v))
        return x;
    if (!v || v->kind != V_REF || depth > 64)
        return v;
    as_obj *r = as_new(V_REF);
    as_obj *keep = r->gc_next;
    *r = *v;
    r->gc_next = keep;
    r->mark = 0;
    r->a = examine(v->a, x, depth + 1);
    return r;
}

/* Whether an element passes a filter's test (false with an error raised
 * when it can't be told). */
static bool passes(as_obj *t, as_obj *x, bool *out, int depth)
{
    if (!t || t->kind != V_REF || depth > 64) {
        as_raise(asErrCantCoerce, t, "A filter's test isn't one.");
        return false;
    }
    if (t->btype == REF_LOGICAL) {
        bool a, b = false;
        if (!passes(t->a, x, &a, depth + 1))
            return false;
        if (t->i == 0x43) {
            *out = !a;
            return true;
        }
        if ((t->i == 0x41 && !a) || (t->i == 0x42 && a)) {
            *out = a;
            return true;
        }
        if (!passes(t->b, x, &b, depth + 1))
            return false;
        *out = b;
        return true;
    }
    as_obj *a = as_deref(examine(t->a, x, 0)), *b = as_deref(examine(t->b, x, 0));
    if (!a || !b) {
        /* an element without the property doesn't pass */
        as_clear_error();
        *out = false;
        return true;
    }
    int c;
    as_obj *r;
    switch (t->i) {
    case 0x38:
    case 0x39:
        *out = as_equal(a, b) == (t->i == 0x38);
        return true;
    case 0x3A: case 0x3B: case 0x3C: case 0x3D:
        if (!compare(a, b, &c)) {
            as_clear_error();
            *out = false;
            return true;
        }
        *out = t->i == 0x3A ? c > 0 : t->i == 0x3B ? c >= 0 : t->i == 0x3C ? c < 0 : c <= 0;
        return true;
    case 0x3E: case 0x3F: case 0x40: case 0x44:
        r = t->i == 0x44 ? containment(b, a, 0) : containment(a, b, t->i == 0x40 ? 0 : t->i == 0x3E ? 1 : 2);
        if (!r) {
            as_clear_error();
            *out = false;
            return true;
        }
        *out = r->kind == V_BOOL && r->i;
        return true;
    }
    as_raise(asErrUnsupported, t, "A filter's comparison we don't know.");
    return false;
}

/* The value an object specifier on the script's own values names. */
static as_obj *get_ref(as_obj *ref)
{
    /* file "Disk:Folder:Name" and alias "...", not in an application: a
     * file specification and an alias */
    uint32_t fc = ref->b && ref->b->kind == V_CONST ? (uint32_t)ref->b->code : 0;
    if ((fc == T("file") || fc == T("alis") || fc == T("fss ")) && (ref->btype == REF_INDEX || ref->btype == REF_NAME)) {
        as_obj *key = as_deref(ref->c);
        if (!key)
            return NULL;
        if (key->kind == V_DESC && (key->code == T("alis") || key->code == T("fss ")))
            return key;
        if (key->kind == V_TEXT)
            return as_file_value(fc, key);
    }
    as_obj *c = ref->a ? as_deref(ref->a) : as_null();
    if (!c)
        return NULL;
    if (c->kind == V_APP)
        return as_app_get(ref);
    if (ref->btype == REF_PROPERTY)
        return get_property(ref, c, ref->b);
    if (ref->btype == REF_FILTER) {
        /* every x of c whose t, on the script's own values: those that pass */
        as_obj *l = c->kind == V_LIST ? c : as_coerce(c, T("list"));
        if (!l)
            return NULL;
        as_obj *r = as_list(l->n);
        for (uint32_t i = 0; i < l->n; i++) {
            bool keep;
            if (!passes(ref->c, l->items[i], &keep, 0))
                return NULL;
            if (keep)
                as_list_push(r, l->items[i]);
        }
        return r;
    }
    if (ref->btype == REF_RELATIVE) {
        /* the element before or after one, by its index */
        as_obj *base = ref->a;
        uint32_t cls = ref->b && ref->b->kind == V_CONST ? (uint32_t)ref->b->code : T("cobj");
        if (base && base->kind == V_REF && base->btype == REF_INDEX && cls != T("insl")) {
            as_obj *bc = base->a ? as_deref(base->a) : NULL, *k = base->c ? as_deref(base->c) : NULL;
            as_obj *els = bc ? elements(bc, cls == T("TEXT") || cls == T("ctxt") ? T("cha ") : cls) : NULL;
            uint32_t i;
            double d;
            bool is_int;
            if (els && k && k->kind != V_CONST && as_to_number(k, &d, &is_int) && index_of(k, els->n, &i)) {
                bool prev = ref->c && ref->c->kind == V_CONST && ref->c->code == T("prev");
                if (prev ? i > 0 : i + 1 < els->n)
                    return els->items[prev ? i - 1 : i + 1];
            }
        }
        return cant_get(ref);
    }
    uint32_t cls = ref->b && ref->b->kind == V_CONST ? (uint32_t)ref->b->code : T("cobj");
    if (c->kind == V_TEXT && is_text_class(cls) && ref->btype == REF_RANGE) {
        /* text a thru b: characters a to b as one text */
        uint32_t a, b;
        if (!text_boundary(c, ref->c, false, &a) || !text_boundary(c, ref->d, true, &b))
            return as_error_pending() ? NULL : cant_get(ref);
        if (a > b) {
            uint32_t t = a;
            a = b;
            b = t;
        }
        return as_text(c->bytes + a, b - a + 1);
    }
    if (c->kind == V_TEXT && is_text_class(cls) && ref->btype == REF_EVERY)
        return c;
    as_obj *els = elements(c, cls == T("TEXT") || cls == T("ctxt") ? T("cha ") : cls);
    if (!els)
        return cant_get(ref);
    switch (ref->btype) {
    case REF_EVERY:
        return els;
    case REF_INDEX: {
        as_obj *k = as_deref(ref->c);
        if (!k)
            return NULL;
        if (k->kind == V_CONST) { /* first, last, middle, some */
            if (!els->n)
                return cant_get(ref);
            if (k->code == T("firs"))
                return els->items[0];
            if (k->code == T("last"))
                return els->items[els->n - 1];
            if (k->code == T("midd"))
                return els->items[(els->n - 1) / 2];
            if (k->code == T("any "))
                return els->items[as_random() % els->n];
        }
        uint32_t i;
        if (!index_of(k, els->n, &i))
            return cant_get(ref);
        return els->items[i];
    }
    case REF_SOME:
        if (!els->n)
            return cant_get(ref);
        return els->items[as_random() % els->n];
    case REF_MIDDLE:
        if (!els->n)
            return cant_get(ref);
        return els->items[(els->n - 1) / 2];
    case REF_RANGE: {
        as_obj *ka = as_deref(ref->c), *kb = as_deref(ref->d);
        if (!ka || !kb)
            return NULL;
        uint32_t a, b;
        if (!index_of(ka, els->n, &a) || !index_of(kb, els->n, &b))
            return cant_get(ref);
        if (a > b) {
            uint32_t t = a;
            a = b;
            b = t;
        }
        as_obj *l = as_list(b - a + 1);
        for (uint32_t i = a; i <= b; i++)
            as_list_push(l, els->items[i]);
        return l;
    }
    case REF_NAME: {
        /* a record's item by its user label */
        if (c->kind == V_RECORD) {
            as_obj *v = as_record_get(c, ref->c);
            if (v)
                return v;
        }
        return cant_get(ref);
    }
    }
    return cant_get(ref);
}

as_obj *as_deref(as_obj *v)
{
    for (int depth = 0; v && v->kind == V_REF; depth++) {
        if (depth > 64)
            return as_raise(asErrCantGet, v, "A reference refers to itself.");
        if (as_app_rooted(v))
            return as_app_get(v);
        v = get_ref(v);
    }
    return v;
}

bool as_app_rooted(as_obj *v)
{
    while (v && v->kind == V_REF)
        v = v->a;
    return v && v->kind == V_APP;
}

/* set (or copy) value into what a specifier names */
static as_obj *set_ref(as_obj *ref, as_obj *value)
{
    if (ref->kind != V_REF) {
        char s[128];
        as_show(ref, s, sizeof s);
        return as_raise(-10006, ref, "Can't set %s.", s);
    }
    if (as_app_rooted(ref))
        return as_app_set(ref, value);
    as_obj *c = as_deref(ref->a);
    if (!c)
        return NULL;
    uint32_t code = ref->b && ref->b->kind == V_CONST ? (uint32_t)ref->b->code : 0;
    if (ref->btype == REF_PROPERTY) {
        if (c->kind == V_CONST && c->code == T("ascr") && code == T("txdl")) {
            as_obj *l = value->kind == V_LIST ? value : NULL;
            delimiters = as_list(1);
            if (l) {
                for (uint32_t i = 0; i < l->n; i++) {
                    as_obj *t = as_to_text(l->items[i]);
                    if (!t)
                        return NULL;
                    as_list_push(delimiters, t);
                }
            } else {
                as_obj *t = as_to_text(value);
                if (!t)
                    return NULL;
                as_list_push(delimiters, t);
            }
            return value;
        }
        if (c->kind == V_RECORD) {
            as_record_set(c, ref->b, value);
            return value;
        }
        if (c->kind == V_SCRIPT && ref->b) {
            /* a script object's property (an inherited one is its parent's) */
            int i;
            as_obj *o = owner_of(c, ref->b, &i);
            if (o) {
                o->b->items[i] = value;
                return value;
            }
            int at = c->c && ref->b->kind == V_IDENT ? record_find(c->c, ref->b) : -1;
            if (at >= 0) {
                c->c->items[at] = value;
                return value;
            }
            if (is_parent_name(ref->b)) {
                as_list_push(c->a, ref->b);
                as_list_push(c->b, value);
                return value;
            }
        }
    }
    if (c->kind == V_LIST) {
        if (ref->btype == REF_END) {
            as_list_push(c, value);
            return value;
        }
        if (ref->btype == REF_BEGINNING) {
            as_list_insert(c, 0, value);
            return value;
        }
        if (ref->btype == REF_INDEX && (code == T("cobj") || code == 0)) {
            as_obj *k = as_deref(ref->c);
            uint32_t i;
            if (!k)
                return NULL;
            if (!index_of(k, c->n, &i))
                return cant_get(ref);
            c->items[i] = value;
            return value;
        }
    }
    char s[128], vs[128];
    as_show(ref, s, sizeof s);
    as_show(value, vs, sizeof vs);
    return as_raise(-10006, ref, "Can't set %s to %s.", s, vs);
}

/* ---------------------------------------------------------------------- */
/* The interpreter */

static void push(as_obj *v)
{
    if (sp == stack_cap) {
        stack_cap = stack_cap ? stack_cap * 2 : 256;
        stack = bb_realloc(stack, stack_cap * sizeof *stack, BB_TAG(as_obj *));
    }
    stack[sp++] = v ? v : as_undef();
}

static frame *top(void) { return nframes ? &frames[nframes - 1] : NULL; }

static as_obj *pop(void)
{
    frame *f = top();
    if (sp == 0 || (f && sp <= f->sp))
        return as_undef(); /* an underflow: the bytecode wasn't as we understood it */
    return stack[--sp];
}

static block *push_block(int kind)
{
    if (nblocks == blocks_cap) {
        blocks_cap = blocks_cap ? blocks_cap * 2 : 32;
        blocks = bb_realloc(blocks, blocks_cap * sizeof *blocks, BB_TAG(block));
    }
    block *b = &blocks[nblocks++];
    memset(b, 0, sizeof *b);
    b->kind = kind;
    b->sp = sp;
    return b;
}

static bool considering_case(void)
{
    frame *f = top();
    for (uint32_t i = nblocks; f && i-- > f->blk;)
        if (blocks[i].kind == BLK_CONSIDER)
            return blocks[i].case_sensitive;
    return false;
}

/* The target of commands: the innermost tell, else the script itself
 * (`me`, which may be one inheriting the handler that runs). */
static as_obj *current_target(void)
{
    frame *f = top();
    for (uint32_t i = nblocks; f && i-- > f->blk;)
        if (blocks[i].kind == BLK_TELL)
            return blocks[i].v;
    return f ? f->me : as_undef();
}

static as_obj *lit(frame *f, uint32_t i)
{
    if (!f->lits || i >= f->lits->n)
        return as_raise(asErrCorruptData, NULL, "The script refers to literal %u, which it doesn't have.", i);
    return f->lits->items[i];
}

/* A script object's slot for a name (an identifier, an event handler's
 * event, a property's code): its index, or -1. */
static int slot_of(as_obj *s, const as_obj *key)
{
    as_obj *names = s->a;
    for (uint32_t i = 0; names && i < names->n && i < s->b->n; i++) {
        as_obj *n = names->items[i];
        if (!n || n->kind != key->kind)
            continue;
        if (n->kind == V_EVENT ? n->ev[0] == key->ev[0] && n->ev[1] == key->ev[1] : key_eq(n, key))
            return (int)i;
    }
    return -1;
}

static as_obj *script_property(as_obj *script, as_obj *key)
{
    int i = slot_of(script, key);
    return i < 0 ? NULL : script->b->items[i];
}

as_obj *as_script_parent(as_obj *s)
{
    if (s && s->kind == V_SCRIPT) {
        for (uint32_t i = 0; s->a && i < s->a->n && i < s->b->n; i++)
            if (is_parent_name(s->a->items[i])) {
                as_obj *p = s->b->items[i];
                if (p && p->kind == V_REF && !as_app_rooted(p))
                    p = as_deref(p);
                if (p && p->kind != V_UNDEF)
                    return p;
            }
        if (!s->i && s->e)
            return s->e->kind == V_SCRIPT && s->e->btype == AS_CLOSURE ? s->e->e : s->e;
    }
    return as_const(T("ascr"));
}

/* The script object, of s and those it inherits from, that has a slot
 * for a name (*slot: which); NULL when none has. */
static as_obj *owner_of(as_obj *s, const as_obj *key, int *slot)
{
    for (int depth = 0; s && s->kind == V_SCRIPT && depth < 64; depth++) {
        int i = slot_of(s, key);
        if (i >= 0) {
            *slot = i;
            return s;
        }
        s = as_script_parent(s);
    }
    return NULL;
}

/* A handler of a script object or of one it inherits from; *owner: the
 * script that has it, whose properties it sees. */
static as_obj *find_handler_in(as_obj *script, const as_obj *name, as_obj **owner)
{
    int i;
    as_obj *o = owner_of(script, name, &i);
    if (!o || o->b->items[i]->kind != V_HANDLER)
        return NULL;
    if (owner)
        *owner = o;
    return o->b->items[i];
}

static as_obj *find_event_handler_in(as_obj *script, uint32_t cls, uint32_t id, as_obj **owner)
{
    as_obj key = { .kind = V_EVENT, .ev = { cls, id } };
    return find_handler_in(script, &key, owner);
}

/* A global (by name): the script's globals, then its properties and
 * handlers by name (and those it inherits), then the scripts it is in. */
static as_obj *get_global(frame *f, as_obj *name)
{
    if (name->kind == V_CONST) {
        switch ((uint32_t)name->code) {
        case 0x72736C74: /* 'rslt' */
            return f->result ? f->result : as_undef();
        case 0x61736372: /* 'ascr': AppleScript, the object */
            return name;
        case 0x70692020: /* 'pi  ' */
            return as_real(M_PI);
        case 0x72657420: /* 'ret ' */
            return as_cstr("\r");
        case 0x73706163: /* 'spac' */
            return as_cstr(" ");
        case 0x74616220: /* 'tab ' */
            return as_cstr("\t");
        case 0x71756F74: /* 'quot' */
            return as_cstr("\"");
        case 0x7478646C: /* 'txdl' */
        {
            as_obj *d = as_delimiters();
            return d->n == 1 ? d->items[0] : d;
        }
        case 0x70617265: /* 'pare': my parent */
            return as_script_parent(f->script);
        case 0x6D696E20: /* 'min ': minutes, in seconds */
            return as_int(60);
        case 0x686F7572: /* 'hour' */
            return as_int(3600);
        case 0x64617973: /* 'days' */
            return as_int(86400);
        case 0x7765656B: /* 'week' */
            return as_int(604800);
        }
        return name; /* a class or constant used as a value */
    }
    /* The scripts it is in, then those of the handlers that called it:
     * globals are the run's, as AppleScript's are (a loaded library's
     * handler sees its caller's). */
    for (uint32_t k = nframes; k-- > 0;) {
        frame *fk = k == nframes - 1 ? f : &frames[k];
        if (fk != f && fk->script == f->script)
            continue;
        for (as_obj *s = fk->script; s && s->kind == V_SCRIPT; s = s->e) {
            as_obj *v = s->c ? as_record_get(s->c, name) : NULL;
            if (v)
                return v;
            int i;
            as_obj *o = owner_of(s, name, &i);
            if (o)
                return o->b->items[i];
        }
    }
    char n[128];
    as_show(name, n, sizeof n);
    return as_raise(asErrNotDefined, name, "The variable %s is not defined.", n);
}

/* Set a global: where the name is already (a global or a property of the
 * script, or of a script it is in), else a new global of the outermost. */
static void set_global(frame *f, as_obj *name, as_obj *v)
{
    if (name->kind == V_CONST) {
        if (name->code == T("rslt"))
            f->result = v;
        else if (name->code == T("txdl"))
            set_ref(&(as_obj){ .kind = V_REF, .btype = REF_PROPERTY, .a = as_const(T("ascr")), .b = name }, v);
        return;
    }
    as_obj *outer = f->script;
    for (uint32_t k = nframes; k-- > 0;) {
        frame *fk = k == nframes - 1 ? f : &frames[k];
        if (fk != f && fk->script == f->script)
            continue;
        for (as_obj *s = fk->script; s && s->kind == V_SCRIPT; s = s->e) {
            outer = s;
            int at = s->c ? record_find(s->c, name) : -1;
            if (at >= 0) {
                s->c->items[at] = v;
                return;
            }
            int i = slot_of(s, name);
            if (i >= 0) {
                s->b->items[i] = v;
                return;
            }
        }
    }
    /* a new global: the run's (its outermost script's) */
    if (!outer->c)
        outer->c = as_record();
    as_record_set(outer->c, name, v);
}

/* A parameter's value into its local, or a pattern's (on f({a, b})): a
 * list taken apart into the locals its names have, in order. */
static bool bind_param(as_obj **locals, uint32_t nlocals, as_obj *name, as_obj *v, uint32_t *at, int depth)
{
    if (name && name->kind == V_VECTOR && name->btype == 4 && name->n == 2 && name->items[1] &&
        name->items[1]->kind == V_VECTOR && depth < 16) {
        as_obj *names = name->items[1];
        if (v && v->kind == V_REF)
            v = as_deref(v);
        if (!v)
            return false;
        as_obj *l = v->kind == V_LIST ? v : as_coerce(v, T("list"));
        if (!l)
            return false;
        if (l->n < names->n) {
            as_raise(-1728, NULL, "Can't get item %u of the list given.", l->n + 1);
            return false;
        }
        for (uint32_t i = 0; i < names->n; i++)
            if (!bind_param(locals, nlocals, names->items[i], l->items[i], at, depth + 1))
                return false;
        return true;
    }
    if (*at < nlocals)
        locals[*at] = v;
    (*at)++;
    return true;
}

/* Enter a handler of script (the one that has it) sent to me: a new
 * frame with its arguments in the first locals. */
static bool enter_as(as_obj *script, as_obj *me, as_obj *h, as_obj **args, uint32_t nargs)
{
    uint32_t nparams = h->b ? h->b->n : 0;
    if (h->i == 1 && nargs != nparams) {
        char n[64];
        as_show(h->a, n, sizeof n);
        as_raise(-1721, NULL, "%s takes %u parameters, not %u.", n, nparams, nargs);
        return false;
    }
    if (nframes == frames_cap) {
        frames_cap = frames_cap ? frames_cap * 2 : 16;
        frames = bb_realloc(frames, frames_cap * sizeof *frames, BB_TAG(frame));
    }
    if (nframes > 400) {
        as_raise(-2706, NULL, "Stack overflow.");
        return false;
    }
    frame *f = &frames[nframes];
    memset(f, 0, sizeof *f);
    f->handler = h;
    f->script = script;
    f->nlocals = h->n > nparams ? h->n : nparams;
    f->locals = bb_calloc(f->nlocals ? f->nlocals : 1, sizeof *f->locals, BB_TAG(as_obj *));
    for (uint32_t i = 0; i < f->nlocals; i++)
        f->locals[i] = NULL;
    for (uint32_t i = 0, at = 0; i < nargs; i++)
        if (!bind_param(f->locals, f->nlocals, h->b && i < h->b->n ? h->b->items[i] : NULL, args[i], &at, 0)) {
            bb_free(f->locals);
            return false;
        }
    f->code = h->d->bytes;
    f->len = h->d->n;
    f->sp = sp;
    f->blk = nblocks;
    f->lits = h->c;
    f->me = me ? me : script;
    nframes++;
    return true;
}

/* A handler entered by a command: its direct parameter and the labelled
 * ones it names, each into its local (those not given stay undefined). */
/* A labelled parameter's value into the argument of the local it names,
 * or a pattern's items into theirs (given «class Kat »:{h, v}). */
static bool bind_named(as_obj *h, as_obj **args, uint32_t n, uint32_t *nargs, as_obj *nm, as_obj *v, int depth)
{
    if (nm && nm->kind == V_VECTOR && nm->btype == 4 && nm->n == 2 && nm->items[1] && nm->items[1]->kind == V_VECTOR &&
        depth < 16) {
        as_obj *names = nm->items[1];
        if (v->kind == V_REF)
            v = as_deref(v);
        as_obj *l = !v ? NULL : v->kind == V_LIST ? v : as_coerce(v, T("list"));
        if (!l)
            return false;
        if (l->n < names->n) {
            as_raise(-1728, NULL, "Can't get item %u of the list given.", l->n + 1);
            return false;
        }
        for (uint32_t i = 0; i < names->n; i++)
            if (!bind_named(h, args, n, nargs, names->items[i], l->items[i], depth + 1))
                return false;
        return true;
    }
    for (uint32_t i = 0; nm && i < h->n && i < n; i++)
        if (h->items[i] && key_eq(h->items[i], nm)) {
            args[i] = v;
            if (i + 1 > *nargs)
                *nargs = i + 1;
            break;
        }
    return true;
}

static bool enter_labelled(as_obj *owner, as_obj *me, as_obj *h, as_obj *direct, as_obj *params)
{
    if (h->i == 1)
        return enter_as(owner, me, h, NULL, 0);
    uint32_t n = h->n > 1 ? h->n : 1;
    as_obj **args = bb_calloc(n, sizeof *args, BB_TAG(as_obj *));
    uint32_t nargs = 0;
    if (h->i == 2) {
        args[0] = direct ? direct : as_undef();
        nargs = 1;
    }
    bool ok = true;
    for (uint32_t k = 0; h->e && k < h->e->n && ok; k++) {
        as_obj *v = params ? as_record_get(params, h->e->keys[k]) : NULL;
        if (v)
            ok = bind_named(h, args, n, &nargs, h->e->items[k], v, 0);
    }
    if (!ok) {
        bb_free(args);
        return false;
    }
    ok = enter_as(owner, me, h, args, nargs);
    bb_free(args);
    return ok;
}

static bool enter(as_obj *script, as_obj *h, as_obj **args, uint32_t nargs)
{
    return enter_as(script, script, h, args, nargs);
}

/* A script object a definition made: its properties and handlers are the
 * definition's locals, in their order (its handlers' references to its
 * properties are by that order). */
/* A frame's locals as a script's slots (names and values). */
static as_obj *locals_script(frame *f)
{
    as_obj *h = f->handler;
    as_obj *s = as_new(V_SCRIPT);
    s->a = as_new(V_VECTOR);
    s->a->btype = -1;
    s->b = as_list(f->nlocals);
    for (uint32_t i = 0; i < f->nlocals; i++) {
        as_list_push(s->a, h && i < h->n && h->items[i] ? h->items[i] : as_ident(""));
        as_list_push(s->b, f->locals[i] ? f->locals[i] : as_undef());
    }
    s->c = as_record();
    s->e = f->script;
    return s;
}

static as_obj *defined_script(frame *f)
{
    as_obj *s = locals_script(f);
    /* made in a handler: the handler's locals are the level its handlers
     * find after their own script's (PushParentVariable 2 n), as they
     * were when it was made; the script it is in after them */
    if (f > frames && f[-1].handler && f[-1].script == f->script && !f[-1].init) {
        as_obj *c = locals_script(&f[-1]);
        c->btype = AS_CLOSURE;
        s->e = c;
    }
    return s;
}

/* A frame's value as it returns: a definition's is its script object. */
static as_obj *frame_value(frame *f, as_obj *v)
{
    return f->init ? defined_script(f) : v;
}

static void leave(void)
{
    frame *f = top();
    sp = f->sp;
    nblocks = f->blk;
    bb_free(f->locals);
    nframes--;
}

static uint32_t operand(frame *f)
{
    if (f->pc + 2 > f->len) {
        f->pc = f->len;
        return 0;
    }
    uint32_t v = (uint32_t)f->code[f->pc] << 8 | f->code[f->pc + 1];
    f->pc += 2;
    return v;
}

/* A jump's target: relative to its operand. */
static uint32_t jump_target(frame *f)
{
    uint32_t at = f->pc;
    int16_t off = (int16_t)operand(f);
    return (uint32_t)((int32_t)at + off);
}

bool as_is_examined(const as_obj *v) { return v && v->kind == V_VECTOR && v->btype == 19 && v->n == 0; }

/* A range's boundary: an element of the container (word 2, end) as its
 * index, else the value. */
static as_obj *boundary(as_obj *v)
{
    if (v && v->kind == V_REF && !as_app_rooted(v)) {
        if (v->btype == REF_INDEX && v->c)
            return as_deref(v->c);
        if (v->btype == REF_BEGINNING)
            return as_int(1);
        if (v->btype == REF_END)
            return as_int(-1);
        return as_deref(v);
    }
    return v;
}

/* text from word 2 to character -3 of t: a boundary of another class of
 * text, kept to be found as characters when the range is got. */
static bool kept_boundary(as_obj *v, const as_obj *cls)
{
    return v && v->kind == V_REF && v->btype == REF_INDEX && !as_app_rooted(v) && v->b && v->b->kind == V_CONST &&
           cls && cls->kind == V_CONST && is_text_class((uint32_t)cls->code) && v->b->code != cls->code &&
           !is_text_class((uint32_t)v->b->code);
}

static bool examined_in(const as_obj *v)
{
    for (int depth = 0; v && depth < 64; depth++) {
        if (as_is_examined(v))
            return true;
        if (v->kind != V_REF)
            return false;
        v = v->a;
    }
    return false;
}

static as_obj *make_ref(int op)
{
    as_obj *r = as_new(V_REF);
    switch (op) {
    case 0x2C: /* a property */
    case 0x2D: /* every */
    case 0x2E: /* some */
    case 0x37: /* middle */
        r->btype = op == 0x2C ? REF_PROPERTY : op == 0x2D ? REF_EVERY : op == 0x2E ? REF_SOME : REF_MIDDLE;
        r->b = pop();
        r->a = pop();
        break;
    case 0x2F: /* an index, or a name when the key is text */
        r->c = pop();
        r->b = pop();
        r->a = pop();
        r->btype = r->c->kind == V_TEXT ? REF_NAME : REF_INDEX;
        break;
    case 0x30: { /* a key form: ID, name or index */
        as_obj *form = pop();
        r->c = pop();
        r->b = pop();
        r->a = pop();
        uint32_t f = form->kind == V_CONST ? (uint32_t)form->code : 0;
        r->btype = f == T("name") ? REF_NAME : f == T("indx") ? REF_INDEX : REF_KEY;
        break;
    }
    case 0x31: /* a filter: whose */
        r->btype = REF_FILTER;
        r->c = pop();
        r->a = pop();
        break;
    case 0x32: { /* a range */
        r->btype = REF_RANGE;
        as_obj *d = pop(), *c = pop();
        r->b = pop();
        r->a = pop();
        r->c = kept_boundary(c, r->b) ? c : boundary(c);
        r->d = kept_boundary(d, r->b) ? d : boundary(d);
        if (!r->c || !r->d)
            return NULL;
        return r;
    }
    case 0x33: /* before, after: an element next to one, or a location */
    case 0x34:
        r->btype = REF_RELATIVE;
        r->b = pop();
        r->a = pop();
        r->c = as_const(op == 0x33 ? T("prev") : T("next"));
        return r;
    case 0x35:
    case 0x36:
        r->btype = op == 0x35 ? REF_BEGINNING : REF_END;
        r->a = pop();
        return r;
    }
    /* A key that is a specifier itself (item (count of x) of y) is
     * evaluated now, as AppleScript does. */
    if (r->c && r->c->kind == V_REF && !as_app_rooted(r->c) && r->btype != REF_FILTER && !examined_in(r->c))
        r->c = as_deref(r->c);
    if (r->btype != REF_FILTER && r->c == NULL && (op == 0x2F || op == 0x30))
        return NULL;
    return r;
}

/* A filter's comparison or logical term (MakeComp). */
static as_obj *make_test(uint8_t op)
{
    as_obj *t = as_new(V_REF);
    t->i = op;
    if (op == 0x43) {
        t->btype = REF_LOGICAL;
        t->a = pop();
        return t;
    }
    t->b = pop();
    t->a = pop();
    if (op == 0x41 || op == 0x42) {
        t->btype = REF_LOGICAL;
        return t;
    }
    t->btype = REF_COMPARE;
    /* the right side is a value, unless it is in the application too */
    if (t->b->kind == V_REF && !as_app_rooted(t->b) && !examined_in(t->b))
        t->b = as_deref(t->b);
    return t->b ? t : NULL;
}

static as_obj *param_of(as_obj *params, uint32_t code)
{
    return params && params->kind == V_RECORD ? as_record_get_code(params, code) : NULL;
}

/* `run script` and `run` of a script object (or of a script file, or of
 * source text, which needs a compiler we don't have): its run handler,
 * with the parameters as its direct parameter.  False with an error. */
static bool run_object(as_obj *direct, as_obj *params)
{
    as_obj *v = direct;
    if (v && v->kind == V_REF && !as_app_rooted(v))
        v = as_deref(v);
    if (!v)
        return false;
    if (v->kind == V_DESC && (v->code == T("alis") || v->code == T("fss "))) {
        v = as_load_script_file(v);
        if (!v)
            return false;
    }
    if (v->kind == V_TEXT || (v->kind == V_DESC && v->code == T("TEXT"))) {
        /* source: compiled, then run */
        as_parse_error pe;
        as_obj *c = as_compile(v->bytes, v->n, &pe);
        if (!c)
            return as_raise(pe.number, v, "%s", pe.message) != NULL;
        v = c;
    }
    if (v->kind != V_SCRIPT) {
        char sh[128];
        as_show(v, sh, sizeof sh);
        return as_raise(asErrCantCoerce, v, "Can't make %s into a script.", sh) != NULL;
    }
    as_obj *owner = NULL;
    as_obj *h = find_event_handler_in(v, T("aevt"), T("oapp"), &owner);
    if (!h) {
        push(as_undef());
        return true;
    }
    as_obj *args[1] = { param_of(params, T("plst")) };
    if (!args[0])
        args[0] = as_list(0);
    else if (args[0]->kind != V_LIST) {
        as_obj *l = as_list(1);
        as_list_push(l, args[0]);
        args[0] = l;
    }
    return enter_as(owner, v, h, args, h->i == 2 ? 1 : 0);
}

/* An event a script sends: to its own handler for it when the target is
 * a script that has one (or inherits one), otherwise a command
 * (as_osax.c); `run` and `run script` of a script object run it. */
static bool send_event(as_obj *event, as_obj *direct, as_obj *params, as_obj *target)
{
    if (event->ev[0] == T("syso") && event->ev[1] == T("dsct"))
        return run_object(direct, params);
    if (event->ev[0] == T("aevt") && event->ev[1] == T("oapp") && direct) {
        as_obj *d = direct->kind == V_REF && !as_app_rooted(direct) ? as_deref(direct) : direct;
        if (!d)
            return false;
        if (d->kind == V_SCRIPT)
            return run_object(d, params);
    }
    if (target && target->kind == V_SCRIPT) {
        as_obj *owner = NULL;
        as_obj *h = find_event_handler_in(target, event->ev[0], event->ev[1], &owner);
        if (h)
            return enter_labelled(owner, target, h, direct, params);
    }
    as_obj *r = as_command(event, direct, params, target);
    if (!r)
        return false;
    push(r);
    return true;
}

static bool not_understood(as_obj *target, as_obj *name)
{
    char s[128], t[128];
    as_show(name, s, sizeof s);
    as_show(target, t, sizeof t);
    return as_raise(asErrNotHandled, target, "%s doesn't understand the %s message.", t, s) != NULL;
}

/* MessageSend: the direct parameter (`it` when there is none), the other
 * parameters as keyword and value pairs, and their count. */
static bool message_send(frame *f, uint32_t li)
{
    as_obj *name = lit(f, li);
    if (!name)
        return false;
    as_obj *cnt = pop();
    int32_t n = cnt->kind == V_INT ? cnt->i : 0;
    if (n < 0 || (uint32_t)n > sp - f->sp)
        n = 0;
    as_obj **items = &stack[sp - (uint32_t)n];
    as_obj *params = as_record();
    for (int32_t i = 0; i + 1 < n; i += 2) {
        as_obj *v = items[i + 1];
        if (v->kind == V_REF && !as_app_rooted(v)) {
            v = as_deref(v);
            if (!v)
                return false;
        }
        as_record_set(params, items[i], v);
    }
    sp -= (uint32_t)n;
    as_obj *direct = pop();
    as_obj *target = current_target();
    if (direct == target)
        direct = NULL;
    if (name->kind == V_EVENT)
        return send_event(name, direct, params, target);
    /* A handler called with labelled parameters (or none). */
    as_obj *script = target && target->kind == V_SCRIPT ? target : f->me;
    as_obj *owner = NULL;
    as_obj *h = find_handler_in(script, name, &owner);
    if (!h && n == 0 && direct && name->kind == V_IDENT) {
        /* x of r compiled as a call (AppleScript 1.0's, and a property of a
         * script object its handler defined): an item of a record, a
         * property of a script */
        as_obj *r = direct->kind == V_REF && !as_app_rooted(direct) ? as_deref(direct) : direct;
        as_obj *v = r && r->kind == V_RECORD ? as_record_get(r, name)
                    : r && r->kind == V_SCRIPT ? script_property(r, name) : NULL;
        if (v && v->kind == V_HANDLER)
            v = NULL;
        if (v) {
            push(v);
            return true;
        }
    }
    if (!h)
        return not_understood(script, name);
    return enter_labelled(owner, script, h, direct, params);
}

static bool pop_args(frame *f, as_obj **args, int32_t *count)
{
    as_obj *cnt = pop();
    int32_t n = cnt->kind == V_INT ? cnt->i : 0;
    if (n < 0 || (uint32_t)n > sp - f->sp)
        n = 0;
    if (n > 64)
        return as_raise(asErrUnsupported, NULL, "Too many parameters.") != NULL;
    for (int32_t i = n; i-- > 0;) {
        as_obj *v = pop();
        if (v->kind == V_REF && !as_app_rooted(v)) {
            v = as_deref(v);
            if (!v)
                return false;
        }
        args[i] = v;
    }
    *count = n;
    return true;
}

static bool positional_send(frame *f, uint32_t li)
{
    as_obj *name = lit(f, li);
    if (!name)
        return false;
    as_obj *args[64];
    int32_t n;
    if (!pop_args(f, args, &n))
        return false;
    as_obj *target = pop();
    if (target->kind == V_REF)
        target = as_deref(target);
    if (!target)
        return false;
    if (target->kind == V_SCRIPT) {
        as_obj *owner = NULL;
        as_obj *h = find_handler_in(target, name, &owner);
        if (h)
            return enter_as(owner, target, h, args, (uint32_t)n);
    }
    return not_understood(target, name);
}

/* continue: the command goes on to the parent of the script whose handler
 * runs (me stays the same); AppleScript's own (the applet's) quit quits,
 * and its run, open and idle do nothing more.  The compiler pushes me, the
 * parameters, then the parent and the direct parameter (`it` when there is
 * none: continue open fileList, continue quit). */
static bool continue_op(frame *f, uint8_t op, uint32_t li)
{
    as_obj *name = lit(f, li);
    if (!name)
        return false;
    as_obj *parent = as_script_parent(f->script), *last = NULL;
    if (sp >= f->sp + 3 &&
        (stack[sp - 2] == parent || (stack[sp - 2]->kind == V_CONST && parent->kind == V_CONST &&
                                     stack[sp - 2]->code == parent->code))) {
        last = pop();
        parent = pop();
        if (last == current_target())
            last = NULL;
    }
    if (op == 0x4A) { /* PositionalContinue: the target, the arguments and their count */
        as_obj *args[64];
        int32_t n;
        if (!pop_args(f, args, &n))
            return false;
        pop();
        as_obj *owner = NULL;
        as_obj *h = parent->kind == V_SCRIPT ? find_handler_in(parent, name, &owner) : NULL;
        if (!h)
            return not_understood(parent, name);
        return enter_as(owner, f->me, h, args, (uint32_t)n);
    }
    as_obj *cnt = pop();
    int32_t n = cnt->kind == V_INT ? cnt->i : 0;
    if (n < 0 || (uint32_t)n > sp - f->sp)
        n = 0;
    as_obj *params = as_record();
    for (int32_t i = 0; i + 1 < n; i += 2)
        as_record_set(params, stack[sp - (uint32_t)n + (uint32_t)i], stack[sp - (uint32_t)n + (uint32_t)i + 1]);
    sp -= (uint32_t)n;
    as_obj *direct = pop();
    if (direct == f->me || direct == current_target())
        direct = NULL;
    if (last && op == 0x10) {
        direct = last->kind == V_REF && !as_app_rooted(last) ? as_deref(last) : last;
        if (!direct)
            return false;
    }
    if (parent->kind == V_SCRIPT) {
        as_obj *owner = NULL, *h;
        if (name->kind == V_EVENT) {
            h = find_event_handler_in(parent, name->ev[0], name->ev[1], &owner);
            if (h)
                return enter_labelled(owner, f->me, h, direct, params);
        } else {
            h = find_handler_in(parent, name, &owner);
            if (h)
                return enter_labelled(owner, f->me, h, direct, params);
        }
    }
    if (name->kind == V_EVENT && (name->ev[0] == T("aevt") || (name->ev[0] == T("misc") && name->ev[1] == T("idle")))) {
        if (name->ev[1] == T("quit"))
            as_quit_requested = true;
        push(as_undef());
        return true;
    }
    if (name->kind != V_EVENT)
        return not_understood(parent, name);
    return send_event(name, direct, params, parent->kind == V_SCRIPT ? NULL : parent);
}

static as_obj *get_local(frame *f, uint32_t i)
{
    if (i >= f->nlocals)
        return as_raise(asErrCorruptData, NULL, "The script refers to variable %u, which it doesn't have.", i);
    if (!f->locals[i]) {
        char n[128] = "a variable";
        if (f->handler && i < f->handler->n)
            as_show(f->handler->items[i], n, sizeof n);
        return as_raise(asErrNotDefined, NULL, "The variable %s is not defined.", n);
    }
    return f->locals[i];
}

static bool set_local(frame *f, uint32_t i, as_obj *v)
{
    if (i >= f->nlocals)
        return as_raise(asErrCorruptData, NULL, "The script refers to variable %u, which it doesn't have.", i) != NULL;
    f->locals[i] = v;
    return true;
}

/* A variable named in a handler (on error's): a local of that name, else a global. */
static void set_named(frame *f, as_obj *name, as_obj *v)
{
    /* a name, or a term's code (on error «class RAms»: a local so named) */
    if (!name || (name->kind != V_IDENT && (name->kind != V_CONST || name->code >> 32)))
        return;
    for (uint32_t i = 0; f->handler && i < f->handler->n && i < f->nlocals; i++)
        if (f->handler->items[i] && key_eq(f->handler->items[i], name)) {
            f->locals[i] = v;
            return;
        }
    set_global(f, name, v);
}

static block *innermost(int kind)
{
    frame *f = top();
    for (uint32_t i = nblocks; f && i-- > f->blk;)
        if (blocks[i].kind == kind)
            return &blocks[i];
    return NULL;
}

/* Leave a loop for its exit with the loop's value (none) on the stack. */
static void exit_loop(frame *f, block *b)
{
    sp = b->sp;
    nblocks = (uint32_t)(b - blocks);
    f->pc = b->target;
    push(as_undef());
}

/* The repeat instructions: on the first pass their operands come off the
 * stack; on later ones the stack holds the body's value, dropped. */
static bool repeat_op(frame *f, int op, uint32_t var)
{
    block *b = innermost(BLK_LOOP);
    if (!b)
        return as_raise(asErrCorruptData, NULL, "A repeat outside a loop.") != NULL;
    as_obj *cond = NULL;
    if (op == 0x19 || op == 0x1a) /* while, until: the condition is evaluated each time */
        cond = as_deref(pop());
    if (op == 0x19 || op == 0x1a) {
        if (!cond)
            return false;
        bool t;
        if (!as_truth(cond, &t))
            return cant_make(cond, T("bool")) != NULL;
        sp = b->sp;
        if (t != (op == 0x19))
            exit_loop(f, b);
        return true;
    }
    if (!b->state) {
        b->state = 1;
        pop(); /* the slot for the body's value */
        double d;
        bool is_int;
        if (op == 0x18) { /* n times: count, 1 */
            as_obj *start = as_deref(pop()), *count = as_deref(pop());
            if (!start || !count)
                return false;
            if (!as_to_number(count, &d, &is_int))
                return cant_make(count, T("long")) != NULL;
            b->end = floor(d);
            b->cur = 0;
            b->step = 1;
        } else if (op == 0x1c) { /* with i from a to b by c */
            as_obj *step = as_deref(pop()), *end = as_deref(pop()), *start = as_deref(pop());
            if (!step || !end || !start)
                return false;
            double s = 1, e, a;
            if (step->kind != V_UNDEF && !as_to_number(step, &s, &is_int))
                return cant_make(step, T("long")) != NULL;
            if (!as_to_number(end, &e, &is_int))
                return cant_make(end, T("long")) != NULL;
            if (!as_to_number(start, &a, &is_int))
                return cant_make(start, T("long")) != NULL;
            if (s == 0)
                return as_raise(asErrUnsupported, step, "A repeat can't go by 0.") != NULL;
            b->cur = a - s;
            b->end = e;
            b->step = s;
            b->var = (int)var;
        } else { /* with x in a list: the list and its count, 1 */
            pop();
            as_obj *count = as_deref(pop()), *coll = as_deref(pop());
            if (!count || !coll)
                return false;
            if (coll->kind != V_LIST)
                coll = as_coerce(coll, T("list"));
            if (!coll)
                return false;
            b->v = coll;
            b->cur = 0;
            b->end = coll->n;
            b->step = 1;
            b->var = (int)var;
        }
    }
    sp = b->sp;
    b->cur += b->step;
    bool done = op == 0x18 || op == 0x1b ? b->cur > b->end : (b->step > 0 ? b->cur > b->end : b->cur < b->end);
    if (done) {
        exit_loop(f, b);
        return true;
    }
    if (op == 0x1c)
        return set_local(f, (uint32_t)b->var, as_number(b->cur));
    if (op == 0x1b) {
        uint32_t i = (uint32_t)b->cur - 1;
        if (!b->v || i >= b->v->n) {
            exit_loop(f, b);
            return true;
        }
        return set_local(f, (uint32_t)b->var, b->v->items[i]);
    }
    return true;
}

/* Raise the error an `error` statement gives: message, then parameters. */
static bool error_op(void)
{
    as_obj *msg = as_deref(pop());
    as_obj *cnt = pop();
    int32_t n = cnt->kind == V_INT ? cnt->i : 0;
    int32_t num = -2700;
    as_obj *offending = NULL, *partial = NULL;
    for (int32_t i = n - 2; i >= 0; i -= 2) {
        (void)i;
        as_obj *v = as_deref(pop()), *k = pop();
        if (!v)
            return false;
        uint32_t code = k->kind == V_CONST ? (uint32_t)k->code : 0;
        double d;
        bool is_int;
        if (code == T("errn") && as_to_number(v, &d, &is_int))
            num = (int32_t)d;
        else if (code == T("erob"))
            offending = v;
        else if (code == T("ptlr"))
            partial = v;
    }
    pop(); /* the target */
    char text[512] = "";
    if (msg && msg->kind != V_UNDEF) {
        as_obj *t = as_to_text(msg);
        if (!t)
            return false;
        snprintf(text, sizeof text, "%.*s", (int)t->n, (const char *)t->bytes);
    } else if (num != -2700) {
        snprintf(text, sizeof text, "%s", error_text(num));
    }
    as_raise(num, offending, "%s", text);
    as_last_error.partial = partial;
    return false;
}

static as_obj *coerce_op(void)
{
    as_obj *type = as_deref(pop()), *v = pop();
    if (!type)
        return NULL;
    if (type->kind != V_CONST)
        return as_raise(asErrCantCoerce, type, "Can't coerce to that.");
    return as_coerce(v, (uint32_t)type->code);
}

/* Unwind to the innermost try in the frames above base (true: caught). */
static bool unwind(uint32_t base_frames)
{
    if (error_abort)
        return false;
    for (;;) {
        frame *f = top();
        if (!f || nframes <= base_frames)
            return false;
        for (uint32_t i = nblocks; i-- > f->blk;) {
            if (blocks[i].kind == BLK_TRY) {
                block b = blocks[i];
                nblocks = i;
                sp = b.sp;
                f->pc = b.target;
                error_pending = false;
                caught_offending = as_last_error.offending;
                caught_partial = as_last_error.partial;
                return true;
            }
        }
        if (nframes == base_frames + 1)
            return false;
        leave();
    }
}

/* Each instruction counts as some of the processor's on the machine's
 * clock (AppleScript 1.1 ran a few tens of thousands a second on a 68040),
 * so the instruction limit and the clock go on while a script runs. */
enum { INSTRUCTION_COST = 1000 };

static bool out_of_time(void)
{
    if (!g_cpu)
        return false;
    g_cpu->icount += INSTRUCTION_COST;
    if (g_cpu->halted)
        return true;
    uint64_t cap = trap_instruction_limit();
    if (cap && g_cpu->icount >= cap) {
        cpu_halt(g_cpu, "instruction limit reached in a script");
        return true;
    }
    if ((instructions & 1023) == 0)
        machine_advance_ticks();
    return false;
}

static bool step(frame *f);

/* Run until the frame at depth base returns: its result, or NULL with the
 * error in as_last_error. */
static as_obj *run(uint32_t base)
{
    as_obj *result = NULL;
    while (nframes > base) {
        frame *f = top();
        /* Only the outermost run collects: a nested one (an event the
         * script sent itself) runs inside a command whose values are in C
         * variables. */
        if (base == 0 && allocated_since > 200000)
            as_collect();
        instructions++;
        if (out_of_time()) {
            as_raise(asErrUserCanceled, NULL, "The script was stopped.");
            error_abort = true;
        } else if (f->pc >= f->len) {
            /* fell off the end: return the statement's value */
            as_obj *v = frame_value(f, sp > f->sp ? stack[sp - 1] : as_undef());
            leave();
            if (nframes == base) {
                result = v;
                break;
            }
            push(v);
            continue;
        } else if (f->code[f->pc] == 0x0F) { /* Return: the value, to the caller */
            f->pc++;
            as_obj *v = sp > f->sp ? stack[--sp] : as_undef();
            if (v->kind == V_REF && !as_app_rooted(v))
                v = as_deref(v);
            if (v) {
                v = frame_value(f, v);
                leave();
                if (nframes == base) {
                    result = v;
                    break;
                }
                push(v);
            }
        } else {
            step(f);
        }
        if (error_pending) {
            if (!unwind(base)) {
                while (nframes > base)
                    leave();
                return NULL;
            }
        }
    }
    return result ? result : as_undef();
}

/* BLUEBOX_AS_TRACE: each instruction to the log, with the stack's depth
 * and its top (for working out what a script does). */
BB_HOST static int trace = -1; /* the run's environment */

static void trace_op(frame *f)
{
    char top[96] = "";
    if (sp > f->sp)
        as_show(stack[sp - 1], top, sizeof top);
    char name[48] = "?";
    if (f->handler)
        as_show(f->handler->a, name, sizeof name);
    log_printf("AS %s %04X %02X sp %u  %s\n", name, f->pc, f->code[f->pc], sp - f->sp, top);
}

static bool step(frame *f)
{
    if (trace < 0)
        trace = getenv("BLUEBOX_AS_TRACE") != NULL;
    if (trace)
        trace_op(f);
    uint8_t op = f->code[f->pc++];
    as_obj *a, *b, *v;
    switch (op) {
    case 0x00: /* Equal */
    case 0x01: /* NotEqual */
        b = as_deref(pop());
        a = as_deref(pop());
        if (!a || !b)
            return false;
        push(as_bool(as_equal(a, b) == (op == 0x00)));
        return true;
    case 0x02: /* GreaterThan */
    case 0x03: /* GreaterThanOrEqual */
    case 0x04: /* LessThan */
    case 0x05: { /* LessThanOrEqual */
        b = as_deref(pop());
        a = as_deref(pop());
        int c;
        if (!a || !b || !compare(a, b, &c))
            return false;
        bool r = op == 0x02 ? c > 0 : op == 0x03 ? c >= 0 : op == 0x04 ? c < 0 : c <= 0;
        push(as_bool(r));
        return true;
    }
    case 0x06: /* StartsWith */
    case 0x07: /* EndsWith */
    case 0x08: /* Contains */
        b = as_deref(pop());
        a = as_deref(pop());
        if (!a || !b)
            return false;
        v = containment(a, b, op == 0x08 ? 0 : op == 0x06 ? 1 : 2);
        if (!v)
            return false;
        push(v);
        return true;
    case 0x09: /* And */
    case 0x0A: { /* Or */
        uint32_t t = jump_target(f);
        a = as_deref(pop());
        bool x;
        if (!a)
            return false;
        if (!as_truth(a, &x))
            return cant_make(a, T("bool")) != NULL;
        if (x == (op == 0x0A)) {
            push(as_bool(x));
            f->pc = t;
        }
        return true;
    }
    case 0x0B: /* Not */
    {
        a = as_deref(pop());
        bool x;
        if (!a)
            return false;
        if (!as_truth(a, &x))
            return cant_make(a, T("bool")) != NULL;
        push(as_bool(!x));
        return true;
    }
    case 0x0C: /* MessageSend */
        return message_send(f, operand(f));
    case 0x0D: /* MakeList */
    case 0x76: { /* MakeVector */
        as_obj *cnt = pop();
        int32_t n = cnt->kind == V_INT ? cnt->i : 0;
        if (n < 0 || (uint32_t)n > sp - f->sp)
            n = 0;
        as_obj *l = as_list((uint32_t)n);
        for (int32_t i = 0; i < n; i++) {
            as_obj *e = stack[sp - (uint32_t)n + (uint32_t)i];
            if (e->kind == V_REF && !as_app_rooted(e))
                e = as_deref(e);
            if (!e)
                return false;
            as_list_push(l, e);
        }
        sp -= (uint32_t)n;
        push(l);
        return true;
    }
    case 0x0E: { /* MakeRecord */
        as_obj *cnt = pop();
        int32_t n = cnt->kind == V_INT ? cnt->i : 0;
        if (n < 0 || (uint32_t)n > sp - f->sp)
            n = 0;
        as_obj *r = as_record();
        for (int32_t i = 0; i + 1 < n; i += 2) {
            as_obj *e = stack[sp - (uint32_t)n + (uint32_t)i + 1];
            if (e->kind == V_REF && !as_app_rooted(e))
                e = as_deref(e);
            if (!e)
                return false;
            as_record_set(r, stack[sp - (uint32_t)n + (uint32_t)i], e);
        }
        sp -= (uint32_t)n;
        push(r);
        return true;
    }
    case 0x10: /* Continue */
    case 0x4A: /* PositionalContinue */
        return continue_op(f, op, operand(f));
    case 0x11: /* ObjectAliasQuote: `a reference to`, which GetData leaves as it is */
        a = pop();
        if (a->kind == V_REF) {
            v = as_new(V_REF);
            *v = (as_obj){ .kind = V_REF, .btype = a->btype, .gc_next = v->gc_next, .i = 1,
                           .a = a->a, .b = a->b, .c = a->c, .d = a->d };
            a = v;
        }
        push(a);
        return true;
    case 0x12: /* Tell */
    {
        operand(f);
        a = pop();
        if (a->kind == V_REF && !as_app_rooted(a))
            a = as_deref(a);
        if (!a)
            return false;
        block *bl = push_block(BLK_TELL);
        bl->v = a;
        return true;
    }
    case 0x13: { /* Consider: considering, then ignoring */
        operand(f);
        as_obj *ign = pop(), *cons = pop();
        bool cs = considering_case();
        for (int k = 0; k < 2; k++) {
            as_obj *l = k ? ign : cons;
            for (uint32_t i = 0; l->kind == V_LIST && i < l->n; i++)
                if (l->items[i]->kind == V_CONST && (uint32_t)l->items[i]->code == T("case"))
                    cs = k == 0;
        }
        block *bl = push_block(BLK_CONSIDER);
        bl->case_sensitive = cs;
        return true;
    }
    case 0x14: { /* ErrorHandler */
        uint32_t t = jump_target(f);
        block *bl = push_block(BLK_TRY);
        bl->target = t;
        return true;
    }
    case 0x15: /* Error */
        return error_op();
    case 0x16: { /* Exit */
        block *bl = innermost(BLK_LOOP);
        if (!bl)
            return as_raise(asErrCorruptData, NULL, "An exit outside a loop.") != NULL;
        exit_loop(f, bl);
        return true;
    }
    case 0x17: { /* LinkRepeat */
        uint32_t t = jump_target(f);
        block *bl = push_block(BLK_LOOP);
        bl->target = t;
        return true;
    }
    case 0x18: /* RepeatNTimes */
    case 0x19: /* RepeatWhile */
    case 0x1A: /* RepeatUntil */
        return repeat_op(f, op, 0);
    case 0x1B: /* RepeatInCollection */
    case 0x1C: /* RepeatInRange */
        return repeat_op(f, op, operand(f));
    case 0x1D: { /* TestIf */
        uint32_t t = jump_target(f);
        a = as_deref(pop());
        bool x;
        if (!a)
            return false;
        if (!as_truth(a, &x))
            return cant_make(a, T("bool")) != NULL;
        if (!x)
            f->pc = t;
        return true;
    }
    case 0x1E: /* Add */
    case 0x1F: /* Subtract */
    case 0x20: /* Multiply */
    case 0x21: /* Divide */
    case 0x22: /* Quotient */
    case 0x23: /* Remainder */
    case 0x24: /* Power */
        b = as_deref(pop());
        a = as_deref(pop());
        if (!a || !b)
            return false;
        v = arith(op - 0x1E, a, b);
        if (!v)
            return false;
        push(v);
        return true;
    case 0x25: /* Concatenate */
        b = as_deref(pop());
        a = as_deref(pop());
        if (!a || !b)
            return false;
        v = concat(a, b);
        if (!v)
            return false;
        push(v);
        return true;
    case 0x26: /* Coerce */
        v = coerce_op();
        if (!v)
            return false;
        push(v);
        return true;
    case 0x27: /* Negate */
        a = as_deref(pop());
        if (!a)
            return false;
        v = arith(1, as_int(0), a);
        if (!v)
            return false;
        push(v);
        return true;
    case 0x28: /* GetData */
    case 0x45:
        a = pop();
        if (a->kind == V_REF && a->i) { /* a reference to: the reference itself */
            v = as_new(V_REF);
            *v = (as_obj){ .kind = V_REF, .btype = a->btype, .gc_next = v->gc_next, .a = a->a, .b = a->b,
                           .c = a->c, .d = a->d };
            push(v);
            return true;
        }
        v = as_deref(a);
        if (!v)
            return false;
        push(v);
        return true;
    case 0x29: /* PushMe */
        push(f->me);
        return true;
    case 0x2A: /* PushIt */
        push(current_target());
        return true;
    case 0x2B: /* PositionalMessageSend */
        return positional_send(f, operand(f));
    case 0x2C: case 0x2D: case 0x2E: case 0x2F: case 0x30: case 0x31:
    case 0x32: case 0x33: case 0x34: case 0x35: case 0x36: case 0x37: /* MakeObjectAlias */
        v = make_ref(op);
        if (!v)
            return false;
        push(v);
        return true;
    case 0x38: case 0x39: case 0x3A: case 0x3B: case 0x3C: case 0x3D: case 0x3E: case 0x3F:
    case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: /* MakeComp: a filter's terms */
        v = make_test(op);
        if (!v)
            return false;
        push(v);
        return true;
    case 0x46: /* SetData */
    case 0x47: { /* CopyData */
        as_obj *target = pop();
        v = pop();
        if (v->kind == V_REF && !as_app_rooted(v))
            v = as_deref(v);
        if (!v)
            return false;
        if (op == 0x47)
            v = as_clone(v);
        if (!set_ref(target, v))
            return false;
        push(v);
        return true;
    }
    case 0x4F: /* StoreResult */
        f->result = pop();
        return true;
    case 0x50: /* GetResult */
        push(f->result);
        return true;
    case 0x51: /* Clone */
        a = as_deref(pop());
        if (!a)
            return false;
        push(as_clone(a));
        return true;
    case 0x55: { /* EndTell */
        block *bl = innermost(BLK_TELL);
        if (bl)
            nblocks = (uint32_t)(bl - blocks);
        return true;
    }
    case 0x56: { /* EndConsider */
        block *bl = innermost(BLK_CONSIDER);
        if (bl)
            nblocks = (uint32_t)(bl - blocks);
        return true;
    }
    case 0x57: { /* EndErrorHandler: the try's body ended without an error */
        uint32_t t = jump_target(f);
        block *bl = innermost(BLK_TRY);
        if (bl)
            nblocks = (uint32_t)(bl - blocks);
        f->pc = t;
        return true;
    }
    case 0x58: { /* HandleError: on error's variables */
        uint32_t m = operand(f), r = operand(f);
        as_obj *mv = lit(f, m), *rv = lit(f, r);
        if (!mv || !rv)
            return false;
        set_named(f, mv, as_cstr(as_last_error.message)); /* nil and values name nothing */
        if (rv->kind == V_RECORD) {
            for (uint32_t i = 0; i < rv->n; i++) {
                uint32_t code = rv->keys[i]->kind == V_CONST ? (uint32_t)rv->keys[i]->code : 0;
                as_obj *val = code == T("errn")   ? as_int(as_last_error.number)
                              : code == T("erob") ? (caught_offending ? caught_offending : as_missing())
                              : code == T("ptlr") ? (caught_partial ? caught_partial : as_missing())
                                                  : as_missing();
                set_named(f, rv->items[i], val);
            }
        }
        return true;
    }
    case 0x59: /* Jump */
        f->pc = jump_target(f);
        return true;
    case 0x5A: /* Pop */
        pop();
        return true;
    case 0x5B: /* Dup */
        a = pop();
        push(a);
        push(a);
        return true;
    case 0x5C: /* GCSwap */
        b = pop();
        a = pop();
        push(b);
        push(a);
        return true;
    case 0x5D: /* PushVariableExtended */
        v = get_local(f, operand(f));
        if (!v)
            return false;
        push(v);
        return true;
    case 0x5E: /* PopVariableExtended */
        a = pop();
        push(a);
        return set_local(f, operand(f), a);
    case 0x5F: /* PushGlobalExtended */
        a = lit(f, operand(f));
        if (!a || !(v = get_global(f, a)))
            return false;
        push(v);
        return true;
    case 0x60: /* PopGlobalExtended */
        a = lit(f, operand(f));
        if (!a)
            return false;
        b = pop();
        push(b);
        set_global(f, a, b);
        return true;
    case 0x61: /* PushLiteralExtended */
        a = lit(f, operand(f));
        if (!a)
            return false;
        push(a->kind == V_LIST || a->kind == V_RECORD ? as_clone(a) : a);
        return true;
    case 0x62: /* PushParentVariable */
    case 0x63: { /* PopParentVariable: a property of the script (level 1) or of one it is in */
        uint32_t level = operand(f), index = operand(f);
        as_obj *s = f->script;
        for (uint32_t k = 1; k < level && s && s->kind == V_SCRIPT; k++)
            s = s->e;
        if (!s || s->kind != V_SCRIPT || index >= s->b->n)
            return as_raise(asErrCorruptData, NULL, "The script refers to property %u, which it doesn't have.", index) != NULL;
        if (op == 0x62) {
            push(s->b->items[index]);
        } else {
            a = pop();
            push(a);
            s->b->items[index] = a;
        }
        return true;
    }
    case 0x64: /* PushParent: the parent of the script whose handler runs */
        push(as_script_parent(f->script));
        return true;
    case 0x4B: { /* a script object's definition: its handler runs, making it */
        a = lit(f, operand(f));
        if (!a)
            return false;
        if (a->kind != V_HANDLER)
            return as_raise(asErrCorruptData, a, "A script object's definition isn't a handler.") != NULL;
        if (!enter_as(f->script, f->me, a, NULL, 0))
            return false;
        top()->init = true;
        return true;
    }
    case 0x53: { /* the script object defined, under its name */
        as_obj *so = pop();
        pop(); /* its statement */
        as_obj *name = pop();
        if (so->kind == V_SCRIPT && name->kind == V_IDENT)
            so->nm = name;
        push(so);
        return true;
    }
    case 0x4C: { /* a handler of the script object being defined */
        a = lit(f, operand(f));
        if (!a)
            return false;
        if (a->kind != V_HANDLER)
            return as_raise(asErrCorruptData, a, "A script object's handler isn't one.") != NULL;
        for (uint32_t i = 0; f->handler && i < f->handler->n && i < f->nlocals; i++) {
            as_obj *n = f->handler->items[i];
            if (n && n->kind == a->a->kind &&
                (n->kind == V_EVENT ? n->ev[0] == a->a->ev[0] && n->ev[1] == a->a->ev[1] : key_eq(n, a->a))) {
                f->locals[i] = a;
                push(a);
                return true;
            }
        }
        return as_raise(asErrCorruptData, a, "A script object's handler has no place in it.") != NULL;
    }
    case 0x4E: { /* a property of the script object being defined, by name (its parent) */
        a = lit(f, operand(f));
        if (!a)
            return false;
        b = pop();
        push(b);
        for (uint32_t i = 0; f->handler && i < f->handler->n && i < f->nlocals; i++)
            if (f->handler->items[i] && key_eq(f->handler->items[i], a)) {
                f->locals[i] = b;
                return true;
            }
        set_global(f, a, b);
        return true;
    }
    case 0x65: /* PushTrue */
        push(as_bool(true));
        return true;
    case 0x66: /* PushFalse */
        push(as_bool(false));
        return true;
    case 0x67: /* PushEmpty */
        push(as_list(0));
        return true;
    case 0x68: /* PushUndefined */
        push(as_undef());
        return true;
    case 0x69: /* PushMinus1 */
    case 0x6A: /* Push0 */
    case 0x6B: /* Push1 */
    case 0x6C: /* Push2 */
    case 0x6D: /* Push3 */
        push(as_int(op - 0x6A));
        return true;
    case 0x6E: /* BeginTimeout */
        pop();
        push_block(BLK_TIMEOUT);
        return true;
    case 0x6F: { /* EndTimeout */
        block *bl = innermost(BLK_TIMEOUT);
        if (bl)
            nblocks = (uint32_t)(bl - blocks);
        return true;
    }
    case 0x70: /* BeginTransaction */
        push_block(BLK_TRANSACTION);
        return true;
    case 0x71: { /* EndTransaction */
        block *bl = innermost(BLK_TRANSACTION);
        if (bl)
            nblocks = (uint32_t)(bl - blocks);
        return true;
    }
    }
    if (op >= 0xA0 && op <= 0xAF) { /* PushVariable */
        v = get_local(f, op & 0xF);
        if (!v)
            return false;
        push(v);
        return true;
    }
    if (op >= 0xB0 && op <= 0xBF) { /* PopVariable: stores, leaving the value */
        a = pop();
        push(a);
        return set_local(f, op & 0xF, a);
    }
    if (op >= 0xC0 && op <= 0xCF) { /* PushGlobal */
        a = lit(f, op & 0xF);
        if (!a || !(v = get_global(f, a)))
            return false;
        push(v);
        return true;
    }
    if (op >= 0xD0 && op <= 0xDF) { /* PopGlobal */
        a = lit(f, op & 0xF);
        if (!a)
            return false;
        b = pop();
        push(b);
        set_global(f, a, b);
        return true;
    }
    if (op >= 0xE0) { /* PushLiteral */
        a = lit(f, op & 0x1F);
        if (!a)
            return false;
        push(a->kind == V_LIST || a->kind == V_RECORD ? as_clone(a) : a);
        return true;
    }
    /* Script objects (DefineActor ...), filters (whose) and the rest that
     * no script we have uses yet. */
    LOGF(LOG_UNIMPL, "AppleScript: instruction %02X at %04X isn't supported\n", op, f->pc - 1);
    return as_raise(asErrUnsupported, NULL, "This script uses something our AppleScript can't do yet (instruction %02X).",
                    op) != NULL;
}

/* ---------------------------------------------------------------------- */
/* Calls from outside */

static as_obj *call(as_obj *script, as_obj *me, as_obj *h, as_obj **args, uint32_t n)
{
    error_pending = error_abort = false;
    uint32_t base = nframes, saved_sp = sp, saved_blk = nblocks;
    if (!enter_as(script, me, h, args, n))
        return NULL;
    as_obj *r = run(base);
    sp = saved_sp;
    nblocks = saved_blk;
    return r;
}

as_obj *as_call_event(as_obj *script, uint32_t cls, uint32_t id, as_obj *direct, bool *found)
{
    as_obj *owner = NULL;
    as_obj *h = find_event_handler_in(script, cls, id, &owner);
    *found = h != NULL;
    if (!h)
        return NULL;
    as_obj *args[1] = { direct ? direct : as_undef() };
    return call(owner, script, h, args, h->i == 2 ? 1 : 0);
}

as_obj *as_call_named(as_obj *script, const char *name, as_obj *args, bool *found)
{
    as_obj *owner = NULL;
    as_obj *h = find_handler_in(script, as_ident(name), &owner);
    *found = h != NULL;
    if (!h)
        return NULL;
    return call(owner, script, h, args ? args->items : NULL, args ? args->n : 0);
}

uint32_t as_random(void)
{
    static uint64_t state;
    if (!state)
        state = (g_cpu ? g_cpu->icount : 0) ^ 0x9E3779B97F4A7C15ull ^ (uint64_t)rd32(LM_Ticks) << 17;
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return (uint32_t)(state >> 11);
}

/* ---------------------------------------------------------------------- */
/* IDs (OSAID) and the public calls */

typedef struct {
    as_obj *v;
    uint8_t *data; /* a loaded script's data, for OSAStore */
    size_t len;
} id_slot;

static id_slot *ids;
static uint32_t nids;

static uint32_t new_id(as_obj *v)
{
    if (!v)
        return 0;
    for (uint32_t i = 0; i < nids; i++)
        if (!ids[i].v) {
            ids[i].v = v;
            as_pin(v);
            return i + 1;
        }
    ids = bb_realloc(ids, (nids + 1) * sizeof *ids, BB_TAG(id_slot));
    ids[nids] = (id_slot){ v, NULL, 0 };
    as_pin(v);
    return ++nids;
}

static as_obj *of_id(uint32_t id) { return id && id <= nids ? ids[id - 1].v : NULL; }

void as_reset(void)
{
    for (uint32_t i = 0; i < nids; i++)
        bb_free(ids[i].data);
    bb_free(ids);
    ids = NULL;
    nids = 0;
    while (nframes)
        leave();
    sp = nblocks = 0;
    npinned = 0;
    delimiters = NULL;
    caught_offending = caught_partial = NULL;
    as_clear_error();
    as_quit_requested = false;
    s_undef = s_null = s_missing = s_true = s_false = NULL;
    as_collect();
    instructions = 0;
}

int32_t as_load_script(const uint8_t *data, size_t len, uint32_t *id_out)
{
    char err[160];
    as_clear_error();
    as_obj *s = as_fasload(data, len, err, sizeof err);
    *id_out = 0;
    if (!s) {
        as_raise(asErrCorruptData, NULL, "The script's data is damaged (%s).", err);
        LOGF(LOG_UNIMPL, "AppleScript: can't load a script: %s\n", err);
        return asErrCorruptData;
    }
    *id_out = new_id(s);
    ids[*id_out - 1].data = bb_malloc(len ? len : 1, BB_BYTES);
    memcpy(ids[*id_out - 1].data, data, len);
    ids[*id_out - 1].len = len;
    return 0;
}

/* The source range of the last compile error (OSAScriptError's
 * kOSAErrorRange): none after a run. */
static struct {
    bool set;
    uint32_t start, end;
} compile_range;

bool as_error_range(uint32_t *start, uint32_t *end)
{
    *start = compile_range.start;
    *end = compile_range.end;
    return compile_range.set;
}

int32_t as_compile_script(const uint8_t *src, size_t n, uint32_t *id_inout)
{
    as_clear_error();
    compile_range.set = false;
    as_parse_error pe;
    as_obj *s = as_compile(src, n, &pe);
    if (!s) {
        as_raise(pe.number, NULL, "%s", pe.message);
        compile_range.set = true;
        compile_range.start = pe.start;
        compile_range.end = pe.end;
        return pe.number;
    }
    /* Written as AppleScript writes it and read back: what runs is what is
     * stored, and OSAStore has its data. */
    char err[160];
    size_t len;
    uint8_t *data = as_fasdump(s, NULL, 0, &len, err, sizeof err);
    as_obj *loaded = data ? as_fasload(data, len, err, sizeof err) : NULL;
    if (!loaded) {
        bb_free(data);
        as_raise(asErrUnsupported, NULL, "The compiled script can't be written (%s).", err);
        return asErrUnsupported;
    }
    uint32_t id = *id_inout && *id_inout <= nids && ids[*id_inout - 1].v ? *id_inout : 0;
    if (id) {
        /* compiled into an existing script ID: it is replaced */
        as_unpin(ids[id - 1].v);
        bb_free(ids[id - 1].data);
        ids[id - 1].v = loaded;
        as_pin(loaded);
    } else {
        id = new_id(loaded);
    }
    ids[id - 1].data = data;
    ids[id - 1].len = len;
    *id_inout = id;
    return 0;
}

/* A script's source (decompiled), or a value as source; bb_host_malloc'd. */
char *as_source_text(uint32_t id, size_t *len)
{
    as_obj *v = of_id(id);
    if (!v)
        return NULL;
    char why[160];
    char *s = as_source_of(v, len, why, sizeof why, false);
    if (!s)
        LOGF(LOG_UNIMPL, "AppleScript: can't decompile the script: %s\n", why);
    return s;
}

const uint8_t *as_script_data(uint32_t id, size_t *len)
{
    if (!id || id > nids || !ids[id - 1].data)
        return NULL;
    *len = ids[id - 1].len;
    return ids[id - 1].data;
}

/* A script or value written (as_fasdump): 0 or errOSACorruptData's kin;
 * *changed when it differs from the data the script was loaded from. */
static int32_t dump(uint32_t id, uint8_t **data, size_t *len, bool *changed)
{
    as_obj *v = of_id(id);
    *data = NULL;
    *len = 0;
    *changed = false;
    if (!v)
        return -1751; /* errOSAInvalidID */
    char err[160];
    const uint8_t *orig = v->kind == V_SCRIPT ? ids[id - 1].data : NULL;
    size_t olen = orig ? ids[id - 1].len : 0;
    if (v->kind == V_SCRIPT && !orig)
        return -1751;
    *data = as_fasdump(v, orig, olen, len, err, sizeof err);
    if (!*data) {
        LOGF(LOG_UNIMPL, "AppleScript: can't write the script: %s\n", err);
        return asErrUnsupported;
    }
    *changed = !orig || *len != olen || memcmp(*data, orig, olen);
    return 0;
}

int32_t as_store_script(uint32_t id, uint8_t **data, size_t *len, bool *changed)
{
    int32_t err = dump(id, data, len, changed);
    if (!err && *changed && ids[id - 1].data) {
        /* What is stored is the script's own from now on. */
        bb_free(ids[id - 1].data);
        ids[id - 1].data = bb_malloc(*len, BB_BYTES);
        memcpy(ids[id - 1].data, *data, *len);
        ids[id - 1].len = *len;
    }
    return err;
}

bool as_script_modified(uint32_t id)
{
    uint8_t *data;
    size_t len;
    bool changed;
    as_obj *v = of_id(id);
    if (!v || v->kind != V_SCRIPT || dump(id, &data, &len, &changed))
        return false;
    bb_free(data);
    return changed;
}

bool as_is_script(uint32_t id)
{
    as_obj *v = of_id(id);
    return v && v->kind == V_SCRIPT;
}

static int32_t finish_call(as_obj *r, uint32_t *result)
{
    if (result)
        *result = 0;
    if (!r) {
        if (!as_last_error.number)
            as_raise(asErrUnsupported, NULL, NULL);
        error_pending = false;
        return as_last_error.number;
    }
    if (result && r->kind != V_UNDEF)
        *result = new_id(r);
    return 0;
}

int32_t as_run_event(uint32_t id, uint32_t cls, uint32_t eid, uint32_t direct, uint32_t *result, int *found)
{
    as_obj *s = of_id(id);
    bool f = false;
    as_clear_error();
    if (result)
        *result = 0;
    if (!s || s->kind != V_SCRIPT) {
        if (found)
            *found = 0;
        return -1751; /* errOSAInvalidID */
    }
    as_obj *r = as_call_event(s, cls, eid, direct ? of_id(direct) : NULL, &f);
    if (found)
        *found = f;
    if (!f)
        return 0;
    return finish_call(r, result);
}

int32_t as_run_script(uint32_t id, uint32_t *result)
{
    as_obj *v = of_id(id);
    if (v && v->kind != V_SCRIPT) {
        /* A value runs to itself. */
        if (result)
            *result = new_id(v);
        return 0;
    }
    int found;
    int32_t err = as_run_event(id, T("aevt"), T("oapp"), 0, result, &found);
    return err;
}

int32_t as_run_idle(uint32_t id, int *found)
{
    uint32_t r = 0;
    int32_t err = as_run_event(id, T("misc"), T("idle"), 0, &r, found);
    if (err)
        return err;
    double d;
    bool is_int;
    as_obj *v = of_id(r);
    int32_t secs = v && as_to_number(v, &d, &is_int) && d > 0 ? (int32_t)d : 30;
    if (r)
        as_dispose(r);
    return secs;
}

int32_t as_display(uint32_t id, char *out, size_t cap)
{
    as_obj *v = of_id(id);
    if (!v)
        return -1751;
    as_show(v, out, cap);
    return 0;
}

void as_dispose(uint32_t id)
{
    if (!id || id > nids || !ids[id - 1].v)
        return;
    as_unpin(ids[id - 1].v);
    ids[id - 1].v = NULL;
    bb_free(ids[id - 1].data);
    ids[id - 1].data = NULL;
}

uint32_t as_copy_id(uint32_t id)
{
    as_obj *v = of_id(id);
    if (!v)
        return 0;
    uint32_t n = new_id(v);
    size_t len;
    const uint8_t *d = as_script_data(id, &len);
    if (d) {
        ids[n - 1].data = bb_malloc(len, BB_BYTES);
        memcpy(ids[n - 1].data, d, len);
        ids[n - 1].len = len;
    }
    return n;
}

uint32_t as_new_text(const char *s) { return new_id(as_cstr(s)); }
uint32_t as_new_int(int32_t v) { return new_id(as_int(v)); }
uint32_t as_new_from_desc(uint32_t desc) { return new_id(as_from_desc(desc)); }

int16_t as_coerce_to_desc(uint32_t id, uint32_t type, uint32_t out)
{
    as_obj *v = of_id(id);
    if (!v)
        return -1751; /* errOSAInvalidID */
    if (!as_to_desc(v, out))
        return -1700; /* errAECoercionFail */
    if (type == T("****") || type == rd32(out))
        return 0;
    gaddr tmp = tb_NewPtr(8, false, true);
    gmemcpy(tmp, out, 8);
    int16_t err = tb_AECoerceDesc(tmp, (int32_t)type, out);
    tb_AEDisposeDesc(tmp);
    tb_DisposePtr(tmp);
    return err;
}
int32_t as_error_number(void) { return as_last_error.number; }
const char *as_error_message(void) { return as_last_error.message; }
uint64_t as_instructions(void) { return instructions; }

/* ---------------------------------------------------------------------- */
/* Contexts (ASDebugging.h): a script object's properties and handlers,
 * by name, as OSAGetProperty and its kin reach them. */

enum { ctxInvalidID = -1751, ctxNoSuchObject = -1728 };

static as_obj *context_of(uint32_t id)
{
    as_obj *s = of_id(id);
    return s && s->kind == V_SCRIPT ? s : NULL;
}

/* The names of the properties (handlers: false) or the handlers, in a
 * list of text; the list's value ID. */
int32_t as_context_names(uint32_t ctx, bool handlers, uint32_t *list_id)
{
    as_obj *s = context_of(ctx);
    *list_id = 0;
    if (!s)
        return ctxInvalidID;
    as_obj *l = as_list(s->a->n);
    for (uint32_t i = 0; i < s->a->n; i++) {
        as_obj *n = s->a->items[i];
        bool is_handler = s->b->items[i]->kind == V_HANDLER;
        if (n->kind == V_IDENT && is_handler == handlers)
            as_list_push(l, as_text(n->bytes, n->n));
    }
    if (!handlers) /* the script's globals are properties of it too */
        for (uint32_t i = 0; i < s->c->n; i++)
            if (s->c->keys[i]->kind == V_IDENT)
                as_list_push(l, as_text(s->c->keys[i]->bytes, s->c->keys[i]->n));
    *list_id = new_id(l);
    return 0;
}

/* A property or handler by name: its value's ID. */
int32_t as_context_get(uint32_t ctx, const uint8_t *name, size_t n, bool handler, uint32_t *value_id)
{
    as_obj *s = context_of(ctx);
    *value_id = 0;
    if (!s)
        return ctxInvalidID;
    as_obj *key = as_new(V_IDENT);
    key->n = (uint32_t)n;
    key->bytes = bb_malloc(n ? n : 1, BB_BYTES);
    memcpy(key->bytes, name, n);
    as_obj *v = script_property(s, key);
    if (!v && !handler)
        v = as_record_get(s->c, key);
    bb_free(key->bytes);
    key->bytes = NULL;
    if (!v || (v->kind == V_HANDLER) != handler)
        return ctxNoSuchObject;
    *value_id = new_id(v);
    return 0;
}

/* Set one (a handler's value is a handler value); a name the context
 * lacks is defined unless dont_define. */
int32_t as_context_set(uint32_t ctx, const uint8_t *name, size_t n, bool handler, uint32_t value_id, bool dont_define)
{
    as_obj *s = context_of(ctx), *v = of_id(value_id);
    if (!s || !v)
        return ctxInvalidID;
    if (handler != (v->kind == V_HANDLER))
        return -1700; /* errAECoercionFail: not a handler / a handler where a value goes */
    as_obj *key = as_ident("");
    bb_free(key->bytes);
    key->n = (uint32_t)n;
    key->bytes = bb_malloc(n ? n : 1, BB_BYTES);
    memcpy(key->bytes, name, n);
    for (uint32_t i = 0; i < s->a->n; i++)
        if (s->a->items[i]->kind == V_IDENT && key_eq(s->a->items[i], key)) {
            s->b->items[i] = v;
            return 0;
        }
    if (!handler) {
        int at = record_find(s->c, key);
        if (at >= 0) {
            s->c->items[at] = v;
            return 0;
        }
    }
    if (dont_define)
        return ctxNoSuchObject;
    as_list_push(s->a, key);
    as_list_push(s->b, v);
    return 0;
}

size_t as_list_length(uint32_t id)
{
    as_obj *l = of_id(id);
    return l && l->kind == V_LIST ? l->n : 0;
}

size_t as_list_text(uint32_t id, size_t i, const uint8_t **text)
{
    as_obj *l = of_id(id);
    *text = NULL;
    if (!l || l->kind != V_LIST || i >= l->n || l->items[i]->kind != V_TEXT)
        return 0;
    *text = l->items[i]->bytes;
    return l->items[i]->n;
}

/* OSACopyScript: a script object of its own, with its properties' values copied. */
uint32_t as_copy_script(uint32_t id)
{
    as_obj *s = of_id(id);
    if (!s || s->kind != V_SCRIPT)
        return 0;
    uint32_t out = new_id(as_clone(s));
    size_t len;
    const uint8_t *d = as_script_data(id, &len);
    if (d) {
        ids[out - 1].data = bb_malloc(len, BB_BYTES);
        memcpy(ids[out - 1].data, d, len);
        ids[out - 1].len = len;
    }
    return out;
}

/* ---------------------------------------------------------------------- */
/* Script objects as compiled scripts (load script, store script) */

as_obj *as_script_from_data(const uint8_t *data, size_t len)
{
    char err[160];
    as_obj *s = as_fasload(data, len, err, sizeof err);
    if (!s)
        return as_raise(asErrCorruptData, NULL, "The script's data is damaged (%s).", err);
    if (s->kind == V_SCRIPT) {
        s->d = as_new(V_BYTES);
        set_bytes(s->d, data, len);
    }
    return s;
}

uint8_t *as_script_to_data(as_obj *v, size_t *len)
{
    char err[160];
    bool own = v->kind == V_SCRIPT && v->d && v->d->kind == V_BYTES;
    uint8_t *out = as_fasdump(v, own ? v->d->bytes : NULL, own ? v->d->n : 0, len, err, sizeof err);
    if (!out) {
        char s[64];
        as_show(v, s, sizeof s);
        as_raise(asErrUnsupported, v, "Can't store %s (%s).", s, err);
    }
    return out;
}

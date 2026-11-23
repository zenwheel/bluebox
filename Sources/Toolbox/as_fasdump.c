/*
 * AppleScript, our own runtime (M14): the writer for compiled scripts, the
 * other half of the loader in applescript.c (FasLoad).  AppleScript writes
 * a script back, with its properties' and globals' current values, when
 * an applet quits and when a program stores it (OSAStore); this does the
 * same, in the format the loader reads.
 *
 * A script is written from the data it was loaded from: that data is read
 * again as a graph of objects (each object's header and bytes as they
 * were, and its references to others), the properties whose values
 * changed get new objects, globals the script made get a name and a value
 * each, and the graph is written out as AppleScript writes one: each
 * object at its first reference, right after the references of the object
 * that holds it, numbered as the references are written (positive numbers
 * for what can be shared, negative for the rest, counting from 1 and -1).
 * Every AppleScript 1.1-1.4 script in the corpus comes out the same,
 * byte for byte, when written so unchanged; AppleScript 1.0's numbering
 * differs, and those keep their numbers, the new objects numbered after
 * them.  Handlers and anything else not changed are written as they were.
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "as_internal.h"
#include "tb_internal.h"

#define T(s) fourcc(s)

/* ---------------------------------------------------------------------- */
/* The graph */

typedef struct rnode rnode;
struct rnode {
    uint8_t index;
    int16_t ref;          /* as read; for a new object, its sign */
    uint16_t size;
    const uint8_t *pre;   /* the bytes after the header besides the references */
    uint32_t npre;
    rnode **kids;         /* NULL: no object (ref 0, or one the data left out) */
    int16_t *kref;        /* such a reference's number */
    uint32_t nkids, kcap;
    int16_t out;          /* its number as written */
    bool numbered, emitted, built;
    rnode *all;           /* every node, to free them */
};

typedef struct {
    rnode *all;
    uint8_t *own;         /* bytes the new objects hold */
    size_t nown, own_cap;
} graph;

static rnode *node_new(graph *g, uint8_t index, int16_t ref, uint16_t size)
{
    rnode *n = bb_host_calloc(1, sizeof *n);
    n->index = index;
    n->ref = ref;
    n->size = size;
    n->all = g->all;
    g->all = n;
    return n;
}

static void kid_add(rnode *n, rnode *k, int16_t ref)
{
    if (n->nkids == n->kcap) {
        n->kcap = n->kcap ? n->kcap * 2 : 4;
        n->kids = bb_host_realloc(n->kids, n->kcap * sizeof *n->kids);
        n->kref = bb_host_realloc(n->kref, n->kcap * sizeof *n->kref);
    }
    n->kids[n->nkids] = k;
    n->kref[n->nkids++] = ref;
}

static void graph_free(graph *g)
{
    while (g->all) {
        rnode *n = g->all;
        g->all = n->all;
        bb_host_free(n->kids);
        bb_host_free(n->kref);
        if (n->built)
            bb_host_free((void *)n->pre);
        bb_host_free(n);
    }
}

/* ---------------------------------------------------------------------- */
/* Reading the graph: as the loader reads the data (fas_load and fas_body),
 * keeping every object's bytes. */

typedef struct {
    graph *g;
    const uint8_t *p;
    size_t len, pos;
    bool bad;
    rnode **table;        /* objects by their (positive) reference */
    bool reuse;
    int index, ref, size;
    int mismatches, depth;
} reader;

static bool rd_need(reader *r, size_t n)
{
    if (r->bad || r->pos + n > r->len) {
        r->bad = true;
        return false;
    }
    return true;
}

static uint32_t rd_u8(reader *r) { return rd_need(r, 1) ? r->p[r->pos++] : 0; }

static uint32_t rd_u16(reader *r)
{
    if (!rd_need(r, 2))
        return 0;
    uint32_t v = (uint32_t)r->p[r->pos] << 8 | r->p[r->pos + 1];
    r->pos += 2;
    return v;
}

static void rd_skip(reader *r, size_t n)
{
    if (rd_need(r, n))
        r->pos += n;
}

static void rd_register(reader *r, rnode *n)
{
    if (n->ref > 0 && !r->table[n->ref])
        r->table[n->ref] = n;
}

static rnode *rd_load(reader *r, int num, bool *missing);

static void rd_kids(reader *r, rnode *n, int count)
{
    int16_t *refs = bb_host_malloc((size_t)(count ? count : 1) * sizeof *refs);
    for (int i = 0; i < count; i++)
        refs[i] = (int16_t)rd_u16(r);
    for (int i = 0; i < count && !r->bad; i++) {
        rnode *k = NULL;
        if (refs[i] > 0 && r->table[refs[i]])
            k = r->table[refs[i]];
        else if (refs[i] != 0) {
            bool missing;
            k = rd_load(r, refs[i], &missing);
        }
        kid_add(n, k, refs[i]);
    }
    bb_host_free(refs);
}

static rnode *rd_body(reader *r, int index, int ref, int size)
{
    rnode *n = node_new(r->g, (uint8_t)index, (int16_t)ref, (uint16_t)size);
    size_t start = r->pos;
    switch (index) {
    case 4:
    case 14: { /* a value block: its type, then its references */
        int btype = (int)rd_u8(r);
        n->pre = r->p + start;
        n->npre = 1;
        if (!(size == 0 && btype == 15))
            rd_kids(r, n, size);
        rd_register(r, n);
        return n;
    }
    case 2: /* a list's pair */
        if (size == 2)
            rd_kids(r, n, 2);
        return n;
    case 6: /* a record's binding */
        rd_register(r, n);
        if (size == 3)
            rd_kids(r, n, 3);
        return n;
    case 13: /* a statement */
        rd_skip(r, 7);
        n->pre = r->p + start;
        n->npre = 7;
        rd_register(r, n);
        rd_kids(r, n, size);
        return n;
    case 16: /* a pointer block */
        rd_kids(r, n, size);
        rd_register(r, n);
        return n;
    case 1:
        rd_skip(r, size ? 8 : 0);
        break;
    case 3:
    case 9:
        break;
    case 7:
        rd_skip(r, 4);
        break;
    case 8:
        rd_skip(r, 8);
        break;
    case 10:
    case 15:
        rd_skip(r, 1 + (size_t)size);
        break;
    case 11:
        rd_skip(r, 1);
        rd_skip(r, rd_u16(r));
        rd_skip(r, rd_u16(r));
        break;
    case 12:
        rd_skip(r, rd_u16(r));
        rd_skip(r, rd_u16(r));
        break;
    case 17:
        rd_skip(r, (size_t)size);
        break;
    case 18:
    case 19: {
        if (index == 18)
            rd_skip(r, 1);
        uint32_t hi = rd_u16(r);
        rd_skip(r, hi << 16 | rd_u16(r));
        break;
    }
    default:
        r->bad = true;
        return n;
    }
    n->pre = r->p + start;
    n->npre = (uint32_t)(r->pos - start);
    if (index != 2 && index != 7 && index != 10 && index != 11)
        rd_register(r, n);
    return n;
}

static rnode *rd_load(reader *r, int num, bool *missing)
{
    *missing = false;
    if (r->bad)
        return NULL;
    if (r->reuse)
        r->reuse = false;
    else {
        r->index = (int)rd_u8(r);
        r->ref = (int16_t)rd_u16(r);
        r->size = (int)rd_u16(r);
    }
    if (r->bad)
        return NULL;
    if (r->ref != num) {
        /* As the loader takes it: the object is missing, and this header
         * is the next one's. */
        r->reuse = true;
        *missing = true;
        if (++r->mismatches > 200)
            r->bad = true;
        return NULL;
    }
    if (++r->depth > 20000) {
        r->bad = true;
        return NULL;
    }
    rnode *n = rd_body(r, r->index, r->ref, r->size);
    r->depth--;
    return n;
}

/* The data's header (its version and anything before it), its root and
 * what follows the root (AppleScript's trailer); false if it isn't one. */
static bool graph_read(graph *g, const uint8_t *data, size_t len, size_t *head, rnode **root, size_t *tail)
{
    size_t pos = 0;
    if (len >= 2 && data[0] == '#' && data[1] == '!')
        while (pos < len && data[pos++] != '\n')
            ;
    if (pos + 12 > len || memcmp(data + pos, "FasdUAS ", 8))
        return false;
    pos += 12;
    if (memcmp(data + pos - 4, "1.10", 4) >= 0)
        pos += 4;
    if (pos > len)
        return false;
    reader r = { .g = g, .p = data, .len = len, .pos = pos };
    r.table = bb_host_calloc(32768, sizeof *r.table);
    bool missing;
    *root = rd_load(&r, 0, &missing);
    bb_host_free(r.table);
    if (r.bad || !*root)
        return false;
    *head = pos;
    *tail = r.pos;
    return true;
}

/* ---------------------------------------------------------------------- */
/* Writing the graph */

typedef struct {
    uint8_t *b;
    size_t n, cap;
    bool renumber;
    int next_pos, next_neg;
    bool overflow;
} writer;

static void put(writer *w, const void *p, size_t n)
{
    if (w->n + n > w->cap) {
        size_t cap = w->cap ? w->cap : 1024;
        while (cap < w->n + n)
            cap *= 2;
        w->b = bb_host_realloc(w->b, cap);
        w->cap = cap;
    }
    memcpy(w->b + w->n, p, n);
    w->n += n;
}

static void put16(writer *w, uint32_t v)
{
    uint8_t b[2] = { (uint8_t)(v >> 8), (uint8_t)v };
    put(w, b, 2);
}

/* An object's number, given when its first reference is written. */
static int16_t number(writer *w, rnode *n)
{
    if (n->numbered)
        return n->out;
    n->numbered = true;
    if (n->ref == 0)
        n->out = 0;
    else if (w->renumber || n->built) {
        if (n->ref > 0) {
            if (w->next_pos > 32767)
                w->overflow = true;
            n->out = (int16_t)w->next_pos++;
        } else {
            if (w->next_neg < -32767)
                w->overflow = true;
            n->out = (int16_t)w->next_neg--;
        }
    } else {
        n->out = n->ref;
    }
    return n->out;
}

static void emit(writer *w, rnode *n, int depth)
{
    if (depth > 20000) {
        w->overflow = true;
        return;
    }
    n->emitted = true;
    uint8_t h[1] = { n->index };
    put(w, h, 1);
    put16(w, (uint16_t)number(w, n));
    put16(w, n->size);
    if (n->npre)
        put(w, n->pre, n->npre);
    for (uint32_t i = 0; i < n->nkids; i++)
        put16(w, (uint16_t)(n->kids[i] ? number(w, n->kids[i]) : n->kref[i]));
    for (uint32_t i = 0; i < n->nkids; i++)
        if (n->kids[i] && !n->kids[i]->emitted)
            emit(w, n->kids[i], depth + 1);
}

static void reset_marks(graph *g)
{
    for (rnode *n = g->all; n; n = n->all)
        n->numbered = n->emitted = false;
}

/* The graph written between the original's header and trailer; NULL when
 * it can't be (too many objects). */
static uint8_t *graph_write(graph *g, rnode *root, bool renumber, int max_pos, int min_neg, const uint8_t *head,
                            size_t nhead, const uint8_t *tail, size_t ntail, size_t *len)
{
    reset_marks(g);
    writer w = { .renumber = renumber, .next_pos = renumber ? 1 : max_pos + 1, .next_neg = renumber ? -1 : min_neg - 1 };
    put(&w, head, nhead);
    root->numbered = true;
    root->out = 0;
    emit(&w, root, 0);
    put(&w, tail, ntail);
    if (w.overflow) {
        bb_host_free(w.b);
        return NULL;
    }
    *len = w.n;
    return w.b;
}

/* ---------------------------------------------------------------------- */
/* New objects for values */

static rnode *leaf(graph *g, uint8_t index, int sign, uint16_t size, const void *pre, size_t npre)
{
    rnode *n = node_new(g, index, (int16_t)sign, size);
    n->built = true;
    if (npre) {
        uint8_t *p = bb_host_malloc(npre);
        memcpy(p, pre, npre);
        n->pre = p;
        n->npre = (uint32_t)npre;
    }
    return n;
}

static rnode *block(graph *g, uint8_t btype)
{
    return leaf(g, 14, 1, 0, &btype, 1);
}

static void be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static rnode *const_node(graph *g, uint64_t code)
{
    uint8_t b[9];
    if (code >> 32) {
        b[0] = 11;
        be32(b + 1, (uint32_t)(code >> 32));
        be32(b + 5, (uint32_t)code);
        return leaf(g, 10, -1, 8, b, 9);
    }
    b[0] = 10;
    be32(b + 1, (uint32_t)code);
    return leaf(g, 10, -1, 4, b, 5);
}

static rnode *int_node(graph *g, int32_t v)
{
    if (v >= -32768 && v <= 32767)
        return leaf(g, 3, -1, (uint16_t)v, NULL, 0);
    uint8_t b[4];
    be32(b, (uint32_t)v);
    return leaf(g, 7, -1, 4, b, 4);
}

/* A user identifier: its name folded to lower case, then as written when
 * that differs. */
static rnode *ident_node(graph *g, const uint8_t *s, uint32_t n)
{
    if (n > 32000)
        return NULL;
    uint8_t *b = bb_host_malloc(5 + 2 * (size_t)n);
    bool same = true;
    b[0] = 0x30;
    b[1] = (uint8_t)(n >> 8);
    b[2] = (uint8_t)n;
    for (uint32_t i = 0; i < n; i++) {
        b[3 + i] = s[i] < 128 ? (uint8_t)tolower(s[i]) : s[i];
        same &= b[3 + i] == s[i];
    }
    uint32_t m = same ? 0 : n;
    b[3 + n] = (uint8_t)(m >> 8);
    b[4 + n] = (uint8_t)m;
    memcpy(b + 5 + n, s, m);
    rnode *r = leaf(g, 11, -1, (uint16_t)(4 + n + m), b, 5 + n + m);
    bb_host_free(b);
    return r;
}

/* Typed data as a descriptor: its type, four bytes of zero, its data. */
static rnode *desc_node(graph *g, uint32_t type, const uint8_t *d, uint32_t n)
{
    if (n > 65000)
        return NULL;
    uint8_t *b = bb_host_malloc(9 + (size_t)n);
    b[0] = 13;
    be32(b + 1, type);
    be32(b + 5, 0);
    if (n)
        memcpy(b + 9, d, n);
    rnode *r = leaf(g, 15, 1, (uint16_t)(8 + n), b, 9 + n);
    bb_host_free(b);
    return r;
}

/* The script's handlers by the value the script holds for each, and the
 * object each was read from (a handler kept in a property or a global). */
typedef struct {
    as_obj **values;
    rnode **nodes;
    uint32_t n;
} handler_map;

static rnode *value_node(graph *g, as_obj *v, const handler_map *hm, int depth)
{
    if (!v || depth > 100)
        return NULL;
    switch ((as_kind)v->kind) {
    case V_NULL:
        return leaf(g, 1, -1, 0, NULL, 0);
    case V_MISSING:
        return const_node(g, T("msng"));
    case V_BOOL:
        return const_node(g, (uint64_t)T("boov") << 32 | (v->i ? T("true") : T("fals")));
    case V_INT:
        return int_node(g, v->i);
    case V_REAL: {
        uint64_t bits;
        memcpy(&bits, &v->r, sizeof bits);
        uint8_t b[8];
        be32(b, (uint32_t)(bits >> 32));
        be32(b + 4, (uint32_t)bits);
        return leaf(g, 8, 1, 8, b, 8);
    }
    case V_TEXT: {
        if (v->n > 65000)
            return NULL;
        uint8_t *b = bb_host_malloc(6 + (size_t)v->n);
        b[0] = (uint8_t)(v->n >> 8);
        b[1] = (uint8_t)v->n;
        memcpy(b + 2, v->bytes, v->n);
        /* no style runs */
        b[2 + v->n] = 0;
        b[3 + v->n] = 2;
        b[4 + v->n] = 0;
        b[5 + v->n] = 0;
        rnode *r = leaf(g, 12, 1, (uint16_t)(6 + v->n), b, 6 + v->n);
        bb_host_free(b);
        return r;
    }
    case V_IDENT:
        return ident_node(g, v->bytes, v->n);
    case V_CONST:
        return const_node(g, v->code);
    case V_LIST: {
        /* a list: its count and a block of its items (none: null) */
        rnode *l = block(g, 4);
        rnode *items = v->n ? block(g, 0) : leaf(g, 1, -1, 0, NULL, 0);
        for (uint32_t i = 0; i < v->n; i++) {
            rnode *k = value_node(g, v->items[i], hm, depth + 1);
            if (!k)
                return NULL;
            kid_add(items, k, 0);
        }
        if (v->n) {
            if (v->n > 65535)
                return NULL;
            items->size = (uint16_t)v->n;
        }
        kid_add(l, int_node(g, (int32_t)v->n), 0);
        kid_add(l, items, 0);
        l->size = 2;
        return l;
    }
    case V_RECORD: {
        /* a chain of bindings (key, value, the next), ended by an empty one */
        rnode *first = NULL, *prev = NULL;
        for (uint32_t i = 0; i < v->n; i++) {
            as_obj *key = v->keys[i];
            rnode *k = key->kind == V_CONST ? const_node(g, key->code)
                       : key->kind == V_IDENT || key->kind == V_TEXT ? ident_node(g, key->bytes, key->n)
                                                                    : NULL;
            rnode *val = value_node(g, v->items[i], hm, depth + 1);
            if (!k || !val)
                return NULL;
            rnode *b = leaf(g, 6, 1, 3, NULL, 0);
            kid_add(b, k, 0);
            kid_add(b, val, 0);
            if (prev)
                kid_add(prev, b, 0);
            else
                first = b;
            prev = b;
        }
        rnode *end = leaf(g, 6, -1, 0, NULL, 0);
        if (prev)
            kid_add(prev, end, 0);
        return first ? first : end;
    }
    case V_DATE: {
        int64_t secs = (int64_t)v->r;
        uint8_t b[8];
        be32(b, (uint32_t)((uint64_t)secs >> 32));
        be32(b + 4, (uint32_t)secs);
        return desc_node(g, T("ldt "), b, 8);
    }
    case V_DESC:
        return desc_node(g, (uint32_t)v->code, v->bytes, v->n);
    case V_HANDLER:
        for (uint32_t i = 0; i < hm->n; i++)
            if (hm->values[i] == v)
                return hm->nodes[i];
        return NULL;
    default:
        /* applications, object specifiers, script objects made while
         * running: not written (the value read stays) */
        return NULL;
    }
}

/* ---------------------------------------------------------------------- */
/* Values compared as they would be written */

static bool same_value(as_obj *a, as_obj *b, int depth)
{
    if (a == b)
        return true;
    if (!a || !b || a->kind != b->kind || depth > 200)
        return false;
    switch ((as_kind)a->kind) {
    case V_UNDEF:
    case V_NULL:
    case V_MISSING:
        return true;
    case V_BOOL:
    case V_INT:
        return a->i == b->i;
    case V_REAL:
    case V_DATE:
        return !memcmp(&a->r, &b->r, sizeof a->r);
    case V_CONST:
        return a->code == b->code;
    case V_TEXT:
    case V_IDENT:
    case V_BYTES:
    case V_DESC:
        return a->code == b->code && a->n == b->n && (!a->n || !memcmp(a->bytes, b->bytes, a->n));
    case V_APP:
        return a->code == b->code && a->i == b->i && a->n == b->n && (!a->n || !memcmp(a->bytes, b->bytes, a->n)) &&
               same_value(a->a, b->a, depth + 1);
    case V_EVENT:
        return !memcmp(a->ev, b->ev, sizeof a->ev);
    case V_LIST:
    case V_VECTOR:
        if (a->n != b->n || a->btype != b->btype)
            return false;
        for (uint32_t i = 0; i < a->n; i++)
            if (!same_value(a->items[i], b->items[i], depth + 1))
                return false;
        return true;
    case V_RECORD:
        if (a->n != b->n)
            return false;
        for (uint32_t i = 0; i < a->n; i++)
            if (!same_value(a->keys[i], b->keys[i], depth + 1) || !same_value(a->items[i], b->items[i], depth + 1))
                return false;
        return true;
    default:
        return false;
    }
}

/* ---------------------------------------------------------------------- */
/* Scripts */

static bool is_vector(const rnode *n) { return n && (n->index == 4 || n->index == 14 || n->index == 16); }
static bool is_handler(const rnode *n) { return n && (n->index == 4 || n->index == 14) && n->npre && n->pre[0] == 16; }

static void bounds(graph *g, int *max_pos, int *min_neg)
{
    *max_pos = 0;
    *min_neg = 0;
    for (rnode *n = g->all; n; n = n->all) {
        if (n->ref > *max_pos)
            *max_pos = n->ref;
        if (n->ref < *min_neg)
            *min_neg = n->ref;
        for (uint32_t i = 0; i < n->nkids; i++) {
            if (n->kref[i] > *max_pos)
                *max_pos = n->kref[i];
            if (n->kref[i] < *min_neg)
                *min_neg = n->kref[i];
        }
    }
}

/* AppleScript's names ignore case. */
static bool same_name(const as_obj *a, const as_obj *b)
{
    return a && b && a->kind == V_IDENT && b->kind == V_IDENT && a->n == b->n &&
           !strncasecmp((const char *)a->bytes, (const char *)b->bytes, a->n);
}

/* A global of the script by name. */
static as_obj *global_named(as_obj *globals, as_obj *name)
{
    for (uint32_t i = 0; globals && i < globals->n; i++)
        if (same_name(globals->keys[i], name))
            return globals->items[i];
    return NULL;
}

static const uint8_t value_head[] = "FasdUAS 1.101.10";
static const uint8_t value_tail[] = { 0, 'a', 's', 'c', 'r', 0, 1, 0, 13, 0xFA, 0xDE, 0xDE, 0xAD };

uint8_t *as_fasdump(as_obj *v, const uint8_t *orig, size_t orig_len, size_t *out_len, char *err, size_t errlen)
{
    graph g = { 0 };
    uint8_t *out = NULL;
    *out_len = 0;
    snprintf(err, errlen, "%s", "");

    if (!v || v->kind != V_SCRIPT || !orig) {
        /* A value of its own: it is the root. */
        handler_map none = { 0 };
        rnode *root = value_node(&g, v, &none, 0);
        if (!root) {
            snprintf(err, errlen, "a value we can't write");
        } else {
            uint8_t *w = graph_write(&g, root, true, 0, 0, value_head, sizeof value_head - 1, value_tail,
                                     sizeof value_tail, out_len);
            if (w) {
                out = bb_malloc(*out_len, BB_BYTES);
                memcpy(out, w, *out_len);
                bb_host_free(w);
            } else {
                snprintf(err, errlen, "too many objects");
            }
        }
        graph_free(&g);
        return out;
    }

    size_t head, tail;
    rnode *root;
    if (!graph_read(&g, orig, orig_len, &head, &root, &tail)) {
        snprintf(err, errlen, "the script's own data can't be read again");
        graph_free(&g);
        return NULL;
    }
    int max_pos, min_neg;
    bounds(&g, &max_pos, &min_neg);
    /* AppleScript's numbering, if it gives the data back unchanged. */
    size_t n0;
    uint8_t *w0 = graph_write(&g, root, true, 0, 0, orig, head, orig + tail, orig_len - tail, &n0);
    bool renumber = w0 && n0 == orig_len && !memcmp(w0, orig, n0);
    bb_host_free(w0);

    /* The property vector, found as the loader finds it. */
    rnode *props = NULL;
    for (uint32_t i = root->nkids; i-- > 0 && !props;) {
        rnode *p = root->kids[i];
        if (is_vector(p) && p->nkids >= 2 && is_vector(p->kids[1]))
            props = p;
    }
    char why[128];
    as_obj *fresh = props ? as_fasload(orig, orig_len, why, sizeof why) : NULL;
    if (!props || !fresh || fresh->kind != V_SCRIPT || !v->b || !fresh->b || !fresh->a || v->b->n > fresh->b->n) {
        snprintf(err, errlen, "the script's properties aren't where they were read");
        graph_free(&g);
        return NULL;
    }
    rnode *names = props->kids[1];
    /* Each name's value now: the script's own, or for the globals an
     * earlier store wrote (names the script object read without), its
     * global of that name. */
    uint32_t count = fresh->b->n;
    as_obj **now = bb_host_calloc(count + 1, sizeof *now);
    for (uint32_t i = 0; i < count; i++)
        now[i] = i < v->b->n ? v->b->items[i] : global_named(v->c, fresh->a->items[i]);

    handler_map hm = { 0 };
    hm.values = bb_host_calloc(count + 1, sizeof *hm.values);
    hm.nodes = bb_host_calloc(count + 1, sizeof *hm.nodes);
    for (uint32_t i = 0; i < count; i++) {
        rnode *raw = i + 2 < props->nkids ? props->kids[i + 2] : NULL;
        if (is_handler(raw) && now[i] && now[i]->kind == V_HANDLER) {
            hm.values[hm.n] = now[i];
            hm.nodes[hm.n++] = raw;
        }
    }

    /* Each property: its object as read unless its value changed. */
    bool touched = false;
    for (uint32_t i = 0; i < count; i++) {
        as_obj *cur = now[i];
        rnode *raw = i + 2 < props->nkids ? props->kids[i + 2] : NULL;
        if (!cur || (is_handler(raw) && cur->kind == V_HANDLER))
            continue;
        if (same_value(cur, fresh->b->items[i], 0))
            continue;
        rnode *k = value_node(&g, cur, &hm, 0);
        if (!k) {
            char n[64] = "?";
            if (i < fresh->a->n && fresh->a->items[i])
                as_show(fresh->a->items[i], n, sizeof n);
            LOGF(LOG_UNIMPL, "AppleScript: the property %s holds a value we can't write: kept as it was\n", n);
            continue;
        }
        while (props->nkids < i + 3)
            kid_add(props, NULL, 0);
        props->kids[i + 2] = k;
        touched = true;
    }

    /* Globals the script made: a name and a value each, after the rest. */
    if (v->c && v->c->n && props->nkids == names->nkids + 2) {
        for (uint32_t i = 0; i < v->c->n; i++) {
            as_obj *key = v->c->keys[i], *val = v->c->items[i];
            if (!key || key->kind != V_IDENT || !val || val->kind == V_UNDEF)
                continue;
            bool known = false;
            for (uint32_t j = v->b->n; j < count && !known; j++)
                known = same_name(key, fresh->a->items[j]);
            if (known)
                continue;
            rnode *k = value_node(&g, val, &hm, 0);
            rnode *nm = ident_node(&g, key->bytes, key->n);
            if (!k || !nm) {
                LOGF(LOG_UNIMPL, "AppleScript: the global %.*s holds a value we can't write: not kept\n", (int)key->n,
                     key->bytes);
                continue;
            }
            kid_add(names, nm, 0);
            kid_add(props, k, 0);
            touched = true;
        }
    }
    bb_host_free(now);
    if (!touched) {
        /* Nothing changed: the data as it was. */
        out = bb_malloc(orig_len ? orig_len : 1, BB_BYTES);
        memcpy(out, orig, orig_len);
        *out_len = orig_len;
    } else if (names->nkids > 65535 || props->nkids > 65535) {
        snprintf(err, errlen, "too many properties");
    } else {
        names->size = (uint16_t)names->nkids;
        props->size = (uint16_t)props->nkids;
        uint8_t *w = graph_write(&g, root, renumber, max_pos, min_neg, orig, head, orig + tail, orig_len - tail,
                                 out_len);
        if (w) {
            out = bb_malloc(*out_len ? *out_len : 1, BB_BYTES);
            memcpy(out, w, *out_len);
            bb_host_free(w);
        } else {
            snprintf(err, errlen, "too many objects");
        }
    }
    bb_host_free(hm.values);
    bb_host_free(hm.nodes);
    graph_free(&g);
    return out;
}

/* Whether data reads back as a graph that, written in AppleScript's
 * numbering, is the same bytes (the tests check the corpus's scripts). */
bool as_fasdump_check(const uint8_t *data, size_t len)
{
    graph g = { 0 };
    size_t head, tail, n;
    rnode *root;
    bool same = false;
    if (graph_read(&g, data, len, &head, &root, &tail)) {
        uint8_t *w = graph_write(&g, root, true, 0, 0, data, head, data + tail, len - tail, &n);
        same = w && n == len && !memcmp(w, data, n);
        bb_host_free(w);
    }
    graph_free(&g);
    return same;
}

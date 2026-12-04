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
    bool fresh;           /* numbered as a new object (one read from another script) */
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
        rd_skip(r, (size_t)size); /* 8 bytes, or 4 in AppleScript 1.0 */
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
    else if (w->renumber || n->built || n->fresh) {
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

/* AppleScript's trailer: the component's type, 1, the trailer's length and
 * 0xFADEDEAD, 12 bytes, appended to the handle.  The handle's size must be
 * even (AppleScript 1.1's OSALoad refuses an odd one with
 * errOSABadStorageType), so when what comes before is odd AppleScript
 * grows it by a byte first and the trailer counts that byte, 13.  A
 * trailer read with a script is kept, its pad byte too, and made again
 * only when the script's new length needs the other one. */
static void put_trailer(writer *w, const uint8_t *tail, size_t ntail)
{
    static const uint8_t dead[4] = { 0xFA, 0xDE, 0xDE, 0xAD };
    if (ntail < 12 || memcmp(tail + ntail - 4, dead, 4) || tail[ntail - 8] != 0 || tail[ntail - 7] != 1) {
        put(w, tail, ntail); /* not AppleScript's: as it was */
        return;
    }
    bool odd = w->n & 1;
    if (ntail == (odd ? 13u : 12u) && tail[ntail - 5] == ntail && tail[ntail - 6] == 0) {
        put(w, tail, ntail);
        return;
    }
    uint8_t t[13] = { 0 };
    memcpy(t + 1, tail + ntail - 12, 12);
    t[1 + 7] = odd ? 13 : 12;
    t[1 + 6] = 0;
    put(w, odd ? t : t + 1, odd ? 13 : 12);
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
    put_trailer(&w, tail, ntail);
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

static rnode *event_node(graph *g, const uint32_t ev[6])
{
    uint8_t b[25];
    b[0] = 46;
    for (int i = 0; i < 6; i++)
        be32(b + 1 + 4 * i, ev[i]);
    return leaf(g, 10, -1, 24, b, 25);
}

/* What a value is written with: the graph, the handlers it holds (by
 * their code), the script objects written so far (each once, so a script
 * object two places hold stays one) and AppleScript's empty script
 * object, the parent of a script of its own. */
typedef struct {
    graph *g;
    rnode **handlers;
    uint32_t nhandlers;
    as_obj **sv;
    rnode **sn;
    uint32_t ns, scap;
    rnode *ascr;
    const char *why;
} wctx;

static bool handler_block(const rnode *n)
{
    return n && (n->index == 4 || n->index == 14) && n->npre && (n->pre[0] == 16 || n->pre[0] == 17) &&
           n->nkids == 7;
}

static void index_handlers(wctx *w)
{
    bb_host_free(w->handlers);
    w->handlers = NULL;
    w->nhandlers = 0;
    uint32_t cap = 0;
    for (rnode *n = w->g->all; n; n = n->all)
        if (handler_block(n) && n->kids[6]) {
            if (w->nhandlers == cap) {
                cap = cap ? cap * 2 : 32;
                w->handlers = bb_host_realloc(w->handlers, cap * sizeof *w->handlers);
            }
            w->handlers[w->nhandlers++] = n;
        }
}

/* The code an untyped data node holds (17, or 18 and 19 for long code). */
static bool node_code(const rnode *c, const uint8_t **p, size_t *n)
{
    size_t skip = c->index == 17 ? 0 : c->index == 18 ? 5 : c->index == 19 ? 4 : (size_t)-1;
    if (skip == (size_t)-1 || c->npre < skip)
        return false;
    *p = c->pre + skip;
    *n = c->npre - skip;
    return true;
}

/* A name node (an identifier, an event) is the name a value has. */
static bool name_matches(const rnode *n, const as_obj *name)
{
    if (!n || !name)
        return false;
    if (name->kind == V_EVENT)
        return n->index == 10 && n->npre == 25 && n->pre[0] == 46 &&
               !memcmp(n->pre + 1, (uint8_t[8]){ (uint8_t)(name->ev[0] >> 24), (uint8_t)(name->ev[0] >> 16),
                                                  (uint8_t)(name->ev[0] >> 8), (uint8_t)name->ev[0],
                                                  (uint8_t)(name->ev[1] >> 24), (uint8_t)(name->ev[1] >> 16),
                                                  (uint8_t)(name->ev[1] >> 8), (uint8_t)name->ev[1] }, 8);
    if (name->kind == V_IDENT && n->index == 11 && n->npre >= 3) {
        uint32_t al = (uint32_t)n->pre[1] << 8 | n->pre[2];
        if (al != name->n || n->npre < 3 + al)
            return false;
        for (uint32_t i = 0; i < al; i++)
            if (n->pre[3 + i] != (name->bytes[i] < 128 ? (uint8_t)tolower(name->bytes[i]) : name->bytes[i]))
                return false;
        return true;
    }
    return false;
}

static rnode *value_node(wctx *w, as_obj *v, int depth);

static rnode *name_node(graph *g, as_obj *name)
{
    if (!name)
        return NULL;
    if (name->kind == V_IDENT || name->kind == V_TEXT)
        return ident_node(g, name->bytes, name->n);
    if (name->kind == V_EVENT)
        return event_node(g, name->ev);
    if (name->kind == V_CONST)
        return const_node(g, name->code);
    return NULL;
}

/* A name as a handler keeps it (its locals' may be none, or a pattern). */
static rnode *handler_name(wctx *w, as_obj *name, int depth)
{
    rnode *n = name_node(w->g, name);
    return n ? n : value_node(w, name, depth + 1);
}

/* A handler: the block it was read from (the same code, name and
 * literals), else one made from it. */
static rnode *handler_node(wctx *w, as_obj *h, int depth)
{
    for (uint32_t i = 0; i < w->nhandlers; i++) {
        rnode *n = w->handlers[i];
        const uint8_t *p;
        size_t len;
        if (n->kids[6] && node_code(n->kids[6], &p, &len) && len == h->d->n && !memcmp(p, h->d->bytes, len) &&
            name_matches(n->kids[0], h->a) && n->kids[5] && h->c && n->kids[5]->nkids == h->c->n)
            return n;
    }
    graph *g = w->g;
    rnode *blk = block(g, 16);
    rnode *name = handler_name(w, h->a, depth);
    rnode *args;
    if (h->i == 2 && h->b && h->b->n)
        args = handler_name(w, h->b->items[0], depth);
    else if (h->i == 1 && (!h->b || !h->b->n))
        args = leaf(g, 2, -1, 0, NULL, 0);
    else if (h->i == 1) {
        args = block(g, 4);
        rnode *names = block(g, 0);
        for (uint32_t k = 0; k < h->b->n; k++)
            kid_add(names, handler_name(w, h->b->items[k], depth), 0);
        names->size = (uint16_t)names->nkids;
        kid_add(args, int_node(g, (int32_t)h->b->n), 0);
        kid_add(args, names, 0);
        args->size = 2;
    } else
        args = leaf(g, 1, -1, 0, NULL, 0);
    rnode *locals = leaf(g, 16, 1, 0, NULL, 0);
    for (uint32_t k = 0; k < h->n; k++) {
        rnode *nn = handler_name(w, h->items[k], depth);
        if (!nn)
            return NULL;
        kid_add(locals, nn, 0);
    }
    rnode *lits = leaf(g, 16, 1, 0, NULL, 0);
    for (uint32_t k = 0; h->c && k < h->c->n; k++) {
        rnode *l = value_node(w, h->c->items[k], depth + 1);
        if (!l)
            return NULL;
        kid_add(lits, l, 0);
    }
    if (!name || !args || h->d->n > 65535 || locals->nkids > 65535 || lits->nkids > 65535)
        return NULL;
    locals->size = (uint16_t)locals->nkids;
    lits->size = (uint16_t)lits->nkids;
    rnode *code = leaf(g, 17, -1, (uint16_t)h->d->n, h->d->bytes, h->d->n);
    /* its labelled parameters: their keys to their names */
    rnode *labelled = h->e && h->e->kind == V_RECORD && h->e->n ? value_node(w, h->e, depth + 1)
                                                                 : leaf(g, 2, -1, 0, NULL, 0);
    if (!labelled)
        return NULL;
    kid_add(blk, name, 0);
    kid_add(blk, leaf(g, 1, -1, 0, NULL, 0), 0);
    kid_add(blk, args, 0);
    kid_add(blk, labelled, 0);
    kid_add(blk, locals, 0);
    kid_add(blk, lits, 0);
    kid_add(blk, code, 0);
    blk->size = 7;
    return blk;
}

/* An application: as it was read, else its alias after a header. */
static rnode *app_node(graph *g, as_obj *app)
{
    uint8_t *b;
    size_t n;
    if (app->b && app->b->kind == V_BYTES) {
        n = app->b->n;
        b = bb_host_malloc(1 + n);
        memcpy(b + 1, app->b->bytes, n);
    } else {
        n = 94 + (size_t)app->n;
        b = bb_host_calloc(1, 1 + n);
        memcpy(b + 1 + 90, "alis", 4);
        if (app->n)
            memcpy(b + 1 + 94, app->bytes, app->n);
        /* no file found for it (the Finder): its name and signature in
         * the header, where the loader looks when the alias is missing */
        if (app->a && app->a->kind == V_TEXT && app->a->n && app->a->n < 64) {
            b[1 + 18] = (uint8_t)app->a->n;
            memcpy(b + 1 + 19, app->a->bytes, app->a->n);
        }
        for (int k = 0; k < 4; k++)
            b[1 + 82 + k] = (uint8_t)(app->code >> (24 - 8 * k));
    }
    b[0] = 8;
    rnode *r = n <= 65535 ? leaf(g, 15, 1, (uint16_t)n, b, 1 + n) : NULL;
    bb_host_free(b);
    return r;
}

/* An object specifier: a property of its container (21), an element by
 * name or index (24) or by its ID (25), on a container that is itself one,
 * an application, or nothing (the script). */
/* A filter's test term (REF_COMPARE, REF_LOGICAL): the MakeComp
 * instruction's block (inferred, as the specifiers' are: AppleScript's
 * block numbers follow its instructions', 0x2C a property in block 21),
 * holding its sides (one for not). */
static rnode *ref_node(wctx *w, as_obj *r, int depth);

static rnode *term_node(wctx *w, as_obj *v, int depth)
{
    return v && v->kind == V_REF ? ref_node(w, v, depth + 1) : value_node(w, v, depth + 1);
}

static rnode *test_node(wctx *w, as_obj *r, int depth)
{
    if (r->i < 0x38 || r->i > 0x44) {
        w->why = "a test of a form we don't write";
        return NULL;
    }
    rnode *x = term_node(w, r->a, depth), *y = r->i == 0x43 ? NULL : term_node(w, r->b, depth);
    if (!x || (r->i != 0x43 && !y))
        return NULL;
    rnode *n = block(w->g, (uint8_t)(r->i - 0x2C + 21));
    kid_add(n, x, 0);
    if (y)
        kid_add(n, y, 0);
    n->size = (uint16_t)n->nkids;
    return n;
}

static rnode *ref_node(wctx *w, as_obj *r, int depth)
{
    graph *g = w->g;
    if (depth > 64)
        return NULL;
    if (r->btype == REF_COMPARE || r->btype == REF_LOGICAL)
        return test_node(w, r, depth);
    rnode *c = NULL;
    as_obj *a = r->a;
    if (a && a->kind == V_REF)
        c = ref_node(w, a, depth + 1);
    else if (a && a->kind != V_SCRIPT && a->kind != V_NULL && a->kind != V_UNDEF)
        c = value_node(w, a, depth + 1);
    if (a && a->kind != V_SCRIPT && a->kind != V_NULL && a->kind != V_UNDEF && !c)
        return NULL;
    rnode *n;
    switch (r->btype) {
    case REF_PROPERTY:
        if (!r->b || r->b->kind != V_CONST)
            return NULL;
        n = block(g, 21);
        kid_add(n, c, 0);
        kid_add(n, const_node(g, r->b->code), 0);
        n->size = 2;
        return n;
    case REF_INDEX:
    case REF_NAME:
    case REF_KEY: {
        if (!r->b || r->b->kind != V_CONST)
            return NULL;
        rnode *key = value_node(w, r->c, depth + 1);
        if (!key)
            return NULL;
        bool id = r->btype == REF_KEY;
        n = block(g, id ? 25 : 24);
        kid_add(n, c, 0);
        kid_add(n, const_node(g, r->b->code), 0);
        kid_add(n, key, 0);
        if (id)
            kid_add(n, const_node(g, (uint64_t)T("kfrm") << 32 | T("ID  ")), 0);
        n->size = (uint16_t)n->nkids;
        return n;
    }
    case REF_EVERY:
    case REF_SOME:
    case REF_MIDDLE:
    case REF_RELATIVE:
        /* (the container, the class) */
        if (!r->b || r->b->kind != V_CONST)
            break;
        n = block(g, r->btype == REF_EVERY ? 22 : r->btype == REF_SOME ? 23 : r->btype == REF_MIDDLE ? 32
                     : r->c && r->c->kind == V_CONST && r->c->code == T("next") ? 29 : 28);
        kid_add(n, c, 0);
        kid_add(n, const_node(g, r->b->code), 0);
        n->size = 2;
        return n;
    case REF_BEGINNING:
    case REF_END:
        n = block(g, r->btype == REF_BEGINNING ? 30 : 31);
        kid_add(n, c, 0);
        n->size = 1;
        return n;
    case REF_RANGE: {
        /* (the container, the class, the boundaries) */
        if (!r->b || r->b->kind != V_CONST)
            break;
        rnode *from = value_node(w, r->c, depth + 1), *to = value_node(w, r->d, depth + 1);
        if (!from || !to)
            return NULL;
        n = block(g, 27);
        kid_add(n, c, 0);
        kid_add(n, const_node(g, r->b->code), 0);
        kid_add(n, from, 0);
        kid_add(n, to, 0);
        n->size = 4;
        return n;
    }
    case REF_FILTER: {
        /* (the elements, the test) */
        rnode *test = r->c && r->c->kind == V_REF ? ref_node(w, r->c, depth + 1) : NULL;
        if (!test)
            return NULL;
        n = block(g, 26);
        kid_add(n, c, 0);
        kid_add(n, test, 0);
        n->size = 2;
        return n;
    }
    }
    w->why = "an object specifier of a form we don't write";
    return NULL;
}

static rnode *script_node(wctx *w, as_obj *s, int depth);

static rnode *value_node(wctx *w, as_obj *v, int depth)
{
    graph *g = w->g;
    if (!v || depth > 100)
        return NULL;
    switch ((as_kind)v->kind) {
    case V_UNDEF:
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
    case V_EVENT:
        return event_node(g, v->ev);
    case V_LIST: {
        /* a list: its count and a block of its items (none: null) */
        rnode *l = block(g, 4);
        rnode *items = v->n ? block(g, 0) : leaf(g, 1, -1, 0, NULL, 0);
        for (uint32_t i = 0; i < v->n; i++) {
            rnode *k = value_node(w, v->items[i], depth + 1);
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
    case V_VECTOR: {
        /* a block kept as read (a pointer block, block -1) */
        rnode *b = v->btype < 0 ? leaf(g, 16, 1, 0, NULL, 0) : block(g, (uint8_t)v->btype);
        for (uint32_t i = 0; i < v->n; i++) {
            rnode *k = value_node(w, v->items[i], depth + 1);
            if (!k)
                return NULL;
            kid_add(b, k, 0);
        }
        if (v->n > 65535)
            return NULL;
        b->size = (uint16_t)v->n;
        return b;
    }
    case V_BYTES:
        if (v->n > 65535)
            return NULL;
        return leaf(g, 17, -1, (uint16_t)v->n, v->bytes, v->n);
    case V_RECORD: {
        /* a chain of bindings (key, value, the next), ended by an empty one */
        rnode *first = NULL, *prev = NULL;
        for (uint32_t i = 0; i < v->n; i++) {
            as_obj *key = v->keys[i];
            rnode *k = key->kind == V_CONST ? const_node(g, key->code)
                       : key->kind == V_IDENT || key->kind == V_TEXT ? ident_node(g, key->bytes, key->n)
                                                                    : NULL;
            rnode *val = value_node(w, v->items[i], depth + 1);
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
        return handler_node(w, v, depth);
    case V_APP:
        return app_node(g, v);
    case V_REF: {
        /* a reference held as a value: block 20 around the specifier */
        rnode *r = ref_node(w, v, depth + 1);
        if (!r)
            return NULL;
        rnode *b = block(g, 20);
        kid_add(b, r, 0);
        b->size = 1;
        return b;
    }
    case V_SCRIPT:
        return script_node(w, v, depth);
    }
    return NULL;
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
    case V_HANDLER:
        /* the same code under the same name */
        return same_value(a->a, b->a, depth + 1) && same_value(a->d, b->d, depth + 1) && a->n == b->n &&
               (a->c ? a->c->n : 0) == (b->c ? b->c->n : 0);
    case V_REF:
        return a->btype == b->btype && same_value(a->a, b->a, depth + 1) && same_value(a->b, b->b, depth + 1) &&
               same_value(a->c, b->c, depth + 1) && same_value(a->d, b->d, depth + 1);
    case V_SCRIPT:
        return a->i == b->i && same_value(a->nm, b->nm, depth + 1) && same_value(a->a, b->a, depth + 1) &&
               same_value(a->b, b->b, depth + 1) && same_value(a->c, b->c, depth + 1);
    default:
        return false;
    }
}

/* ---------------------------------------------------------------------- */
/* Scripts */

static bool is_vector(const rnode *n) { return n && (n->index == 4 || n->index == 14 || n->index == 16); }
static bool is_handler(const rnode *n) { return handler_block(n); }
static bool is_script_block(const rnode *n) { return n && (n->index == 4 || n->index == 14) && n->npre && n->pre[0] == 15; }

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

/* A script object's property vector, found as the loader finds it. */
static rnode *props_of(rnode *so)
{
    for (uint32_t i = so->nkids; i-- > 0;) {
        rnode *p = so->kids[i];
        if (is_vector(p) && p->nkids >= 2 && is_vector(p->kids[1]))
            return p;
    }
    return NULL;
}

/* A script object read as so, now cur (fresh: as it was read): each
 * property's object as read unless its value changed (a script object it
 * holds that was read with it changed in place), and the globals it made
 * after the rest.  *touched when anything changed; false when it can't be
 * written so. */
static bool update_script(wctx *w, rnode *so, as_obj *fresh, as_obj *cur, bool *touched, int depth)
{
    rnode *props = props_of(so);
    if (!props || !fresh || fresh->kind != V_SCRIPT || !cur || cur->kind != V_SCRIPT || !cur->b || !fresh->b ||
        !fresh->a || cur->b->n > fresh->b->n || depth > 32)
        return false;
    rnode *names = props->kids[1];
    /* Each name's value now: the script's own, or for the globals an
     * earlier store wrote (names the script object read without), its
     * global of that name. */
    uint32_t count = fresh->b->n;
    for (uint32_t i = 0; i < count; i++) {
        as_obj *now = i < cur->b->n ? cur->b->items[i] : global_named(cur->c, fresh->a->items[i]);
        rnode *raw = i + 2 < props->nkids ? props->kids[i + 2] : NULL;
        if (!now || (is_handler(raw) && now->kind == V_HANDLER && same_value(now, fresh->b->items[i], 0)))
            continue;
        if (same_value(now, fresh->b->items[i], 0))
            continue;
        if (is_script_block(raw) && now->kind == V_SCRIPT && fresh->b->items[i]->kind == V_SCRIPT) {
            bool t = false;
            if (update_script(w, raw, fresh->b->items[i], now, &t, depth + 1)) {
                *touched |= t;
                continue;
            }
        }
        rnode *k = value_node(w, now, 0);
        if (!k) {
            char n[64] = "?";
            if (i < fresh->a->n && fresh->a->items[i])
                as_show(fresh->a->items[i], n, sizeof n);
            LOGF(LOG_UNIMPL, "AppleScript: the property %s holds a value we can't write (%s): kept as it was\n", n,
                 w->why ? w->why : "?");
            continue;
        }
        while (props->nkids < i + 3)
            kid_add(props, NULL, 0);
        props->kids[i + 2] = k;
        *touched = true;
    }

    /* Globals the script made: a name and a value each, after the rest. */
    if (cur->c && cur->c->n && props->nkids == names->nkids + 2) {
        for (uint32_t i = 0; i < cur->c->n; i++) {
            as_obj *key = cur->c->keys[i], *val = cur->c->items[i];
            if (!key || key->kind != V_IDENT || !val || val->kind == V_UNDEF)
                continue;
            bool known = false;
            for (uint32_t j = cur->b->n; j < count && !known; j++)
                known = same_name(key, fresh->a->items[j]);
            if (known)
                continue;
            rnode *k = value_node(w, val, 0);
            rnode *nm = ident_node(w->g, key->bytes, key->n);
            if (!k || !nm) {
                LOGF(LOG_UNIMPL, "AppleScript: the global %.*s holds a value we can't write: not kept\n", (int)key->n,
                     key->bytes);
                continue;
            }
            kid_add(names, nm, 0);
            kid_add(props, k, 0);
            *touched = true;
        }
    }
    if (names->nkids > 65535 || props->nkids > 65535)
        return false;
    names->size = (uint16_t)names->nkids;
    props->size = (uint16_t)props->nkids;
    return true;
}

/* A script object of a compiled script of its own (`load script`): that
 * script's objects read into the graph, as the script is now; NULL if it
 * can't be. */
static rnode *graft_script(wctx *w, as_obj *s)
{
    rnode *before = w->g->all;
    size_t head, tail;
    rnode *root;
    if (!graph_read(w->g, s->d->bytes, s->d->n, &head, &root, &tail))
        return NULL;
    /* its objects are numbered as new ones */
    for (rnode *n = w->g->all; n && n != before; n = n->all)
        n->fresh = true;
    root->ref = 1;
    char why[128];
    as_obj *fresh = as_fasload(s->d->bytes, s->d->n, why, sizeof why);
    bool touched = false;
    index_handlers(w);
    if (!update_script(w, root, fresh, s, &touched, 1))
        return NULL;
    /* AppleScript's empty script object is the same one everywhere */
    if (root->nkids >= 3 && root->kids[2] && is_script_block(root->kids[2]) && !root->kids[2]->nkids) {
        if (w->ascr)
            root->kids[2] = w->ascr;
        else
            w->ascr = root->kids[2];
    }
    return root;
}

/* A script object: [name, statement, parent, property vector], the
 * vector being something, the names, then the values. */
static rnode *script_node(wctx *w, as_obj *s, int depth)
{
    for (uint32_t i = 0; i < w->ns; i++)
        if (w->sv[i] == s)
            return w->sn[i];
    if (depth > 32 || !s->a || !s->b)
        return NULL;
    graph *g = w->g;
    rnode *so;
    if (s->d && s->d->kind == V_BYTES) {
        so = graft_script(w, s);
        if (!so)
            return NULL;
    } else {
        so = block(g, 15);
        if (w->ns == w->scap) {
            w->scap = w->scap ? w->scap * 2 : 8;
            w->sv = bb_host_realloc(w->sv, w->scap * sizeof *w->sv);
            w->sn = bb_host_realloc(w->sn, w->scap * sizeof *w->sn);
        }
        w->sv[w->ns] = s;
        w->sn[w->ns++] = so;
        rnode *props = leaf(g, 16, 1, 0, NULL, 0), *names = leaf(g, 16, 1, 0, NULL, 0);
        kid_add(props, leaf(g, 1, -1, 0, NULL, 0), 0);
        kid_add(props, names, 0);
        for (uint32_t i = 0; i < s->a->n && i < s->b->n; i++) {
            rnode *nm = handler_name(w, s->a->items[i], depth);
            rnode *val = value_node(w, s->b->items[i], depth + 1);
            if (!nm || !val)
                return NULL;
            kid_add(names, nm, 0);
            kid_add(props, val, 0);
        }
        /* its globals are properties too */
        for (uint32_t i = 0; s->c && i < s->c->n; i++) {
            as_obj *key = s->c->keys[i], *val = s->c->items[i];
            if (!key || key->kind != V_IDENT || !val || val->kind == V_UNDEF)
                continue;
            rnode *nm = ident_node(g, key->bytes, key->n), *vn = value_node(w, val, depth + 1);
            if (!nm || !vn)
                return NULL;
            kid_add(names, nm, 0);
            kid_add(props, vn, 0);
        }
        if (names->nkids > 65535 || props->nkids > 65535)
            return NULL;
        names->size = (uint16_t)names->nkids;
        props->size = (uint16_t)props->nkids;
        kid_add(so, s->nm ? ident_node(g, s->nm->bytes, s->nm->n) : leaf(g, 1, -1, 0, NULL, 0), 0);
        kid_add(so, leaf(g, 1, -1, 0, NULL, 0), 0);
        if (s->i) {
            if (!w->ascr)
                w->ascr = block(g, 15);
            kid_add(so, w->ascr, 0);
        } else {
            kid_add(so, NULL, 0);
        }
        kid_add(so, props, 0);
        so->size = 4;
        return so;
    }
    if (w->ns == w->scap) {
        w->scap = w->scap ? w->scap * 2 : 8;
        w->sv = bb_host_realloc(w->sv, w->scap * sizeof *w->sv);
        w->sn = bb_host_realloc(w->sn, w->scap * sizeof *w->sn);
    }
    w->sv[w->ns] = s;
    w->sn[w->ns++] = so;
    return so;
}

static void wctx_free(wctx *w)
{
    bb_host_free(w->handlers);
    bb_host_free(w->sv);
    bb_host_free(w->sn);
}

static const uint8_t value_head[] = "FasdUAS 1.101.10";
/* (put_trailer pads it when the script's length is odd) */
static const uint8_t value_tail[] = { 'a', 's', 'c', 'r', 0, 1, 0, 12, 0xFA, 0xDE, 0xDE, 0xAD };

uint8_t *as_fasdump(as_obj *v, const uint8_t *orig, size_t orig_len, size_t *out_len, char *err, size_t errlen)
{
    graph g = { 0 };
    wctx w = { .g = &g };
    uint8_t *out = NULL;
    *out_len = 0;
    snprintf(err, errlen, "%s", "");

    if (!v || v->kind != V_SCRIPT || !orig) {
        /* A value of its own: it is the root (a script object as a
         * script of its own, AppleScript its parent). */
        rnode *root = NULL;
        if (v && v->kind == V_SCRIPT && !v->d) {
            int32_t own = v->i;
            v->i = 1;
            root = value_node(&w, v, 0);
            v->i = own;
        } else {
            root = value_node(&w, v, 0);
        }
        if (!root) {
            snprintf(err, errlen, "%s", w.why ? w.why : "a value we can't write");
        } else {
            const uint8_t *head = value_head, *tail = value_tail;
            size_t nhead = sizeof value_head - 1, ntail = sizeof value_tail;
            if (v->kind == V_SCRIPT && v->d) {
                /* a loaded script keeps its own header and trailer */
                size_t h, t;
                graph g2 = { 0 };
                rnode *r2;
                if (graph_read(&g2, v->d->bytes, v->d->n, &h, &r2, &t)) {
                    head = v->d->bytes;
                    nhead = h;
                    tail = v->d->bytes + t;
                    ntail = v->d->n - t;
                }
                graph_free(&g2);
            }
            uint8_t *wr = graph_write(&g, root, true, 0, 0, head, nhead, tail, ntail, out_len);
            if (wr) {
                out = bb_malloc(*out_len, BB_BYTES);
                memcpy(out, wr, *out_len);
                bb_host_free(wr);
            } else {
                snprintf(err, errlen, "too many objects");
            }
        }
        wctx_free(&w);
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

    char why[128];
    as_obj *fresh = as_fasload(orig, orig_len, why, sizeof why);
    index_handlers(&w);
    if (root->nkids >= 3 && root->kids[2] && is_script_block(root->kids[2]) && !root->kids[2]->nkids)
        w.ascr = root->kids[2];
    bool touched = false, ok = true;
    if (is_handler(root)) {
        /* a run handler alone: it has nothing to change */
        if (v->c && v->c->n)
            LOGF(LOG_UNIMPL, "AppleScript: a script that is a run handler alone keeps no globals\n");
    } else if (!update_script(&w, root, fresh, v, &touched, 0)) {
        snprintf(err, errlen, "the script's properties aren't where they were read");
        ok = false;
    }
    if (!ok) {
        /* not written */
    } else if (!touched) {
        /* Nothing changed: the data as it was. */
        out = bb_malloc(orig_len ? orig_len : 1, BB_BYTES);
        memcpy(out, orig, orig_len);
        *out_len = orig_len;
    } else {
        uint8_t *wr = graph_write(&g, root, renumber, max_pos, min_neg, orig, head, orig + tail, orig_len - tail,
                                  out_len);
        if (wr) {
            out = bb_malloc(*out_len ? *out_len : 1, BB_BYTES);
            memcpy(out, wr, *out_len);
            bb_host_free(wr);
        } else {
            snprintf(err, errlen, "too many objects");
        }
    }
    wctx_free(&w);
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

bool as_fas_has_statements(const uint8_t *data, size_t len)
{
    graph g = { 0 };
    size_t head, tail;
    rnode *root;
    bool has = false;
    if (graph_read(&g, data, len, &head, &root, &tail))
        for (rnode *n = g.all; n && !has; n = n->all)
            has = n->index == 13;
    graph_free(&g);
    return has;
}

/* Whether a script, written with every object made anew from its values
 * (as a script object made at run time is), reads back as the same
 * values (the tests check the corpus's scripts); true for data that
 * doesn't read as a script. */
bool as_fasdump_rebuild_check(const uint8_t *data, size_t len)
{
    char why[128];
    as_obj *v = as_fasload(data, len, why, sizeof why);
    if (!v)
        return true; /* nothing read, nothing to write */
    size_t n;
    uint8_t *out = as_fasdump(v, NULL, 0, &n, why, sizeof why);
    if (!out)
        return false;
    as_obj *back = as_fasload(out, n, why, sizeof why);
    bb_free(out);
    return back && same_value(v, back, 0);
}

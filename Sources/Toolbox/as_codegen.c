/*
 * AppleScript's compiler, the last half (M14): the tree of as_ast.h
 * written as a handler's bytecode, literals and locals, the way
 * AppleScript 1.1's compiler writes them: literals numbered as they are
 * first used (classes, numbers and names shared, text not), the short
 * instructions for the first locals, globals and literals, jumps relative
 * to their operand, and the stack shuffles of ranges, filters, `set {a,
 * b} to` and `repeat with x in` made again from the holes the tree has.
 */
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "as_ast.h"
#include "tb_internal.h"

#define T(s) fourcc(s)

typedef struct {
    uint8_t *code;
    uint32_t n, cap;
    as_obj *lits;
    as_obj *h;  /* the handler, for its locals' names */
    bool init;  /* a script object's definition: its locals are properties */
    bool bad;
    char *why;
    size_t whylen;
} gctx;

static bool gfail(gctx *g, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static bool gfail(gctx *g, const char *fmt, ...)
{
    if (!g->bad) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(g->why, g->whylen, fmt, ap);
        va_end(ap);
    }
    g->bad = true;
    return false;
}

static void put8(gctx *g, uint32_t b)
{
    if (g->n == g->cap) {
        g->cap = g->cap ? g->cap * 2 : 256;
        g->code = bb_host_realloc(g->code, g->cap);
    }
    g->code[g->n++] = (uint8_t)b;
}

static void put16(gctx *g, uint32_t v)
{
    put8(g, v >> 8);
    put8(g, v);
}

/* A forward jump: its operand's position, patched when the target is known. */
static uint32_t jump(gctx *g, uint8_t op)
{
    put8(g, op);
    uint32_t at = g->n;
    put16(g, 0);
    return at;
}

static void patch(gctx *g, uint32_t at, uint32_t target)
{
    int32_t off = (int32_t)target - (int32_t)at;
    if (off < -32768 || off > 32767)
        gfail(g, "a jump too far");
    g->code[at] = (uint8_t)((uint32_t)off >> 8);
    g->code[at + 1] = (uint8_t)off;
}

static void jump_back(gctx *g, uint8_t op, uint32_t target)
{
    put8(g, op);
    uint32_t at = g->n;
    put16(g, 0);
    patch(g, at, target);
}

/* Literals AppleScript shares: the same class, constant, number, name or
 * event is one literal; text, lists and the rest are each their own. */
static bool shared_literal(const as_obj *a, const as_obj *b)
{
    if (a == b)
        return true;
    if (a->kind != b->kind)
        return false;
    switch (a->kind) {
    case V_CONST:
        return a->code == b->code;
    case V_INT:
    case V_BOOL:
        return a->i == b->i;
    case V_REAL:
        return a->r == b->r;
    case V_IDENT:
        if (a->n != b->n)
            return false;
        for (uint32_t i = 0; i < a->n; i++)
            if (tolower(a->bytes[i]) != tolower(b->bytes[i]))
                return false;
        return true;
    case V_EVENT:
        return !memcmp(a->ev, b->ev, sizeof a->ev);
    case V_APP: /* the same application, named again */
        return a->a && b->a && a->a->n == b->a->n && a->a->n &&
               !strncasecmp((const char *)a->a->bytes, (const char *)b->a->bytes, a->a->n);
    case V_MISSING:
        return true;
    case V_DESC: /* raw data, the same again («data ldt ...» in Entourage's scripts) */
        return a->code == b->code && a->n == b->n && (!a->n || !memcmp(a->bytes, b->bytes, a->n));
    case V_REF: /* a literal reference (a recorded event's), the same again */
        if (a->btype != b->btype || !a->b || !b->b || !shared_literal(a->b, b->b) || !a->a != !b->a ||
            (a->a && !shared_literal(a->a, b->a)) || !a->c != !b->c)
            return false;
        if (!a->c)
            return true;
        if (a->c->kind == V_TEXT && b->c->kind == V_TEXT)
            return a->c->n == b->c->n && !memcmp(a->c->bytes, b->c->bytes, a->c->n);
        return shared_literal(a->c, b->c);
    case V_VECTOR: /* the examined object of a whose: one for the handler */
        return a->btype == 19 && b->btype == 19 && !a->n && !b->n;
    default:
        return false;
    }
}

static uint32_t new_literal(gctx *g, as_obj *v)
{
    if (g->lits->n == g->lits->cap) {
        g->lits->cap = g->lits->cap ? g->lits->cap * 2 : 16;
        g->lits->items = bb_realloc(g->lits->items, g->lits->cap * sizeof *g->lits->items, BB_TAG(as_obj *));
    }
    g->lits->items[g->lits->n++] = v;
    return g->lits->n - 1;
}

/* A try's literals: shared with an earlier try's that are the same. */
static bool same_value(const as_obj *a, const as_obj *b, int depth)
{
    if (shared_literal(a, b))
        return true;
    if (a->kind != b->kind || a->n != b->n || depth > 8 || (a->kind != V_RECORD && a->kind != V_LIST))
        return false;
    for (uint32_t i = 0; i < a->n; i++)
        if (!same_value(a->items[i], b->items[i], depth + 1) ||
            (a->kind == V_RECORD && !same_value(a->keys[i], b->keys[i], depth + 1)))
            return false;
    return true;
}

static uint32_t try_literal(gctx *g, as_obj *v)
{
    for (uint32_t i = 0; i < g->lits->n; i++)
        if (same_value(g->lits->items[i], v, 0))
            return i;
    return new_literal(g, v);
}

static uint32_t lit_index(gctx *g, as_obj *v)
{
    for (uint32_t i = 0; i < g->lits->n; i++)
        if (shared_literal(g->lits->items[i], v))
            return i;
    return new_literal(g, v);
}

static void push_lit(gctx *g, as_obj *v)
{
    uint32_t i = lit_index(g, v);
    if (i < 16) /* the short form's last 16 AppleScript doesn't use */
        put8(g, 0xE0 | i);
    else {
        put8(g, 0x61);
        put16(g, i);
    }
}

static void push_int(gctx *g, int32_t v)
{
    if (v >= -1 && v <= 3)
        put8(g, (uint32_t)(0x6A + v));
    else
        push_lit(g, as_int(v));
}

/* A count: the literal it was read with (the same object), else made. */
static void push_count(gctx *g, int32_t v, as_obj *orig)
{
    if (v >= -1 && v <= 3)
        put8(g, (uint32_t)(0x6A + v));
    else
        push_lit(g, orig && orig->kind == V_INT && orig->i == v ? orig : as_int(v));
}

static void emit(gctx *g, as_node *n, int depth);

/* Holes: as a Dup (the value under them again), or nothing where the
 * shuffles around them are made by their structure. */
enum { HOLE_DUP, HOLE_NONE };

static void emit_h(gctx *g, as_node *n, int depth, int holes);

static void emit_kids(gctx *g, as_node *n, int depth, int holes)
{
    for (uint32_t i = 0; i < n->nkids; i++)
        emit_h(g, n->kids[i], depth + 1, holes);
}

static bool contains_hole(const as_node *n, int depth)
{
    if (!n || depth > 200)
        return false;
    if (n->k == N_HOLE)
        return true;
    for (uint32_t i = 0; i < n->nkids; i++)
        if (contains_hole(n->kids[i], depth + 1))
            return true;
    return false;
}

/* The examined object's literal, at the bottom of a filter's holes. */
static as_obj *examined(const as_node *n, int depth)
{
    if (!n || depth > 200)
        return NULL;
    if (n->k == N_HOLE) {
        if (n->v)
            return n->v;
        return n->nkids ? examined(n->kids[0], depth + 1) : NULL;
    }
    for (uint32_t i = 0; i < n->nkids; i++) {
        as_obj *v = examined(n->kids[i], depth + 1);
        if (v)
            return v;
    }
    return NULL;
}

/* A filter's test, with the examined object on the stack: a comparison
 * takes it (its left side built on a copy), and/or keep a copy for their
 * right side, not works on its operand's result. */
static void emit_test(gctx *g, as_node *n, int depth)
{
    if (n->k == N_COMP && n->nkids == 2) {
        put8(g, 0x5B);
        emit_h(g, n->kids[0], depth + 1, HOLE_NONE);
        put8(g, 0x5C);
        put8(g, 0x5A);
        emit_h(g, n->kids[1], depth + 1, HOLE_DUP);
        put8(g, n->op);
    } else if (n->k == N_OP && (n->op == 0x41 || n->op == 0x42) && n->nkids == 2) {
        put8(g, 0x5B);
        emit_test(g, n->kids[0], depth + 1);
        put8(g, 0x5C);
        emit_test(g, n->kids[1], depth + 1);
        put8(g, n->op);
    } else if (n->k == N_OP && n->op == 0x43 && n->nkids == 1) {
        emit_test(g, n->kids[0], depth + 1);
        put8(g, n->op);
    } else {
        gfail(g, "a filter's test of a form we don't write");
    }
}

static void emit_boundary(gctx *g, as_node *b, int depth)
{
    if (contains_hole(b, 0)) {
        emit_h(g, b, depth + 1, HOLE_NONE);
    } else {
        put8(g, 0x5A);
        emit_h(g, b, depth + 1, HOLE_DUP);
    }
}

static void emit_block(gctx *g, as_node *b, int depth)
{
    for (uint32_t i = 0; b && i < b->nkids; i++) {
        as_node *s = b->kids[i];
        emit(g, s, depth + 1);
        switch (s->term) {
        case TERM_STORE:
            put8(g, 0x4F);
            break;
        case TERM_DUPSTORE:
            put8(g, 0x5B);
            put8(g, 0x4F);
            break;
        case TERM_POP:
            put8(g, 0x5A);
            break;
        }
    }
}

static void emit_send(gctx *g, as_node *n, int depth, int holes)
{
    /* continue: the parent and `it` after the count */
    uint32_t extra = n->op == 0x10 || n->op == 0x4A ? 2 : 0;
    for (uint32_t i = 0; i + extra < n->nkids; i++)
        emit_h(g, n->kids[i], depth + 1, holes);
    push_count(g, n->n1, n->w);
    for (uint32_t i = n->nkids - extra; i < n->nkids; i++)
        emit_h(g, n->kids[i], depth + 1, holes);
    put8(g, n->op);
    put16(g, lit_index(g, n->v));
}

static void emit_op(gctx *g, as_node *n, int depth, int holes)
{
    uint8_t op = n->op;
    switch (op) {
    case 0xA0: /* PushVariable */
        if (n->n1 < 16)
            put8(g, 0xA0 | (uint32_t)n->n1);
        else {
            put8(g, 0x5D);
            put16(g, (uint32_t)n->n1);
        }
        return;
    case 0xB0:
        emit_kids(g, n, depth, holes);
        /* a script object's property: its name a literal as it is declared */
        if (g->init && n->n1 >= 0 && (uint32_t)n->n1 < g->h->n && g->h->items[n->n1])
            lit_index(g, g->h->items[n->n1]);
        if (n->n1 < 16)
            put8(g, 0xB0 | (uint32_t)n->n1);
        else {
            put8(g, 0x5E);
            put16(g, (uint32_t)n->n1);
        }
        return;
    case 0xC0:
    case 0xD0: {
        emit_kids(g, n, depth, holes);
        uint32_t i = lit_index(g, n->v);
        if (i < 16)
            put8(g, op | i);
        else {
            put8(g, op == 0xC0 ? 0x5F : 0x60);
            put16(g, i);
        }
        return;
    }
    case 0xE0:
        push_lit(g, n->v);
        return;
    case 0x62:
    case 0x63:
        emit_kids(g, n, depth, holes);
        put8(g, op);
        put16(g, (uint32_t)n->n1);
        put16(g, (uint32_t)n->n2);
        return;
    case 0x0C:
    case 0x10:
    case 0x2B:
    case 0x4A:
        emit_send(g, n, depth, holes);
        return;
    case 0x0D:
    case 0x0E:
    case 0x76:
        emit_kids(g, n, depth, holes);
        push_count(g, n->n1, n->w);
        put8(g, op);
        return;
    case 0x15: /* Error: target, parameters, their count, the message */
        for (uint32_t i = 0; i + 1 < n->nkids; i++)
            emit_h(g, n->kids[i], depth + 1, holes);
        push_count(g, n->n1, n->w);
        if (n->nkids)
            emit_h(g, n->kids[n->nkids - 1], depth + 1, holes);
        put8(g, op);
        return;
    case 0x09:
    case 0x0A: {
        if (n->nkids != 2) {
            gfail(g, "an and/or without its sides");
            return;
        }
        emit_h(g, n->kids[0], depth + 1, holes);
        uint32_t at = jump(g, op);
        emit_h(g, n->kids[1], depth + 1, holes);
        patch(g, at, g->n);
        return;
    }
    case 0x4B:
    case 0x4C:
        put8(g, op);
        put16(g, lit_index(g, n->v));
        return;
    case 0x4E:
        emit_kids(g, n, depth, holes);
        put8(g, op);
        put16(g, lit_index(g, n->v));
        return;
    }
    emit_kids(g, n, depth, holes);
    put8(g, op);
}

static void emit_h(gctx *g, as_node *n, int depth, int holes)
{
    if (g->bad)
        return;
    if (!n) {
        gfail(g, "a missing node");
        return;
    }
    if (depth > 400) {
        gfail(g, "nested too deeply");
        return;
    }
    switch (n->k) {
    case N_BLOCK:
        emit_block(g, n, depth);
        return;
    case N_OP:
        emit_op(g, n, depth, holes);
        return;
    case N_HOLE:
        if (holes == HOLE_NONE)
            return; /* its value is on the stack already */
        if (n->v) /* the examined object itself */
            push_lit(g, n->v);
        else
            put8(g, 0x5B);
        return;
    case N_FILTER: {
        if (n->nkids != 2) {
            gfail(g, "a filter without its test");
            return;
        }
        emit_h(g, n->kids[0], depth + 1, holes);
        as_obj *x = examined(n->kids[1], 0);
        if (!x) {
            gfail(g, "a filter without its examined object");
            return;
        }
        push_lit(g, x);
        emit_test(g, n->kids[1], depth + 1);
        put8(g, 0x31);
        return;
    }
    case N_RANGE:
        if (n->nkids != 4) {
            gfail(g, "a range without its parts");
            return;
        }
        emit_h(g, n->kids[0], depth + 1, holes);
        put8(g, 0x5B);
        emit_h(g, n->kids[1], depth + 1, holes);
        put8(g, 0x5C);
        put8(g, 0x5B);
        emit_boundary(g, n->kids[2], depth);
        put8(g, 0x5C);
        emit_boundary(g, n->kids[3], depth);
        put8(g, 0x32);
        return;
    case N_COMP:
        gfail(g, "a comparison outside a filter");
        return;
    case N_SETLIST:
        if (n->op) { /* {a, b} of x: each built on x, x dropped, a list made */
            emit_h(g, n->kids[0], depth + 1, holes);
            for (uint32_t i = 1; i < n->nkids; i++) {
                emit_h(g, n->kids[i], depth + 1, HOLE_DUP);
                put8(g, 0x5C);
            }
            put8(g, 0x5A);
            push_int(g, n->n1);
            put8(g, n->op);
            return;
        }
        emit_h(g, n->kids[0], depth + 1, holes);
        for (uint32_t i = 1; i < n->nkids; i++) {
            emit_h(g, n->kids[i], depth + 1, HOLE_DUP);
            put8(g, 0x5A);
        }
        return;
    case N_IF: {
        emit_h(g, n->kids[0], depth + 1, holes);
        uint32_t at = jump(g, 0x1D);
        emit_block(g, n->kids[1], depth);
        if (n->nkids > 2 && n->kids[2]) {
            uint32_t j = jump(g, 0x59);
            patch(g, at, g->n);
            emit_block(g, n->kids[2], depth);
            patch(g, j, g->n);
        } else {
            patch(g, at, g->n);
        }
        return;
    }
    case N_REPEAT: {
        uint32_t exit = jump(g, 0x17), back;
        as_node *body = n->kids[n->nkids - 1];
        if (n->op == 0) {
            put8(g, 0x68);
            back = g->n;
            put8(g, 0x5A);
        } else if (n->op == 0x19 || n->op == 0x1A) {
            put8(g, 0x68);
            back = g->n;
            emit_h(g, n->kids[0], depth + 1, HOLE_DUP);
            put8(g, n->op);
        } else {
            for (uint32_t i = 0; i + 1 < n->nkids; i++)
                emit_h(g, n->kids[i], depth + 1, HOLE_DUP);
            put8(g, 0x68);
            back = g->n;
            put8(g, n->op);
            if (n->op != 0x18)
                put16(g, (uint32_t)n->n1);
        }
        emit_block(g, body, depth);
        jump_back(g, 0x59, back);
        patch(g, exit, g->n);
        return;
    }
    case N_TRY: {
        uint32_t h = jump(g, 0x14);
        emit_block(g, n->kids[0], depth);
        uint32_t e = jump(g, 0x57);
        patch(g, h, g->n);
        put8(g, 0x58);
        put16(g, try_literal(g, n->v));
        put16(g, try_literal(g, n->w));
        emit_block(g, n->kids[1], depth);
        patch(g, e, g->n);
        return;
    }
    case N_TELL:
    case N_CONSIDER: {
        for (uint32_t i = 0; i + 1 < n->nkids; i++) {
            as_node *k = n->kids[i];
            if (n->k == N_CONSIDER && k->k == N_OP && k->op == 0xE0 && k->v && k->v->kind == V_LIST) {
                /* the attributes: one literal for the same list again */
                uint32_t li = try_literal(g, k->v);
                if (li < 16)
                    put8(g, 0xE0 | li);
                else {
                    put8(g, 0x61);
                    put16(g, li);
                }
                continue;
            }
            emit_h(g, k, depth + 1, holes);
        }
        uint32_t at = jump(g, n->k == N_TELL ? 0x12 : 0x13);
        emit_block(g, n->kids[n->nkids - 1], depth);
        if (n->k == N_TELL) {
            patch(g, at, g->n);
            put8(g, 0x55);
        } else { /* considering's jumps past its end */
            put8(g, 0x56);
            patch(g, at, g->n);
        }
        return;
    }
    case N_TIMEOUT:
    case N_TRANSACTION:
        for (uint32_t i = 0; i + 1 < n->nkids; i++)
            emit_h(g, n->kids[i], depth + 1, holes);
        put8(g, n->k == N_TIMEOUT ? 0x6E : 0x70);
        emit_block(g, n->kids[n->nkids - 1], depth);
        put8(g, n->k == N_TIMEOUT ? 0x6F : 0x71);
        return;
    case N_HANDLER:
        emit_block(g, n->kids[0], depth);
        return;
    }
    gfail(g, "a node of kind %d", n->k);
}

static void emit(gctx *g, as_node *n, int depth) { emit_h(g, n, depth, HOLE_DUP); }

/* The applications a handler names come first among its literals:
 * AppleScript makes them as it reads the source, to have their terms. */
static void applications_first(gctx *g, as_node *n, int depth)
{
    if (!n || depth > 300 || n->k == N_HOLE)
        return;
    if (n->k == N_OP && n->op == 0xE0 && n->v && n->v->kind == V_APP)
        lit_index(g, n->v);
    for (uint32_t i = 0; i < n->nkids; i++)
        applications_first(g, n->kids[i], depth + 1);
}

bool as_codegen(as_node *body, as_obj *h, char *why, size_t whylen)
{
    gctx g = { .why = why, .whylen = whylen, .h = h };
    g.init = h->a && h->a->kind == V_EVENT && h->a->ev[0] == T("ascr") && h->a->ev[1] == T("init");
    snprintf(why, whylen, "%s", "");
    g.lits = as_new(V_VECTOR);
    g.lits->btype = -1;

    emit(&g, body, 0);
    if (g.n > 65535)
        gfail(&g, "a handler too long");
    if (!g.bad) {
        as_obj *code = as_text(g.code, g.n);
        code->kind = V_BYTES;
        h->d = code;
        h->c = g.lits;
    }
    bb_host_free(g.code);
    return !g.bad;
}

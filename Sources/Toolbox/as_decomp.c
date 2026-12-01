/*
 * AppleScript's decompiler, the first half (M14): a handler's bytecode
 * read into the tree of as_ast.h by running it symbolically.  Every
 * instruction that makes a value pushes a node holding the nodes it took
 * off the stack; the jumps' structures (if, repeat, try, tell, considering,
 * timeouts) become statements with blocks of their own.
 *
 * The compiler's stack shuffles are kept as holes: a Dup pushes a hole
 * standing for the value under it, which the instructions after it build
 * on (a range's boundaries, a filter's left sides, the items of `set {a,
 * b} to ...`, the count a `repeat with x in` takes); the code generator
 * makes the same shuffles again from where the holes are.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "as_ast.h"
#include "tb_internal.h"

#define T(s) fourcc(s)

/* ---------------------------------------------------------------------- */
/* The arena */

struct as_arena {
    void **ptrs;
    uint32_t n, cap;
};

as_arena *as_arena_new(void)
{
    as_arena *a = bb_host_calloc(1, sizeof *a);
    return a;
}

static void *arena_alloc(as_arena *a, size_t n)
{
    if (a->n == a->cap) {
        a->cap = a->cap ? a->cap * 2 : 256;
        a->ptrs = bb_host_realloc(a->ptrs, a->cap * sizeof *a->ptrs);
    }
    void *p = bb_host_calloc(1, n);
    a->ptrs[a->n++] = p;
    return p;
}

void as_arena_free(as_arena *a)
{
    if (!a)
        return;
    for (uint32_t i = 0; i < a->n; i++)
        bb_host_free(a->ptrs[i]);
    bb_host_free(a->ptrs);
    bb_host_free(a);
}

as_node *as_node_new(as_arena *a, as_node_kind k)
{
    as_node *n = arena_alloc(a, sizeof *n);
    n->k = (uint8_t)k;
    return n;
}

void as_node_add(as_arena *a, as_node *n, as_node *kid)
{
    if (n->nkids == n->cap) {
        uint32_t cap = n->cap ? n->cap * 2 : 4;
        as_node **k = arena_alloc(a, cap * sizeof *k);
        if (n->nkids)
            memcpy(k, n->kids, n->nkids * sizeof *k);
        n->kids = k;
        n->cap = cap;
    }
    n->kids[n->nkids++] = kid;
}

/* ---------------------------------------------------------------------- */
/* The symbolic machine */

typedef struct {
    as_arena *a;
    const uint8_t *code;
    uint32_t len;
    as_obj *lits;
    as_node **st;
    uint32_t sp, cap;
    int filter; /* inside a filter: its shuffles are free */
    bool bad;
    char *why;
    size_t whylen;
} dctx;

static bool fail(dctx *d, uint32_t pc, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static bool fail(dctx *d, uint32_t pc, const char *fmt, ...)
{
    if (!d->bad) {
        char m[160];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(m, sizeof m, fmt, ap);
        va_end(ap);
        snprintf(d->why, d->whylen, "%s at %04X", m, pc);
    }
    d->bad = true;
    return false;
}

static void spush(dctx *d, as_node *n)
{
    if (d->sp == d->cap) {
        d->cap = d->cap ? d->cap * 2 : 64;
        d->st = bb_host_realloc(d->st, d->cap * sizeof *d->st);
    }
    d->st[d->sp++] = n;
}

static uint32_t u16at(dctx *d, uint32_t pc) { return pc + 2 <= d->len ? (uint32_t)d->code[pc] << 8 | d->code[pc + 1] : 0; }

/* A jump's target: relative to its operand. */
static uint32_t target_at(dctx *d, uint32_t pc) { return (uint32_t)((int32_t)pc + (int16_t)u16at(d, pc)); }

static as_obj *lit(dctx *d, uint32_t i, uint32_t pc)
{
    if (!d->lits || i >= d->lits->n) {
        fail(d, pc, "literal %u out of range", i);
        return NULL;
    }
    return d->lits->items[i];
}

static as_node *op_node(dctx *d, uint8_t op)
{
    as_node *n = as_node_new(d->a, N_OP);
    n->op = op;
    return n;
}

/* An integer a count instruction pushed. */
static bool int_of(const as_node *n, int32_t *out)
{
    if (n->k != N_OP)
        return false;
    if (n->op >= 0x69 && n->op <= 0x6D) {
        *out = n->op - 0x6A;
        return true;
    }
    if ((n->op == 0x61 || n->op >= 0xE0) && n->v && n->v->kind == V_INT) {
        *out = n->v->i;
        return true;
    }
    return false;
}

static bool has_hole(const as_node *n, int depth)
{
    if (!n || depth > 200)
        return false;
    if (n->k == N_HOLE)
        return true;
    for (uint32_t i = 0; i < n->nkids; i++)
        if (has_hole(n->kids[i], depth + 1))
            return true;
    return false;
}

/* The block's statements are the stack's nodes above base, each taken
 * off as a StoreResult or a Pop ends it. */
static as_node *run(dctx *d, uint32_t from, uint32_t to, const uint8_t *stops, uint32_t *end, as_node *first);

/* Take n nodes off the stack (into a new node's kids, in push order). */
static bool take(dctx *d, uint32_t base, as_node *n, uint32_t count, uint32_t pc)
{
    if (d->sp < base + count)
        return fail(d, pc, "stack underflow (op %02X)", d->code[pc]);
    for (uint32_t i = d->sp - count; i < d->sp; i++)
        as_node_add(d->a, n, d->st[i]);
    d->sp -= count;
    return true;
}

/* An expression: a block that leaves one value and nothing else. */
static as_node *expr(dctx *d, uint32_t from, uint32_t to, const uint8_t *stops, uint32_t *end, as_node *first)
{
    as_node *b = run(d, from, to, stops, end, first);
    if (!b)
        return NULL;
    if (b->nkids != 1 || b->kids[0]->term != TERM_NONE || !b->valued) {
        fail(d, from, "not one expression (%u statements)", b->nkids);
        return NULL;
    }
    return b->kids[0];
}

/* The structure a statement leaves: its value on the stack, or in the
 * block's statements when it leaves none. */
static void place(dctx *d, as_node *blk, uint32_t base, as_node *n)
{
    if (n->valued) {
        spush(d, n);
    } else {
        /* the values above base are statements before it */
        for (uint32_t i = base; i < d->sp; i++)
            as_node_add(d->a, blk, d->st[i]);
        d->sp = base;
        as_node_add(d->a, blk, n);
    }
}

static bool block_valued(const as_node *b) { return b && b->valued; }

/* The repeat instructions, with their own operand or none. */
static bool is_repeat_op(uint8_t op) { return op >= 0x18 && op <= 0x1C; }

static bool parse_repeat(dctx *d, as_node *blk, uint32_t base, uint32_t pc, uint32_t *next)
{
    uint32_t exit = target_at(d, pc + 1);
    if (exit < pc + 6 || exit > d->len || d->code[exit - 3] != 0x59)
        return fail(d, pc, "a repeat without its jump back");
    uint32_t back = target_at(d, exit - 2);
    as_node *r = as_node_new(d->a, N_REPEAT);
    r->valued = true;
    uint32_t body_from;
    if (back < pc + 3 || back >= exit) {
        return fail(d, pc, "a repeat's jump back goes elsewhere");
    } else if (is_repeat_op(d->code[back]) && d->code[back] != 0x19 && d->code[back] != 0x1A) {
        /* times, in a list, from/to: the operands, then the instruction */
        uint8_t op = d->code[back];
        r->op = op;
        as_node *init = run(d, pc + 3, back, NULL, NULL, NULL);
        if (!init)
            return false;
        uint32_t want = op == 0x18 ? 3 : 4;
        if (init->nkids != want)
            return fail(d, pc, "a repeat with %u operands", init->nkids);
        for (uint32_t i = 0; i + 1 < want; i++)
            as_node_add(d->a, r, init->kids[i]);
        if (init->kids[want - 1]->k != N_OP || init->kids[want - 1]->op != 0x68)
            return fail(d, pc, "a repeat without its slot");
        if (op != 0x18) {
            r->n1 = (int32_t)u16at(d, back + 1);
            body_from = back + 3;
        } else {
            body_from = back + 1;
        }
    } else if (back == pc + 4 && d->code[pc + 3] == 0x68 && d->code[back] == 0x5A) {
        /* forever: a slot, and each pass drops the last one's value */
        r->op = 0;
        body_from = back + 1;
    } else if (back == pc + 4 && d->code[pc + 3] == 0x68) {
        /* while, until: a slot, the condition, the instruction */
        static const uint8_t stops[] = { 0x19, 0x1A, 0 };
        uint32_t at;
        as_node *cond = expr(d, back, exit, stops, &at, NULL);
        if (!cond)
            return false;
        if (at >= exit || (d->code[at] != 0x19 && d->code[at] != 0x1A))
            return fail(d, pc, "a while without its test");
        r->op = d->code[at];
        as_node_add(d->a, r, cond);
        body_from = at + 1;
    } else {
        return fail(d, pc, "a repeat of a form we don't know (back to %04X)", back);
    }
    as_node *body = run(d, body_from, exit - 3, NULL, NULL, NULL);
    if (!body)
        return false;
    as_node_add(d->a, r, body);
    place(d, blk, base, r);
    *next = exit;
    return true;
}

static bool parse_if(dctx *d, as_node *blk, uint32_t base, uint32_t pc, uint32_t *next)
{
    if (d->sp <= base)
        return fail(d, pc, "an if without its condition");
    as_node *cond = d->st[--d->sp];
    uint32_t t = target_at(d, pc + 1);
    if (t < pc + 3 || t > d->len)
        return fail(d, pc, "an if that jumps out");
    as_node *r = as_node_new(d->a, N_IF);
    as_node_add(d->a, r, cond);
    uint32_t then_end = t, end = t;
    bool has_else = false;
    if (t >= pc + 6 && d->code[t - 3] == 0x59) {
        uint32_t j = target_at(d, t - 2);
        if (j >= t && j <= d->len) {
            then_end = t - 3;
            end = j;
            has_else = true;
        }
    }
    as_node *then = run(d, pc + 3, then_end, NULL, NULL, NULL);
    if (!then)
        return false;
    as_node_add(d->a, r, then);
    if (has_else) {
        as_node *els = run(d, t, end, NULL, NULL, NULL);
        if (!els)
            return false;
        as_node_add(d->a, r, els);
        r->valued = block_valued(then) || block_valued(els);
        if (block_valued(then) != block_valued(els))
            r->n1 = block_valued(then) ? 1 : 2; /* which side has the value */
    } else {
        as_node_add(d->a, r, NULL);
        r->valued = false;
        r->n1 = block_valued(then) ? 1 : 0;
    }
    place(d, blk, base, r);
    *next = end;
    return true;
}

static bool parse_try(dctx *d, as_node *blk, uint32_t base, uint32_t pc, uint32_t *next)
{
    uint32_t h = target_at(d, pc + 1);
    if (h < pc + 6 || h + 5 > d->len || d->code[h - 3] != 0x57 || d->code[h] != 0x58)
        return fail(d, pc, "a try without its handler");
    uint32_t end = target_at(d, h - 2);
    if (end < h + 5 || end > d->len)
        return fail(d, pc, "a try that ends elsewhere");
    as_node *r = as_node_new(d->a, N_TRY);
    as_node *body = run(d, pc + 3, h - 3, NULL, NULL, NULL);
    if (!body)
        return false;
    r->v = lit(d, u16at(d, h + 1), h);
    r->w = lit(d, u16at(d, h + 3), h);
    if (!r->v || !r->w)
        return false;
    as_node *handler = run(d, h + 5, end, NULL, NULL, NULL);
    if (!handler)
        return false;
    as_node_add(d->a, r, body);
    as_node_add(d->a, r, handler);
    r->valued = block_valued(body) || block_valued(handler);
    if (block_valued(body) != block_valued(handler))
        r->n1 = block_valued(body) ? 1 : 2;
    place(d, blk, base, r);
    *next = end;
    return true;
}

/* tell and considering: an operand to their end instruction. */
static bool parse_span(dctx *d, as_node *blk, uint32_t base, uint32_t pc, uint32_t *next, as_node_kind k, uint8_t endop,
                       uint32_t nops)
{
    uint32_t e = target_at(d, pc + 1);
    if (k == N_CONSIDER) /* considering's goes past its end */
        e--;
    if (e < pc + 3 || e >= d->len || d->code[e] != endop)
        return fail(d, pc, "a block without its end");
    as_node *r = as_node_new(d->a, k);
    if (!take(d, base, r, nops, pc))
        return false;
    as_node *body = run(d, pc + 3, e, NULL, NULL, NULL);
    if (!body)
        return false;
    as_node_add(d->a, r, body);
    r->valued = block_valued(body);
    place(d, blk, base, r);
    *next = e + 1;
    return true;
}

/* with timeout and with transaction: their end has no operand; the block
 * runs to the end instruction at its own level. */
static bool parse_with(dctx *d, as_node *blk, uint32_t base, uint32_t pc, uint32_t *next, as_node_kind k, uint8_t endop,
                       uint32_t nops)
{
    as_node *r = as_node_new(d->a, k);
    if (!take(d, base, r, nops, pc))
        return false;
    uint8_t stops[] = { endop, 0 };
    uint32_t at;
    as_node *body = run(d, pc + 1, d->len, stops, &at, NULL);
    if (!body)
        return false;
    if (at >= d->len || d->code[at] != endop)
        return fail(d, pc, "a with block without its end");
    as_node_add(d->a, r, body);
    r->valued = block_valued(body);
    place(d, blk, base, r);
    *next = at + 1;
    return true;
}

static bool is_examined(const as_obj *v) { return v && v->kind == V_VECTOR && v->btype == 19 && v->n == 0; }

/* Run [from, to) as a block, stopping early at an instruction in stops
 * (*end: where it stopped).  first: a node on the stack at the start. */
static as_node *run(dctx *d, uint32_t from, uint32_t to, const uint8_t *stops, uint32_t *end, as_node *first)
{
    as_node *blk = as_node_new(d->a, N_BLOCK);
    uint32_t base = d->sp;
    if (first)
        spush(d, first);
    uint32_t pc = from;
    while (pc < to && !d->bad) {
        uint8_t op = d->code[pc];
        if (stops && op && strchr((const char *)stops, op))
            break;
        as_node *n;
        uint32_t next = pc + 1;
        switch (op) {
        case 0x00: case 0x01: case 0x02: case 0x03: case 0x04: case 0x05: case 0x06: case 0x07: case 0x08:
        case 0x1E: case 0x1F: case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: case 0x26:
        case 0x38: case 0x39: case 0x3A: case 0x3B: case 0x3C: case 0x3D: case 0x3E: case 0x3F: case 0x40:
        case 0x41: case 0x42: case 0x44:
            n = op >= 0x38 && op <= 0x40 ? as_node_new(d->a, N_COMP) : op_node(d, op);
            n->op = op;
            if (!take(d, base, n, 2, pc))
                return NULL;
            spush(d, n);
            break;
        case 0x0B: case 0x27: case 0x11: case 0x45: case 0x28: case 0x51: case 0x43:
            n = op_node(d, op);
            if (!take(d, base, n, 1, pc))
                return NULL;
            spush(d, n);
            break;
        case 0x09: case 0x0A: { /* And, Or: the right side up to the target */
            uint32_t t = target_at(d, pc + 1);
            if (t <= pc + 3 || t > to)
                return fail(d, pc, "an and/or that jumps out"), NULL;
            n = op_node(d, op);
            if (!take(d, base, n, 1, pc))
                return NULL;
            as_node *b = expr(d, pc + 3, t, NULL, NULL, NULL);
            if (!b)
                return NULL;
            as_node_add(d->a, n, b);
            spush(d, n);
            next = t;
            break;
        }
        case 0x0C: case 0x10: case 0x2B: case 0x4A: { /* sends: direct or target, parameters, their count */
            n = op_node(d, op);
            n->v = lit(d, u16at(d, pc + 1), pc);
            if (!n->v)
                return NULL;
            as_node *extra[2] = { NULL, NULL };
            if (op == 0x10 || op == 0x4A) { /* continue: the parent and `it` after the count */
                if (d->sp < base + 2)
                    return fail(d, pc, "a continue without its parent"), NULL;
                extra[1] = d->st[--d->sp];
                extra[0] = d->st[--d->sp];
            }
            int32_t cnt;
            if (d->sp <= base || !int_of(d->st[d->sp - 1], &cnt) || cnt < 0)
                return fail(d, pc, "a send without its count"), NULL;
            n->n1 = cnt;
            n->w = d->st[d->sp - 1]->v; /* the count's own literal, if one */
            d->sp--;
            if (!take(d, base, n, (uint32_t)cnt + 1, pc))
                return NULL;
            if (extra[0]) {
                as_node_add(d->a, n, extra[0]);
                as_node_add(d->a, n, extra[1]);
            }
            spush(d, n);
            next = pc + 3;
            break;
        }
        case 0x0D: case 0x0E: case 0x76: case 0x15: { /* lists, records, error: their count on top */
            int32_t cnt;
            as_node *msg = NULL;
            if (op == 0x15) { /* Error: the message above the count */
                if (d->sp <= base)
                    return fail(d, pc, "an error without its message"), NULL;
                msg = d->st[--d->sp];
            }
            if (d->sp <= base || !int_of(d->st[d->sp - 1], &cnt) || cnt < 0)
                return fail(d, pc, "a list without its count"), NULL;
            n = op_node(d, op);
            n->n1 = cnt;
            n->w = d->st[d->sp - 1]->v;
            d->sp--;
            if (!take(d, base, n, (uint32_t)cnt + (op == 0x15), pc))
                return NULL;
            if (msg)
                as_node_add(d->a, n, msg);
            spush(d, n);
            break;
        }
        case 0x0F: /* Return: as a value, for the stack's balance (the
                    * handler's own last Return takes it) */
            n = op_node(d, op);
            if (!take(d, base, n, 1, pc))
                return NULL;
            n->valued = true;
            spush(d, n);
            break;
        case 0x12:
            if (!parse_span(d, blk, base, pc, &next, N_TELL, 0x55, 1))
                return NULL;
            break;
        case 0x13:
            if (!parse_span(d, blk, base, pc, &next, N_CONSIDER, 0x56, 2))
                return NULL;
            break;
        case 0x14:
            if (!parse_try(d, blk, base, pc, &next))
                return NULL;
            break;
        case 0x16: /* Exit: leaves the loop's value */
            n = op_node(d, op);
            n->valued = true;
            spush(d, n);
            break;
        case 0x17:
            if (!parse_repeat(d, blk, base, pc, &next))
                return NULL;
            break;
        case 0x1D:
            if (!parse_if(d, blk, base, pc, &next))
                return NULL;
            break;
        case 0x6E:
            if (!parse_with(d, blk, base, pc, &next, N_TIMEOUT, 0x6F, 1))
                return NULL;
            break;
        case 0x70:
            if (!parse_with(d, blk, base, pc, &next, N_TRANSACTION, 0x71, 0))
                return NULL;
            break;
        case 0x29: case 0x2A: case 0x50: case 0x64: case 0x65: case 0x66: case 0x67: case 0x68:
        case 0x69: case 0x6A: case 0x6B: case 0x6C: case 0x6D:
            spush(d, op_node(d, op));
            break;
        case 0x2C: case 0x2D: case 0x2E: case 0x2F: case 0x30: case 0x31: case 0x32: case 0x33: case 0x34:
        case 0x35: case 0x36: case 0x37: { /* object specifiers */
            static const uint8_t takes[12] = { 2, 2, 2, 3, 4, 2, 4, 2, 2, 1, 1, 2 };
            if (op == 0x31) {
                n = as_node_new(d->a, N_FILTER);
                n->op = op;
            } else if (op == 0x32) {
                n = as_node_new(d->a, N_RANGE);
                n->op = op;
            } else {
                n = op_node(d, op);
            }
            if (!take(d, base, n, takes[op - 0x2C], pc))
                return NULL;
            if (op == 0x31) {
                if (!d->filter)
                    return fail(d, pc, "a filter without its examined object"), NULL;
                d->filter--;
            }
            spush(d, n);
            break;
        }
        case 0x46: case 0x47: /* SetData, CopyData: the value, the target */
            n = op_node(d, op);
            if (!take(d, base, n, 2, pc))
                return NULL;
            spush(d, n);
            break;
        case 0x4F: /* StoreResult: the statement's end */
            if (d->sp <= base)
                return fail(d, pc, "a statement without a value"), NULL;
            if (d->sp > base + 1)
                return fail(d, pc, "values left before a statement (%u)", d->sp - base - 1), NULL;
            n = d->st[--d->sp];
            n->term = TERM_STORE;
            as_node_add(d->a, blk, n);
            break;
        case 0x5A: /* Pop */
            if (d->sp <= base)
                return fail(d, pc, "a pop of nothing"), NULL;
            n = d->st[d->sp - 1];
            if (n->k == N_HOLE) {
                d->sp--; /* a shuffle the code generator makes again */
            } else if (has_hole(n, 0) && d->sp >= base + 2) {
                /* an item of set {a, b} to ...: the value under it */
                as_node *v = d->st[d->sp - 2];
                if (v->k != N_SETLIST) {
                    as_node *s = as_node_new(d->a, N_SETLIST);
                    as_node_add(d->a, s, v);
                    d->st[d->sp - 2] = v = s;
                }
                as_node_add(d->a, v, n);
                d->sp--;
            } else if (d->sp >= base + 2 && has_hole(d->st[d->sp - 2], 0)) {
                /* {a, b} of x: each item built on x, then x dropped and
                 * the items made a list */
                uint32_t k = 0;
                while (d->sp - 1 - k > base && has_hole(d->st[d->sp - 2 - k], 0))
                    k++;
                int32_t cnt;
                as_node *c = NULL;
                uint32_t at = pc + 1;
                if (at < to && d->code[at] >= 0x69 && d->code[at] <= 0x6D) {
                    cnt = d->code[at] - 0x6A;
                    at++;
                } else if (at < to && d->code[at] >= 0xE0) {
                    as_obj *cv = lit(d, d->code[at] & 0x1F, at);
                    if (!cv || cv->kind != V_INT)
                        return fail(d, pc, "a list of properties without its count"), NULL;
                    cnt = cv->i;
                    at++;
                } else {
                    return fail(d, pc, "values left before a pop"), NULL;
                }
                if (at >= to || (d->code[at] != 0x76 && d->code[at] != 0x0D) || cnt <= 0 || (uint32_t)cnt > k)
                    return fail(d, pc, "values left before a pop"), NULL;
                as_node *l = as_node_new(d->a, N_SETLIST);
                l->op = d->code[at];
                l->n1 = cnt;
                (void)c;
                as_node *x = d->st[d->sp - 1];
                as_node_add(d->a, l, x);
                for (uint32_t i = d->sp - 1 - (uint32_t)cnt; i < d->sp - 1; i++)
                    as_node_add(d->a, l, d->st[i]);
                d->sp -= (uint32_t)cnt + 1;
                spush(d, l);
                next = at + 1;
            } else {
                if (d->sp > base + 1)
                    return fail(d, pc, "values left before a pop"), NULL;
                n->term = TERM_POP;
                as_node_add(d->a, blk, n);
                d->sp--;
            }
            break;
        case 0x5B: /* Dup */
            if (d->sp <= base)
                return fail(d, pc, "a dup of nothing"), NULL;
            if (pc + 2 == to && d->code[pc + 1] == 0x4F) {
                /* the last statement of a loop's body: its value kept */
                d->st[d->sp - 1]->term = TERM_DUPSTORE;
                next = pc + 2;
                break;
            }
            n = as_node_new(d->a, N_HOLE);
            as_node_add(d->a, n, d->st[d->sp - 1]);
            spush(d, n);
            break;
        case 0x5C: { /* Swap */
            if (d->sp < base + 2)
                return fail(d, pc, "a swap of too little"), NULL;
            as_node *t = d->st[d->sp - 1];
            d->st[d->sp - 1] = d->st[d->sp - 2];
            d->st[d->sp - 2] = t;
            break;
        }
        case 0x5D: case 0x5E: /* PushVariableExtended, PopVariableExtended */
            n = op_node(d, op == 0x5D ? 0xA0 : 0xB0);
            n->n1 = (int32_t)u16at(d, pc + 1);
            if (op == 0x5E && !take(d, base, n, 1, pc))
                return NULL;
            spush(d, n);
            next = pc + 3;
            break;
        case 0x5F: case 0x60: case 0x61: /* globals and literals, extended */
            n = op_node(d, op == 0x5F ? 0xC0 : op == 0x60 ? 0xD0 : 0xE0);
            n->v = lit(d, u16at(d, pc + 1), pc);
            if (!n->v)
                return NULL;
            if (op == 0x60 && !take(d, base, n, 1, pc))
                return NULL;
            if (op == 0x61 && is_examined(n->v)) {
                n->k = N_HOLE;
                d->filter++;
            }
            spush(d, n);
            next = pc + 3;
            break;
        case 0x62: case 0x63: /* properties of the script or one it is in */
            n = op_node(d, op);
            n->n1 = (int32_t)u16at(d, pc + 1);
            n->n2 = (int32_t)u16at(d, pc + 3);
            if (op == 0x63 && !take(d, base, n, 1, pc))
                return NULL;
            spush(d, n);
            next = pc + 5;
            break;
        case 0x4B: case 0x4C: /* a script object's definition, a handler of one */
            n = op_node(d, op);
            n->v = lit(d, u16at(d, pc + 1), pc);
            if (!n->v)
                return NULL;
            spush(d, n);
            next = pc + 3;
            break;
        case 0x4E: /* a property of the script object being defined, by name */
            n = op_node(d, op);
            n->v = lit(d, u16at(d, pc + 1), pc);
            if (!n->v || !take(d, base, n, 1, pc))
                return NULL;
            spush(d, n);
            next = pc + 3;
            break;
        case 0x53: /* the script object defined, under its name */
            n = op_node(d, op);
            if (!take(d, base, n, 3, pc))
                return NULL;
            spush(d, n);
            break;
        default:
            if (op >= 0xA0 && op <= 0xBF) {
                n = op_node(d, op & 0xF0);
                n->n1 = op & 0xF;
                if (op >= 0xB0 && !take(d, base, n, 1, pc))
                    return NULL;
                spush(d, n);
            } else if (op >= 0xC0 && op <= 0xDF) {
                n = op_node(d, op & 0xF0);
                n->v = lit(d, op & 0xF, pc);
                if (!n->v)
                    return NULL;
                if (op >= 0xD0 && !take(d, base, n, 1, pc))
                    return NULL;
                spush(d, n);
            } else if (op >= 0xE0) {
                n = op_node(d, 0xE0);
                n->v = lit(d, op & 0x1F, pc);
                if (!n->v)
                    return NULL;
                if (is_examined(n->v)) {
                    n->k = N_HOLE;
                    d->filter++;
                }
                spush(d, n);
            } else {
                return fail(d, pc, "instruction %02X", op), NULL;
            }
            break;
        }
        pc = next;
    }
    if (d->bad)
        return NULL;
    if (end)
        *end = pc;
    else if (pc != to)
        return fail(d, pc, "a block that runs past its end"), NULL;
    blk->valued = d->sp > base;
    for (uint32_t i = base; i < d->sp; i++)
        as_node_add(d->a, blk, d->st[i]);
    d->sp = base;
    return blk;
}

as_node *as_decompile(as_arena *a, as_obj *h, char *why, size_t whylen)
{
    if (!h || h->kind != V_HANDLER || !h->d || h->d->kind != V_BYTES) {
        snprintf(why, whylen, "not a handler");
        return NULL;
    }
    dctx d = { .a = a, .code = h->d->bytes, .len = h->d->n, .lits = h->c, .why = why, .whylen = whylen };
    snprintf(why, whylen, "%s", "");
    as_node *body = run(&d, 0, d.len, NULL, NULL, NULL);
    bb_host_free(d.st);
    if (!body)
        return NULL;
    as_node *hn = as_node_new(a, N_HANDLER);
    hn->v = h->a;
    hn->w = h;
    as_node_add(a, hn, body);
    return hn;
}

/* ---------------------------------------------------------------------- */
/* The round trip (tests) */

typedef struct {
    as_obj **v;
    uint32_t n, cap;
} hlist;

static void collect(hlist *l, as_obj *v, int depth)
{
    if (!v || depth > 64)
        return;
    for (uint32_t i = 0; i < l->n; i++)
        if (l->v[i] == v)
            return;
    if (v->kind == V_HANDLER) {
        if (l->n == l->cap) {
            l->cap = l->cap ? l->cap * 2 : 32;
            l->v = bb_host_realloc(l->v, l->cap * sizeof *l->v);
        }
        l->v[l->n++] = v;
        for (uint32_t i = 0; v->c && i < v->c->n; i++)
            collect(l, v->c->items[i], depth + 1);
    } else if (v->kind == V_SCRIPT) {
        if (l->n == l->cap) {
            l->cap = l->cap ? l->cap * 2 : 32;
            l->v = bb_host_realloc(l->v, l->cap * sizeof *l->v);
        }
        l->v[l->n++] = v;
        for (uint32_t i = 0; v->b && i < v->b->n; i++)
            collect(l, v->b->items[i], depth + 1);
    } else if (v->kind == V_LIST || v->kind == V_RECORD) {
        for (uint32_t i = 0; i < v->n; i++)
            collect(l, v->items[i], depth + 1);
    }
}

/* BLUEBOX_RT_STATS: where the compiler put GetData, to the log (for
 * working out the parser's rule). */
static bool is_ref_op(const as_node *n)
{
    return n && ((n->k == N_OP && n->op >= 0x2C && n->op <= 0x37) || n->k == N_FILTER || n->k == N_RANGE);
}

static void rt_stats(const as_node *n, const as_node *parent, int slot, int depth)
{
    if (!n || depth > 200 || n->k == N_HOLE) /* a hole's kid is a value seen already */
        return;
    char pk[32];
    if (parent)
        snprintf(pk, sizeof pk, "%d/%02X/%d", parent->k, parent->op, slot);
    else
        snprintf(pk, sizeof pk, "-");
    if (n->k == N_BLOCK && n->nkids) {
        const as_node *l = n->kids[n->nkids - 1];
        const as_node *p = n->nkids > 1 ? n->kids[n->nkids - 2] : NULL;
        if (l->k == N_OP && l->op == 0x50 && p)
            fprintf(stderr, "RTS end getresult after %d/%02X in %s\n", p->k, p->op, pk);
        else
            fprintf(stderr, "RTS end last %d/%02X term %d in %s\n", l->k, l->op, l->term, pk);
    }
    if (n->k == N_OP && n->op == 0x45 && n->nkids == 1)
        fprintf(stderr, "RTS get %s kid %d/%02X%s\n", pk, n->kids[0]->k, n->kids[0]->op, is_ref_op(n->kids[0]) ? " ref" : "");
    else if (is_ref_op(n) && !(parent && parent->k == N_OP && parent->op == 0x45))
        fprintf(stderr, "RTS bare %s ref %d/%02X\n", pk, n->k, n->op);
    for (uint32_t i = 0; i < n->nkids; i++)
        rt_stats(n->kids[i], n, (int)i, depth + 1);
}

bool as_roundtrip_check(const uint8_t *data, size_t len, int *handlers, int *same, char *why, size_t whylen)
{
    char err[160];
    *handlers = *same = 0;
    snprintf(why, whylen, "%s", "");
    as_obj *s = as_fasload(data, len, err, sizeof err);
    if (!s) {
        snprintf(why, whylen, "not read: %s", err);
        return false;
    }
    hlist l = { 0 };
    collect(&l, s, 0);
    bool ok = true;
    for (uint32_t i = 0; i < l.n; i++) {
        as_obj *h = l.v[i];
        if (h->kind != V_HANDLER)
            continue;
        (*handlers)++;
        if (getenv("BLUEBOX_RT_STATS")) {
            char nm[64];
            as_show(h->a, nm, sizeof nm);
            fprintf(stderr, "RTS handler %s\n", nm);
        }
        as_arena *a = as_arena_new();
        char w[160];
        as_node *t = as_decompile(a, h, w, sizeof w);
        if (t && getenv("BLUEBOX_RT_STATS"))
            rt_stats(t, NULL, 0, 0);
        as_obj copy = *h;
        bool good = false;
        if (!t) {
            snprintf(err, sizeof err, "decompile: %s", w);
        } else if (!as_codegen(t->kids[0], &copy, w, sizeof w)) {
            snprintf(err, sizeof err, "codegen: %s", w);
        } else if (copy.d->n != h->d->n || memcmp(copy.d->bytes, h->d->bytes, h->d->n)) {
            uint32_t k = 0;
            while (k < copy.d->n && k < h->d->n && copy.d->bytes[k] == h->d->bytes[k])
                k++;
            snprintf(err, sizeof err, "code differs at %04X (%u vs %u bytes)", k, copy.d->n, h->d->n);
            if (getenv("BLUEBOX_RT_DUMP")) {
                fprintf(stderr, "RT orig ");
                for (uint32_t j = 0; j < h->d->n; j++)
                    fprintf(stderr, "%02x", h->d->bytes[j]);
                fprintf(stderr, "\nRT mine ");
                for (uint32_t j = 0; j < copy.d->n; j++)
                    fprintf(stderr, "%02x", copy.d->bytes[j]);
                fprintf(stderr, "\n");
            }
        } else if (copy.c->n != h->c->n) {
            snprintf(err, sizeof err, "%u literals, not %u", copy.c->n, h->c->n);
        } else {
            good = true;
            for (uint32_t k = 0; k < h->c->n && good; k++)
                if (copy.c->items[k] != h->c->items[k] &&
                    !(copy.c->items[k]->kind == V_IDENT && h->c->items[k]->kind == V_IDENT &&
                      copy.c->items[k]->n == h->c->items[k]->n &&
                      !memcmp(copy.c->items[k]->bytes, h->c->items[k]->bytes, h->c->items[k]->n))) {
                    good = false;
                    snprintf(err, sizeof err, "literal %u differs", k);
                }
        }
        as_arena_free(a);
        if (good) {
            (*same)++;
        } else if (ok) {
            char nm[64];
            as_show(h->a, nm, sizeof nm);
            snprintf(why, whylen, "%s: %s", nm, err);
            ok = false;
        }
    }
    bb_host_free(l.v);
    return ok;
}

/* ---------------------------------------------------------------------- */
/* The round trip through source (tests) */

#include "as_parse.h"

static int event_flag_diffs;

static bool lit_equal(as_obj *a, as_obj *b, int depth);

/* BLUEBOX_RT_DUMP: a file the round trip writes each differing handler's
 * bytecode and literals to (tests). */
static void rt_dump(as_obj *a, as_obj *b)
{
    FILE *df = getenv("BLUEBOX_RT_DUMP") && a->d && b->d ? fopen(getenv("BLUEBOX_RT_DUMP"), "a") : NULL;
    if (df) {
        char nm[64];
        as_show(a->a, nm, sizeof nm);
        fprintf(df, "RT handler %s\n", nm);
        fprintf(df, "RT orig ");
        for (uint32_t j = 0; j < a->d->n; j++)
            fprintf(df, "%02x", a->d->bytes[j]);
        fprintf(df, "\nRT mine ");
        for (uint32_t j = 0; j < b->d->n; j++)
            fprintf(df, "%02x", b->d->bytes[j]);
        fprintf(df, "\n");
        for (int w = 0; w < 2; w++) {
            as_obj *c = w ? b->c : a->c;
            fprintf(df, "RT lits %s", w ? "mine" : "orig");
            for (uint32_t j = 0; c && j < c->n; j++) {
                char x[96];
                as_show(c->items[j], x, sizeof x);
                for (char *q = x; *q; q++)
                    if (*q == '\t' || *q == '\r' || *q == '\n')
                        *q = ' ';
                fprintf(df, "\t%s", x);
            }
            fprintf(df, "\n");
        }
        fclose(df);
    }
}

static bool handler_equal(as_obj *a, as_obj *b, int depth, char *why, size_t whylen)
{
    if (!a->d || !b->d || a->d->n != b->d->n || memcmp(a->d->bytes, b->d->bytes, a->d->n)) {
        uint32_t k = 0;
        while (a->d && b->d && k < a->d->n && k < b->d->n && a->d->bytes[k] == b->d->bytes[k])
            k++;
        snprintf(why, whylen, "code differs at %04X (%u vs %u bytes)", k, b->d ? b->d->n : 0, a->d ? a->d->n : 0);
        rt_dump(a, b);
        return false;
    }
    if (!a->c || !b->c || a->c->n != b->c->n) {
        snprintf(why, whylen, "%u literals, not %u", b->c ? b->c->n : 0, a->c ? a->c->n : 0);
        return false;
    }
    for (uint32_t i = 0; i < a->c->n; i++)
        if (!lit_equal(a->c->items[i], b->c->items[i], depth + 1)) {
            char x[96], y[96];
            as_show(a->c->items[i], x, sizeof x);
            as_show(b->c->items[i], y, sizeof y);
            snprintf(why, whylen, "literal %u: %s, not %s", i, y, x);
            rt_dump(a, b);
            return false;
        }
    if (a->n != b->n) {
        snprintf(why, whylen, "%u locals, not %u", b->n, a->n);
        return false;
    }
    return true;
}

static bool lit_equal(as_obj *a, as_obj *b, int depth)
{
    if (a == b)
        return true;
    if (!a || !b || depth > 32)
        return false;
    if (a->kind != b->kind)
        return false;
    switch (a->kind) {
    case V_NULL:
    case V_MISSING:
    case V_UNDEF:
        return true;
    case V_INT:
    case V_BOOL:
        return a->i == b->i;
    case V_REAL:
    case V_DATE:
        return a->r == b->r;
    case V_TEXT:
    case V_BYTES:
        return a->n == b->n && !memcmp(a->bytes, b->bytes, a->n);
    case V_IDENT:
        return a->n == b->n && !strncasecmp((const char *)a->bytes, (const char *)b->bytes, a->n);
    case V_CONST:
    case V_DESC:
        return a->code == b->code && a->n == b->n && (!a->n || !memcmp(a->bytes, b->bytes, a->n));
    case V_EVENT:
        if (a->ev[0] != b->ev[0] || a->ev[1] != b->ev[1])
            return false;
        if (!memcmp(a->ev, b->ev, sizeof a->ev) && getenv("BLUEBOX_RT_FLAGS"))
            fprintf(stderr, "FLAGSOK %08x%08x %08x %08x %08x %08x\n", a->ev[0], a->ev[1], a->ev[2], a->ev[3], a->ev[4],
                    a->ev[5]);
        if (memcmp(a->ev, b->ev, sizeof a->ev)) {
            event_flag_diffs++;
            if (getenv("BLUEBOX_RT_FLAGS"))
                fprintf(stderr, "FLAGS %08x%08x %08x %08x %08x %08x | %08x %08x %08x %08x\n", a->ev[0], a->ev[1], a->ev[2],
                        a->ev[3], a->ev[4], a->ev[5], b->ev[2], b->ev[3], b->ev[4], b->ev[5]);
        }
        return true;
    case V_APP:
        return a->a && b->a && a->a->n == b->a->n && !strncasecmp((const char *)a->a->bytes, (const char *)b->a->bytes, a->a->n);
    case V_VECTOR:
        return a->btype == b->btype && a->n == b->n;
    case V_LIST:
    case V_RECORD:
        if (a->n != b->n)
            return false;
        for (uint32_t i = 0; i < a->n; i++)
            if (!lit_equal(a->items[i], b->items[i], depth + 1) ||
                (a->kind == V_RECORD && !lit_equal(a->keys[i], b->keys[i], depth + 1)))
                return false;
        return true;
    case V_HANDLER: {
        char w[160];
        return handler_equal(a, b, depth, w, sizeof w);
    }
    case V_SCRIPT:
        return true;
    case V_REF:
        return a->btype == b->btype && lit_equal(a->b, b->b, depth + 1) &&
               (a->c == b->c || lit_equal(a->c, b->c, depth + 1)) && (a->a == b->a || lit_equal(a->a, b->a, depth + 1));
    default:
        return false;
    }
}

bool as_source_roundtrip_check(const uint8_t *data, size_t len, int *handlers, int *same, char *why, size_t whylen,
                               char **source)
{
    char err[200];
    *handlers = *same = 0;
    *source = NULL;
    snprintf(why, whylen, "%s", "");
    as_obj *s = as_fasload(data, len, err, sizeof err);
    if (!s || s->kind != V_SCRIPT) {
        snprintf(why, whylen, "not read");
        return false;
    }
    size_t n;
    err[0] = 0;
    char *src = as_source_of(s, &n, err, sizeof err, true);
    *source = src;
    if (!src || err[0]) {
        snprintf(why, whylen, "decompile: %s", err);
        return false;
    }
    as_parse_error pe;
    as_obj *c = as_compile_as((const uint8_t *)src, n, &pe, len >= 12 && !memcmp(data, "FasdUAS 1.00", 12));
    if (!c) {
        snprintf(why, whylen, "compile: %s (at %u)", pe.message, pe.start);
        return false;
    }
    uint32_t nslots = s->a->n;
    while (nslots && s->a->items[nslots - 1]->kind == V_NULL)
        nslots--; /* the room left at the end */
    if (!c->a || c->a->n != nslots) {
        snprintf(why, whylen, "%u slots, not %u", c->a ? c->a->n : 0, nslots);
        return false;
    }
    bool ok = true;
    for (uint32_t i = 0; i < nslots && ok; i++) {
        as_obj *x = s->b->items[i], *y = c->b->items[i];
        if (!lit_equal(s->a->items[i], c->a->items[i], 0)) {
            char x[64], y[64];
            as_show(s->a->items[i], x, sizeof x);
            as_show(c->a->items[i], y, sizeof y);
            snprintf(why, whylen, "slot %u's name differs (%s %d, not %s %d)", i, y, c->a->items[i]->kind, x, s->a->items[i]->kind);
            ok = false;
        } else if (x->kind == V_HANDLER) {
            (*handlers)++;
            char w[160];
            if (y->kind == V_HANDLER && handler_equal(x, y, 0, w, sizeof w)) {
                (*same)++;
            } else {
                char nm[64];
                as_show(x->a, nm, sizeof nm);
                snprintf(why, whylen, "%s: %s", nm, y->kind == V_HANDLER ? w : "not a handler");
                ok = false;
            }
        } else if (!lit_equal(x, y, 0)) {
            snprintf(why, whylen, "slot %u's value differs", i);
            ok = false;
        }
    }
    return ok;
}

int as_roundtrip_event_flag_diffs(void) { return event_flag_diffs; }

/* Compile source and print what came of it (tests, debugging): the error,
 * or each handler's bytecode and the source decompiled again. */
char *as_compile_report(const uint8_t *src, size_t n)
{
    as_parse_error pe;
    as_obj *c = as_compile(src, n, &pe);
    size_t cap = 65536, len = 0;
    char *out = bb_host_malloc(cap);
    out[0] = 0;
    if (!c) {
        snprintf(out, cap, "error %d at %u-%u: %s\n", pe.number, pe.start, pe.end, pe.message);
        return out;
    }
    for (uint32_t i = 0; i < c->a->n && len + 200 < cap; i++) {
        as_obj *v = c->b->items[i];
        char nm[64];
        as_show(c->a->items[i], nm, sizeof nm);
        len += (size_t)snprintf(out + len, cap - len, "slot %u %s:", i, nm);
        if (v->kind == V_HANDLER && v->d)
            for (uint32_t k = 0; k < v->d->n && len + 8 < cap; k++)
                len += (size_t)snprintf(out + len, cap - len, " %02X", v->d->bytes[k]);
        len += (size_t)snprintf(out + len, cap - len, "\n");
    }
    size_t sl;
    char why[160] = "";
    char *s = as_source_of(c, &sl, why, sizeof why, true);
    if (s && len + sl + 64 < cap) {
        len += (size_t)snprintf(out + len, cap - len, "-- source%s%s\n", why[0] ? " (failed: " : "", why[0] ? why : "");
        for (size_t k = 0; k < sl; k++)
            out[len++] = s[k] == '\r' ? '\n' : s[k];
        out[len] = 0;
    }
    bb_host_free(s);
    return out;
}

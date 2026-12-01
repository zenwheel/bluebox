/*
 * AppleScript, our own compiler and decompiler (M14): the tree both work
 * on.  The decompiler (as_decomp.c) reads a handler's bytecode into it and
 * the source writer (as_source.c) prints it; the parser (as_parse.c) reads
 * source into it and the code generator (as_codegen.c) writes the bytecode
 * AppleScript 1.1 would.  A compiled script decompiled and compiled again
 * gives its own bytecode back: the corpus's scripts check both halves.
 *
 * The tree stays close to the stack machine: an expression is the
 * instruction that makes its value, its kids the values it takes off the
 * stack in the order they were pushed.  Statements are the structures the
 * jumps make (if, repeat, try, tell ...), and a block is a list of them,
 * each with what follows it (StoreResult, a Pop, nothing for the last).
 */
#ifndef AS_AST_H
#define AS_AST_H

#include "as_internal.h"

typedef enum {
    N_BLOCK,     /* kids: statements */
    N_OP,        /* op: the instruction; kids: its operands; v: its literal; n1, n2: other operands */
    N_IF,        /* kids: condition, then block, else block (or NULL) */
    N_REPEAT,    /* op: 0 forever, 0x18 times, 0x19 while, 0x1A until, 0x1B in a list, 0x1C from/to;
                    kids: times: count; while/until: condition; in: list; from/to: start, end, step (NULL
                    for none); the body last.  v: the variable's name (in, from/to); n1: its local or -1
                    for a global (v the literal); w: `count`'s event (in a list) */
    N_TRY,       /* kids: body, the error handler's block; v, w: HandleError's literals */
    N_TELL,      /* kids: target, body */
    N_CONSIDER,  /* kids: considering, ignoring, body */
    N_TIMEOUT,   /* kids: seconds, body */
    N_TRANSACTION, /* kids: body */
    N_FILTER,    /* kids: container, test (N_COMP, And/Or/Not of them as N_OP 0x41-0x43); v: the
                    examined object's literal */
    N_COMP,      /* op: 0x38-0x40; kids: the left side (relative to the examined object: N_HOLE
                    alone for `it`), the right side */
    N_RANGE,     /* kids: container, class, start, stop (each relative to the container: an
                    expression, or one built on N_HOLE) */
    N_HOLE,      /* the container a boundary or a filter's left side is built on */
    N_SETLIST,   /* set {a, b} to x: kids: the value, then a store for each (an N_OP PopVar ...
                    on N_HOLE, holding the item reference) ; v: `item`'s class literal */
    N_HANDLER,   /* a handler: v its name; kids: its body; h: the compiled handler it came from */
} as_node_kind;

/* What follows a statement in its block. */
enum { TERM_NONE, TERM_STORE, TERM_DUPSTORE, TERM_POP };

typedef struct as_node as_node;
struct as_node {
    uint8_t k, op, term;
    bool valued;      /* a structure that leaves its last statement's value */
    bool paren;       /* (the compiler's) read in parentheses */
    int32_t n1, n2;
    as_obj *v, *w;
    as_node **kids;
    uint32_t nkids, cap;
};

/* Nodes live in an arena freed at once. */
typedef struct as_arena as_arena;
as_arena *as_arena_new(void);
void as_arena_free(as_arena *a);
as_node *as_node_new(as_arena *a, as_node_kind k);
void as_node_add(as_arena *a, as_node *n, as_node *kid);

/* A handler's bytecode as a tree (NULL with why set when it isn't one
 * the decompiler understands). */
as_node *as_decompile(as_arena *a, as_obj *handler, char *why, size_t whylen);

/* The tree as a handler's bytecode, its literals and its locals: the
 * handler h (a V_HANDLER) gets code (V_BYTES), literals (V_VECTOR) and
 * local names.  The locals' names are given (params first); others are
 * added in the order they are met.  False with why set. */
bool as_codegen(as_node *body, as_obj *h, char *why, size_t whylen);

/* Whether every handler of compiled script data decompiles and compiles
 * back to the same bytecode, literals and locals (tests); counts in
 * *handlers and *same, the first difference in why. */
bool as_roundtrip_check(const uint8_t *data, size_t len, int *handlers, int *same, char *why, size_t whylen);

#endif

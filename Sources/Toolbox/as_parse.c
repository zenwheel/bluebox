/*
 * AppleScript's compiler, the first half (M14): AppleScript 1.x source
 * read into the tree of as_ast.h, which as_codegen.c writes as bytecode.
 *
 * The language as the AppleScript Language Guide (1.1-1.3) describes it:
 * properties, globals and locals, handlers with positional or labelled
 * parameters and event handlers, script objects, tell, if, repeat (its
 * six forms), try with on error, considering and ignoring, timeouts and
 * transactions, set and copy (to variables, references and lists of
 * variables), return, exit, error, continue; expressions with
 * AppleScript's precedence and its English operators, references (every,
 * some, middle, index, name, ID, ranges, before and after, beginning and
 * end, whose filters, 's), lists, records, `a reference to`, get; and
 * commands named by the terminology in force (as_terms.c), raw forms
 * («event», «class», «constant») for the rest.
 *
 * Where AppleScript's compiler adds a GetData (the value of a reference)
 * was worked out from the corpus's scripts: always for what is stored in
 * a variable and for the value set {a, b} to takes; for a reference as a
 * statement, a returned value, a condition and a repeat's count or
 * bounds; nowhere else unless `get` is written.
 */
#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "as_ast.h"
#include "as_parse.h"
#include "as_terms.h"
#include "tb_internal.h"

#define T(s) fourcc(s)

/* ---------------------------------------------------------------------- */
/* Tokens */

enum {
    K_END, K_NL, K_WORD, K_NUM, K_STR, K_RAW, K_SYM, K_POSS, K_EMPTY_COMMENT,
};

typedef struct {
    uint8_t kind;
    uint32_t start, end; /* in the source */
    char w[64];          /* a word, lower case; a symbol's text; a raw form's text */
    double num;
    bool is_int;
    uint8_t *str;        /* a string's bytes (bb_host) */
    uint32_t len;
    bool barred;         /* |a name| */
    char orig[64];       /* a word as written */
} tok;

typedef struct ps ps;
typedef struct scope scope;
typedef struct sctx sctx;

/* A script (or script object) being compiled: its slots. */
struct sctx {
    sctx *up;
    as_obj *names;  /* V_VECTOR of names (V_IDENT, V_EVENT, V_CONST) */
    as_obj *values; /* V_LIST */
    as_obj *script; /* the V_SCRIPT */
    int run_slot;   /* the implicit run handler's slot, or -1 */
    bool object;    /* a script object defined in a handler: its slots are the definition's locals */
};

/* A handler being compiled: its locals and the globals it declared. */
struct scope {
    scope *up;
    sctx *script;   /* the script it belongs to (level 1) */
    as_obj *h;      /* the V_HANDLER being made (its locals' names grow) */
    as_obj *globals;
    as_obj *declared; /* the implicit run handler's `local` names */
    bool top;       /* the implicit run handler: what it sets is global */
    as_obj *sent;   /* properties of script objects it defines: x of y sends x */
};

struct ps {
    const uint8_t *src;
    size_t n;
    tok *t;
    uint32_t nt, cap, i;
    as_arena *a;
    scope *sc;
    const as_terms *terms;
    const as_term *event;   /* the command whose parameters are being read */
    as_node *paren;         /* the last expression read in parentheses */
    as_node *cmd;           /* its node: the labels it has had (while event is cmd_ev) */
    const as_term *cmd_ev;
    int hole;               /* > 0: an element's container is the hole */
    as_node *hole_node;
    bool filter;
    as_obj *labelled;       /* names of the script's handlers called with labels */
    bool bad;
    int32_t err;
    char msg[256];
    uint32_t err_start, err_end;
    char words[512];        /* words_ahead's text (kept here, off the stack) */
    as_term rawterm;        /* a raw class, as a term */
    as_obj *try_nil, *try_empty; /* a try's literals when it names no variables */
    bool key;               /* reading an element's key: `i of x` is item i of x */
    int trans;              /* with transaction blocks being read */
    int no_whose;           /* reading a container: whose is the whole reference's */
    bool want_class;        /* after `as`: a class, not a property of the same name */
    bool as10;              /* compiling as AppleScript 1.0 did */
    int tells;              /* tell blocks being read */
    as_obj *uprops;         /* user identifiers seen as properties (x of y, {x: v}) */
    size_t ends[12];
};

static bool perr(ps *p, int32_t num, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static bool perr(ps *p, int32_t num, const char *fmt, ...)
{
    if (!p->bad) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(p->msg, sizeof p->msg, fmt, ap);
        va_end(ap);
        p->err = num;
        tok *t = p->i < p->nt ? &p->t[p->i] : &p->t[p->nt - 1];
        p->err_start = t->start;
        p->err_end = t->end;
    }
    p->bad = true;
    return false;
}

static void push_tok(ps *p, const tok *t)
{
    if (p->nt == p->cap) {
        p->cap = p->cap ? p->cap * 2 : 256;
        p->t = bb_host_realloc(p->t, p->cap * sizeof *p->t);
    }
    p->t[p->nt++] = *t;
}

static bool is_symbol_byte(uint8_t c)
{
    /* MacRoman's symbols that aren't letters */
    return c == 0xAD || c == 0xB2 || c == 0xB3 || c == 0xD6 || c == 0xC7 || c == 0xC8 || c == 0xC2 || c == 0xD2 ||
           c == 0xD3 || c == 0xD4 || c == 0xD5 || c == 0xA5 || c == 0xCA || c == 0xD0 || c == 0xD1 || c == 0xB1;
}

static bool word_byte(uint8_t c, bool first)
{
    return isalpha(c) || c == '_' || (c >= 0x80 && !is_symbol_byte(c)) || (!first && isdigit(c));
}

static bool lex(ps *p)
{
    const uint8_t *s = p->src;
    size_t n = p->n, i = 0;
    bool line_has_tokens = false;
    while (i < n) {
        uint8_t c = s[i];
        tok t = { 0 };
        t.start = (uint32_t)i;
        if (c == ' ' || c == '\t' || c == 0xCA) {
            i++;
            continue;
        }
        if (c == 0xC2) { /* ¬: the statement goes on on the next line */
            i++;
            while (i < n && (s[i] == ' ' || s[i] == '\t'))
                i++;
            if (i + 1 < n && s[i] == '-' && s[i + 1] == '-')
                while (i < n && s[i] != '\r' && s[i] != '\n')
                    i++;
            if (i < n && s[i] == '\r')
                i++;
            if (i < n && s[i] == '\n')
                i++;
            continue;
        }
        if (c == '\r' || c == '\n') {
            i += c == '\r' && i + 1 < n && s[i + 1] == '\n' ? 2 : 1;
            t.kind = K_NL;
            t.end = (uint32_t)i;
            push_tok(p, &t);
            line_has_tokens = false;
            continue;
        }
        if (c == '-' && i + 1 < n && s[i + 1] == '-') {
            size_t j = i + 2;
            bool empty = true;
            while (j < n && s[j] != '\r' && s[j] != '\n') {
                if (s[j] != ' ' && s[j] != '\t')
                    empty = false;
                j++;
            }
            if (empty && !line_has_tokens) {
                /* `--` alone: AppleScript's empty statement */
                t.kind = K_EMPTY_COMMENT;
                t.end = (uint32_t)j;
                push_tok(p, &t);
            }
            i = j;
            continue;
        }
        if (c == '(' && i + 1 < n && s[i + 1] == '*') {
            int depth = 0;
            while (i < n) {
                if (s[i] == '(' && i + 1 < n && s[i + 1] == '*') {
                    depth++;
                    i += 2;
                } else if (s[i] == '*' && i + 1 < n && s[i + 1] == ')') {
                    depth--;
                    i += 2;
                    if (!depth)
                        break;
                } else {
                    i++;
                }
            }
            continue;
        }
        line_has_tokens = true;
        if (c == '"' || c == 0xD2) {
            uint8_t close = c == '"' ? '"' : 0xD3;
            size_t j = i + 1;
            uint8_t *buf = bb_host_malloc(n - i + 1);
            uint32_t len = 0;
            while (j < n && s[j] != close && !(close == 0xD3 && s[j] == '"')) {
                if (s[j] == '\\' && j + 1 < n) {
                    j++;
                    uint8_t e = s[j];
                    buf[len++] = e == 'r' ? '\r' : e == 'n' ? '\n' : e == 't' ? '\t' : e;
                } else {
                    buf[len++] = s[j];
                }
                j++;
            }
            if (j >= n) {
                bb_host_free(buf);
                p->i = p->nt;
                push_tok(p, &t);
                return perr(p, -2741, "Expected “\"” but found end of script.");
            }
            t.kind = K_STR;
            t.str = buf;
            t.len = len;
            i = j + 1;
            t.end = (uint32_t)i;
            push_tok(p, &t);
            continue;
        }
        if (c == 0xC7) { /* «raw form» */
            size_t j = i + 1;
            while (j < n && s[j] != 0xC8)
                j++;
            t.kind = K_RAW;
            size_t len = j - i - 1 < sizeof t.w - 1 ? j - i - 1 : sizeof t.w - 1;
            memcpy(t.w, s + i + 1, len);
            t.w[len] = 0;
            if (j - i - 1 >= sizeof t.w - 1) {
                /* a long raw form («data ...»): kept as a string */
                t.str = bb_host_malloc(j - i);
                memcpy(t.str, s + i + 1, j - i - 1);
                t.str[j - i - 1] = 0; /* read as a C string (raw()) */
                t.len = (uint32_t)(j - i - 1);
            }
            i = j < n ? j + 1 : j;
            t.end = (uint32_t)i;
            push_tok(p, &t);
            continue;
        }
        if (c == '|') {
            size_t j = i + 1;
            while (j < n && s[j] != '|' && s[j] != '\r')
                j++;
            t.kind = K_WORD;
            t.barred = true;
            size_t len = j - i - 1 < sizeof t.w - 1 ? j - i - 1 : sizeof t.w - 1;
            memcpy(t.orig, s + i + 1, len);
            t.orig[len] = 0;
            for (size_t k = 0; k < len; k++)
                t.w[k] = (char)((uint8_t)t.orig[k] < 128 ? tolower((uint8_t)t.orig[k]) : t.orig[k]);
            i = j + 1;
            t.end = (uint32_t)i;
            push_tok(p, &t);
            continue;
        }
        if (isdigit(c) || (c == '.' && i + 1 < n && isdigit(s[i + 1]))) {
            size_t j = i;
            bool real = false;
            while (j < n && isdigit(s[j]))
                j++;
            if (j < n && s[j] == '.' && j + 1 < n && isdigit(s[j + 1])) {
                real = true;
                j++;
                while (j < n && isdigit(s[j]))
                    j++;
            }
            if (j < n && (s[j] == 'E' || s[j] == 'e') &&
                ((j + 1 < n && isdigit(s[j + 1])) ||
                 (j + 2 < n && (s[j + 1] == '+' || s[j + 1] == '-') && isdigit(s[j + 2])))) {
                real = true;
                j += 2;
                while (j < n && isdigit(s[j]))
                    j++;
            }
            char buf[64];
            size_t len = j - i < 63 ? j - i : 63;
            memcpy(buf, s + i, len);
            buf[len] = 0;
            t.kind = K_NUM;
            t.num = strtod(buf, NULL);
            t.is_int = !real && t.num <= 2147483647.0;
            i = j;
            t.end = (uint32_t)i;
            push_tok(p, &t);
            continue;
        }
        if (word_byte(c, true)) {
            size_t j = i;
            while (j < n && word_byte(s[j], false))
                j++;
            t.kind = K_WORD;
            size_t len = j - i < sizeof t.w - 1 ? j - i : sizeof t.w - 1;
            memcpy(t.orig, s + i, len);
            t.orig[len] = 0;
            for (size_t k = 0; k < len; k++)
                t.w[k] = (char)((uint8_t)t.orig[k] < 128 ? tolower((uint8_t)t.orig[k]) : t.orig[k]);
            i = j;
            t.end = (uint32_t)i;
            push_tok(p, &t);
            continue;
        }
        if ((c == '\'' || c == 0xD5) && i + 1 < n && (s[i + 1] == 's' || s[i + 1] == 'S') &&
            !(i + 2 < n && word_byte(s[i + 2], false))) {
            t.kind = K_POSS;
            i += 2;
            t.end = (uint32_t)i;
            push_tok(p, &t);
            continue;
        }
        /* symbols, the two-character ones first */
        t.kind = K_SYM;
        if (i + 1 < n && ((c == '>' && s[i + 1] == '=') || (c == '<' && s[i + 1] == '=') || (c == '<' && s[i + 1] == '>'))) {
            t.w[0] = (char)c;
            t.w[1] = (char)s[i + 1];
            i += 2;
        } else {
            t.w[0] = (char)c;
            i++;
        }
        t.end = (uint32_t)i;
        push_tok(p, &t);
    }
    tok e = { .kind = K_END, .start = (uint32_t)n, .end = (uint32_t)n };
    push_tok(p, &e);
    return true;
}

/* ---------------------------------------------------------------------- */
/* Token helpers */

static tok *cur(ps *p) { return &p->t[p->i < p->nt ? p->i : p->nt - 1]; }
static tok *peek(ps *p, uint32_t k) { return &p->t[p->i + k < p->nt ? p->i + k : p->nt - 1]; }

static bool is_word(const tok *t, const char *w) { return t->kind == K_WORD && !t->barred && !strcmp(t->w, w); }
static bool is_sym(const tok *t, const char *s) { return t->kind == K_SYM && !strcmp(t->w, s); }
static bool at_word(ps *p, const char *w) { return is_word(cur(p), w); }
static bool at_sym(ps *p, const char *s) { return is_sym(cur(p), s); }

static bool accept_word(ps *p, const char *w)
{
    if (at_word(p, w)) {
        p->i++;
        return true;
    }
    return false;
}

static bool accept_sym(ps *p, const char *s)
{
    if (at_sym(p, s)) {
        p->i++;
        return true;
    }
    return false;
}

static void found(ps *p, char *out, size_t cap)
{
    tok *t = cur(p);
    switch (t->kind) {
    case K_END:
        snprintf(out, cap, "end of script");
        break;
    case K_NL:
        snprintf(out, cap, "end of line");
        break;
    case K_WORD:
        snprintf(out, cap, "“%s”", t->orig[0] ? t->orig : t->w);
        break;
    case K_NUM:
        snprintf(out, cap, "number");
        break;
    case K_STR:
        snprintf(out, cap, "“\"”");
        break;
    default:
        snprintf(out, cap, "“%s”", t->w);
        break;
    }
}

static bool expect_word(ps *p, const char *w)
{
    if (accept_word(p, w))
        return true;
    char f[96];
    found(p, f, sizeof f);
    return perr(p, -2741, "Expected “%s” but found %s.", w, f);
}

static bool expect_sym(ps *p, const char *s)
{
    if (accept_sym(p, s))
        return true;
    char f[96];
    found(p, f, sizeof f);
    return perr(p, -2741, "Expected “%s” but found %s.", s, f);
}

static bool at_line_end(ps *p) { return cur(p)->kind == K_NL || cur(p)->kind == K_END; }

static bool expect_line_end(ps *p)
{
    if (at_line_end(p)) {
        if (cur(p)->kind == K_NL)
            p->i++;
        return true;
    }
    char f[96];
    found(p, f, sizeof f);
    return perr(p, -2741, "Expected end of line but found %s.", f);
}

static void skip_blank_lines(ps *p)
{
    while (cur(p)->kind == K_NL)
        p->i++;
}

/* The words from the current token on, lower case and single spaced (for
 * matching terms); ends[k]: where word k ends in that text. */
static void words_ahead(ps *p, char *out, size_t cap, size_t *ends, uint32_t *count)
{
    size_t o = 0;
    uint32_t k = 0;
    out[0] = 0;
    for (uint32_t j = p->i; j < p->nt && k < 12; j++) {
        tok *t = &p->t[j];
        if (t->kind != K_WORD || t->barred)
            break;
        size_t len = strlen(t->w);
        if (o + len + 2 >= cap)
            break;
        if (k)
            out[o++] = ' ';
        memcpy(out + o, t->w, len);
        o += len;
        out[o] = 0;
        ends[k++] = o;
    }
    *count = k;
}

/* The term of the kinds asked that the next words name (the longest);
 * *nwords how many words it takes. */
static const as_term *term_ahead(ps *p, int kinds, const as_term *event, uint32_t *nwords)
{
    uint32_t count;
    words_ahead(p, p->words, sizeof p->words, p->ends, &count);
    if (!count)
        return NULL;
    size_t len;
    const as_term *t = as_terms_by_name(p->terms, kinds, p->words, &len, event);
    if (!t || !len)
        return NULL;
    for (uint32_t k = 0; k < count; k++)
        if (p->ends[k] == len) {
            *nwords = k + 1;
            return t;
        }
    return NULL;
}

/* ---------------------------------------------------------------------- */
/* Nodes */

static as_node *node(ps *p, as_node_kind k) { return as_node_new(p->a, k); }

static as_node *op0(ps *p, uint8_t op)
{
    as_node *n = node(p, N_OP);
    n->op = op;
    return n;
}

static as_node *op1(ps *p, uint8_t op, as_node *a)
{
    as_node *n = op0(p, op);
    as_node_add(p->a, n, a);
    return n;
}

static as_node *op2(ps *p, uint8_t op, as_node *a, as_node *b)
{
    as_node *n = op1(p, op, a);
    as_node_add(p->a, n, b);
    return n;
}

static as_node *lit(ps *p, as_obj *v)
{
    as_node *n = op0(p, 0xE0);
    n->v = v;
    return n;
}

static as_node *int_node(ps *p, int32_t v)
{
    if (v >= -1 && v <= 3)
        return op0(p, (uint8_t)(0x6A + v));
    return lit(p, as_int(v));
}

static as_node *const_node(ps *p, uint64_t code) { return lit(p, as_const(code)); }

/* `it`, where nothing is said: the hole in a filter or a range, else the
 * target (marked, so `{a, b} of x` can put x there). */
static as_node *implicit_container(ps *p)
{
    if (p->hole > 0 && p->hole_node)
        return p->hole_node;
    as_node *n = op0(p, 0x2A);
    n->n2 = 1;
    return n;
}

static bool is_op(const as_node *n, uint8_t op) { return n && n->k == N_OP && n->op == op; }

static bool is_ref(const as_node *n)
{
    return n && ((n->k == N_OP && n->op >= 0x2C && n->op <= 0x37) || n->k == N_FILTER || n->k == N_RANGE ||
                 (n->k == N_SETLIST && n->op));
}

/* The value of a reference, as AppleScript gets it where it must. */
static as_node *got(ps *p, as_node *n) { return is_ref(n) ? op1(p, 0x45, n) : n; }

static as_obj *ident(const tok *t) { return as_ident(t->orig[0] ? t->orig : t->w); }

/* The terms in force, for names that are terms' codes (a parameter
 * AppleScript keeps as the property it names: on f(name)). */
BB_HOST static const as_terms *name_terms;

static bool same_name(const as_obj *a, const char *w)
{
    if (a && a->kind == V_CONST && !(a->code >> 32)) {
        const as_term *t = as_terms_by_code(name_terms, TKM(TK_PROP) | TKM(TK_CLASS), (uint32_t)a->code, 0);
        return t && !strcasecmp(t->name, w);
    }
    if (!a || (a->kind != V_IDENT && a->kind != V_TEXT))
        return false;
    size_t n = strlen(w);
    if (a->n != n)
        return false;
    for (size_t i = 0; i < n; i++)
        if (tolower(a->bytes[i]) != tolower((uint8_t)w[i]))
            return false;
    return true;
}

/* ---------------------------------------------------------------------- */
/* Variables */

static int find_local(scope *s, const char *w)
{
    for (uint32_t i = 0; s && s->h && i < s->h->n; i++)
        if (same_name(s->h->items[i], w))
            return (int)i;
    return -1;
}

/* A local named by a code (a parameter written «class x»). */
static int find_local_code(scope *s, uint32_t code)
{
    for (uint32_t i = 0; s && s->h && i < s->h->n; i++)
        if (s->h->items[i] && s->h->items[i]->kind == V_CONST && s->h->items[i]->code == code)
            return (int)i;
    return -1;
}

static int add_local(scope *s, as_obj *name)
{
    as_obj *h = s->h;
    h->items = bb_realloc(h->items, (h->n + 1) * sizeof *h->items, BB_TAG(as_obj *));
    h->items[h->n] = name;
    return (int)h->n++;
}

static bool is_global(scope *s, const char *w)
{
    for (uint32_t i = 0; s && s->globals && i < s->globals->n; i++)
        if (same_name(s->globals->items[i], w))
            return true;
    return false;
}

/* A property (or handler) of the script the handler is in, or of one it
 * is in: its level and slot. */
static bool find_property(scope *s, const char *w, int *level, int *index)
{
    int lv = 1;
    for (sctx *c = s ? s->script : NULL; c; c = c->up, lv++)
        for (uint32_t i = 0; c->names && i < c->names->n; i++)
            if (c->names->items[i]->kind == V_IDENT && same_name(c->names->items[i], w)) {
                *level = lv;
                *index = (int)i;
                return true;
            }
    /* the handler's own name, in its body: the slot it is about to get
     * (set main to ... in on main()) */
    if (s && s->script && !s->script->object && s->h && s->h->a && s->h->a->kind == V_IDENT &&
        same_name(s->h->a, w)) {
        *level = 1;
        *index = (int)s->script->names->n;
        return true;
    }
    return false;
}

/* A user identifier used as a property: AppleScript's compiler remembers
 * it, and in a tell takes it so from then on. */
static void note_uprop(ps *p, const tok *t)
{
    if (!p->uprops)
        p->uprops = as_list(0);
    for (uint32_t i = 0; i < p->uprops->n; i++)
        if (same_name(p->uprops->items[i], t->w))
            return;
    as_list_push(p->uprops, ident(t));
}

static bool is_uprop(ps *p, const char *w)
{
    for (uint32_t i = 0; p->uprops && i < p->uprops->n; i++)
        if (same_name(p->uprops->items[i], w))
            return true;
    return false;
}

/* A name nothing defines, used as a property before, in a tell of a
 * handler: a property of the target (tell s to get settings, of a script
 * object or a record). */
static bool uprop_here(ps *p, const tok *t)
{
    int lv, ix;
    return p->tells && !p->sc->top && !t->barred && is_uprop(p, t->w) && find_local(p->sc, t->w) < 0 &&
           !is_global(p->sc, t->w) && !find_property(p->sc, t->w, &lv, &ix);
}

static as_node *var_get(ps *p, const tok *t)
{
    int i = find_local(p->sc, t->w), lv, ix;
    as_node *n;
    if (i >= 0) {
        n = op0(p, 0xA0);
        n->n1 = i;
    } else if (!is_global(p->sc, t->w) && find_property(p->sc, t->w, &lv, &ix)) {
        n = op0(p, 0x62);
        n->n1 = lv;
        n->n2 = ix;
    } else if (uprop_here(p, t)) {
        n = op2(p, 0x2C, implicit_container(p), lit(p, ident(t)));
    } else {
        n = op0(p, 0xC0);
        n->v = ident(t);
    }
    return n;
}

/* A store into a variable: a local, a declared global, a property, else
 * a new local (a new global in the implicit run handler). */
static bool declared_local(scope *s, const char *w)
{
    for (uint32_t i = 0; s && s->declared && i < s->declared->n; i++)
        if (same_name(s->declared->items[i], w))
            return true;
    return false;
}

static as_node *var_set(ps *p, const tok *t, as_node *value, bool force_local)
{
    int i = find_local(p->sc, t->w), lv, ix;
    if (i >= 0 && p->sc->top && !force_local && !declared_local(p->sc, t->w))
        i = -1; /* at the top level, a repeat's variable set again is a global */
    as_node *n;
    if (i < 0 && force_local && !is_global(p->sc, t->w))
        i = add_local(p->sc, ident(t));
    if (i >= 0) {
        n = op1(p, 0xB0, value);
        n->n1 = i;
    } else if (is_global(p->sc, t->w)) {
        n = op1(p, 0xD0, value);
        n->v = ident(t);
    } else if (find_property(p->sc, t->w, &lv, &ix)) {
        n = op1(p, 0x63, value);
        n->n1 = lv;
        n->n2 = ix;
    } else if (p->sc->top) {
        n = op1(p, 0xD0, value);
        n->v = ident(t);
    } else {
        n = op1(p, 0xB0, value);
        n->n1 = add_local(p->sc, ident(t));
    }
    return n;
}

/* ---------------------------------------------------------------------- */
/* Expressions */

enum {
    P_LOW, P_OR, P_AND, P_NOT, P_EQ, P_CMP, P_AS, P_CAT, P_ADD, P_MUL, P_POW, P_NEG, P_OF, P_PRIM,
};

static as_node *expr(ps *p, int min);
static as_node *reference(ps *p);
static as_node *primary(ps *p);
static bool command_params(ps *p, as_node *n, const as_term *ev, bool user);

/* Words that end an expression (a statement's keywords). */
/* The language's own words, never a variable. */
static bool keyword(const char *w)
{
    static const char *const k[] = {
        "about", "above", "after", "against", "and", "apart", "around", "as", "aside", "at", "back", "before",
        "beginning", "behind", "below", "beneath", "beside", "between", "but", "by", "considering", "contain",
        "contains", "continue", "copy", "div", "does", "eighth", "else", "end", "equal", "equals", "error",
        "every", "exit", "false", "fifth", "first", "for", "fourth", "from", "front", "get", "given", "global",
        "if", "ignoring", "in", "instead", "into", "is", "it", "its", "last", "local", "me", "middle", "mod",
        "my", "ninth", "not", "of", "on", "onto", "or", "out", "over", "prop", "property", "put", "ref",
        "reference", "repeat", "return", "returning", "script", "second", "set", "seventh", "since", "sixth",
        "some", "tell", "tenth", "that", "the", "then", "third", "through", "thru", "timeout", "times", "to",
        "transaction", "true", "try", "until", "where", "while", "whose", "with", "without", NULL,
    };
    for (int i = 0; k[i]; i++)
        if (!strcmp(k[i], w))
            return true;
    return false;
}

static bool stop_word(const tok *t)
{
    static const char *const w[] = { "then", "to", "thru", "through", "from", "by", "times", "else", "given",
                                     "with", "without", "but", "seconds", "of", "in", "whose", "where", "returning",
                                     NULL };
    if (t->kind != K_WORD || t->barred)
        return false;
    for (int i = 0; w[i]; i++)
        if (!strcmp(t->w, w[i]))
            return true;
    return false;
}

/* Whether the next words name a parameter of the command being read. */
static bool at_param(ps *p)
{
    uint32_t nw;
    const as_term *pt = p->event ? term_ahead(p, TKM(TK_PARAM), p->event, &nw) : NULL;
    if (pt) {
        /* a label the command has had already: of in `offset of month of
         * d in s` is month's container */
        for (uint32_t i = 1; p->cmd && p->cmd_ev == p->event && i < p->cmd->nkids; i += 2)
            if (is_op(p->cmd->kids[i], 0xE0) && p->cmd->kids[i]->v && p->cmd->kids[i]->v->kind == V_CONST &&
                (uint32_t)p->cmd->kids[i]->v->code == pt->code)
                return false;
        return true;
    }
    if (p->event && (at_word(p, "with") || at_word(p, "without") || at_word(p, "given")))
        return true;
    return false;
}

typedef struct {
    const char *words; /* lower case, spaced */
    uint8_t op;
    int prec;
    bool negate, swap;
} binop;

static const binop binops[] = {
    { "or", 0x0A, P_OR },
    { "and", 0x09, P_AND },
    { "is not equal to", 0x01, P_EQ }, { "is not equal", 0x01, P_EQ }, { "is not", 0x01, P_EQ },
    { "isn't equal to", 0x01, P_EQ }, { "isn't", 0x01, P_EQ }, { "does not equal", 0x01, P_EQ },
    { "doesn't equal", 0x01, P_EQ }, { "is equal to", 0x00, P_EQ }, { "is equal", 0x00, P_EQ },
    { "equals", 0x00, P_EQ }, { "equal to", 0x00, P_EQ }, { "equal", 0x00, P_EQ },
    { "is greater than or equal to", 0x03, P_CMP }, { "is less than or equal to", 0x05, P_CMP },
    { "is not greater than", 0x05, P_CMP }, { "is not less than", 0x03, P_CMP },
    { "is greater than", 0x02, P_CMP }, { "comes after", 0x02, P_CMP }, { "greater than", 0x02, P_CMP },
    { "is less than", 0x04, P_CMP }, { "comes before", 0x04, P_CMP }, { "less than", 0x04, P_CMP },
    { "is not in", 0x08, P_CMP, true, true }, { "is not contained by", 0x08, P_CMP, true, true },
    { "is in", 0x08, P_CMP, false, true }, { "is contained by", 0x08, P_CMP, false, true },
    { "does not contain", 0x08, P_CMP, true }, { "doesn't contain", 0x08, P_CMP, true },
    { "contains", 0x08, P_CMP }, { "contain", 0x08, P_CMP },
    { "does not start with", 0x06, P_CMP, true }, { "does not begin with", 0x06, P_CMP, true },
    { "starts with", 0x06, P_CMP }, { "start with", 0x06, P_CMP }, { "begins with", 0x06, P_CMP },
    { "begin with", 0x06, P_CMP }, { "does not end with", 0x07, P_CMP, true }, { "ends with", 0x07, P_CMP },
    { "end with", 0x07, P_CMP },
    { "is", 0x00, P_EQ },
    { "as", 0x26, P_AS },
    { "div", 0x22, P_MUL }, { "mod", 0x23, P_MUL },
    { NULL, 0, 0 },
};

/* The binary operator at the current token: words or a symbol. */
static const binop *binop_ahead(ps *p, uint32_t *ntoks)
{
    tok *t = cur(p);
    static const binop syms[] = {
        { "=", 0x00, P_EQ }, { "\xAD", 0x01, P_EQ }, { "<>", 0x01, P_EQ }, { ">", 0x02, P_CMP },
        { "\xB3", 0x03, P_CMP }, { ">=", 0x03, P_CMP }, { "<", 0x04, P_CMP }, { "\xB2", 0x05, P_CMP },
        { "<=", 0x05, P_CMP }, { "&", 0x25, P_CAT }, { "+", 0x1E, P_ADD }, { "-", 0x1F, P_ADD },
        { "*", 0x20, P_MUL }, { "/", 0x21, P_MUL }, { "\xD6", 0x21, P_MUL }, { "^", 0x24, P_POW },
    };
    if (t->kind == K_SYM) {
        for (size_t i = 0; i < sizeof syms / sizeof *syms; i++)
            if (!strcmp(t->w, syms[i].words)) {
                *ntoks = 1;
                return &syms[i];
            }
        return NULL;
    }
    if (t->kind != K_WORD || t->barred)
        return NULL;
    if (at_param(p))
        return NULL;
    uint32_t count;
    words_ahead(p, p->words, sizeof p->words, p->ends, &count);
    for (const binop *b = binops; b->words; b++) {
        size_t len = strlen(b->words);
        if (strncmp(p->words, b->words, len) || (p->words[len] && p->words[len] != ' '))
            continue;
        for (uint32_t k = 0; k < count; k++)
            if (p->ends[k] == len) {
                *ntoks = k + 1;
                return b;
            }
    }
    return NULL;
}

static as_node *expr(ps *p, int min)
{
    as_node *left;
    if (p->bad)
        return NULL;
    if (accept_word(p, "not")) {
        as_node *a = expr(p, P_NOT);
        if (!a)
            return NULL;
        left = op1(p, 0x0B, a);
        if (min > P_NOT)
            return left;
    } else {
        left = reference(p);
    }
    while (left && !p->bad) {
        uint32_t ntoks;
        const binop *b = binop_ahead(p, &ntoks);
        if (!b || b->prec < min)
            break;
        p->i += ntoks;
        if (b->op == 0x26) { /* as: a class */
            bool was = p->want_class;
            p->want_class = true;
            as_node *type = expr(p, P_AS + 1);
            p->want_class = was;
            if (!type)
                return NULL;
            left = op2(p, 0x26, left, type);
            continue;
        }
        as_node *right = expr(p, b->op == 0x24 ? b->prec : b->prec + 1);
        if (!right)
            return NULL;
        left = b->swap ? op2(p, b->op, right, left) : op2(p, b->op, left, right);
        if (b->negate)
            left = op1(p, 0x0B, left);
    }
    return left;
}

/* ---- literals ---- */

static as_obj *text_of(const tok *t) { return as_text(t->str, t->len); }

static bool hexbyte(const char *s, uint8_t *out)
{
    unsigned v;
    if (sscanf(s, "%2x", &v) != 1)
        return false;
    *out = (uint8_t)v;
    return true;
}

/* A raw form's four-character code: its characters, or $ and eight hex
 * digits (as the decompiler writes a code that isn't text). */
static bool hex_code(const char *s, uint32_t *out)
{
    if (s[0] != '$')
        return false;
    uint32_t c = 0;
    for (int i = 1; i <= 8; i++) {
        if (!isxdigit((uint8_t)s[i]))
            return false;
        c = c << 4 | (uint32_t)(isdigit((uint8_t)s[i]) ? s[i] - '0' : tolower((uint8_t)s[i]) - 'a' + 10);
    }
    *out = c;
    return true;
}

static uint32_t code_of(const char *s)
{
    uint32_t c = 0;
    if (hex_code(s, &c))
        return c;
    for (int i = 0; i < 4; i++) {
        c = c << 8 | (uint8_t)(*s ? *s : ' ');
        if (*s)
            s++;
    }
    return c;
}

/* Past the first code of a raw form's two (an event's, a constant's). */
static const char *code_after(const char *s)
{
    uint32_t c;
    if (hex_code(s, &c))
        return s + 9;
    for (int i = 0; i < 4 && *s; i++)
        s++;
    return s;
}

/* A raw form: «class xxxx», «event xxxxyyyy», «constant xxxxyyyy», «data ...». */
static bool raw(const tok *t, const char *kw, const char **rest)
{
    const char *w = t->str ? (const char *)t->str : t->w;
    size_t n = strlen(kw);
    if ((!strcmp(kw, "class") || !strcmp(kw, "property")) && !strncmp(w, "symbol ", 7) && isdigit((uint8_t)w[7])) {
        /* «symbol n»: an AppleScript 1.0 term we don't know, by its number */
        BB_HOST static char code[10];
        snprintf(code, sizeof code, "$%08X", (unsigned)strtoul(w + 7, NULL, 10));
        *rest = code;
        return true;
    }
    if (strncmp(w, kw, n) || w[n] != ' ')
        return false;
    *rest = w + n + 1;
    return true;
}

/* A date as AppleScript writes one, read back: "Weekday, Month d, yyyy h:mm:ss AM". */
static bool parse_date(const as_obj *s, double *out)
{
    char buf[128];
    snprintf(buf, sizeof buf, "%.*s", (int)s->n, (const char *)s->bytes);
    static const char *months[] = { "january", "february", "march",     "april",   "may",      "june",
                                    "july",    "august",   "september", "october", "november", "december" };
    char *q = buf;
    for (char *c = buf; *c; c++)
        *c = (char)tolower((unsigned char)*c);
    char *comma = strchr(q, ',');
    if (comma)
        q = comma + 1;
    while (*q == ' ')
        q++;
    int mon = -1;
    for (int i = 0; i < 12; i++)
        if (!strncmp(q, months[i], strlen(months[i]))) {
            mon = i;
            q += strlen(months[i]);
            break;
        }
    int day = 1, year = 1904, hh = 0, mm = 0, ss = 0;
    char ampm[8] = "";
    if (mon < 0)
        return false;
    if (sscanf(q, " %d, %d %d:%d:%d %7s", &day, &year, &hh, &mm, &ss, ampm) < 2)
        return false;
    if (!strcmp(ampm, "pm") && hh < 12)
        hh += 12;
    if (!strcmp(ampm, "am") && hh == 12)
        hh = 0;
    struct tm tm = { .tm_year = year - 1900, .tm_mon = mon, .tm_mday = day, .tm_hour = hh, .tm_min = mm, .tm_sec = ss };
    time_t t = timegm(&tm);
    *out = (double)t + 2082844800.0;
    return true;
}

/* An application named in a script: its file found on the guest's disks
 * (as_terms.c), else just its name. */
static as_obj *app_literal(ps *p, as_obj *name)
{
    (void)p;
    return as_application_named(name);
}

/* ---- references ---- */

static as_node *element_key(ps *p)
{
    tok *t = cur(p);
    if (t->kind == K_NUM && t->is_int) {
        p->i++;
        return int_node(p, (int32_t)t->num);
    }
    if (is_sym(t, "-") && peek(p, 1)->kind == K_NUM && peek(p, 1)->is_int) {
        p->i += 2;
        return int_node(p, -(int32_t)peek(p, -1)->num);
    }
    if (t->kind == K_STR) {
        p->i++;
        return lit(p, text_of(t));
    }
    bool was = p->key;
    p->key = true;
    as_node *k = primary(p);
    p->key = was;
    return k;
}

/* Whether a token can start an element's key (item 1, file "x", item i). */
static bool key_starts(ps *p, const tok *t)
{
    if (t->kind == K_NUM || t->kind == K_STR || is_sym(t, "("))
        return true;
    if (is_sym(t, "-") && t + 1 < p->t + p->nt && t[1].kind == K_NUM) /* the token after t, not after the current one */
        return true;
    if (t->kind == K_WORD && (t->barred || (!stop_word(t) && !binop_ahead(p, &(uint32_t){ 0 })))) {
        /* a variable, not a term or a keyword */
        static const char *const kw[] = { "named", "id", "index", "before", "after", "thru", "through", "whose",
                                          "where", "of", "in", "then", "and", "or", "as", "is", "it", "me",
                                          "every", "some", "first", "last", "middle", "end", "beginning",
                                          "true", "false", "not", "returning", NULL };
        if (t->barred)
            return true;
        for (int i = 0; kw[i]; i++)
            if (!strcmp(t->w, kw[i]))
                return false;
        uint32_t nw;
        uint32_t save = p->i;
        p->i = (uint32_t)(t - p->t);
        bool term = term_ahead(p, ~0, NULL, &nw) != NULL || at_param(p);
        p->i = save;
        return !term;
    }
    return false;
}

static const char *const ordinals[] = { "first", "second", "third", "fourth", "fifth", "sixth", "seventh",
                                        "eighth", "ninth", "tenth", NULL };

/* A class term (singular or plural) at the current token. */
static const as_term *class_ahead(ps *p, uint32_t *nw, bool *plural)
{
    const as_term *t = term_ahead(p, TKM(TK_CLASS) | TKM(TK_PLURAL), NULL, nw);
    if (t) {
        *plural = t->kind == TK_PLURAL;
        return t;
    }
    /* «class xxxx», made a term for the while */
    const char *rest;
    if (cur(p)->kind == K_RAW && raw(cur(p), "class", &rest)) {
        p->rawterm = (as_term){ .kind = TK_CLASS, .code = code_of(rest) };
        *plural = false;
        *nw = 1;
        return &p->rawterm;
    }
    return NULL;
}

static bool is_spec(const as_node *n)
{
    return n && ((n->k == N_OP && n->op >= 0x2C && n->op <= 0x37) || n->k == N_FILTER || n->k == N_RANGE);
}

static void set_container(as_node *spec, as_node *container)
{
    /* the innermost container that was left implicit */
    for (int depth = 0; is_spec(spec) && spec->nkids && depth < 64; depth++) {
        as_node *c = spec->kids[0];
        if ((is_op(c, 0x2A) && c->n2 == 1) || (c->k == N_HOLE && c->v)) {
            /* (in a filter, the examined object: whose x of item 1) */
            spec->kids[0] = container;
            return;
        }
        spec = c;
    }
}

static bool builtin_value(uint32_t code);

static as_node *range_boundary(ps *p, as_node *container_hole)
{
    /* a boundary: beginning, end, an element of the container, or a value */
    if (accept_word(p, "beginning") || accept_word(p, "front"))
        return op1(p, 0x35, container_hole);
    if (accept_word(p, "end") || accept_word(p, "back"))
        return op1(p, 0x36, container_hole);
    uint32_t nw;
    bool pl;
    const as_term *pt = term_ahead(p, TKM(TK_PROP), NULL, &nw);
    if ((class_ahead(p, &nw, &pl) && key_starts(p, peek(p, nw))) || (pt && !builtin_value(pt->code))) {
        /* an element of the container, or a property of it (items 2 thru
         * length of x: x's length) */
        int was = p->hole;
        as_node *wh = p->hole_node;
        p->hole = 1;
        p->hole_node = container_hole;
        /* the element alone: `of` after it is the range's container's */
        as_node *b = primary(p);
        p->hole = was;
        p->hole_node = wh;
        return b;
    }
    int was = p->hole;
    p->hole = 0;
    /* a value in parentheses: `of` after it is the range's container
     * (text from character 2 to (length of s) of s) */
    as_node *b = at_sym(p, "(") ? primary(p) : expr(p, P_CAT);
    p->hole = was;
    return b;
}

/* An element specifier after its class: index, name, key forms, ranges,
 * before and after. */
static as_node *element(ps *p, uint32_t cls, bool plural)
{
    as_node *c = implicit_container(p);
    if (at_word(p, "named") || at_word(p, "id") || at_word(p, "index")) {
        uint32_t form = at_word(p, "named") ? T("name") : at_word(p, "id") ? T("ID  ") : T("indx");
        p->i++;
        bool was = p->key;
        p->key = true;
        as_node *k = expr(p, P_PRIM);
        p->key = was;
        as_node *n = op0(p, 0x30);
        as_node_add(p->a, n, c);
        as_node_add(p->a, n, const_node(p, cls));
        as_node_add(p->a, n, k);
        as_node_add(p->a, n, const_node(p, (uint64_t)T("kfrm") << 32 | form));
        return n;
    }
    if (at_word(p, "from") && !at_param(p)) { /* read f as text from a to b: read's from */
        p->i++;
        as_node *r = node(p, N_RANGE);
        r->op = 0x32;
        as_node *h = node(p, N_HOLE);
        as_node_add(p->a, r, c);
        as_node_add(p->a, r, const_node(p, cls));
        as_node *b1 = range_boundary(p, h);
        if (!b1 || !expect_word(p, "to"))
            return NULL;
        as_node *b2 = range_boundary(p, h);
        if (!b2)
            return NULL;
        as_node_add(p->a, r, b1);
        as_node_add(p->a, r, b2);
        return r;
    }
    if (at_word(p, "before") || at_word(p, "after")) {
        uint8_t op = at_word(p, "before") ? 0x33 : 0x34;
        p->i++;
        as_node *base = reference(p);
        if (!base)
            return NULL;
        return op2(p, op, base, const_node(p, cls));
    }
    if (key_starts(p, cur(p))) {
        as_node *k = element_key(p);
        if (!k)
            return NULL;
        if (accept_word(p, "thru") || accept_word(p, "through")) {
            as_node *k2 = element_key(p);
            if (!k2)
                return NULL;
            as_node *r = node(p, N_RANGE);
            r->op = 0x32;
            as_node_add(p->a, r, c);
            as_node_add(p->a, r, const_node(p, cls));
            as_node_add(p->a, r, k);
            as_node_add(p->a, r, k2);
            return r;
        }
        as_node *n = op0(p, 0x2F);
        as_node_add(p->a, n, c);
        as_node_add(p->a, n, const_node(p, cls));
        as_node_add(p->a, n, k);
        return n;
    }
    if (plural)
        return op2(p, 0x2D, c, const_node(p, cls));
    return NULL; /* the class as a value */
}

static as_node *command(ps *p, const as_term *ev, as_obj *raw_event);
static as_node *handler_call(ps *p, const tok *name);
static as_node *list_or_record(ps *p);
static as_node *filter_test(ps *p);

/* Whether a labelled parameter follows an identifier that isn't a
 * variable: a call of a handler defined in another script (a library's,
 * a parent's), as `nameFromPath of x given isFolder:true` or `wait for
 * 5000` are.  Not in a command's parameters, an element's key or after a
 * known variable (`to n by 2`). */
static bool labelled_call_ahead(ps *p, const tok *name)
{
    if (p->key || p->event || p->hole > 0)
        return false;
    int lv, ix;
    if (name && (name->barred || find_local(p->sc, name->w) >= 0 || is_global(p->sc, name->w)))
        return false;
    if (name && find_property(p->sc, name->w, &lv, &ix)) {
        /* a handler of the script's may be called so; a property not */
        sctx *c = p->sc->script;
        for (int k = 1; c && k < lv; k++)
            c = c->up;
        as_obj *v = c && c->values && (uint32_t)ix < c->values->n ? c->values->items[ix] : NULL;
        if (!v || v->kind != V_HANDLER)
            return false;
    }
    tok *t = cur(p);
    const char *rest;
    if (t->kind == K_RAW)
        return raw(t, "class", &rest) || raw(t, "property", &rest);
    if (t->kind != K_WORD || t->barred)
        return false;
    if (is_word(t, "given"))
        return true;
    static const char *const not_labels[] = { "of", "in", "to", "thru", "through", "with", "without", "until", NULL };
    for (int i = 0; not_labels[i]; i++)
        if (is_word(t, not_labels[i]))
            return false;
    uint32_t nw;
    const as_term *psbr = as_terms_by_code(as_terms_builtin(), TKM(TK_EVENT), T("ascr"), T("psbr"));
    return psbr && term_ahead(p, TKM(TK_PARAM), psbr, &nw) != NULL;
}

static as_obj *event_literal(const as_term *t)
{
    as_obj *e = as_new(V_EVENT);
    e->ev[0] = t->code;
    e->ev[1] = t->code2;
    e->ev[2] = t->ev[0];
    e->ev[3] = t->ev[1];
    e->ev[4] = t->ev[2];
    e->ev[5] = t->ev[3];
    if (t->code == T("core") && t->code2 == T("cnte")) { /* AppleScript's own count */
        e->ev[2] = T("****");
        e->ev[3] = 0;
        e->ev[4] = 0x1000;
        e->ev[5] = T("****");
    }
    return e;
}

static as_obj *raw_event(uint32_t cls, uint32_t id)
{
    as_obj *e = as_new(V_EVENT);
    e->ev[0] = cls;
    e->ev[1] = id;
    e->ev[2] = T("****");
    e->ev[3] = 0;
    e->ev[4] = 0x9000;
    e->ev[5] = T("****");
    return e;
}

/* AppleScript's properties that are values of its own (result, return,
 * tab, space, pi, AppleScript, minutes ...): pushed as globals. */
static bool builtin_value(uint32_t code)
{
    switch (code) {
    case 0x72736C74: /* rslt */
    case 0x72657420: /* ret  */
    case 0x74616220: /* tab  */
    case 0x73706163: /* spac */
    case 0x70692020: /* pi   */
    case 0x61736372: /* ascr */
    case 0x6D696E20: /* min  */
    case 0x686F7572: /* hour */
    case 0x64617973: /* days */
    case 0x7765656B: /* week */
    case 0x71756F74: /* quot */
        return true;
    }
    return false;
}

static as_node *primary(ps *p)
{
    tok *t = cur(p);
    if (p->bad)
        return NULL;
    switch (t->kind) {
    case K_NUM:
        p->i++;
        if (t->is_int)
            return int_node(p, (int32_t)t->num);
        return lit(p, as_real(t->num));
    case K_STR:
        p->i++;
        return lit(p, text_of(t));
    case K_RAW: {
        const char *rest;
        p->i++;
        if ((raw(t, "class", &rest) || raw(t, "property", &rest)) && find_local_code(p->sc, code_of(rest)) >= 0) {
            as_node *n = op0(p, 0xA0); /* a parameter named so */
            n->n1 = find_local_code(p->sc, code_of(rest));
            return n;
        }
        if (raw(t, "property", &rest))
            return op2(p, 0x2C, implicit_container(p), const_node(p, code_of(rest)));
        if (raw(t, "class", &rest)) {
            uint32_t code = code_of(rest);
            /* a raw class as an element or property, else a value */
            if (key_starts(p, cur(p)) || at_word(p, "named") || at_word(p, "id"))
                return element(p, code, false);
            if ((at_word(p, "of") || at_word(p, "in") || cur(p)->kind == K_POSS) && !at_param(p))
                return op2(p, 0x2C, implicit_container(p), const_node(p, code));
            return const_node(p, code); /* save x as «class GIFf» in f: a value, then a label */
        }
        if (raw(t, "constant", &rest))
            return const_node(p, (uint64_t)code_of(rest) << 32 | code_of(code_after(rest)));
        if (raw(t, "event", &rest))
            return command(p, NULL, raw_event(code_of(rest), code_of(code_after(rest))));
        if (raw(t, "data", &rest)) {
            uint32_t type = code_of(rest);
            const char *hex = rest + 4;
            size_t hn = strlen(hex) / 2;
            uint8_t *b = bb_host_malloc(hn + 1);
            for (size_t i = 0; i < hn; i++)
                hexbyte(hex + 2 * i, &b[i]);
            as_obj *d = as_desc(type, b, hn);
            bb_host_free(b);
            return lit(p, d);
        }
        if (!strcmp(t->w, "nil")) {
            as_obj *z = as_new(V_NULL);
            return lit(p, z);
        }
        if (!strcmp(t->w, "undefined"))
            return op0(p, 0x68);
        perr(p, -2741, "A raw form we don't know: \xC7%s\xC8.", t->w);
        return NULL;
    }
    case K_SYM:
        if (accept_sym(p, "(")) {
            int was = p->hole, nw = p->no_whose;
            bool key = p->key;
            const as_term *ev = p->event;
            p->hole = 0;
            p->no_whose = 0;
            p->event = NULL;
            p->key = false;
            as_node *e = expr(p, P_LOW);
            p->hole = was;
            p->no_whose = nw;
            p->event = ev;
            p->key = key;
            if (!e || !expect_sym(p, ")"))
                return NULL;
            p->paren = e;
            e->paren = true;
            return e;
        }
        if (at_sym(p, "{") || at_sym(p, "["))
            return list_or_record(p);
        if (is_sym(t, "-")) {
            p->i++;
            if (cur(p)->kind == K_NUM) {
                tok *nt = cur(p);
                p->i++;
                if (nt->is_int)
                    return int_node(p, -(int32_t)nt->num);
                return lit(p, as_real(-nt->num));
            }
            as_node *a = expr(p, P_NEG);
            return a ? op1(p, 0x27, a) : NULL;
        }
        if (is_sym(t, "+")) {
            p->i++;
            return expr(p, P_NEG);
        }
        break;
    case K_WORD:
        break;
    default: {
        char f[96];
        found(p, f, sizeof f);
        perr(p, -2740, "A %s can't go here.", f);
        return NULL;
    }
    }
    if (t->kind != K_WORD) {
        char f[96];
        found(p, f, sizeof f);
        perr(p, -2740, "A %s can't go here.", f);
        return NULL;
    }
    if (t->barred) {
        p->i++;
        if (at_sym(p, "("))
            return handler_call(p, t);
        if (at_word(p, "of") && !p->key) {
            note_uprop(p, t);
            return op2(p, 0x2C, implicit_container(p), lit(p, ident(t)));
        }
        return var_get(p, t);
    }
    /* a command of several words (get eof, open for access) before the keywords */
    {
        uint32_t nw;
        const as_term *ev = term_ahead(p, TKM(TK_EVENT), NULL, &nw);
        if (ev && nw > 1) {
            p->i += nw;
            return command(p, ev, NULL);
        }
    }
    /* keywords */
    if (accept_word(p, "true"))
        return op0(p, 0x65);
    if (accept_word(p, "false"))
        return op0(p, 0x66);
    if (accept_word(p, "me"))
        return op0(p, 0x29);
    if (accept_word(p, "it")) {
        if (p->hole > 0 && p->hole_node)
            return p->hole_node;
        return op0(p, 0x2A);
    }
    if (at_word(p, "my") || at_word(p, "its")) {
        bool mine = at_word(p, "my");
        p->i++;
        tok *nt = cur(p);
        as_node *r = reference(p);
        if (!r)
            return NULL;
        if (r->k == N_OP && r->op == 0x2B) { /* my handler(...) */
            r->kids[0] = op0(p, mine ? 0x29 : 0x2A);
            return r;
        }
        if (is_op(r, 0xC0) || is_op(r, 0x62) || is_op(r, 0xA0)) {
            /* my x: the script's property x, by name */
            return op2(p, 0x2C, op0(p, mine ? 0x29 : 0x2A), lit(p, ident(nt)));
        }
        set_container(r, op0(p, mine ? 0x29 : 0x2A));
        return r;
    }
    if (accept_word(p, "result")) {
        as_node *n = op0(p, 0xC0);
        n->v = as_const(T("rslt"));
        return n;
    }
    if (at_word(p, "a") && is_word(peek(p, 1), "reference") && is_word(peek(p, 2), "to")) {
        p->i += 3;
        as_node *r = expr(p, P_OF);
        return r ? op1(p, 0x11, r) : NULL;
    }
    if (accept_word(p, "get")) {
        as_node *r = expr(p, P_CAT);
        return r ? op1(p, 0x45, r) : NULL;
    }
    if (accept_word(p, "every")) {
        uint32_t nw;
        bool pl;
        const as_term *c = class_ahead(p, &nw, &pl);
        if (!c)
            return perr(p, -2741, "Expected a class name after “every”."), NULL;
        p->i += nw;
        return op2(p, 0x2D, implicit_container(p), const_node(p, c->code));
    }
    if (at_word(p, "some") || at_word(p, "middle")) {
        uint8_t op = at_word(p, "some") ? 0x2E : 0x37;
        uint32_t nw;
        bool pl;
        p->i++;
        const as_term *c = class_ahead(p, &nw, &pl);
        if (!c)
            return perr(p, -2741, "Expected a class name."), NULL;
        p->i += nw;
        return op2(p, op, implicit_container(p), const_node(p, c->code));
    }
    for (int k = 0; ordinals[k]; k++)
        if (at_word(p, ordinals[k]) || at_word(p, "last")) {
            bool last = at_word(p, "last");
            uint32_t nw;
            bool pl;
            p->i++;
            const as_term *c = class_ahead(p, &nw, &pl);
            if (!c)
                return perr(p, -2741, "Expected a class name."), NULL;
            p->i += nw;
            as_node *n = op0(p, 0x2F);
            as_node_add(p->a, n, implicit_container(p));
            as_node_add(p->a, n, const_node(p, c->code));
            as_node_add(p->a, n, int_node(p, last ? -1 : k + 1));
            return n;
        }
    if (at_word(p, "beginning") || at_word(p, "end") || at_word(p, "front") || at_word(p, "back")) {
        if (is_word(peek(p, 1), "of")) {
            uint8_t op = at_word(p, "beginning") || at_word(p, "front") ? 0x35 : 0x36;
            p->i += 2;
            as_node *c = reference(p);
            return c ? op1(p, op, c) : NULL;
        }
    }
    if (at_word(p, "before") || at_word(p, "after")) {
        uint8_t op = at_word(p, "before") ? 0x33 : 0x34;
        p->i++;
        as_node *b = reference(p);
        return b ? op2(p, op, b, const_node(p, T("insl"))) : NULL;
    }
    if (at_word(p, "missing") && is_word(peek(p, 1), "value")) {
        p->i += 2;
        return lit(p, as_missing());
    }
    if ((at_word(p, "application") || at_word(p, "app")) && peek(p, 1)->kind == K_STR) {
        p->i++;
        tok *s = cur(p);
        p->i++;
        return lit(p, app_literal(p, text_of(s)));
    }
    if ((at_word(p, "alias") || at_word(p, "date")) && peek(p, 1)->kind == K_STR) {
        bool date = at_word(p, "date");
        p->i++;
        tok *s = cur(p);
        p->i++;
        as_obj *str = text_of(s);
        if (date) {
            double secs;
            if (!parse_date(str, &secs))
                return perr(p, -2741, "Invalid date and time date \"%.*s\".", (int)str->n, (const char *)str->bytes), NULL;
            as_obj *d = as_new(V_DATE);
            d->r = secs;
            return lit(p, d);
        }
        as_obj *f = as_file_value(T("alis"), str);
        if (!f) {
            as_clear_error();
            return perr(p, -43, "File %.*s wasn't found.", (int)str->n, (const char *)str->bytes), NULL;
        }
        return lit(p, f);
    }
    /* a handler defined in the script with labelled parameters */
    for (uint32_t k = 0; p->labelled && k < p->labelled->n; k++)
        if (same_name(p->labelled->items[k], t->w) && find_local(p->sc, t->w) < 0) {
            p->i++;
            return handler_call(p, t);
        }
    /* terms: commands, classes, properties, enumerators */
    uint32_t nw;
    const as_term *term = term_ahead(p, TKM(TK_EVENT) | TKM(TK_CLASS) | TKM(TK_PLURAL) | TKM(TK_PROP) | TKM(TK_ENUM),
                                     NULL, &nw);
    if (term && find_local(p->sc, t->w) >= 0 && nw == 1)
        term = NULL; /* a local of the same name hides a one-word term */
    if (term) {
        p->i += nw;
        switch (term->kind) {
        case TK_EVENT:
            return command(p, term, NULL);
        case TK_CLASS:
        case TK_PLURAL: {
            as_node *e = element(p, term->code, term->kind == TK_PLURAL);
            if (e || p->bad)
                return e;
            /* a word that names a property too is the property (not after `as`) */
            if (!p->want_class) {
                uint32_t save = p->i, nw2;
                p->i -= nw;
                const as_term *pr = term_ahead(p, TKM(TK_PROP), NULL, &nw2);
                p->i = save;
                if (pr && nw2 == nw)
                    return op2(p, 0x2C, implicit_container(p), const_node(p, pr->code));
            }
            /* a class as a value, unless it is also a property of the container */
            if (at_word(p, "of") || at_word(p, "in") || cur(p)->kind == K_POSS) {
                const as_term *pr = as_terms_by_code(p->terms, TKM(TK_PROP), term->code, 0);
                if (pr)
                    return op2(p, 0x2C, implicit_container(p), const_node(p, pr->code));
            }
            return const_node(p, term->code);
        }
        case TK_PROP: {
            /* a property named as a class is (disk of x, disk id 3): the
             * element when a key follows */
            uint32_t save = p->i, nw2;
            p->i -= nw;
            const as_term *cl = term_ahead(p, TKM(TK_CLASS) | TKM(TK_PLURAL), NULL, &nw2);
            p->i = save;
            if (cl && nw2 == nw && (at_word(p, "named") || at_word(p, "id") || at_word(p, "index") || key_starts(p, cur(p)))) {
                as_node *e = element(p, cl->code, cl->kind == TK_PLURAL);
                if (e || p->bad)
                    return e;
            }
            if (builtin_value(term->code)) {
                as_node *n = op0(p, 0xC0);
                n->v = as_const(term->code);
                return n;
            }
            return op2(p, 0x2C, implicit_container(p), const_node(p, term->code));
        }
        case TK_ENUM:
            return const_node(p, (uint64_t)term->code2 << 32 | term->code);
        }
    }
    /* a user identifier: a handler call or a variable */
    p->i++;
    if (at_sym(p, "("))
        return handler_call(p, t);
    if (labelled_call_ahead(p, t))
        return handler_call(p, t);
    if (at_word(p, "of") && !p->key && !at_param(p)) { /* (choose file with prompt x of type ...: of type's) */
        /* a property of a script object by name */
        note_uprop(p, t);
        return op2(p, 0x2C, implicit_container(p), lit(p, ident(t)));
    }
    return var_get(p, t);
}

/* A reference: primaries with 's and of (in) chains, then whose. */
static as_node *reference(ps *p)
{
    as_node *r = primary(p);
    while (r && !p->bad) {
        if (cur(p)->kind == K_POSS) {
            p->i++;
            int was = p->hole;
            p->hole = 0;
            as_node *n = primary(p);
            p->hole = was;
            if (!n)
                return NULL;
            set_container(n, r);
            if (n->k == N_OP && n->op == 0x2B)
                n->kids[0] = r;
            r = n;
            continue;
        }
        if (is_op(r, 0xE0) && r->v && r->v->kind == V_APP && r->v->a && r->v->a->n && at_word(p, "of") &&
            !at_param(p)) {
            /* application "Finder" of machine m (and a reference an
             * application gave, rooted in it again): the application as
             * an element of its container */
            p->i++;
            int was = p->hole;
            p->hole = 0;
            as_node *c = reference(p);
            p->hole = was;
            if (!c)
                return NULL;
            as_node *e = op0(p, 0x2F);
            as_node_add(p->a, e, c);
            as_node_add(p->a, e, const_node(p, T("capp")));
            as_node_add(p->a, e, lit(p, as_text(r->v->a->bytes, r->v->a->n)));
            r = e;
            break;
        }
        if ((at_word(p, "of") || (at_word(p, "in") && is_ref(r))) && !at_param(p) &&
            (is_ref(r) || (r->k == N_OP && r->op == 0x2B) || (r->k == N_OP && (r->op == 0x76 || r->op == 0x0D)))) {
            p->i++;
            int was = p->hole;
            if (!p->filter)
                p->hole = 0; /* a filter's left side: its innermost container is the examined object */
            p->no_whose++; /* whose filters the whole reference, read below */
            as_node *c = reference(p);
            p->no_whose--;
            p->hole = was;
            if (!c)
                return NULL;
            if (r->k == N_OP && r->op == 0x2B) { /* handler(...) of x */
                r->kids[0] = c;
                return r;
            }
            if (r->k == N_OP && (r->op == 0x76 || r->op == 0x0D)) {
                /* {a, b} of x: each item of x */
                as_node *l = node(p, N_SETLIST);
                l->op = r->op;
                l->n1 = (int32_t)r->nkids;
                as_node_add(p->a, l, c);
                for (uint32_t i = 0; i < r->nkids; i++) {
                    as_node *h = node(p, N_HOLE);
                    set_container(r->kids[i], h);
                    as_node_add(p->a, l, r->kids[i]);
                }
                return l;
            }
            set_container(r, c);
            break;
        }
        break;
    }
    /* handler of x given ...: a labelled call, x its direct parameter (and
     * in AppleScript 1.0 any name of x: copyList of folder1result, a
     * record's item, was sent as a call to it) */
    if (r && !p->bad && is_op(r, 0x2C) && r->nkids == 2 && is_op(r->kids[1], 0xE0) && r->kids[1]->v &&
        r->kids[1]->v->kind == V_IDENT && !is_op(r->kids[0], 0x2A)) {
        as_obj *nm = r->kids[1]->v;
        char w[256];
        size_t n = nm->n < sizeof w - 1 ? nm->n : sizeof w - 1;
        for (size_t k = 0; k < n; k++)
            w[k] = (char)tolower(nm->bytes[k]);
        w[n] = 0;
        tok fake = { .kind = K_WORD };
        snprintf(fake.w, sizeof fake.w, "%s", w);
        bool sent = false;
        for (uint32_t k = 0; p->sc && p->sc->sent && k < p->sc->sent->n; k++)
            sent = sent || same_name(p->sc->sent->items[k], w);
        if (labelled_call_ahead(p, &fake) || p->as10 || sent) {
            as_node *call = op0(p, 0x0C);
            call->v = nm;
            as_node_add(p->a, call, r->kids[0]);
            const as_term *was = p->event;
            const as_term *psbr = as_terms_by_code(as_terms_builtin(), TKM(TK_EVENT), T("ascr"), T("psbr"));
            p->event = psbr;
            command_params(p, call, psbr, true);
            p->event = was;
            return p->bad ? NULL : call;
        }
    }
    if (r && !p->no_whose && (at_word(p, "whose") || at_word(p, "where")) && !p->bad) {
        bool paren = r == p->paren; /* (name of every x) whose: the names filtered */
        p->i++;
        as_node *f = node(p, N_FILTER);
        f->op = 0x31;
        as_node *h = node(p, N_HOLE);
        as_obj *x = as_new(V_VECTOR);
        x->btype = 19;
        h->v = x;
        int was = p->hole;
        as_node *wh = p->hole_node;
        bool wf = p->filter;
        p->hole_node = h;
        p->filter = true;
        as_node *t = filter_test(p);
        p->hole = was;
        p->hole_node = wh;
        p->filter = wf;
        if (!t)
            return NULL;
        /* name of every process whose ...: the elements are filtered, then
         * their property taken */
        as_node *owner = NULL, *target = r;
        while (!paren && is_op(target, 0x2C) && target->nkids == 2 && is_spec(target->kids[0])) {
            owner = target;
            target = target->kids[0];
        }
        as_node_add(p->a, f, target);
        as_node_add(p->a, f, t);
        if (owner) {
            owner->kids[0] = f;
            return r;
        }
        return f;
    }
    return r;
}

/* A filter's test: comparisons whose left side is of the examined object. */
static as_node *filter_term(ps *p, int min);

static as_node *filter_primary(ps *p)
{
    if (accept_word(p, "not")) {
        as_node *a = filter_primary(p);
        return a ? op1(p, 0x43, a) : NULL;
    }
    if (at_sym(p, "(")) {
        /* a parenthesized test, or a parenthesized left side */
        uint32_t save = p->i;
        p->i++;
        as_node *t = filter_term(p, 0);
        if (t && accept_sym(p, ")") && (t->k == N_COMP || is_op(t, 0x41) || is_op(t, 0x42) || is_op(t, 0x43)))
            return t;
        p->i = save;
        p->bad = false;
    }
    p->hole = 1;
    as_node *lhs = expr(p, P_CAT);
    p->hole = 0;
    if (!lhs)
        return NULL;
    uint32_t ntoks;
    const binop *b = binop_ahead(p, &ntoks);
    if (!b || (b->prec != P_EQ && b->prec != P_CMP)) {
        perr(p, -2741, "Expected a comparison in the whose clause.");
        return NULL;
    }
    p->i += ntoks;
    as_node *rhs = expr(p, P_CAT);
    if (!rhs)
        return NULL;
    static const uint8_t map[9] = { 0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40 };
    as_node *c = node(p, N_COMP);
    if (b->swap) { /* is in */
        c->op = 0x44;
    } else {
        c->op = map[b->op];
    }
    as_node_add(p->a, c, lhs->k == N_HOLE ? lhs : lhs);
    as_node_add(p->a, c, rhs);
    return b->negate ? op1(p, 0x43, c) : c;
}

static as_node *filter_term(ps *p, int min)
{
    as_node *left = filter_primary(p);
    while (left && !p->bad) {
        bool is_and = at_word(p, "and"), is_or = at_word(p, "or");
        if (!is_and && !is_or)
            break;
        int prec = is_and ? 2 : 1;
        if (prec < min)
            break;
        p->i++;
        as_node *right = filter_term(p, prec + 1);
        if (!right)
            return NULL;
        left = op2(p, is_and ? 0x41 : 0x42, left, right);
    }
    return left;
}

static as_node *filter_test(ps *p) { return filter_term(p, 0); }

/* {a, b}, {label: v}, [a, b] */
static as_node *list_or_record(ps *p)
{
    bool linked = at_sym(p, "[");
    p->i++;
    const char *close = linked ? "]" : "}";
    int was = p->hole;
    const as_term *ev = p->event;
    p->hole = 0;
    p->event = NULL;
    as_node *n = op0(p, linked ? 0x0D : 0x76);
    if (accept_sym(p, close)) {
        p->hole = was;
        p->event = ev;
        if (p->as10 && !linked)
            n->op = 0x67; /* AppleScript 1.0's {}: one instruction */
        return n; /* {}: an empty list made */
    }
    if (!linked && at_sym(p, ":") && is_sym(peek(p, 1), "}")) { /* {:}, the empty record */
        p->i += 2;
        n->op = 0x0E;
        p->hole = was;
        p->event = ev;
        return n;
    }
    bool record = false;
    for (;;) {
        skip_blank_lines(p);
        /* a label: a property name or a user identifier, then a colon */
        uint32_t nw = 0;
        const as_term *pt = NULL;
        bool labelled = false;
        if (cur(p)->kind == K_WORD) {
            pt = term_ahead(p, TKM(TK_PROP) | TKM(TK_CLASS), NULL, &nw);
            if (pt && is_sym(peek(p, nw), ":"))
                labelled = true;
            else if (is_sym(peek(p, 1), ":")) {
                labelled = true;
                pt = NULL;
                nw = 1;
            }
        } else if (cur(p)->kind == K_RAW && is_sym(peek(p, 1), ":")) {
            labelled = true;
            nw = 1;
        }
        if (labelled && !linked) {
            record = true;
            as_node *key;
            if (cur(p)->kind == K_RAW) {
                const char *rest;
                if (!raw(cur(p), "class", &rest) && !raw(cur(p), "property", &rest))
                    return perr(p, -2741, "Expected a label."), NULL;
                key = const_node(p, code_of(rest));
            } else if (pt) {
                key = const_node(p, pt->code);
            } else {
                note_uprop(p, cur(p));
                key = lit(p, ident(cur(p)));
            }
            p->i += nw + 1;
            as_node *v = expr(p, P_LOW);
            if (!v)
                return NULL;
            as_node_add(p->a, n, key);
            as_node_add(p->a, n, v);
        } else {
            if (record)
                return perr(p, -2741, "Expected a label."), NULL;
            as_node *v = expr(p, P_LOW);
            if (!v)
                return NULL;
            as_node_add(p->a, n, v);
        }
        skip_blank_lines(p);
        if (accept_sym(p, close))
            break;
        if (!expect_sym(p, ","))
            return NULL;
    }
    if (record)
        n->op = 0x0E;
    n->n1 = (int32_t)n->nkids;
    p->hole = was;
    p->event = ev;
    return n;
}

/* A command's parameters (after its name and direct parameter). */
/* Whether the statement ends, or another parameter starts, k tokens on. */
static bool at_line_end_after(ps *p, uint32_t k)
{
    tok *t = peek(p, k);
    return t->kind == K_NL || t->kind == K_END || is_sym(t, ")");
}

static bool at_param_after(ps *p, uint32_t k)
{
    uint32_t save = p->i;
    p->i += k;
    bool r = at_param(p);
    p->i = save;
    return r;
}

static bool command_params(ps *p, as_node *n, const as_term *ev, bool user)
{
    for (;;) {
        if (p->bad)
            return false;
        uint32_t nw;
        const as_term *pt = NULL;
        pt = ev ? term_ahead(p, TKM(TK_PARAM), ev, &nw) : NULL;
        if (pt && user && (!strcmp(pt->name, "given") || !strcmp(pt->name, "with") || !strcmp(pt->name, "without")))
            pt = NULL; /* a labelled call's own forms, below */
        if (pt && !user && (!strcmp(pt->name, "with") || !strcmp(pt->name, "without"))) {
            /* a parameter named with (ACME replace's), unless a boolean
             * parameter's name follows: with all occurrences */
            uint32_t save = p->i, nw2;
            p->i += nw;
            if (term_ahead(p, TKM(TK_PARAM), ev, &nw2) && (at_line_end_after(p, nw2) || is_sym(peek(p, nw2), ",") ||
                                                          is_word(peek(p, nw2), "and") || at_param_after(p, nw2)))
                pt = NULL;
            p->i = save;
        }
        if (pt && !(user && !strcmp(pt->name, "of"))) {
            p->i += nw;
            /* a parameter that is a class (make new folder): the class, not a
             * property of the same name */
            bool was = p->want_class;
            p->want_class = pt->code2 == T("type");
            as_node_add(p->a, n, const_node(p, pt->code)); /* the label first: had, for at_param */
            as_node *v = expr(p, P_OR);
            p->want_class = was;
            if (!v)
                return false;
            as_node_add(p->a, n, v);
            continue;
        }
        if (at_word(p, "with") || at_word(p, "without")) {
            /* with a, b and c: boolean parameters */
            bool on = at_word(p, "with");
            p->i++;
            for (;;) {
                pt = ev ? term_ahead(p, TKM(TK_PARAM), ev, &nw) : NULL;
                if (!pt)
                    return perr(p, -2741, "Expected a parameter name."), false;
                p->i += nw;
                as_node_add(p->a, n, const_node(p, pt->code));
                as_node_add(p->a, n, op0(p, on ? 0x65 : 0x66));
                if (accept_sym(p, ",") || accept_word(p, "and"))
                    continue;
                break;
            }
            continue;
        }
        if (accept_word(p, "given")) {
            for (;;) {
                as_node *key;
                if (cur(p)->kind == K_RAW) {
                    const char *rest;
                    if (!raw(cur(p), "class", &rest) && !raw(cur(p), "property", &rest))
                        return perr(p, -2741, "Expected a label."), false;
                    key = const_node(p, code_of(rest));
                    p->i++;
                } else if (cur(p)->kind == K_WORD) {
                    pt = ev ? term_ahead(p, TKM(TK_PARAM), ev, &nw) : NULL;
                    if (pt) {
                        key = const_node(p, pt->code);
                        p->i += nw;
                    } else {
                        key = lit(p, ident(cur(p)));
                        p->i++;
                    }
                } else {
                    return perr(p, -2741, "Expected a label."), false;
                }
                if (!expect_sym(p, ":"))
                    return false;
                const as_term *was = p->event;
                p->event = NULL;
                as_node *v = expr(p, P_OR);
                p->event = was;
                if (!v)
                    return false;
                as_node_add(p->a, n, key);
                as_node_add(p->a, n, v);
                if (accept_sym(p, ","))
                    continue;
                break;
            }
            continue;
        }
        if (cur(p)->kind == K_RAW) {
            const char *rest;
            if (raw(cur(p), "class", &rest) || raw(cur(p), "property", &rest)) {
                p->i++;
                as_node *v = expr(p, P_OR);
                if (!v)
                    return false;
                as_node_add(p->a, n, const_node(p, code_of(rest)));
                as_node_add(p->a, n, v);
                continue;
            }
        }
        pt = ev ? term_ahead(p, TKM(TK_PARAM), ev, &nw) : NULL;
        if (!pt)
            break;
        if (user && !strcmp(pt->name, "of"))
            break;
        p->i += nw;
        as_node *v = expr(p, P_OR);
        if (!v)
            return false;
        as_node_add(p->a, n, const_node(p, pt->code));
        as_node_add(p->a, n, v);
    }
    n->n1 = (int32_t)n->nkids - 1;
    return true;
}

static bool direct_starts(ps *p)
{
    tok *t = cur(p);
    if (at_line_end(p) || is_sym(t, ")") || is_sym(t, "}") || is_sym(t, "]") || is_sym(t, ",") || is_sym(t, ":"))
        return false;
    if (t->kind == K_WORD && !t->barred) {
        if (at_param(p))
            return false;
        if (stop_word(t) || at_word(p, "and") || at_word(p, "or") || at_word(p, "as") || at_word(p, "is") ||
            at_word(p, "contains") || at_word(p, "div") || at_word(p, "mod") ||
            (at_word(p, "end") && !is_word(peek(p, 1), "of")))
            return false;
    }
    if (t->kind == K_SYM && !is_sym(t, "(") && !is_sym(t, "{") && !is_sym(t, "[") && !is_sym(t, "-"))
        return false;
    if (t->kind == K_RAW) {
        /* «class x» first: the direct parameter when nothing follows that
         * could be a value (make «class cfol» at ...), or a key does after
         * a named event that takes one; otherwise a parameter's label (a
         * raw event's, or one taking no direct parameter) */
        const char *rest;
        if (raw(t, "class", &rest) && p->event) {
            p->i++;
            tok *nx = cur(p);
            bool alone = at_line_end(p) || is_sym(nx, ")") || is_sym(nx, "}") || is_sym(nx, "]") || is_sym(nx, ",") ||
                         at_param(p) || at_word(p, "of") || at_word(p, "in") || nx->kind == K_POSS;
            bool element = at_word(p, "named") || at_word(p, "id") || at_word(p, "index") || at_word(p, "from") ||
                           at_word(p, "before") || at_word(p, "after") || key_starts(p, nx);
            p->i--;
            if (alone)
                return true;
            if (!p->event->name[0] || p->event->ev[3] == T("null"))
                return false;
            return element;
        }
    }
    return true;
}

/* A command: its event, direct parameter and the rest. */
static as_node *command(ps *p, const as_term *ev, as_obj *raw_ev)
{
    as_node *n = op0(p, 0x0C);
    n->v = ev ? event_literal(ev) : raw_ev;
    const as_term *was = p->event;
    int hole = p->hole;
    p->hole = 0;
    as_term rawt = { .kind = TK_EVENT };
    if (!ev) {
        rawt.code = raw_ev->ev[0];
        rawt.code2 = raw_ev->ev[1];
    }
    as_node *was_cmd = p->cmd;
    const as_term *was_cmd_ev = p->cmd_ev;
    p->event = ev ? ev : &rawt;
    p->cmd = NULL;
    as_node *direct = NULL;
    if (direct_starts(p)) {
        direct = expr(p, P_OR);
        if (!direct) {
            p->event = was;
            p->cmd = was_cmd;
            p->cmd_ev = was_cmd_ev;
            return NULL;
        }
    }
    as_node_add(p->a, n, direct ? direct : op0(p, 0x2A));
    p->cmd = n;
    p->cmd_ev = p->event;
    command_params(p, n, ev, false);
    p->event = was;
    p->cmd = was_cmd;
    p->cmd_ev = was_cmd_ev;
    p->hole = hole;
    return p->bad ? NULL : n;
}

/* A user handler called: name(args) or with labelled parameters. */
static as_node *handler_call(ps *p, const tok *name)
{
    if (accept_sym(p, "(")) {
        as_node *n = op0(p, 0x2B);
        n->v = ident(name);
        as_node_add(p->a, n, op0(p, 0x2A));
        const as_term *was = p->event;
        int hole = p->hole;
        p->event = NULL;
        p->hole = 0;
        if (!accept_sym(p, ")")) {
            for (;;) {
                as_node *a = expr(p, P_LOW);
                if (!a)
                    return NULL;
                as_node_add(p->a, n, a);
                if (accept_sym(p, ")"))
                    break;
                if (!expect_sym(p, ","))
                    return NULL;
            }
        }
        p->event = was;
        p->hole = hole;
        n->n1 = (int32_t)n->nkids - 1;
        return n;
    }
    /* labelled: of/in direct, prepositions, given */
    as_node *n = op0(p, 0x0C);
    n->v = ident(name);
    const as_term *was = p->event;
    const as_term *psbr = as_terms_by_code(as_terms_builtin(), TKM(TK_EVENT), T("ascr"), T("psbr"));
    p->event = psbr;
    as_node *direct = NULL;
    if (accept_word(p, "of") || accept_word(p, "in")) {
        direct = expr(p, P_OR);
        if (!direct)
            return NULL;
    }
    as_node_add(p->a, n, direct ? direct : op0(p, 0x2A));
    command_params(p, n, psbr, true);
    p->event = was;
    return p->bad ? NULL : n;
}

/* A property of a class (number of documents): AppleScript made it a
 * literal reference when compiling. */
static void fold_literal_refs(as_node *n, int depth);

/* A reference wholly of literals, rooted in an application, in
 * parentheses as a command's parameter: a literal reference, as recorded
 * scripts have them (select startup disk of application "Finder": the
 * recorded event's own descriptor), which the decompiler writes so.
 * Compiled from text the same reference is instructions (close window
 * "Document1" of application "Microsoft Word"). */
static bool app_ref_of_literals(as_node *n, int depth)
{
    if (!n || n->k != N_OP || depth > 64)
        return false;
    if (n->op == 0xE0)
        return n->v && n->v->kind == V_APP;
    if ((n->op != 0x2C || n->nkids != 2) && (n->op != 0x2F || n->nkids != 3))
        return false;
    if (!app_ref_of_literals(n->kids[0], depth + 1) || !is_op(n->kids[1], 0xE0) || !n->kids[1]->v ||
        n->kids[1]->v->kind != V_CONST)
        return false;
    as_obj *key = n->op == 0x2F ? (is_op(n->kids[2], 0xE0) ? n->kids[2]->v : NULL) : NULL;
    return n->op == 0x2C || (key && (key->kind == V_TEXT || key->kind == V_INT));
}

static void fold_app_ref(as_node *n, int depth)
{
    if (!is_op(n, 0x2C) && !is_op(n, 0x2F))
        return;
    if (depth == 0 && !app_ref_of_literals(n, 0))
        return;
    fold_app_ref(n->kids[0], depth + 1);
    as_obj *key = n->op == 0x2F ? n->kids[2]->v : NULL;
    as_obj *r = as_new(V_REF);
    r->btype = n->op == 0x2C ? REF_PROPERTY : key->kind == V_TEXT ? REF_NAME : REF_INDEX;
    r->a = n->kids[0]->v;
    r->b = n->kids[1]->v;
    r->c = key;
    n->op = 0xE0;
    n->v = r;
    n->nkids = 0;
}

static void fold_literal_refs(as_node *n, int depth)
{
    if (!n || n->k == N_HOLE || depth > 300)
        return;
    for (uint32_t i = 0; i < n->nkids; i++)
        fold_literal_refs(n->kids[i], depth + 1);
    if (is_op(n, 0x0C))
        for (uint32_t i = 0; i < n->nkids; i++)
            if (n->kids[i]->paren)
                fold_app_ref(n->kids[i], 0);
    /* and as a value got (set v to (version of application "Finder")) */
    if (is_op(n, 0x45) && n->nkids == 1 && n->kids[0]->paren)
        fold_app_ref(n->kids[0], 0);
    if (n->k != N_OP || n->op != 0x2C || n->nkids != 2 || !is_op(n->kids[0], 0xE0) || !is_op(n->kids[1], 0xE0))
        return;
    as_obj *c = n->kids[0]->v, *k = n->kids[1]->v;
    if (!c || !k || k->kind != V_CONST || (c->kind != V_CONST && c->kind != V_REF))
        return;
    as_obj *r = as_new(V_REF);
    r->btype = REF_PROPERTY;
    r->a = c;
    r->b = k;
    n->op = 0xE0;
    n->v = r;
    n->nkids = 0;
}

static bool fold_codegen(as_node *body, as_obj *h, char *why, size_t whylen)
{
    fold_literal_refs(body, 0);
    return as_codegen(body, h, why, whylen);
}

/* ---------------------------------------------------------------------- */
/* Statements */

static as_node *block_until(ps *p, const char *const *ends, bool loop);
static bool statement(ps *p, as_node *blk);
static as_obj *handler_def(ps *p, sctx *script, as_obj **name_out);

static const char *const end_words[] = { "end", NULL };

/* set {a, b} to x's list of targets: each a variable (its token), a
 * reference an item is set into, or a list of targets itself. */
typedef struct pattern pattern;
struct pattern {
    uint32_t n;
    struct {
        uint32_t tok;
        as_node *ref;
        pattern *sub;
    } it[256];
};

static void free_pattern(pattern *pt)
{
    for (uint32_t k = 0; pt && k < pt->n; k++)
        free_pattern(pt->it[k].sub);
    bb_host_free(pt);
}

/* At its { (or a linked list's [): false if it isn't a list of targets. */
static bool read_pattern(ps *p, pattern **out, int depth)
{
    const char *close = at_sym(p, "[") ? "]" : "}";
    pattern *pt = *out = bb_host_calloc(1, sizeof *pt);
    p->i++;
    if (depth > 16)
        return false;
    for (;;) {
        if (pt->n == 256)
            return false;
        tok *t = cur(p);
        pt->it[pt->n].tok = p->i;
        if (at_sym(p, "{")) {
            if (!read_pattern(p, &pt->it[pt->n].sub, depth + 1)) {
                pt->n++; /* freed with the rest */
                return false;
            }
        } else if (t->kind == K_WORD && (is_sym(peek(p, 1), ",") || is_sym(peek(p, 1), close)) &&
                   (t->barred || find_local(p->sc, t->w) >= 0 || !term_ahead(p, ~0, NULL, &(uint32_t){ 0 }))) {
            p->i++;
        } else {
            /* a reference to set an item into */
            as_node *r = reference(p);
            if (!r || !is_ref(r))
                return false;
            pt->it[pt->n].ref = r;
        }
        pt->n++;
        if (accept_sym(p, close))
            return true;
        if (!accept_sym(p, ","))
            return false;
    }
}

/* The targets set, from the value (got): each item of it in turn. */
static as_node *build_pattern(ps *p, pattern *pt, as_node *value)
{
    as_node *s = node(p, N_SETLIST);
    as_node_add(p->a, s, value);
    for (uint32_t k = 0; k < pt->n; k++) {
        as_node *item = op0(p, 0x2F);
        as_node_add(p->a, item, node(p, N_HOLE));
        as_node_add(p->a, item, const_node(p, T("cobj")));
        as_node_add(p->a, item, int_node(p, (int32_t)k + 1));
        if (pt->it[k].sub)
            as_node_add(p->a, s, build_pattern(p, pt->it[k].sub, op1(p, 0x45, item)));
        else if (pt->it[k].ref)
            as_node_add(p->a, s, op2(p, 0x46, item, pt->it[k].ref)); /* the item itself, no GetData */
        else
            as_node_add(p->a, s, var_set(p, &p->t[pt->it[k].tok], op1(p, 0x45, item), false));
    }
    return s;
}

/* An assignment's target: a variable, a list of them, or a reference. */
static bool set_statement(ps *p, as_node *blk, bool copy)
{
    if (copy) {
        /* copy x to y; `copy` alone is the clipboard command */
        if (at_line_end(p)) {
            const as_term *t = as_terms_by_code(p->terms, TKM(TK_EVENT), T("misc"), T("copy"));
            as_node *n = op0(p, 0x0C);
            n->v = t ? event_literal(t) : raw_event(T("misc"), T("copy"));
            as_node_add(p->a, n, op0(p, 0x2A));
            n->n1 = 0;
            as_node_add(p->a, blk, n);
            return true;
        }
        as_node *v = expr(p, P_LOW);
        if (!v || !expect_word(p, "to"))
            return false;
        if (at_sym(p, "{")) {
            /* copy x to {a, b}: each item copied into its variable */
            as_node *s = node(p, N_SETLIST);
            as_node_add(p->a, s, op1(p, 0x45, v));
            p->i++;
            for (int32_t k = 1;; k++) {
                tok *t = cur(p);
                if (t->kind != K_WORD)
                    return perr(p, -2741, "Expected a variable name.");
                p->i++;
                as_node *item = op0(p, 0x2F);
                as_node_add(p->a, item, node(p, N_HOLE));
                as_node_add(p->a, item, const_node(p, T("cobj")));
                as_node_add(p->a, item, int_node(p, k));
                as_node_add(p->a, s, var_set(p, t, op1(p, 0x51, op1(p, 0x45, item)), false));
                if (accept_sym(p, "}"))
                    break;
                if (!expect_sym(p, ","))
                    return false;
            }
            as_node_add(p->a, blk, s);
            return true;
        }
        tok *t = cur(p);
        if (t->kind == K_WORD && peek(p, 1)->kind != K_POSS && !is_word(peek(p, 1), "of") &&
            (t->barred || !term_ahead(p, ~0, NULL, &(uint32_t){ 0 }) || find_local(p->sc, t->w) >= 0 ||
             is_global(p->sc, t->w)) &&
            (t->barred || !keyword(t->w))) { /* (a global named as a term: copy x to result) */
            p->i++;
            as_node_add(p->a, blk, var_set(p, t, op1(p, 0x51, op1(p, 0x45, v)), false));
            return true;
        }
        as_node *target = reference(p);
        if (!target)
            return false;
        if (is_op(target, 0xC0) && target->v && target->v->kind == V_CONST) {
            /* a global named as a term: copy x to result */
            as_node *n = op1(p, 0xD0, op1(p, 0x51, op1(p, 0x45, v)));
            n->v = target->v;
            as_node_add(p->a, blk, n);
            return true;
        }
        as_node_add(p->a, blk, op2(p, 0x47, v, target));
        return true;
    }
    /* set {a, b} to x (set [a, b] to x, and lists in the list) */
    if (at_sym(p, "{") || at_sym(p, "[")) {
        uint32_t save = p->i;
        bool linked = at_sym(p, "[");
        pattern *pt = NULL;
        bool vars = read_pattern(p, &pt, 0);
        if (vars && is_word(cur(p), "to")) {
            p->i++;
            as_node *v = expr(p, P_LOW);
            if (!v) {
                free_pattern(pt);
                return false;
            }
            bool names = true;
            for (uint32_t k = 0; k < pt->n; k++)
                names = names && pt->it[k].sub == NULL && pt->it[k].ref == NULL;
            if (names && is_op(v, 0x0C) && v->nkids >= 1 && v->v && (v->v->kind == V_EVENT || v->v->kind == V_IDENT)) {
                /* a command: AppleScript's compiler gives it the names
                 * set, as its returning parameter after its direct one */
                as_node *l = op0(p, linked ? 0x0D : 0x76);
                for (uint32_t k = 0; k < pt->n; k++)
                    as_node_add(p->a, l, lit(p, ident(&p->t[pt->it[k].tok])));
                l->n1 = (int32_t)l->nkids;
                as_node *key = const_node(p, T("Krtn"));
                as_node_add(p->a, v, key);
                as_node_add(p->a, v, l);
                for (uint32_t k = v->nkids - 1; k > 2; k--)
                    v->kids[k] = v->kids[k - 2];
                v->kids[1] = key;
                v->kids[2] = l;
                v->n1 += 2;
            }
            as_node_add(p->a, blk, build_pattern(p, pt, op1(p, 0x45, v)));
            free_pattern(pt);
            return true;
        }
        free_pattern(pt);
        p->bad = false;
        p->i = save;
    }
    tok *t = cur(p);
    if (t->kind == K_WORD && is_word(peek(p, 1), "to") && uprop_here(p, t)) {
        p->i += 2;
        as_node *v = expr(p, P_LOW);
        if (!v)
            return false;
        as_node_add(p->a, blk, op2(p, 0x46, v, op2(p, 0x2C, implicit_container(p), lit(p, ident(t)))));
        return true;
    }
    if (t->kind == K_WORD && is_word(peek(p, 1), "to") &&
        (t->barred || find_local(p->sc, t->w) >= 0 || is_global(p->sc, t->w) ||
         !term_ahead(p, ~0, NULL, &(uint32_t){ 0 }))) {
        p->i += 2;
        as_node *v = expr(p, P_LOW);
        if (!v)
            return false;
        as_node_add(p->a, blk, var_set(p, t, op1(p, 0x45, v), false));
        return true;
    }
    as_node *target = reference(p);
    if (!target || !expect_word(p, "to"))
        return false;
    as_node *v = expr(p, P_LOW);
    if (!v)
        return false;
    if (is_op(target, 0xC0) || is_op(target, 0xA0) || is_op(target, 0x62)) {
        /* a variable after all (a name that is also a term's) */
        tok *nt = &(tok){ .kind = K_WORD };
        as_obj *nm = target->v;
        if (is_op(target, 0xA0) && p->sc->h->items[target->n1]->kind == V_CONST) {
            /* a parameter named by a code (on f(«class CONT»)): that local */
            as_node *n = op1(p, 0xB0, op1(p, 0x45, v));
            n->n1 = target->n1;
            as_node_add(p->a, blk, n);
            return true;
        } else if (is_op(target, 0xA0)) {
            snprintf(nt->w, sizeof nt->w, "%.*s", (int)p->sc->h->items[target->n1]->n,
                     (const char *)p->sc->h->items[target->n1]->bytes);
        } else if (nm && nm->kind == V_IDENT) {
            snprintf(nt->w, sizeof nt->w, "%.*s", (int)nm->n, (const char *)nm->bytes);
        } else if (is_op(target, 0x62)) {
            as_node *n = op1(p, 0x63, op1(p, 0x45, v));
            n->n1 = target->n1;
            n->n2 = target->n2;
            as_node_add(p->a, blk, n);
            return true;
        } else if (nm && nm->kind == V_CONST) {
            as_node *n = op1(p, 0xD0, op1(p, 0x45, v));
            n->v = nm;
            as_node_add(p->a, blk, n);
            return true;
        }
        for (char *c = nt->w; *c; c++)
            *c = (char)tolower((unsigned char)*c);
        snprintf(nt->orig, sizeof nt->orig, "%s", nt->w);
        as_node_add(p->a, blk, var_set(p, nt, op1(p, 0x45, v), false));
        return true;
    }
    as_node_add(p->a, blk, op2(p, 0x46, v, target));
    return true;
}

/* if c then ... [else if ...] [else ...] end if, or on one line */
static bool if_statement(ps *p, as_node *blk)
{
    as_node *c = expr(p, P_LOW);
    if (!c)
        return false;
    as_node *n = node(p, N_IF);
    as_node_add(p->a, n, got(p, c));
    accept_word(p, "then");
    if (!at_line_end(p)) {
        /* if c then statement */
        as_node *then = node(p, N_BLOCK);
        if (!statement(p, then))
            return false;
        as_node_add(p->a, n, then);
        as_node *e = node(p, N_BLOCK);
        as_node_add(p->a, e, op0(p, 0x68));
        as_node_add(p->a, n, e);
        as_node_add(p->a, blk, n);
        return true;
    }
    static const char *const ends[] = { "end", "else", NULL };
    as_node *then = block_until(p, ends, false);
    if (!then)
        return false;
    as_node_add(p->a, n, then);
    if (accept_word(p, "else")) {
        as_node *e;
        if (at_word(p, "if")) {
            p->i++;
            e = node(p, N_BLOCK);
            if (!if_statement(p, e))
                return false;
            as_node_add(p->a, n, e);
            as_node_add(p->a, blk, n);
            return true;
        }
        e = block_until(p, end_words, false);
        if (!e)
            return false;
        as_node_add(p->a, n, e);
    } else {
        as_node *e = node(p, N_BLOCK);
        as_node_add(p->a, e, op0(p, 0x68));
        as_node_add(p->a, n, e);
    }
    if (!expect_word(p, "end"))
        return false;
    accept_word(p, "if");
    as_node_add(p->a, blk, n);
    return true;
}

static as_node *loop_var(ps *p, int32_t *index)
{
    tok *t = cur(p);
    if (t->kind != K_WORD)
        return perr(p, -2741, "Expected a variable name."), NULL;
    p->i++;
    int i = find_local(p->sc, t->w);
    if (i < 0)
        i = add_local(p->sc, ident(t));
    *index = i;
    return (as_node *)1;
}

static bool repeat_statement(ps *p, as_node *blk)
{
    as_node *n = node(p, N_REPEAT);
    if (at_line_end(p)) {
        n->op = 0;
    } else if (accept_word(p, "while") || (at_word(p, "until") && (p->i++, true))) {
        n->op = is_word(peek(p, -1), "while") ? 0x19 : 0x1A;
        as_node *c = expr(p, P_LOW);
        if (!c)
            return false;
        as_node_add(p->a, n, got(p, c));
    } else if (accept_word(p, "with")) {
        int32_t var;
        if (!loop_var(p, &var))
            return false;
        n->n1 = var;
        if (accept_word(p, "in")) {
            n->op = 0x1B;
            as_node *l = expr(p, P_LOW);
            if (!l)
                return false;
            as_node_add(p->a, n, l);
            as_node *cnt = op0(p, 0x0C);
            const as_term *ct = as_terms_by_code(as_terms_builtin(), TKM(TK_EVENT), T("core"), T("cnte"));
            cnt->v = ct ? event_literal(ct) : raw_event(T("core"), T("cnte"));
            as_node_add(p->a, cnt, node(p, N_HOLE));
            if (!p->as10) { /* 1.0 counted the list as it was */
                as_node_add(p->a, cnt, const_node(p, T("kocl")));
                as_node_add(p->a, cnt, const_node(p, T("cobj")));
                cnt->n1 = 2;
            }
            as_node_add(p->a, n, cnt);
            as_node_add(p->a, n, op0(p, 0x6B));
        } else {
            n->op = 0x1C;
            if (!expect_word(p, "from"))
                return false;
            as_node *a = expr(p, P_LOW);
            if (!a || !expect_word(p, "to"))
                return false;
            as_node *b = expr(p, P_LOW);
            if (!b)
                return false;
            as_node *c = op0(p, 0x6B);
            if (accept_word(p, "by")) {
                c = expr(p, P_LOW);
                if (!c)
                    return false;
            }
            as_node_add(p->a, n, got(p, a));
            as_node_add(p->a, n, got(p, b));
            as_node_add(p->a, n, got(p, c));
        }
    } else {
        n->op = 0x18;
        as_node *c = expr(p, P_LOW);
        if (!c)
            return false;
        accept_word(p, "times");
        as_node_add(p->a, n, got(p, c));
        as_node_add(p->a, n, op0(p, 0x6B));
    }
    as_node *body = block_until(p, end_words, true);
    if (!body || !expect_word(p, "end"))
        return false;
    accept_word(p, "repeat");
    as_node_add(p->a, n, body);
    as_node_add(p->a, blk, n);
    return true;
}

static bool error_var(ps *p, as_obj **out)
{
    tok *t = cur(p);
    if (is_word(t, "true") || is_word(t, "false")) {
        /* not a variable: nothing is set */
        p->i++;
        *out = as_bool(is_word(t, "true"));
        return true;
    }
    if (t->kind == K_NUM || t->kind == K_STR || (is_sym(t, "-") && peek(p, 1)->kind == K_NUM)) {
        bool neg = is_sym(t, "-");
        if (neg)
            t = peek(p, 1);
        p->i += neg ? 2 : 1;
        *out = t->kind == K_STR ? text_of(t) : t->is_int ? as_int(neg ? -(int32_t)t->num : (int32_t)t->num)
                                                         : as_real(neg ? -t->num : t->num);
        return true;
    }
    const char *rest;
    uint32_t nw;
    const as_term *term = t->kind == K_WORD && !t->barred ? term_ahead(p, TKM(TK_PROP) | TKM(TK_CLASS), NULL, &nw) : NULL;
    if ((t->kind == K_RAW && (raw(t, "class", &rest) || raw(t, "property", &rest))) || term) {
        /* a variable named by a term: its code (on error «class RAms») */
        uint32_t code = term ? term->code : code_of(rest);
        p->i += term ? nw : 1;
        *out = as_const(code);
        if (!p->sc->top && find_local_code(p->sc, code) < 0)
            add_local(p->sc, *out);
        return true;
    }
    if (t->kind != K_WORD)
        return perr(p, -2741, "Expected a variable name.");
    p->i++;
    *out = ident(t);
    if (!p->sc->top && find_local(p->sc, t->w) < 0 && !is_global(p->sc, t->w)) {
        int lv, ix;
        if (!find_property(p->sc, t->w, &lv, &ix))
            add_local(p->sc, *out);
    }
    return true;
}

static bool try_statement(ps *p, as_node *blk)
{
    static const char *const ends[] = { "end", "on", NULL };
    as_node *body = block_until(p, ends, false);
    if (!body)
        return false;
    as_node *n = node(p, N_TRY);
    n->v = as_new(V_NULL);
    n->w = as_record();
    as_node *h;
    if (accept_word(p, "on")) {
        if (!expect_word(p, "error"))
            return false;
        if ((cur(p)->kind == K_WORD || cur(p)->kind == K_RAW || cur(p)->kind == K_NUM || cur(p)->kind == K_STR ||
             is_sym(cur(p), "-")) &&
            !at_word(p, "number") && !at_word(p, "from") && !at_word(p, "partial") && !at_word(p, "to") && !at_line_end(p)) {
            if (!error_var(p, &n->v))
                return false;
        }
        while (!at_line_end(p) && !p->bad) {
            uint32_t key;
            if (accept_word(p, "number"))
                key = T("errn");
            else if (accept_word(p, "from"))
                key = T("erob");
            else if (accept_word(p, "partial") && expect_word(p, "result"))
                key = T("ptlr");
            else if (accept_word(p, "to"))
                key = T("errt");
            else
                return perr(p, -2741, "Expected end of line.");
            as_obj *v;
            if (!error_var(p, &v))
                return false;
            as_record_set(n->w, as_const(key), v);
        }
        h = block_until(p, end_words, false);
        if (!h)
            return false;
    } else {
        h = node(p, N_BLOCK);
        as_node_add(p->a, h, op0(p, 0x68));
    }
    if (!n->w->n) {
        /* no variables: an empty list, as AppleScript has it, one for all the trys */
        if (!p->try_empty)
            p->try_empty = as_list(0);
        n->w = p->try_empty;
    }
    if (n->v->kind == V_NULL) {
        if (!p->try_nil)
            p->try_nil = as_new(V_NULL);
        n->v = p->try_nil;
    }
    if (!expect_word(p, "end"))
        return false;
    if (!accept_word(p, "try"))
        accept_word(p, "error");
    as_node_add(p->a, n, body);
    as_node_add(p->a, n, h);
    as_node_add(p->a, blk, n);
    return true;
}

static bool tell_statement(ps *p, as_node *blk)
{
    as_node *t = expr(p, P_LOW);
    if (!t)
        return false;
    as_node *n = node(p, N_TELL);
    as_node_add(p->a, n, t);
    const as_terms *was = p->terms;
    if (is_op(t, 0xE0) && t->v->kind == V_APP)
        p->terms = as_terms_for_app(t->v);
    name_terms = p->terms;
    as_node *body;
    p->tells++;
    if (accept_word(p, "to")) {
        body = node(p, N_BLOCK);
        if (!statement(p, body))
            return false;
    } else {
        body = block_until(p, end_words, false);
        if (!body || !expect_word(p, "end"))
            return false;
        accept_word(p, "tell");
    }
    p->tells--;
    p->terms = was;
    name_terms = was;
    as_node_add(p->a, n, body);
    as_node_add(p->a, blk, n);
    return true;
}

/* using terms from application "X" ... end using terms from: the
 * application got and dropped (all AppleScript's code has of it), and
 * the statements in it, compiled with its terms, the block's own. */
static bool using_terms_statement(ps *p, as_node *blk)
{
    as_node *t = expr(p, P_LOW);
    if (!t)
        return false;
    t->term = TERM_POP;
    as_node_add(p->a, blk, t);
    const as_terms *was = p->terms;
    if (is_op(t, 0xE0) && t->v->kind == V_APP)
        p->terms = as_terms_for_app(t->v);
    name_terms = p->terms;
    as_node *body = block_until(p, end_words, false);
    p->terms = was;
    name_terms = was;
    if (!body || !expect_word(p, "end"))
        return false;
    if (accept_word(p, "using")) {
        accept_word(p, "terms");
        accept_word(p, "from");
    }
    if (body->nkids == 1 && is_op(body->kids[0], 0x68))
        return true; /* empty */
    for (uint32_t i = 0; i < body->nkids; i++)
        as_node_add(p->a, blk, body->kids[i]);
    return true;
}

static as_node *attributes(ps *p)
{
    as_obj *l = as_list(0);
    for (;;) {
        uint32_t nw;
        const as_term *t = term_ahead(p, TKM(TK_ENUM), NULL, &nw);
        if (t && t->code2 == T("cons")) {
            p->i += nw;
            as_list_push(l, as_const((uint64_t)t->code2 << 32 | t->code));
        } else if (cur(p)->kind == K_RAW) {
            const char *rest;
            if (!raw(cur(p), "constant", &rest))
                return perr(p, -2741, "Expected an attribute."), NULL;
            as_list_push(l, as_const((uint64_t)code_of(rest) << 32 | code_of(code_after(rest))));
            p->i++;
        } else {
            return perr(p, -2741, "Expected an attribute."), NULL;
        }
        if (!accept_sym(p, ",") && !(at_word(p, "and") && (p->i++, true)))
            break;
    }
    return lit(p, l);
}

static bool consider_statement(ps *p, as_node *blk, bool considering)
{
    as_node *first = attributes(p);
    if (!first)
        return false;
    as_node *second = op0(p, 0x67);
    if (accept_word(p, "but")) {
        if (!accept_word(p, considering ? "ignoring" : "considering"))
            return perr(p, -2741, "Expected “%s”.", considering ? "ignoring" : "considering");
        second = attributes(p);
        if (!second)
            return false;
    }
    as_node *n = node(p, N_CONSIDER);
    as_node_add(p->a, n, considering ? first : second);
    as_node_add(p->a, n, considering ? second : first);
    as_node *body = block_until(p, end_words, false);
    if (!body || !expect_word(p, "end"))
        return false;
    accept_word(p, considering ? "considering" : "ignoring");
    as_node_add(p->a, n, body);
    as_node_add(p->a, blk, n);
    return true;
}

static bool with_statement(ps *p, as_node *blk)
{
    if (accept_word(p, "timeout")) {
        accept_word(p, "of");
        as_node *s = expr(p, P_CAT);
        if (!s)
            return false;
        if (!accept_word(p, "seconds"))
            accept_word(p, "second");
        as_node *n = node(p, N_TIMEOUT);
        as_node_add(p->a, n, got(p, s));
        as_node *body = block_until(p, end_words, false);
        if (!body || !expect_word(p, "end"))
            return false;
        accept_word(p, "timeout");
        as_node_add(p->a, n, body);
        as_node_add(p->a, blk, n);
        return true;
    }
    if (accept_word(p, "transaction")) {
        as_node *n = node(p, N_TRANSACTION);
        p->trans++;
        as_node *body = block_until(p, end_words, false);
        p->trans--;
        if (!body || !expect_word(p, "end"))
            return false;
        accept_word(p, "transaction");
        as_node_add(p->a, n, body);
        as_node_add(p->a, blk, n);
        return true;
    }
    return perr(p, -2741, "Expected “timeout” or “transaction”.");
}

static bool error_statement(ps *p, as_node *blk)
{
    as_node *n = op0(p, 0x15);
    as_node_add(p->a, n, op0(p, 0x29));
    as_node *msg = NULL;
    if (!at_line_end(p) && !at_word(p, "number") && !at_word(p, "from") && !at_word(p, "partial") && !at_word(p, "to")) {
        msg = expr(p, P_OR);
        if (!msg)
            return false;
    }
    while (!at_line_end(p) && !p->bad) {
        uint32_t key;
        if (accept_word(p, "number"))
            key = T("errn");
        else if (accept_word(p, "from"))
            key = T("erob");
        else if (accept_word(p, "partial") && expect_word(p, "result"))
            key = T("ptlr");
        else if (accept_word(p, "to"))
            key = T("errt");
        else
            return perr(p, -2741, "Expected end of line.");
        as_node *v = expr(p, P_OR);
        if (!v)
            return false;
        as_node_add(p->a, n, const_node(p, key));
        as_node_add(p->a, n, v);
    }
    n->n1 = (int32_t)n->nkids - 1;
    as_node_add(p->a, n, msg ? msg : op0(p, 0x68));
    as_node_add(p->a, blk, n);
    return true;
}

static bool names_list(ps *p, bool global)
{
    for (;;) {
        tok *t = cur(p);
        const char *rest;
        if (!global && t->kind == K_RAW && (raw(t, "class", &rest) || raw(t, "property", &rest))) {
            /* a local named as a term is, kept as its code */
            p->i++;
            if (find_local_code(p->sc, code_of(rest)) < 0)
                add_local(p->sc, as_const(code_of(rest)));
            if (!accept_sym(p, ","))
                return true;
            continue;
        }
        if (t->kind != K_WORD)
            return perr(p, -2741, "Expected a variable name.");
        p->i++;
        if (global) {
            if (!p->sc->globals)
                p->sc->globals = as_list(0);
            as_list_push(p->sc->globals, ident(t));
        } else {
            if (find_local(p->sc, t->w) < 0)
                add_local(p->sc, ident(t));
            if (p->sc->top) {
                if (!p->sc->declared)
                    p->sc->declared = as_list(0);
                as_list_push(p->sc->declared, ident(t));
            }
        }
        if (!accept_sym(p, ","))
            return true;
    }
}

static as_obj *script_object_def(ps *p, sctx *outer, as_obj *name);

static bool statement(ps *p, as_node *blk)
{
    if (p->bad)
        return false;
    tok *t = cur(p);
    if (t->kind == K_EMPTY_COMMENT) {
        p->i++;
        as_node_add(p->a, blk, op0(p, 0x50));
        return true;
    }
    if (t->kind == K_WORD && !t->barred) {
        uint32_t nw;
        const as_term *ev = term_ahead(p, TKM(TK_EVENT), NULL, &nw);
        if (ev && nw > 1 && (at_word(p, "set") || at_word(p, "copy") || at_word(p, "get") || at_word(p, "error") ||
                             at_word(p, "repeat") || at_word(p, "return"))) {
            as_node *e = expr(p, P_LOW);
            if (!e)
                return false;
            as_node_add(p->a, blk, got(p, e));
            return true;
        }
        if (at_word(p, "my") && peek(p, 1)->kind == K_WORD) {
            /* my command: `me` got and dropped, then the command */
            uint32_t save = p->i, nw;
            p->i++;
            const as_term *ev = term_ahead(p, TKM(TK_EVENT), NULL, &nw);
            if (ev) {
                as_node *me = op0(p, 0x29);
                me->term = TERM_POP;
                as_node_add(p->a, blk, me);
                return statement(p, blk);
            }
            p->i = save;
        }
        if (accept_word(p, "if"))
            return if_statement(p, blk);
        if (accept_word(p, "repeat"))
            return repeat_statement(p, blk);
        if (accept_word(p, "try"))
            return try_statement(p, blk);
        if (accept_word(p, "tell"))
            return tell_statement(p, blk);
        if (at_word(p, "using") && is_word(peek(p, 1), "terms") && is_word(peek(p, 2), "from")) {
            p->i += 3;
            return using_terms_statement(p, blk);
        }
        if (accept_word(p, "considering"))
            return consider_statement(p, blk, true);
        if (accept_word(p, "ignoring"))
            return consider_statement(p, blk, false);
        if (at_word(p, "with") && (is_word(peek(p, 1), "timeout") || is_word(peek(p, 1), "transaction"))) {
            p->i++;
            return with_statement(p, blk);
        }
        if (accept_word(p, "set"))
            return set_statement(p, blk, false);
        if (accept_word(p, "copy"))
            return set_statement(p, blk, true);
        if (accept_word(p, "return")) {
            as_node *v = at_line_end(p) ? op0(p, 0x68) : expr(p, P_LOW);
            if (!v)
                return false;
            as_node_add(p->a, blk, op1(p, 0x0F, got(p, v)));
            return true;
        }
        if (accept_word(p, "exit")) {
            accept_word(p, "repeat");
            as_node_add(p->a, blk, op0(p, 0x16));
            return true;
        }
        if (accept_word(p, "error"))
            return error_statement(p, blk);
        if (accept_word(p, "global"))
            return names_list(p, true);
        if (accept_word(p, "local"))
            return names_list(p, false);
        if (accept_word(p, "continue")) {
            as_node *c;
            tok *nt = cur(p);
            uint32_t nw;
            const as_term *ev = term_ahead(p, TKM(TK_EVENT), NULL, &nw);
            if (ev) {
                p->i += nw;
                c = command(p, ev, NULL);
                if (c && is_op(c->kids[0], 0x2A))
                    c->kids[0] = op0(p, 0x29);
            } else if (nt->kind == K_RAW) {
                c = primary(p);
                if (c && is_op(c->kids[0], 0x2A))
                    c->kids[0] = op0(p, 0x29);
            } else {
                p->i++;
                c = handler_call(p, nt);
                if (c && c->op == 0x2B) {
                    c->op = 0x4A;
                    c->kids[0] = op0(p, 0x29);
                } else if (c && is_op(c->kids[0], 0x2A)) {
                    c->kids[0] = op0(p, 0x29);
                }
            }
            if (!c)
                return false;
            if (c->op == 0x0C)
                c->op = 0x10;
            as_node_add(p->a, c, op0(p, 0x64));
            if (c->op == 0x10 && c->v && c->v->kind == V_EVENT && !is_op(c->kids[0], 0x29)) {
                /* continue open fileList: the direct parameter goes last,
                 * me first */
                as_node_add(p->a, c, c->kids[0]);
                c->kids[0] = op0(p, 0x29);
            } else {
                as_node_add(p->a, c, op0(p, 0x2A));
            }
            as_node_add(p->a, blk, c);
            return true;
        }
        if (at_word(p, "script") && !p->sc->top) {
            /* a script object, defined as the handler runs */
            p->i++;
            tok *nt = NULL;
            if (cur(p)->kind == K_WORD) {
                nt = cur(p);
                p->i++;
            }
            if (!expect_line_end(p))
                return false;
            as_obj *init = script_object_def(p, p->sc->script, nt ? ident(nt) : NULL);
            if (!init)
                return false;
            as_node *def = op0(p, 0x4B);
            def->v = init;
            as_obj *stmt = as_new(V_NULL);
            stmt->btype = 13;
            as_node *named = op0(p, 0x53);
            as_node_add(p->a, named, lit(p, nt ? ident(nt) : as_new(V_NULL)));
            as_node_add(p->a, named, lit(p, stmt));
            as_node_add(p->a, named, def);
            if (nt) {
                int i = find_local(p->sc, nt->w);
                as_node *st;
                if (i < 0 && !is_global(p->sc, nt->w))
                    i = add_local(p->sc, ident(nt));
                if (i >= 0) {
                    st = op1(p, 0xB0, named);
                    st->n1 = i;
                } else {
                    st = op1(p, 0xD0, named);
                    st->v = ident(nt);
                }
                as_node_add(p->a, blk, st);
            } else {
                as_node_add(p->a, blk, named);
            }
            return true;
        }
    }
    as_node *e = expr(p, P_LOW);
    if (!e)
        return false;
    as_node_add(p->a, blk, got(p, e));
    return true;
}

/* Statements up to one of the end words (not taken); each ends its line. */
static as_node *block_until(ps *p, const char *const *ends, bool loop)
{
    as_node *b = node(p, N_BLOCK);
    if (!expect_line_end(p))
        return NULL;
    for (;;) {
        skip_blank_lines(p);
        if (p->bad)
            return NULL;
        tok *t = cur(p);
        if (t->kind == K_END)
            return perr(p, -2741, "Expected “end” but found end of script."), NULL;
        bool stop = false;
        for (int i = 0; ends[i]; i++)
            if (is_word(t, ends[i]) && !(strcmp(ends[i], "on") == 0 && !is_word(peek(p, 1), "error")))
                stop = true;
        /* end transaction outside a with transaction block: the command */
        if (stop && is_word(t, "end") && is_word(peek(p, 1), "transaction") && !p->trans &&
            as_terms_by_code(p->terms, TKM(TK_EVENT), T("misc"), T("endt")))
            stop = false;
        if (stop)
            break;
        if (!statement(p, b))
            return NULL;
        if (!at_word(p, "else") && !expect_line_end(p))
            return NULL;
    }
    /* each statement's value stored but the last's, kept (a loop keeps a copy) */
    if (!b->nkids)
        as_node_add(p->a, b, op0(p, 0x68));
    else {
        for (uint32_t i = 0; i + 1 < b->nkids; i++)
            if (b->kids[i]->term == TERM_NONE)
                b->kids[i]->term = TERM_STORE;
        if (loop)
            b->kids[b->nkids - 1]->term = TERM_DUPSTORE;
    }
    return b;
}

/* ---------------------------------------------------------------------- */
/* Handlers and scripts */

static as_obj *new_handler(as_obj *name)
{
    as_obj *h = as_new(V_HANDLER);
    h->a = name;
    h->items = bb_calloc(1, sizeof *h->items, BB_TAG(as_obj *));
    return h;
}

static as_obj *handler_event(uint32_t cls, uint32_t id, const as_term *t)
{
    if (cls == T("aevt") && id == T("oapp")) {
        as_obj *e = raw_event(cls, id);
        e->ev[2] = T("null");
        e->ev[3] = 0x8000;
        e->ev[4] = 0x9000;
        return e;
    }
    if (cls == T("aevt") && id == T("odoc")) {
        as_obj *e = raw_event(cls, id);
        e->ev[2] = T("null");
        e->ev[3] = 0x8000;
        e->ev[4] = 0x1000;
        e->ev[5] = T("alis");
        return e;
    }
    if (t && cls == T("misc") && id == T("idle"))
        return event_literal(t);
    return raw_event(cls, id);
}

/* The body of a handler, compiled into h. */
static bool handler_body(ps *p, as_obj *h, sctx *script, const char *const *ends, bool top)
{
    scope sc = { .up = p->sc, .script = script, .h = h, .top = top };
    p->sc = &sc;
    as_node *body = block_until(p, ends, false);
    p->sc = sc.up;
    if (!body)
        return false;
    /* the handler's end: its last value returned */
    as_node *last = body->kids[body->nkids - 1];
    body->kids[body->nkids - 1] = op1(p, 0x0F, last);
    char why[160];
    if (!fold_codegen(body, h, why, sizeof why))
        return perr(p, -2700, "%s", why);
    return true;
}

/* on name(params) / on name of x label y / on event ... */
/* A parameter's name: an identifier, or a term's code as AppleScript
 * keeps a parameter named as a property or class is (name, «class x»). */
static as_obj *param_name(ps *p)
{
    tok *t = cur(p);
    const char *rest;
    p->i++;
    if (t->kind == K_RAW && (raw(t, "class", &rest) || raw(t, "property", &rest)))
        return as_const(code_of(rest));
    if (t->kind == K_WORD && !t->barred) {
        uint32_t nw;
        p->i--;
        const as_term *term = term_ahead(p, TKM(TK_PROP) | TKM(TK_CLASS), NULL, &nw);
        p->i++;
        if (term && nw == 1)
            return as_const(term->code);
    }
    return ident(t);
}

/* A pattern parameter, on f({a, b}): its names are the handler's next
 * locals, kept as AppleScript keeps a handler's parameters (a count and
 * the names, block 4), a list given is taken apart into them. */
static as_obj *pattern_param(ps *p, scope *sc, int depth)
{
    if (depth > 16)
        return perr(p, -2741, "A pattern nested too deeply."), NULL;
    p->i++; /* { */
    as_obj *names = as_new(V_VECTOR);
    for (;;) {
        as_obj *pn;
        if (at_sym(p, "{")) {
            pn = pattern_param(p, sc, depth + 1);
            if (!pn)
                return NULL;
        } else {
            tok *t = cur(p);
            if (t->kind != K_WORD && t->kind != K_RAW)
                return perr(p, -2741, "Expected a parameter name."), NULL;
            pn = param_name(p);
            add_local(sc, pn);
        }
        as_list_push(names, pn);
        if (accept_sym(p, "}"))
            break;
        if (!expect_sym(p, ","))
            return NULL;
    }
    as_obj *v = as_new(V_VECTOR);
    v->btype = 4;
    as_list_push(v, as_int((int32_t)names->n));
    as_list_push(v, names);
    return v;
}

static as_obj *handler_def(ps *p, sctx *script, as_obj **name_out)
{
    tok *t = cur(p);
    as_obj *h;
    uint32_t nw;
    const as_term *ev = NULL;
    as_obj *name;
    if (t->kind == K_RAW) {
        const char *rest;
        if (!raw(t, "event", &rest))
            return perr(p, -2741, "Expected a handler name."), NULL;
        p->i++;
        name = handler_event(code_of(rest), code_of(code_after(rest)), NULL);
    } else if (t->kind == K_WORD && !t->barred && (ev = term_ahead(p, TKM(TK_EVENT), NULL, &nw)) != NULL) {
        p->i += nw;
        name = handler_event(ev->code, ev->code2, ev);
    } else if (t->kind == K_WORD) {
        p->i++;
        name = ident(t);
    } else {
        return perr(p, -2741, "Expected a handler name."), NULL;
    }
    h = new_handler(name);
    scope sc = { .up = p->sc, .script = script, .h = h };
    scope *was = p->sc;
    p->sc = &sc;
    if (accept_sym(p, "(")) {
        h->i = 1;
        h->b = as_list(0);
        if (!accept_sym(p, ")")) {
            for (;;) {
                tok *pt = cur(p);
                if (at_sym(p, "{")) {
                    as_obj *pat = pattern_param(p, &sc, 0);
                    if (!pat)
                        return NULL;
                    as_list_push(h->b, pat);
                    if (accept_sym(p, ")"))
                        break;
                    if (!expect_sym(p, ","))
                        return NULL;
                    continue;
                }
                if (pt->kind != K_WORD && pt->kind != K_RAW)
                    return perr(p, -2741, "Expected a parameter name."), NULL;
                as_obj *pn = param_name(p);
                as_list_push(h->b, pn);
                add_local(&sc, pn);
                if (accept_sym(p, ")"))
                    break;
                if (!expect_sym(p, ","))
                    return NULL;
            }
        }
    } else {
        const as_term *pev = name->kind == V_EVENT ? ev : as_terms_by_code(as_terms_builtin(), TKM(TK_EVENT), T("ascr"), T("psbr"));
        /* the direct parameter */
        if (name->kind == V_IDENT ? (accept_word(p, "of") || accept_word(p, "in"))
                                  : (cur(p)->kind == K_WORD && !at_line_end(p) && !(pev && term_ahead(p, TKM(TK_PARAM), pev, &nw)) &&
                                     !at_word(p, "given"))) {
            tok *dt = cur(p);
            if (dt->kind != K_WORD && dt->kind != K_RAW)
                return perr(p, -2741, "Expected a parameter name."), NULL;
            as_obj *pn = param_name(p);
            h->i = 2;
            h->b = as_list(1);
            as_list_push(h->b, pn);
            add_local(&sc, pn);
        }
        while (!at_line_end(p) && !p->bad) {
            as_obj *key;
            if (accept_word(p, "given")) {
                if (cur(p)->kind == K_RAW) {
                    const char *rest;
                    if (!raw(cur(p), "class", &rest) && !raw(cur(p), "property", &rest))
                        return perr(p, -2741, "Expected a label."), NULL;
                    key = as_const(code_of(rest));
                } else {
                    key = ident(cur(p));
                }
                p->i++;
                if (!expect_sym(p, ":"))
                    return NULL;
            } else {
                const as_term *pt = pev ? term_ahead(p, TKM(TK_PARAM), pev, &nw) : NULL;
                if (!pt)
                    return perr(p, -2741, "Expected a parameter's label."), NULL;
                p->i += nw;
                key = as_const(pt->code);
            }
            tok *vt = cur(p);
            as_obj *pn;
            if (at_sym(p, "{")) { /* given «class Kat »:{h, v}: a pattern */
                pn = pattern_param(p, &sc, 0);
                if (!pn)
                    return NULL;
            } else {
                if (vt->kind != K_WORD && vt->kind != K_RAW)
                    return perr(p, -2741, "Expected a parameter name."), NULL;
                pn = param_name(p);
                add_local(&sc, pn);
            }
            if (!h->e)
                h->e = as_record();
            as_record_set(h->e, key, pn);
            accept_sym(p, ",");
        }
    }
    p->sc = was;
    if (!handler_body(p, h, script, end_words, false))
        return NULL;
    if (!expect_word(p, "end"))
        return NULL;
    if (!at_line_end(p))
        p->i++; /* the handler's name again */
    while (!at_line_end(p))
        p->i++;
    *name_out = name;
    return h;
}

/* A property's value, worked out as the script is compiled. */
static as_obj *const_value(ps *p, as_node *n, int depth)
{
    if (!n || depth > 64)
        return NULL;
    if (n->k != N_OP)
        return NULL;
    switch (n->op) {
    case 0xE0:
        return n->v;
    case 0x65:
        return as_bool(true);
    case 0x66:
        return as_bool(false);
    case 0x67:
        return as_list(0);
    case 0x69: case 0x6A: case 0x6B: case 0x6C: case 0x6D:
        return as_int(n->op - 0x6A);
    case 0x76: {
        as_obj *l = as_list(n->nkids);
        for (uint32_t i = 0; i < n->nkids; i++) {
            as_obj *v = const_value(p, n->kids[i], depth + 1);
            if (!v)
                return NULL;
            as_list_push(l, v);
        }
        return l;
    }
    case 0x0E: {
        as_obj *r = as_record();
        for (uint32_t i = 0; i + 1 < n->nkids; i += 2) {
            as_obj *k = const_value(p, n->kids[i], depth + 1), *v = const_value(p, n->kids[i + 1], depth + 1);
            if (!k || !v)
                return NULL;
            as_record_set(r, k, v);
        }
        return r;
    }
    case 0x27: {
        as_obj *v = const_value(p, n->kids[0], depth + 1);
        if (v && v->kind == V_INT)
            return as_int(-v->i);
        if (v && v->kind == V_REAL)
            return as_real(-v->r);
        return NULL;
    }
    case 0x2C:
    case 0x2F:
    case 0x30: {
        /* a reference as a value: its container a value too, or none */
        as_obj *r = as_new(V_REF);
        as_node *c = n->kids[0];
        if (is_op(c, 0x2A) && c->n2 == 1)
            r->a = NULL;
        else if (!(r->a = const_value(p, c, depth + 1)))
            return NULL;
        r->b = const_value(p, n->kids[1], depth + 1);
        if (!r->b)
            return NULL;
        if (n->op == 0x2C) {
            r->btype = REF_PROPERTY;
            return r;
        }
        r->c = const_value(p, n->kids[2], depth + 1);
        if (!r->c)
            return NULL;
        if (n->op == 0x2F)
            r->btype = r->c->kind == V_TEXT ? REF_NAME : REF_INDEX;
        else {
            uint32_t f = is_op(n->kids[3], 0xE0) ? (uint32_t)n->kids[3]->v->code : 0;
            r->btype = f == T("name") ? REF_NAME : f == T("indx") ? REF_INDEX : REF_KEY;
        }
        return r;
    }
    case 0xC0:
        if (n->v->kind == V_CONST) {
            switch ((uint32_t)n->v->code) {
            case 0x72657420:
                return as_cstr("\r");
            case 0x74616220:
                return as_cstr("\t");
            case 0x73706163:
                return as_cstr(" ");
            case 0x70692020:
                return as_real(M_PI);
            case 0x6D696E20:
                return as_int(60);
            case 0x686F7572:
                return as_int(3600);
            case 0x64617973:
                return as_int(86400);
            case 0x7765656B:
                return as_int(604800);
            }
        }
        return NULL;
    }
    return NULL;
}

static void add_slot(sctx *s, as_obj *name, as_obj *value)
{
    as_list_push(s->names, name);
    s->names->btype = -1;
    as_list_push(s->values, value);
}

static int slot_named(sctx *s, as_obj *name)
{
    for (uint32_t i = 0; i < s->names->n; i++) {
        as_obj *n = s->names->items[i];
        if (n->kind != name->kind)
            continue;
        if (n->kind == V_EVENT ? n->ev[0] == name->ev[0] && n->ev[1] == name->ev[1]
                               : n->kind == V_CONST ? n->code == name->code : same_name(n, (const char *)name->bytes) && n->n == name->n)
            return (int)i;
    }
    return -1;
}

static bool script_items(ps *p, sctx *s, const char *const *ends, as_obj *run, as_node *run_body, scope *run_scope);

/* A script's items until its end: properties, handlers, script objects,
 * and statements (its implicit run handler). */
static bool script_items(ps *p, sctx *s, const char *const *ends, as_obj *run, as_node *run_body, scope *run_scope)
{
    for (;;) {
        skip_blank_lines(p);
        if (p->bad)
            return false;
        tok *t = cur(p);
        if (t->kind == K_END)
            return ends == NULL ? true : perr(p, -2741, "Expected “end” but found end of script.");
        bool stop = false;
        for (int i = 0; ends && ends[i]; i++)
            if (is_word(t, ends[i]))
                stop = true;
        if (stop)
            return true;
        if (at_word(p, "property") || at_word(p, "prop")) {
            p->i++;
            as_obj *name;
            uint32_t nw;
            const as_term *pt = term_ahead(p, TKM(TK_PROP), NULL, &nw);
            const char *rest;
            if (pt && pt->code == T("pare")) {
                p->i += nw;
                name = as_const(T("pare"));
            } else if (cur(p)->kind == K_RAW && (raw(cur(p), "property", &rest) || raw(cur(p), "class", &rest))) {
                /* a slot named as a term (result, tab): kept as its code */
                name = as_const(code_of(rest));
                p->i++;
            } else if (cur(p)->kind == K_WORD) {
                name = ident(cur(p));
                p->i++;
            } else {
                return perr(p, -2741, "Expected a property name.");
            }
            if (!expect_sym(p, ":"))
                return false;
            scope *was = p->sc;
            p->sc = run_scope;
            as_node *v = expr(p, P_LOW);
            p->sc = was;
            if (!v)
                return false;
            as_obj *val = const_value(p, v, 0);
            if (!val && name->kind == V_CONST && is_op(v, 0xC0) && v->v->kind == V_CONST && v->v->code == T("ascr"))
                val = as_const(T("ascr"));
            if (!val)
                return perr(p, -2740, "A property's initial value must be a constant.");
            add_slot(s, name, val);
            if (!expect_line_end(p))
                return false;
            continue;
        }
        if (at_word(p, "on") || at_word(p, "to")) {
            p->i++;
            as_obj *name = NULL;
            /* the slot goes where the handler is written */
            as_obj *h = handler_def(p, s, &name);
            if (!h)
                return false;
            if (name->kind == V_EVENT && name->ev[0] == T("aevt") && name->ev[1] == T("oapp") && s->run_slot >= 0)
                return perr(p, -2750, "The run handler is defined more than once.");
            if (slot_named(s, name) >= 0)
                return perr(p, -2750, "The handler is defined more than once.");
            add_slot(s, name, h);
            if (name->kind == V_EVENT && name->ev[0] == T("aevt") && name->ev[1] == T("oapp"))
                s->run_slot = (int)s->names->n - 1;
            if (!expect_line_end(p))
                return false;
            continue;
        }
        if (at_word(p, "script")) {
            p->i++;
            tok *nt = cur(p);
            if (nt->kind != K_WORD)
                return perr(p, -2741, "Expected the script's name.");
            p->i++;
            if (!expect_line_end(p))
                return false;
            sctx inner = { .up = s, .names = as_new(V_LIST), .values = as_list(0), .run_slot = -1 };
            inner.names->btype = -1;
            as_obj *so = as_new(V_SCRIPT);
            inner.script = so;
            as_obj *irun = new_handler(handler_event(T("aevt"), T("oapp"), NULL));
            as_node *irb = node(p, N_BLOCK);
            scope isc = { .script = &inner, .h = irun, .top = true };
            static const char *const e[] = { "end", NULL };
            if (!script_items(p, &inner, e, irun, irb, &isc) || !expect_word(p, "end"))
                return false;
            accept_word(p, "script");
            if (inner.run_slot >= 0 && irb->nkids && inner.values->items[inner.run_slot] == irun) {
                for (uint32_t i = 0; i + 1 < irb->nkids; i++)
                    irb->kids[i]->term = TERM_STORE;
                irb->kids[irb->nkids - 1] = op1(p, 0x0F, irb->kids[irb->nkids - 1]);
                char why[160];
                if (!fold_codegen(irb, irun, why, sizeof why))
                    return perr(p, -2700, "%s", why);
            }
            so->a = inner.names;
            so->a->kind = V_VECTOR;
            so->b = inner.values;
            so->c = as_record();
            so->nm = ident(nt);
            so->e = s->script;
            add_slot(s, ident(nt), so);
            if (!expect_line_end(p))
                return false;
            continue;
        }
        if (at_word(p, "global")) {
            p->i++;
            scope *was = p->sc;
            p->sc = run_scope;
            bool ok = names_list(p, true);
            p->sc = was;
            if (!ok || !expect_line_end(p))
                return false;
            continue;
        }
        /* a statement of the implicit run handler */
        if (s->run_slot < 0) {
            add_slot(s, run->a, run);
            s->run_slot = (int)s->names->n - 1;
        } else if (s->values->items[s->run_slot] != run) {
            return perr(p, -2750, "The run handler is defined more than once.");
        }
        scope *was = p->sc;
        p->sc = run_scope;
        bool ok = statement(p, run_body);
        p->sc = was;
        if (!ok || !expect_line_end(p))
            return false;
    }
}

/* A script object defined in a handler: its definition handler, whose
 * locals are its properties and handlers. */
static as_obj *script_object_def(ps *p, sctx *outer, as_obj *name)
{
    as_obj *init = new_handler(handler_event(T("ascr"), T("init"), NULL));
    sctx s = { .up = outer, .names = as_new(V_LIST), .values = as_list(0), .run_slot = -1, .object = true };
    s.names->btype = -1;
    /* the handler it is made in: its locals are the level its handlers
     * find after the object's own (PushParentVariable 2 n), the script
     * after them */
    sctx hl = { .up = outer, .names = as_list(0), .run_slot = -1, .object = true };
    if (p->sc && p->sc->h && !p->sc->top && outer && !outer->object) {
        for (uint32_t i = 0; i < p->sc->h->n; i++)
            as_list_push(hl.names, p->sc->h->items[i]);
        s.up = &hl;
    }
    as_node *body = node(p, N_BLOCK);
    scope sc = { .up = p->sc, .script = &s, .h = init };
    as_obj *run = new_handler(handler_event(T("aevt"), T("oapp"), NULL));
    as_node *run_body = node(p, N_BLOCK);
    scope rsc = { .script = &s, .h = run, .top = true };
    /* properties and handlers in order, each a statement of the definition */
    for (;;) {
        skip_blank_lines(p);
        if (p->bad)
            return NULL;
        if (at_word(p, "end"))
            break;
        if (cur(p)->kind == K_END)
            return perr(p, -2741, "Expected “end” but found end of script."), NULL;
        if (at_word(p, "property") || at_word(p, "prop")) {
            p->i++;
            uint32_t nw;
            const as_term *pt = term_ahead(p, TKM(TK_PROP), NULL, &nw);
            bool parent = pt && pt->code == T("pare");
            tok *nt = cur(p);
            p->i += parent ? nw : 1;
            if (!expect_sym(p, ":"))
                return NULL;
            scope *was = p->sc;
            p->sc = &sc;
            as_node *v = expr(p, P_LOW);
            p->sc = was;
            if (!v)
                return NULL;
            if (parent) {
                as_node *d = op1(p, 0x4E, op1(p, 0x45, v));
                d->v = as_const(T("pare"));
                as_node_add(p->a, body, d);
            } else {
                /* in the handler defining it, StoredPassword of Prefs is
                 * then a call (AppleScript's compiler takes the name so) */
                if (p->sc) {
                    if (!p->sc->sent)
                        p->sc->sent = as_list(0);
                    as_list_push(p->sc->sent, ident(nt));
                }
                int i = add_local(&sc, ident(nt));
                as_list_push(s.names, ident(nt));
                as_list_push(s.values, as_undef());
                as_node *st = op1(p, 0xB0, v); /* its value as it is, not got */
                st->n1 = i;
                as_node_add(p->a, body, st);
            }
        } else if (at_word(p, "on") || at_word(p, "to")) {
            p->i++;
            as_obj *hn = NULL;
            as_obj *h = handler_def(p, &s, &hn);
            if (!h)
                return NULL;
            add_local(&sc, hn);
            as_list_push(s.names, hn);
            as_list_push(s.values, h);
            as_node *d = op0(p, 0x4C);
            d->v = h;
            as_node_add(p->a, body, d);
        } else {
            /* the script object's own run handler */
            if (s.run_slot < 0) {
                add_local(&sc, run->a);
                as_list_push(s.names, run->a);
                as_list_push(s.values, run);
                s.run_slot = (int)s.names->n - 1;
                as_node *d = op0(p, 0x4C);
                d->v = run;
                as_node_add(p->a, body, d);
            }
            scope *was = p->sc;
            p->sc = &rsc;
            bool ok = statement(p, run_body);
            p->sc = was;
            if (!ok)
                return NULL;
        }
        if (!expect_line_end(p))
            return NULL;
    }
    p->i++; /* end */
    accept_word(p, "script");
    if (s.run_slot >= 0) {
        for (uint32_t i = 0; i + 1 < run_body->nkids; i++)
            run_body->kids[i]->term = TERM_STORE;
        run_body->kids[run_body->nkids - 1] = op1(p, 0x0F, run_body->kids[run_body->nkids - 1]);
        char why[160];
        if (!fold_codegen(run_body, run, why, sizeof why))
            return perr(p, -2700, "%s", why), NULL;
    }
    if (!body->nkids)
        as_node_add(p->a, body, op0(p, 0x68));
    for (uint32_t i = 0; i + 1 < body->nkids; i++)
        body->kids[i]->term = TERM_STORE;
    body->kids[body->nkids - 1] = op1(p, 0x0F, body->kids[body->nkids - 1]);
    char why[160];
    if (!fold_codegen(body, init, why, sizeof why))
        return perr(p, -2700, "%s", why), NULL;
    (void)name;
    return init;
}

/* The names of the script's handlers that take labelled parameters (so
 * a call to one is read as such). */
static void find_labelled(ps *p)
{
    p->labelled = as_list(0);
    for (uint32_t i = 0; i + 1 < p->nt; i++) {
        bool line_start = i == 0 || p->t[i - 1].kind == K_NL;
        if (!line_start || !(is_word(&p->t[i], "on") || is_word(&p->t[i], "to")))
            continue;
        tok *n = &p->t[i + 1];
        if (n->kind != K_WORD || is_sym(&p->t[i + 2], "("))
            continue;
        uint32_t save = p->i, nw;
        p->i = i + 1;
        bool event = !n->barred && term_ahead(p, TKM(TK_EVENT), NULL, &nw) != NULL;
        p->i = save;
        if (event)
            continue;
        if (p->t[i + 2].kind == K_NL || p->t[i + 2].kind == K_END)
            continue;
        as_list_push(p->labelled, ident(n));
    }
}

as_obj *as_compile(const uint8_t *src, size_t n, as_parse_error *err) { return as_compile_as(src, n, err, false); }

as_obj *as_compile_as(const uint8_t *src, size_t n, as_parse_error *err, bool as10)
{
    ps p = { .src = src, .n = n, .a = as_arena_new(), .terms = as_terms_builtin(), .as10 = as10 };
    name_terms = p.terms;
    memset(err, 0, sizeof *err);
    as_obj *result = NULL;
    if (lex(&p)) {
        find_labelled(&p);
        sctx s = { .names = as_new(V_LIST), .values = as_list(0), .run_slot = -1 };
        s.names->btype = -1;
        as_obj *script = as_new(V_SCRIPT);
        s.script = script;
        as_obj *run = new_handler(handler_event(T("aevt"), T("oapp"), NULL));
        as_node *run_body = node(&p, N_BLOCK);
        scope rsc = { .script = &s, .h = run, .top = true };
        p.sc = &rsc;
        if (script_items(&p, &s, NULL, run, run_body, &rsc)) {
            if (s.run_slot >= 0 && s.values->items[s.run_slot] == run) {
                for (uint32_t i = 0; i + 1 < run_body->nkids; i++)
                    if (run_body->kids[i]->term == TERM_NONE)
                        run_body->kids[i]->term = TERM_STORE;
                run_body->kids[run_body->nkids - 1] = op1(&p, 0x0F, run_body->kids[run_body->nkids - 1]);
                char why[160];
                if (!fold_codegen(run_body, run, why, sizeof why))
                    perr(&p, -2700, "%s", why);
            }
            if (!p.bad) {
                script->a = s.names;
                script->a->kind = V_VECTOR;
                script->b = s.values;
                script->c = as_record();
                script->i = 1;
                /* the script objects written in it are its own */
                for (uint32_t i = 0; i < script->b->n; i++)
                    if (script->b->items[i]->kind == V_SCRIPT)
                        script->b->items[i]->e = script;
                result = script;
            }
        }
    }
    if (p.bad) {
        err->number = p.err ? p.err : -2741;
        snprintf(err->message, sizeof err->message, "%s", p.msg);
        err->start = p.err_start;
        err->end = p.err_end;
        result = NULL;
    }
    for (uint32_t i = 0; i < p.nt; i++)
        bb_host_free(p.t[i].str);
    bb_host_free(p.t);
    as_arena_free(p.a);
    return result;
}

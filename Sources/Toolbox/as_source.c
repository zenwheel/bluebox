/*
 * AppleScript's decompiler, the second half (M14): a script and the trees
 * of its handlers (as_decomp.c) written as AppleScript 1.1 source, which
 * our parser (as_parse.c) reads back to the same bytecode.  Names come
 * from the terminology in force (as_terms.c: AppleScript's own, the
 * scripting additions', a tell block's application's); codes without a
 * name are written in AppleScript's raw form («class xxxx», «event
 * xxxxyyyy»).
 *
 * The bytecode doesn't say how a script was written, so the source is
 * written in one form that compiles to it: every handler explicit (the
 * run handler `on run` too, where its slot is), its locals and the
 * globals it sets declared at its start, ifs and repeats in their block
 * forms, `--` for the statements AppleScript made of nothing (GetResult).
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

typedef struct {
    char *b;
    size_t n, cap;
} sbuf;

static void put(sbuf *s, const char *p, size_t n)
{
    if (s->n + n + 1 > s->cap) {
        s->cap = (s->n + n + 1) * 2;
        s->b = bb_host_realloc(s->b, s->cap);
    }
    memcpy(s->b + s->n, p, n);
    s->n += n;
    s->b[s->n] = 0;
}

static void puts_(sbuf *s, const char *p) { put(s, p, strlen(p)); }

static void putf(sbuf *s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void putf(sbuf *s, const char *fmt, ...)
{
    char tmp[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    puts_(s, tmp);
}

/* The context a handler is written in. */
typedef struct pctx pctx;
struct pctx {
    sbuf *out;
    int indent;
    as_obj *h;           /* the handler: its locals' names */
    as_obj *levels[16];  /* property names by level (1: the script the handler is in) */
    int nlevels;
    const as_terms *terms;
    as_arena *a;
    as_node *returning;  /* a command whose returning parameter set {a, b} to it made */
    bool bad;
    char why[160];
};

static void pfail(pctx *p, const char *why)
{
    if (!p->bad)
        snprintf(p->why, sizeof p->why, "%s", why);
    p->bad = true;
    if (p->out)
        put(p->out, "\xC7!!\xC8", 4);
}

static void nl(pctx *p)
{
    puts_(p->out, "\r");
    for (int i = 0; i < p->indent; i++)
        puts_(p->out, "\t");
}

/* ---------------------------------------------------------------------- */
/* Names */

/* A four-character code as raw forms write it; one with bytes that
 * can't be written as text (a nul, a control character, «, ») as $ and
 * eight hex digits, which the compiler reads back. */
static void code4(char out[10], uint32_t c)
{
    bool plain = true;
    for (int i = 0; i < 4; i++) {
        uint8_t b = (uint8_t)(c >> (24 - 8 * i));
        if (b < 0x20 || b == 0x7F || b == 0xC7 || b == 0xC8 || (i == 0 && b == '$'))
            plain = false;
        out[i] = (char)b;
    }
    out[4] = 0;
    if (!plain)
        snprintf(out, 10, "$%08X", (unsigned)c);
}

static const char *const reserved[] = {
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

static bool ident_char(unsigned char c, bool first)
{
    return isalpha(c) || c == '_' || c >= 0x80 || (!first && isdigit(c));
}

/* A user identifier, in bars when it isn't one AppleScript would read
 * as such. */
static void put_code(pctx *p, uint64_t code, int kinds);

/* A pattern parameter (on f({a, b})): a count and the names, block 4. */
static bool is_pattern(const as_obj *v)
{
    return v && v->kind == V_VECTOR && v->btype == 4 && v->n == 2 && v->items[1] && v->items[1]->kind == V_VECTOR;
}

/* The locals a handler's parameter takes: one, or a pattern's names. */
static uint32_t param_locals(const as_obj *v, int depth)
{
    if (!is_pattern(v) || depth > 16)
        return 1;
    uint32_t n = 0;
    for (uint32_t i = 0; i < v->items[1]->n; i++)
        n += param_locals(v->items[1]->items[i], depth + 1);
    return n;
}

/* Whether a parameter's name (or a pattern's) is the local's. */
static bool names_local(const as_obj *pn, const as_obj *local, int depth)
{
    if (!pn || !local || depth > 16)
        return false;
    if (is_pattern(pn)) {
        for (uint32_t i = 0; i < pn->items[1]->n; i++)
            if (names_local(pn->items[1]->items[i], local, depth + 1))
                return true;
        return false;
    }
    if (pn->kind != local->kind)
        return false;
    if (pn->kind == V_CONST)
        return pn->code == local->code;
    return pn->n == local->n && !strncasecmp((const char *)pn->bytes, (const char *)local->bytes, local->n);
}

static void put_ident(pctx *p, const as_obj *id)
{
    if (is_pattern(id)) {
        puts_(p->out, "{");
        for (uint32_t i = 0; i < id->items[1]->n && !p->bad; i++) {
            if (i)
                puts_(p->out, ", ");
            put_ident(p, id->items[1]->items[i]);
        }
        puts_(p->out, "}");
        return;
    }
    if (id && id->kind == V_CONST && !(id->code >> 32)) {
        /* a parameter named as a term is (on f(name)): the term */
        put_code(p, id->code, TKM(TK_PROP) | TKM(TK_CLASS));
        return;
    }
    if (!id || (id->kind != V_IDENT && id->kind != V_TEXT)) {
        char m[64];
        snprintf(m, sizeof m, "a name that isn't one (%d)", id ? id->kind : -1);
        pfail(p, m);
        return;
    }
    bool plain = id->n > 0;
    for (uint32_t i = 0; i < id->n && plain; i++)
        plain = ident_char(id->bytes[i], i == 0);
    if (plain) {
        char low[64];
        uint32_t n = id->n < 63 ? id->n : 63;
        for (uint32_t i = 0; i < n; i++)
            low[i] = (char)tolower(id->bytes[i]);
        low[n] = 0;
        for (int i = 0; reserved[i]; i++)
            if (!strcmp(reserved[i], low))
                plain = false;
        size_t m;
        if (plain && as_terms_by_name(p->terms, ~0, low, &m, NULL) && m == n)
            plain = false;
    }
    if (!plain)
        puts_(p->out, "|");
    put(p->out, (const char *)id->bytes, id->n);
    if (!plain)
        puts_(p->out, "|");
}

/* A class, property or enumerator by name, else in raw form. */
static void put_code(pctx *p, uint64_t code, int kinds)
{
    if (code >> 32) {
        const as_term *e = as_terms_by_code(p->terms, TKM(TK_ENUM), (uint32_t)code, (uint32_t)(code >> 32));
        if (e) {
            /* a name that reads back as another term (path to desktop
             * inside a tell of the Finder: its desktop) is written raw */
            size_t len;
            const as_term *q = as_terms_by_name(p->terms, TKM(TK_ENUM) | TKM(TK_PROP) | TKM(TK_CLASS) | TKM(TK_PLURAL),
                                                e->name, &len, NULL);
            if (!q || q == e || len != strlen(e->name) || (q->kind == TK_ENUM && q->code == e->code && q->code2 == e->code2)) {
                puts_(p->out, e->shown);
                return;
            }
        }
        char a[10], b[10];
        code4(a, (uint32_t)(code >> 32));
        code4(b, (uint32_t)code);
        putf(p->out, "\xC7" "constant %s%s\xC8", a, b);
        return;
    }
    if (code < 0x10000) { /* an AppleScript 1.0 symbol we don't know */
        putf(p->out, "\xC7" "symbol %u\xC8", (unsigned)code);
        return;
    }
    const as_term *e = as_terms_by_code(p->terms, kinds, (uint32_t)code, 0);
    if (!e && kinds != (TKM(TK_CLASS) | TKM(TK_PROP)))
        e = as_terms_by_code(p->terms, TKM(TK_CLASS) | TKM(TK_PROP), (uint32_t)code, 0);
    if (e && e->kind == TK_CLASS) {
        /* a name another class has first (string: TEXT, and the Type
         * Names suite's international text) reads back as that one */
        size_t len;
        const as_term *q = as_terms_by_name(p->terms, TKM(TK_CLASS) | TKM(TK_PLURAL), e->name, &len, NULL);
        if (q && q->code != (uint32_t)code && len == strlen(e->name))
            e = NULL;
    }
    if (e) {
        puts_(p->out, e->shown);
        return;
    }
    char a[10];
    code4(a, (uint32_t)code);
    putf(p->out, "\xC7" "class %s\xC8", a);
}

/* ---------------------------------------------------------------------- */
/* Literals */

static void put_text(sbuf *s, const uint8_t *t, uint32_t n)
{
    puts_(s, "\"");
    for (uint32_t i = 0; i < n; i++) {
        if (t[i] == '"' || t[i] == '\\')
            puts_(s, "\\");
        put(s, (const char *)t + i, 1);
    }
    puts_(s, "\"");
}

/* A real as AppleScript writes it, read back as the same number. */
static void put_real(sbuf *s, double r)
{
    char b[64];
    for (int prec = 1; prec <= 17; prec++) {
        snprintf(b, sizeof b, "%.*g", prec, r);
        if (strtod(b, NULL) == r)
            break;
    }
    char *e = strchr(b, 'e');
    if (e) {
        /* 1.0E+20 */
        char mant[64], *dot;
        snprintf(mant, sizeof mant, "%.*s", (int)(e - b), b);
        dot = strchr(mant, '.');
        int ex = atoi(e + 1);
        putf(s, "%s%sE%c%d", mant, dot ? "" : ".0", ex < 0 ? '-' : '+', ex < 0 ? -ex : ex);
        return;
    }
    puts_(s, b);
    if (!strchr(b, '.') && strcmp(b, "inf") && strcmp(b, "nan"))
        puts_(s, ".0");
}

static void put_value(pctx *p, as_obj *v, int depth);

/* A class's code as a value: raw when its name would be read as a
 * property (a property has the code, or one has the class's name). */
static bool const_needs_raw(pctx *p, uint32_t code)
{
    const as_term *c = as_terms_by_code(p->terms, TKM(TK_CLASS), code, 0);
    if (!c)
        return as_terms_by_code(p->terms, TKM(TK_PROP), code, 0) != NULL;
    size_t len;
    const as_term *pr = as_terms_by_name(p->terms, TKM(TK_PROP), c->name, &len, NULL);
    return pr && len == strlen(c->name);
}

static void put_date(sbuf *s, double secs)
{
    time_t t = (time_t)(secs - 2082844800.0);
    struct tm tm;
    gmtime_r(&t, &tm);
    static const char *days[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
    static const char *months[] = { "January", "February", "March",     "April",   "May",      "June",
                                    "July",    "August",   "September", "October", "November", "December" };
    putf(s, "date \"%s, %s %d, %d %d:%02d:%02d %s\"", days[tm.tm_wday], months[tm.tm_mon], tm.tm_mday,
         tm.tm_year + 1900, tm.tm_hour % 12 ? tm.tm_hour % 12 : 12, tm.tm_min, tm.tm_sec, tm.tm_hour < 12 ? "AM" : "PM");
}

static void put_value(pctx *p, as_obj *v, int depth)
{
    if (depth > 64 || !v) {
        pfail(p, "a value nested too deeply");
        return;
    }
    char c[10];
    switch (v->kind) {
    case V_INT:
        putf(p->out, "%d", v->i);
        return;
    case V_REAL:
        put_real(p->out, v->r);
        return;
    case V_TEXT:
        put_text(p->out, v->bytes, v->n);
        return;
    case V_BOOL:
        puts_(p->out, v->i ? "true" : "false");
        return;
    case V_MISSING:
        puts_(p->out, "missing value");
        return;
    case V_CONST:
        if (!(v->code >> 32) && const_needs_raw(p, (uint32_t)v->code)) {
            /* a property's code as a value: raw, so it isn't read as the property */
            code4(c, (uint32_t)v->code);
            putf(p->out, "\xC7" "class %s\xC8", c);
            return;
        }
        put_code(p, v->code, TKM(TK_CLASS) | TKM(TK_PROP));
        return;
    case V_IDENT:
        put_ident(p, v);
        return;
    case V_LIST:
        puts_(p->out, "{");
        for (uint32_t i = 0; i < v->n; i++) {
            if (i)
                puts_(p->out, ", ");
            put_value(p, v->items[i], depth + 1);
        }
        puts_(p->out, "}");
        return;
    case V_RECORD:
        puts_(p->out, "{");
        for (uint32_t i = 0; i < v->n; i++) {
            if (i)
                puts_(p->out, ", ");
            if (v->keys[i]->kind == V_CONST)
                put_code(p, v->keys[i]->code, TKM(TK_PROP));
            else
                put_ident(p, v->keys[i]);
            puts_(p->out, ":");
            put_value(p, v->items[i], depth + 1);
        }
        if (!v->n)
            puts_(p->out, ":");
        puts_(p->out, "}");
        return;
    case V_DATE:
        put_date(p->out, v->r);
        return;
    case V_APP:
        if (v->a && v->a->n) {
            puts_(p->out, "application ");
            put_text(p->out, v->a->bytes, v->a->n);
        } else {
            puts_(p->out, "current application");
        }
        return;
    case V_DESC:
        if (v->code == T("alis") || v->code == T("fss ")) {
            as_obj *path = as_file_path(v);
            if (path) {
                puts_(p->out, v->code == T("alis") ? "alias " : "file ");
                put_text(p->out, path->bytes, path->n);
                return;
            }
        }
        code4(c, (uint32_t)v->code);
        putf(p->out, "\xC7" "data %s", c);
        for (uint32_t i = 0; i < v->n; i++)
            putf(p->out, "%02X", v->bytes[i]);
        puts_(p->out, "\xC8");
        return;
    case V_NULL:
        puts_(p->out, "\xC7" "nil\xC8");
        return;
    case V_REF: {
        /* a reference kept as a value (a property set to one) */
        if (v->btype == REF_PROPERTY && v->b && v->b->kind == V_CONST) {
            const as_term *t = as_terms_by_code(p->terms, TKM(TK_PROP), (uint32_t)v->b->code, 0);
            if (t)
                puts_(p->out, t->shown);
            else {
                code4(c, (uint32_t)v->b->code);
                putf(p->out, "\xC7" "property %s\xC8", c);
            }
        } else if ((v->btype == REF_INDEX || v->btype == REF_NAME || v->btype == REF_KEY) && v->b &&
                   v->b->kind == V_CONST) {
            const as_term *t = as_terms_by_code(p->terms, TKM(TK_CLASS), (uint32_t)v->b->code, 0);
            if (t)
                puts_(p->out, t->shown);
            else {
                code4(c, (uint32_t)v->b->code);
                putf(p->out, "\xC7" "class %s\xC8", c);
            }
            puts_(p->out, v->btype == REF_KEY ? " id " : " ");
            if (v->c && (v->c->kind == V_INT || v->c->kind == V_TEXT) && v->btype != REF_KEY)
                put_value(p, v->c, depth + 1);
            else {
                puts_(p->out, "(");
                put_value(p, v->c, depth + 1);
                puts_(p->out, ")");
            }
        } else {
            pfail(p, "a reference we can't write as a value");
            return;
        }
        if (v->a) {
            puts_(p->out, " of ");
            if (v->a->kind == V_REF || v->a->kind == V_APP)
                put_value(p, v->a, depth + 1);
            else {
                puts_(p->out, "(");
                put_value(p, v->a, depth + 1);
                puts_(p->out, ")");
            }
        }
        return;
    }
    default: {
        char m[64];
        snprintf(m, sizeof m, "a literal of kind %d we can't write", v->kind);
        pfail(p, m);
        return;
    }
    }
}

/* ---------------------------------------------------------------------- */
/* Expressions */

enum {
    P_LOW,  /* commands, which take what follows them */
    P_OR, P_AND, P_NOT, P_EQ, P_CMP, P_AS, P_CAT, P_ADD, P_MUL, P_POW, P_NEG, P_OF, P_PRIM,
};

static int expr(pctx *p, as_node *n, int need, int depth);
static void block(pctx *p, as_node *b, int depth);

static bool is_op(const as_node *n, uint8_t op) { return n && n->k == N_OP && n->op == op; }

static bool is_ref(const as_node *n)
{
    return n && ((n->k == N_OP && n->op >= 0x2C && n->op <= 0x37) || n->k == N_FILTER || n->k == N_RANGE ||
                 (n->k == N_SETLIST && n->op));
}

/* Write e (at least as tight as need), in parentheses when looser. */
static void sub(pctx *p, as_node *n, int need, int depth)
{
    size_t at = p->out->n;
    int got = expr(p, n, need, depth + 1);
    if (got < need) {
        /* written looser than wanted: put it in parentheses */
        sbuf *o = p->out;
        put(o, "", 0);
        size_t len = o->n - at;
        char *tmp = bb_host_malloc(len + 1);
        memcpy(tmp, o->b + at, len);
        o->n = at;
        puts_(o, "(");
        put(o, tmp, len);
        puts_(o, ")");
        bb_host_free(tmp);
    }
}

static void local_name(pctx *p, int32_t i)
{
    if (!p->h || i < 0 || (uint32_t)i >= p->h->n || !p->h->items[i]) {
        putf(p->out, "|local %d|", i);
        pfail(p, "a local without a name");
        return;
    }
    put_ident(p, p->h->items[i]);
}

static void property_name(pctx *p, int32_t level, int32_t index)
{
    as_obj *names = level >= 1 && level <= p->nlevels ? p->levels[level - 1] : NULL;
    if (!names || index < 0 || (uint32_t)index >= names->n) {
        pfail(p, "a property we can't name");
        return;
    }
    as_obj *nm = names->items[index];
    if (nm->kind == V_CONST)
        put_code(p, nm->code, TKM(TK_PROP));
    else
        put_ident(p, nm);
}

static bool same_ident(const as_obj *a, const as_obj *b);

/* A property of a script the handler's script is in, written by name:
 * when no script nearer has one of the same name (nor the handler a
 * local), the compiler finds the same one again. */
static void outer_property_name(pctx *p, int32_t level, int32_t index)
{
    as_obj *names = level >= 1 && level <= p->nlevels ? p->levels[level - 1] : NULL;
    as_obj *nm = names && index >= 0 && (uint32_t)index < names->n ? names->items[index] : NULL;
    bool ok = level == 1 || (nm && nm->kind == V_IDENT);
    for (int l = 0; ok && l < level - 1; l++)
        for (uint32_t i = 0; p->levels[l] && i < p->levels[l]->n; i++)
            if (same_ident(p->levels[l]->items[i], nm))
                ok = false;
    for (uint32_t i = 0; ok && level > 1 && p->h && i < p->h->n; i++)
        if (same_ident(p->h->items[i], nm))
            ok = false;
    if (!ok) {
        pfail(p, "a property of an outer script"); /* written by name; levels follow the scripts */
        return;
    }
    property_name(p, level, index);
}

/* A reference's container, after "of" (nothing for `it`). */
static void of_container(pctx *p, as_node *c, int depth)
{
    if (!c || c->k == N_HOLE || is_op(c, 0x2A))
        return;
    puts_(p->out, " of ");
    sub(p, c, P_OF, depth);
}

/* An element's container: a filtered one in parentheses (cell 3 of (row
 * 1 whose cell 1 = x)), or whose would filter the element. */
static void of_container_elem(pctx *p, as_node *c, int depth)
{
    if (c && c->k == N_FILTER) {
        puts_(p->out, " of (");
        sub(p, c, P_LOW, depth);
        puts_(p->out, ")");
        return;
    }
    of_container(p, c, depth);
}

static const char *const comps[] = { "=", "\xAD", ">", "\xB3", "<", "\xB2", "starts with", "ends with", "contains" };

static void ordinal_key(pctx *p, as_node *cls, as_node *key, int depth)
{
    /* first, last, middle, some: their constants as keys */
    if (is_op(key, 0xE0) && key->v && key->v->kind == V_CONST && !(key->v->code >> 32)) {
        uint32_t k = (uint32_t)key->v->code;
        const char *w = k == T("firs") ? "first" : k == T("last") ? "last" : k == T("midd") ? "middle"
                        : k == T("any ") ? "some" : NULL;
        if (w) {
            putf(p->out, "%s ", w);
            sub(p, cls, P_PRIM, depth);
            return;
        }
    }
    sub(p, cls, P_PRIM, depth);
    puts_(p->out, " ");
    if (is_op(key, 0xE0) && key->v && (key->v->kind == V_INT || key->v->kind == V_TEXT))
        put_value(p, key->v, depth);
    else
        sub(p, key, P_PRIM, depth);
}

static void class_name(pctx *p, as_node *cls, int depth)
{
    if (is_op(cls, 0xE0) && cls->v && cls->v->kind == V_CONST && !(cls->v->code >> 32))
        put_code(p, cls->v->code, TKM(TK_CLASS));
    else
        sub(p, cls, P_PRIM, depth);
}

static void property_ref(pctx *p, as_node *prop, int depth)
{
    if (is_op(prop, 0xE0) && prop->v && prop->v->kind == V_CONST && !(prop->v->code >> 32)) {
        const as_term *t = as_terms_by_code(p->terms, TKM(TK_PROP), (uint32_t)prop->v->code, 0);
        if (t) {
            puts_(p->out, t->shown);
        } else if (prop->v->code < 0x10000) {
            putf(p->out, "\xC7" "symbol %u\xC8", (unsigned)prop->v->code);
        } else {
            char c[10];
            code4(c, (uint32_t)prop->v->code);
            putf(p->out, "\xC7" "property %s\xC8", c);
        }
    } else {
        sub(p, prop, P_PRIM, depth);
    }
}

static void test(pctx *p, as_node *t, int depth);

/* A filter's term: comparisons, and/or, not. */
static void test(pctx *p, as_node *t, int depth)
{
    if (t->k == N_COMP && t->nkids == 2) {
        if (t->kids[0]->k == N_HOLE)
            puts_(p->out, "it");
        else
            sub(p, t->kids[0], P_ADD, depth);
        if (t->op == 0x44)
            puts_(p->out, " is in ");
        else
            putf(p->out, " %s ", comps[t->op - 0x38]);
        sub(p, t->kids[1], P_ADD, depth);
    } else if (is_op(t, 0x41) || is_op(t, 0x42)) {
        bool paren = depth > 0;
        (void)paren;
        puts_(p->out, "(");
        test(p, t->kids[0], depth + 1);
        puts_(p->out, t->op == 0x41 ? ") and (" : ") or (");
        test(p, t->kids[1], depth + 1);
        puts_(p->out, ")");
    } else if (is_op(t, 0x43)) {
        puts_(p->out, "not (");
        test(p, t->kids[0], depth + 1);
        puts_(p->out, ")");
    } else {
        pfail(p, "a filter's test we can't write");
    }
}

/* A range's boundary: a value, or an element of the container. */
static bool boundary_is_ref(as_node *b)
{
    if (!b || !b->nkids || b->k != N_OP || b->op < 0x2C || b->op > 0x37)
        return false;
    /* an element of the range's container, not a value such as `length of x` */
    for (int i = 0; b && i < 64; i++) {
        if (b->k == N_HOLE)
            return true;
        if (!b->nkids || !((b->k == N_OP && b->op >= 0x2C && b->op <= 0x37) || b->k == N_FILTER || b->k == N_RANGE))
            return false;
        b = b->kids[0];
    }
    return false;
}

static void boundary(pctx *p, as_node *b, int depth)
{
    if (is_op(b, 0x35) && b->kids[0]->k == N_HOLE)
        puts_(p->out, "beginning");
    else if (is_op(b, 0x36) && b->kids[0]->k == N_HOLE)
        puts_(p->out, "end");
    else if (boundary_is_ref(b) || (is_op(b, 0xE0) && b->v && (b->v->kind == V_INT || b->v->kind == V_TEXT)) ||
             (b->k == N_OP && b->op >= 0x69 && b->op <= 0x6D))
        sub(p, b, boundary_is_ref(b) ? P_OF : P_PRIM, depth);
    else {
        /* a value: in parentheses, or `to x of t` would read as x's */
        puts_(p->out, "(");
        sub(p, b, P_LOW, depth);
        puts_(p->out, ")");
    }
}

static void send_params(pctx *p, as_node *n, uint32_t first, const as_term *ev, int depth)
{
    for (uint32_t i = first; i + 1 < n->nkids; i += 2) {
        as_node *k = n->kids[i], *v = n->kids[i + 1];
        if (n == p->returning && i == 1)
            continue; /* the compiler's own, from set {a, b} to */
        puts_(p->out, " ");
        if (is_op(k, 0xE0) && k->v && k->v->kind == V_CONST) {
            const as_term *pt = ev ? as_terms_param(p->terms, ev->code, ev->code2, (uint32_t)k->v->code) : NULL;
            if (!pt && !ev && n->v->kind == V_IDENT)
                pt = as_terms_param(p->terms, T("ascr"), T("psbr"), (uint32_t)k->v->code);
            if (pt) {
                puts_(p->out, pt->shown);
            } else {
                char c[10];
                code4(c, (uint32_t)k->v->code);
                if (i == 1 && is_op(n->kids[0], 0x2A) && ev && ev->ev[3] != T("null")) {
                    /* first, after a command that takes a direct parameter
                     * it hasn't: «class NCOP» 1 would read as that */
                    putf(p->out, "given \xC7" "class %s\xC8:", c);
                    sub(p, v, P_CAT, depth);
                    continue;
                }
                putf(p->out, "\xC7" "class %s\xC8", c);
            }
            puts_(p->out, " ");
        } else if (is_op(k, 0xE0) && k->v && k->v->kind == V_IDENT) {
            puts_(p->out, "given ");
            put_ident(p, k->v);
            puts_(p->out, ":");
        } else {
            pfail(p, "a parameter without its name");
            return;
        }
        sub(p, v, P_CAT, depth);
    }
}

/* A command to an event: its name, its direct parameter, the rest. */
static void command(pctx *p, as_node *n, int depth)
{
    as_obj *ev = n->v;
    const as_term *t = as_terms_by_code(p->terms, TKM(TK_EVENT), ev->ev[0], ev->ev[1]);
    if (t) {
        puts_(p->out, t->shown);
    } else {
        char a[10], b[10];
        code4(a, ev->ev[0]);
        code4(b, ev->ev[1]);
        putf(p->out, "\xC7" "event %s%s\xC8", a, b);
    }
    as_node *direct = n->kids[0];
    if (!is_op(direct, 0x2A)) {
        puts_(p->out, " ");
        size_t at = p->out->n;
        sub(p, direct, P_CAT, depth);
        /* «class x» 1 of y after an event taking no direct parameter
         * would read as a parameter's label and its value */
        bool bare = is_op(direct, 0xE0);
        /* a raw class alone before a raw label (make «class alis» «class
         * to » x) would read as a label and an element */
        bool raw_label = n->nkids > 2 && is_op(n->kids[1], 0xE0) && n->kids[1]->v && n->kids[1]->v->kind == V_CONST &&
                         !(t ? as_terms_param(p->terms, t->code, t->code2, (uint32_t)n->kids[1]->v->code) : NULL);
        if (((!bare && (!t || t->ev[3] == T("null"))) || (bare && raw_label)) && p->out->n - at > 7 &&
            !memcmp(p->out->b + at, "\xC7" "class ", 7)) {
            size_t len = p->out->n - at;
            char *tmp = bb_host_malloc(len);
            memcpy(tmp, p->out->b + at, len);
            p->out->n = at;
            puts_(p->out, "(");
            put(p->out, tmp, len);
            puts_(p->out, ")");
            bb_host_free(tmp);
        }
    }
    send_params(p, n, 1, t, depth);
}

static bool is_spec(const as_node *n)
{
    return n && ((n->k == N_OP && n->op >= 0x2C && n->op <= 0x37) || n->k == N_FILTER || n->k == N_RANGE);
}

static int expr(pctx *p, as_node *n, int need, int depth)
{
    if (p->bad)
        return P_PRIM;
    if (depth > 300) {
        pfail(p, "an expression nested too deeply");
        return P_PRIM;
    }
    sbuf *o = p->out;
    switch (n->k) {
    case N_HOLE:
        if (n->v)
            puts_(o, "it");
        return P_PRIM;
    case N_FILTER:
        if (n->kids[0]->k == N_OP && n->kids[0]->op == 0x2C && n->kids[0]->nkids == 2 && is_spec(n->kids[0]->kids[0])) {
            /* the whole of name of every x filtered, not the x's */
            puts_(o, "(");
            sub(p, n->kids[0], P_LOW, depth);
            puts_(o, ")");
        } else {
            sub(p, n->kids[0], P_OF, depth);
        }
        puts_(o, " whose ");
        test(p, n->kids[1], 0);
        return P_OF;
    case N_RANGE: {
        as_node *b1 = n->kids[2], *b2 = n->kids[3];
        bool refs = boundary_is_ref(b1) || boundary_is_ref(b2);
        if (refs) {
            class_name(p, n->kids[1], depth);
            puts_(o, " from ");
            boundary(p, b1, depth);
            puts_(o, " to ");
            boundary(p, b2, depth);
        } else {
            class_name(p, n->kids[1], depth);
            puts_(o, " ");
            sub(p, b1, P_PRIM, depth);
            puts_(o, " thru ");
            sub(p, b2, P_PRIM, depth);
        }
        of_container_elem(p, n->kids[0], depth);
        return P_OF;
    }
    case N_SETLIST:
        if (n->op) { /* {a, b} of x */
            puts_(o, n->op == 0x0D ? "[" : "{");
            for (uint32_t i = 1; i < n->nkids; i++) {
                if (i > 1)
                    puts_(o, ", ");
                sub(p, n->kids[i], P_OF, depth);
            }
            puts_(o, n->op == 0x0D ? "]" : "}");
            puts_(o, " of ");
            sub(p, n->kids[0], P_OF, depth);
            return P_OF;
        }
        pfail(p, "set {...} where a value was wanted");
        return P_PRIM;
    case N_OP:
        break;
    default:
        pfail(p, "a statement where a value was wanted");
        return P_PRIM;
    }
    uint8_t op = n->op;
    as_node **k = n->kids;
    switch (op) {
    case 0xE0: {
        /* a literal reference to an application's object (a recorded
         * event's): in parentheses, which the compiler makes a literal */
        as_obj *root = n->v;
        for (int i = 0; root && root->kind == V_REF && i < 64; i++)
            root = root->a;
        if (n->v->kind == V_REF && root && root->kind == V_APP) {
            puts_(o, "(");
            put_value(p, n->v, depth);
            puts_(o, ")");
            return P_PRIM;
        }
        put_value(p, n->v, depth);
        return n->v->kind == V_INT && n->v->i < 0 ? P_NEG : P_PRIM;
    }
    case 0xA0:
        local_name(p, n->n1);
        return P_PRIM;
    case 0xC0:
        if (n->v->kind == V_CONST)
            put_code(p, n->v->code, TKM(TK_PROP));
        else
            put_ident(p, n->v);
        return P_PRIM;
    case 0x62:
        outer_property_name(p, n->n1, n->n2);
        return P_PRIM;
    case 0x29:
        puts_(o, "me");
        return P_PRIM;
    case 0x2A:
        puts_(o, "it");
        return P_PRIM;
    case 0x50:
        puts_(o, "result");
        return P_PRIM;
    case 0x64:
        puts_(o, "parent");
        return P_PRIM;
    case 0x65:
        puts_(o, "true");
        return P_PRIM;
    case 0x66:
        puts_(o, "false");
        return P_PRIM;
    case 0x67:
        puts_(o, "{}");
        return P_PRIM;
    case 0x68:
        puts_(o, "\xC7" "undefined\xC8");
        return P_PRIM;
    case 0x69: case 0x6A: case 0x6B: case 0x6C: case 0x6D:
        putf(o, "%d", op - 0x6A);
        return op == 0x69 ? P_NEG : P_PRIM;
    case 0x00: case 0x01: case 0x02: case 0x03: case 0x04: case 0x05: case 0x06: case 0x07: case 0x08: {
        int lv = op <= 0x01 ? P_EQ : P_CMP;
        sub(p, k[0], lv + 1, depth);
        putf(o, " %s ", comps[op]);
        sub(p, k[1], lv + 1, depth);
        return lv;
    }
    case 0x09:
    case 0x0A: {
        int lv = op == 0x09 ? P_AND : P_OR;
        sub(p, k[0], lv, depth);
        puts_(o, op == 0x09 ? " and " : " or ");
        sub(p, k[1], lv + 1, depth);
        return lv;
    }
    case 0x0B:
        puts_(o, "not ");
        sub(p, k[0], P_NOT, depth);
        return P_NOT;
    case 0x1E: case 0x1F: case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: {
        static const char *const ops[] = { "+", "-", "*", "/", "div", "mod", "^", "&" };
        static const int lvs[] = { P_ADD, P_ADD, P_MUL, P_MUL, P_MUL, P_MUL, P_POW, P_CAT };
        int lv = lvs[op - 0x1E];
        if (op == 0x24) { /* right associative */
            sub(p, k[0], lv + 1, depth);
            puts_(o, " ^ ");
            sub(p, k[1], lv, depth);
        } else {
            sub(p, k[0], lv, depth);
            putf(o, " %s ", ops[op - 0x1E]);
            sub(p, k[1], lv + 1, depth);
        }
        return lv;
    }
    case 0x26:
        sub(p, k[0], P_AS, depth);
        puts_(o, " as ");
        if (is_op(k[1], 0xE0) && k[1]->v->kind == V_CONST && !(k[1]->v->code >> 32))
            put_code(p, k[1]->v->code, TKM(TK_CLASS));
        else
            sub(p, k[1], P_AS + 1, depth);
        return P_AS;
    case 0x27:
        puts_(o, "-");
        sub(p, k[0], P_NEG, depth);
        return P_NEG;
    case 0x11:
        puts_(o, "a reference to ");
        sub(p, k[0], P_OF, depth);
        return P_LOW;
    case 0x45:
        puts_(o, "get ");
        sub(p, k[0], P_CAT, depth);
        return P_LOW;
    case 0x0D:
    case 0x76:
        puts_(o, op == 0x0D ? "[" : "{");
        for (uint32_t i = 0; i < n->nkids; i++) {
            if (i)
                puts_(o, ", ");
            sub(p, k[i], P_LOW, depth);
        }
        puts_(o, op == 0x0D ? "]" : "}");
        return P_PRIM;
    case 0x0E:
        puts_(o, "{");
        for (uint32_t i = 0; i + 1 < n->nkids; i += 2) {
            if (i)
                puts_(o, ", ");
            as_node *key = k[i];
            if (is_op(key, 0xE0) && key->v->kind == V_CONST)
                put_code(p, key->v->code, TKM(TK_PROP));
            else if (is_op(key, 0xE0) && key->v->kind == V_IDENT)
                put_ident(p, key->v);
            else
                pfail(p, "a record's label we can't write");
            puts_(o, ":");
            sub(p, k[i + 1], P_LOW, depth);
        }
        puts_(o, "}");
        return P_PRIM;
    case 0x2C: /* a property */
        if (is_op(k[0], 0x29)) {
            puts_(o, "my ");
            property_ref(p, k[1], depth);
            return P_OF;
        }
        property_ref(p, k[1], depth);
        of_container(p, k[0], depth);
        return P_OF;
    case 0x2D: case 0x2E: case 0x37:
        puts_(o, op == 0x2D ? "every " : op == 0x2E ? "some " : "middle ");
        class_name(p, k[1], depth);
        of_container_elem(p, k[0], depth);
        return P_OF;
    case 0x2F:
        ordinal_key(p, k[1], k[2], depth);
        of_container_elem(p, k[0], depth);
        return P_OF;
    case 0x30: {
        uint32_t form = is_op(k[3], 0xE0) && k[3]->v->kind == V_CONST ? (uint32_t)k[3]->v->code : 0;
        class_name(p, k[1], depth);
        puts_(o, form == T("name") ? " named " : form == T("indx") ? " index " : " id ");
        sub(p, k[2], P_PRIM, depth);
        of_container_elem(p, k[0], depth);
        return P_OF;
    }
    case 0x33:
    case 0x34:
        if (is_op(k[1], 0xE0) && k[1]->v->kind == V_CONST && k[1]->v->code == T("insl")) {
            puts_(o, op == 0x33 ? "before " : "after ");
        } else {
            class_name(p, k[1], depth);
            puts_(o, op == 0x33 ? " before " : " after ");
        }
        sub(p, k[0], P_OF, depth);
        return P_OF;
    case 0x35:
    case 0x36:
        puts_(o, op == 0x35 ? "beginning" : "end");
        if (k[0]->k != N_HOLE) {
            puts_(o, " of ");
            sub(p, k[0], P_OF, depth);
        }
        return P_OF;
    case 0x0C:
        if (n->v->kind == V_EVENT) {
            command(p, n, depth);
        } else {
            /* a handler called with labelled parameters */
            put_ident(p, n->v);
            if (!is_op(k[0], 0x2A)) {
                puts_(o, " of ");
                sub(p, k[0], P_CAT, depth);
            }
            send_params(p, n, 1, NULL, depth);
            if (n->nkids == 1 && is_op(k[0], 0x2A))
                puts_(o, " given");
        }
        return P_LOW;
    case 0x2B: { /* a handler called with positional parameters */
        bool mine = is_op(k[0], 0x29), its = is_op(k[0], 0x2A);
        if (mine)
            puts_(o, "my ");
        put_ident(p, n->v);
        puts_(o, "(");
        for (uint32_t i = 1; i < n->nkids; i++) {
            if (i > 1)
                puts_(o, ", ");
            sub(p, k[i], P_LOW, depth);
        }
        puts_(o, ")");
        if (!mine && !its) {
            puts_(o, " of ");
            sub(p, k[0], P_OF, depth);
            return P_OF;
        }
        return P_PRIM;
    }
    case 0x10: /* continue: the parent and the direct parameter last */
        puts_(o, "continue ");
        if (n->v->kind == V_EVENT) {
            /* continue open fileList: me first, the direct parameter last */
            as_node tmp = *n, *was = k[0];
            tmp.nkids = n->nkids - 2;
            if (is_op(k[0], 0x29) && !is_op(k[n->nkids - 1], 0x2A))
                k[0] = k[n->nkids - 1];
            command(p, &tmp, depth);
            k[0] = was;
        } else {
            put_ident(p, n->v);
            if (!is_op(k[0], 0x2A)) {
                puts_(o, " of ");
                sub(p, k[0], P_CAT, depth);
            }
            as_node tmp = *n;
            tmp.nkids = n->nkids - 2;
            send_params(p, &tmp, 1, NULL, depth);
        }
        return P_LOW;
    case 0x4A:
        puts_(o, "continue ");
        put_ident(p, n->v);
        puts_(o, "(");
        for (uint32_t i = 1; i + 2 < n->nkids; i++) {
            if (i > 1)
                puts_(o, ", ");
            sub(p, k[i], P_LOW, depth);
        }
        puts_(o, ")");
        return P_PRIM;
    }
    char m[64];
    snprintf(m, sizeof m, "an expression of instruction %02X", op);
    pfail(p, m);
    return P_PRIM;
}

/* ---------------------------------------------------------------------- */
/* Statements */

static bool is_get_of(const as_node *n) { return is_op(n, 0x45) && n->nkids == 1; }

static void set_target(pctx *p, as_node *n, int depth)
{
    if (n->op == 0xB0)
        local_name(p, n->n1);
    else if (n->op == 0xD0) {
        if (n->v->kind == V_CONST)
            put_code(p, n->v->code, TKM(TK_PROP));
        else
            put_ident(p, n->v);
    } else if (n->op == 0x63) {
        outer_property_name(p, n->n1, n->n2);
    }
}

static bool is_store(const as_node *n)
{
    return n && n->k == N_OP && (n->op == 0xB0 || n->op == 0xD0 || n->op == 0x63) && n->nkids == 1;
}

/* set {a, b} to a command: AppleScript's compiler gives the command a
 * returning parameter («class Krtn») listing the variables' names, after
 * its direct parameter; the command, when it has it so (its list, linked
 * for set [a, b] to). */
static as_node *returning_of(pctx *p, as_node *s)
{
    as_node *v = s->kids[0];
    if (is_get_of(v))
        v = v->kids[0];
    if (!is_op(v, 0x0C) || v->nkids < 3)
        return NULL;
    as_node *k = v->kids[1], *l = v->kids[2];
    if (!is_op(k, 0xE0) || !k->v || k->v->kind != V_CONST || k->v->code != T("Krtn") ||
        !(is_op(l, 0x76) || is_op(l, 0x0D)) || l->nkids != s->nkids - 1)
        return NULL;
    for (uint32_t i = 0; i < l->nkids; i++) {
        as_node *it = l->kids[i], *t = s->kids[i + 1];
        if (!is_op(it, 0xE0) || !it->v || it->v->kind != V_IDENT || !is_store(t))
            return NULL;
        /* the same name as the variable set */
        sbuf a = { 0 }, b = { 0 };
        sbuf *was = p->out;
        bool bad = p->bad;
        p->out = &a;
        put_ident(p, it->v);
        p->out = &b;
        set_target(p, t, 0);
        p->out = was;
        bool same = !p->bad && a.n == b.n && a.n && !strncasecmp(a.b, b.b, a.n);
        p->bad = bad; /* (a name it can't write is written, and fails, later) */
        bb_host_free(a.b);
        bb_host_free(b.b);
        if (!same)
            return NULL;
    }
    return v;
}

/* set {a, {b, c}, item 1 of x} to ...: the variables, lists of them and
 * references an item each is set into. */
static void set_pattern(pctx *p, as_node *s, bool linked, int depth)
{
    puts_(p->out, linked ? "[" : "{");
    for (uint32_t i = 1; i < s->nkids && !p->bad; i++) {
        as_node *t = s->kids[i];
        if (i > 1)
            puts_(p->out, ", ");
        if (is_store(t))
            set_target(p, t, depth);
        else if (is_op(t, 0x46) && t->nkids == 2)
            sub(p, t->kids[1], P_OF, depth); /* an item set into a reference */
        else if (t->k == N_SETLIST && !t->op && t->nkids > 1 && is_get_of(t->kids[0]) && is_op(t->kids[0]->kids[0], 0x2F))
            set_pattern(p, t, false, depth + 1); /* an item that is a list itself */
        else {
            char m[64];
            snprintf(m, sizeof m, "set {...} to something we can't write (%d/%02X)", t->k, t->op);
            pfail(p, m);
        }
    }
    puts_(p->out, linked ? "]" : "}");
}

/* An expression as a statement, the implicit get of a reference left out. */
static void statement_expr(pctx *p, as_node *n, int depth)
{
    if (is_get_of(n) && is_ref(n->kids[0]))
        n = n->kids[0];
    expr(p, n, P_LOW, depth);
}

static void handler_def(pctx *p, as_obj *h, int depth);
static void script_object(pctx *p, as_obj *name, as_obj *init, int depth);

static void statement(pctx *p, as_node *s, int depth)
{
    sbuf *o = p->out;
    if (p->bad)
        return;
    switch (s->k) {
    case N_IF: {
        puts_(o, "if ");
        expr(p, is_get_of(s->kids[0]) && is_ref(s->kids[0]->kids[0]) ? s->kids[0]->kids[0] : s->kids[0], P_LOW,
             depth);
        puts_(o, " then");
        p->indent++;
        block(p, s->kids[1], depth);
        p->indent--;
        as_node *e = s->kids[2];
        bool empty_else = e && e->nkids == 1 && is_op(e->kids[0], 0x68) && e->kids[0]->term == TERM_NONE;
        if (e && !empty_else) {
            nl(p);
            puts_(o, "else");
            p->indent++;
            block(p, e, depth);
            p->indent--;
        } else if (!e) {
            pfail(p, "an if without its else");
        }
        nl(p);
        puts_(o, "end if");
        return;
    }
    case N_REPEAT: {
        as_node *body = s->kids[s->nkids - 1];
        switch (s->op) {
        case 0:
            puts_(o, "repeat");
            break;
        case 0x18:
            puts_(o, "repeat ");
            expr(p, is_get_of(s->kids[0]) && is_ref(s->kids[0]->kids[0]) ? s->kids[0]->kids[0] : s->kids[0], P_CAT,
                 depth);
            puts_(o, " times");
            if (!is_op(s->kids[1], 0x6B))
                pfail(p, "a repeat ... times that doesn't count from 1");
            break;
        case 0x19:
        case 0x1A:
            puts_(o, s->op == 0x19 ? "repeat while " : "repeat until ");
            expr(p, is_get_of(s->kids[0]) && is_ref(s->kids[0]->kids[0]) ? s->kids[0]->kids[0] : s->kids[0], P_LOW,
                 depth);
            break;
        case 0x1B:
            puts_(o, "repeat with ");
            local_name(p, s->n1);
            puts_(o, " in ");
            sub(p, s->kids[0], P_CAT, depth);
            break;
        case 0x1C:
            puts_(o, "repeat with ");
            local_name(p, s->n1);
            puts_(o, " from ");
            for (int i = 0; i < 3; i++) {
                as_node *b = s->kids[i];
                if (i == 2 && is_op(b, 0x6B))
                    break;
                if (i)
                    puts_(o, i == 1 ? " to " : " by ");
                sub(p, is_get_of(b) && is_ref(b->kids[0]) ? b->kids[0] : b, P_CAT, depth);
            }
            break;
        }
        p->indent++;
        block(p, body, depth);
        p->indent--;
        nl(p);
        puts_(o, "end repeat");
        return;
    }
    case N_TRY: {
        puts_(o, "try");
        p->indent++;
        block(p, s->kids[0], depth);
        p->indent--;
        as_obj *msg = s->v, *rec = s->w;
        as_node *h = s->kids[1];
        bool vars = (msg && msg->kind != V_NULL) || (rec && rec->kind == V_RECORD && rec->n);
        bool empty = h->nkids == 1 && is_op(h->kids[0], 0x68) && h->kids[0]->term == TERM_NONE;
        if (vars || !empty) {
            nl(p);
            puts_(o, "on error");
            if (msg && msg->kind == V_IDENT) {
                puts_(o, " ");
                put_ident(p, msg);
            } else if (msg && msg->kind != V_NULL) {
                /* a variable named by a term (on error «class RAms»), or
                 * a value: kept as the compiler had it */
                puts_(o, " ");
                put_value(p, msg, depth);
            }
            for (uint32_t i = 0; rec && rec->kind == V_RECORD && i < rec->n; i++) {
                uint32_t key = rec->keys[i]->kind == V_CONST ? (uint32_t)rec->keys[i]->code : 0;
                puts_(o, key == T("errn") ? " number " : key == T("erob") ? " from " : key == T("ptlr") ? " partial result "
                         : " to ");
                if (rec->items[i]->kind == V_IDENT)
                    put_ident(p, rec->items[i]);
                else
                    put_value(p, rec->items[i], depth);
            }
            p->indent++;
            block(p, h, depth);
            p->indent--;
        }
        nl(p);
        puts_(o, "end try");
        return;
    }
    case N_TELL: {
        puts_(o, "tell ");
        sub(p, s->kids[0], P_OF, depth);
        const as_terms *was = p->terms;
        as_node *t = s->kids[0];
        if (is_op(t, 0xE0) && t->v->kind == V_APP)
            p->terms = as_terms_for_app(t->v);
        p->indent++;
        block(p, s->kids[1], depth);
        p->indent--;
        p->terms = was;
        nl(p);
        puts_(o, "end tell");
        return;
    }
    case N_CONSIDER: {
        as_node *cons = s->kids[0], *ign = s->kids[1];
        bool has_cons = !is_op(cons, 0x67);
        for (int pass = 0; pass < 2; pass++) {
            as_node *l = (pass == 0) == has_cons ? cons : ign;
            if (is_op(l, 0x67))
                continue;
            puts_(o, pass == 0 ? (has_cons ? "considering " : "ignoring ") : (has_cons ? " but ignoring " : " but considering "));
            if (!is_op(l, 0xE0) || l->v->kind != V_LIST) {
                char m[64];
                snprintf(m, sizeof m, "considering attributes we can't write (%d/%02X %d)", l->k, l->op,
                         l->v ? l->v->kind : -1);
                pfail(p, m);
                return;
            }
            for (uint32_t i = 0; i < l->v->n; i++) {
                if (i)
                    puts_(o, ", ");
                put_value(p, l->v->items[i], depth);
            }
        }
        if (!has_cons && is_op(ign, 0x67))
            puts_(o, "ignoring");
        p->indent++;
        block(p, s->kids[2], depth);
        p->indent--;
        nl(p);
        puts_(o, has_cons ? "end considering" : "end ignoring");
        return;
    }
    case N_TIMEOUT:
        puts_(o, "with timeout of ");
        sub(p, s->kids[0], P_CAT, depth);
        puts_(o, " seconds");
        p->indent++;
        block(p, s->kids[1], depth);
        p->indent--;
        nl(p);
        puts_(o, "end timeout");
        return;
    case N_TRANSACTION:
        puts_(o, "with transaction");
        p->indent++;
        block(p, s->kids[0], depth);
        p->indent--;
        nl(p);
        puts_(o, "end transaction");
        return;
    case N_SETLIST:
        if (!s->op) {
            /* copy x to {a, b}: each item copied */
            bool copy = s->nkids > 1 && is_store(s->kids[1]) && is_op(s->kids[1]->kids[0], 0x51);
            if (copy) {
                puts_(o, "copy ");
                as_node *v = s->kids[0];
                sub(p, is_get_of(v) ? v->kids[0] : v, P_LOW + 1, depth);
                puts_(o, " to {");
                for (uint32_t i = 1; i < s->nkids; i++) {
                    if (i > 1)
                        puts_(o, ", ");
                    if (is_store(s->kids[i]))
                        set_target(p, s->kids[i], depth);
                    else
                        pfail(p, "copy x to {...} with something we can't write");
                }
                puts_(o, "}");
                return;
            }
            puts_(o, "set ");
            as_node *was = p->returning, *cmd = returning_of(p, s);
            set_pattern(p, s, cmd && is_op(cmd->kids[2], 0x0D), depth);
            puts_(o, " to ");
            as_node *v = s->kids[0];
            p->returning = cmd;
            sub(p, is_get_of(v) ? v->kids[0] : v, P_LOW, depth);
            p->returning = was;
            return;
        }
        statement_expr(p, s, depth);
        return;
    case N_OP:
        break;
    default:
        statement_expr(p, s, depth);
        return;
    }
    as_node **k = s->kids;
    switch (s->op) {
    case 0xB0: case 0xD0: case 0x63:
        if (is_op(k[0], 0x51) && is_get_of(k[0]->kids[0])) {
            puts_(o, "copy ");
            sub(p, k[0]->kids[0]->kids[0], P_LOW + 1, depth); /* a command in parentheses: its `to` isn't copy's */
            puts_(o, " to ");
            set_target(p, s, depth);
        } else if (is_get_of(k[0])) {
            puts_(o, "set ");
            set_target(p, s, depth);
            puts_(o, " to ");
            sub(p, k[0]->kids[0], P_LOW, depth);
        } else if (k[0]->k == N_OP && k[0]->op == 0x53) {
            /* a script object, defined in the handler */
            as_node *d = k[0]->kids[2];
            if (!is_op(d, 0x4B) || !d->v || d->v->kind != V_HANDLER) {
                pfail(p, "a script object we can't write");
                return;
            }
            script_object(p, is_op(k[0]->kids[0], 0xE0) ? k[0]->kids[0]->v : NULL, d->v, depth);
        } else {
            pfail(p, "a store of a value never got");
        }
        return;
    case 0x46:
    case 0x47:
        puts_(o, s->op == 0x46 ? "set " : "copy ");
        if (s->op == 0x46) {
            sub(p, k[1], P_OF, depth);
            puts_(o, " to ");
            sub(p, k[0], P_LOW, depth);
        } else {
            sub(p, k[0], P_LOW + 1, depth);
            puts_(o, " to ");
            sub(p, k[1], P_OF, depth);
        }
        return;
    case 0x0F:
        if (is_op(k[0], 0x68)) {
            puts_(o, "return");
        } else {
            puts_(o, "return ");
            statement_expr(p, k[0], depth);
        }
        return;
    case 0x16:
        puts_(o, "exit repeat");
        return;
    case 0x50:
        puts_(o, "--");
        return;
    case 0x15: { /* error: me, its parameters, the message */
        puts_(o, "error");
        as_node *msg = k[s->nkids - 1];
        if (!is_op(msg, 0x68)) {
            puts_(o, " ");
            sub(p, msg, P_CAT, depth);
        }
        for (uint32_t i = 1; i + 2 < s->nkids; i += 2) {
            as_node *key = k[i];
            uint32_t c = is_op(key, 0xE0) && key->v->kind == V_CONST ? (uint32_t)key->v->code : 0;
            const char *kw = c == T("errn") ? " number " : c == T("erob") ? " from " : c == T("ptlr") ? " partial result "
                             : c == T("errt") ? " to " : NULL;
            if (!kw) {
                pfail(p, "an error's parameter we can't write");
                return;
            }
            puts_(o, kw);
            sub(p, k[i + 1], P_CAT, depth);
        }
        if (!is_op(k[0], 0x29))
            pfail(p, "an error not raised by the script");
        return;
    }
    case 0x4C: { /* a script object's handler */
        if (!s->v || s->v->kind != V_HANDLER) {
            pfail(p, "a script object's handler we can't write");
            return;
        }
        handler_def(p, s->v, depth);
        return;
    }
    case 0x4E: /* property parent : x */
        puts_(o, "property ");
        put_code(p, s->v->kind == V_CONST ? s->v->code : 0, TKM(TK_PROP));
        puts_(o, " : ");
        sub(p, is_get_of(k[0]) ? k[0]->kids[0] : k[0], P_LOW, depth);
        return;
    }
    statement_expr(p, s, depth);
}

/* A block's statements, each on its line; nothing for an empty one. */
/* A block's statements, each on a line of its own (the first after a
 * line end too when nl_first). */
static void statements(pctx *p, as_node **kids, uint32_t n, bool nl_first, int depth)
{
    for (uint32_t i = 0; i < n && !p->bad; i++) {
        if (i || nl_first)
            nl(p);
        if (is_op(kids[i], 0x29) && kids[i]->term == TERM_POP && i + 1 < n) {
            /* my command: `me` got and dropped before it */
            puts_(p->out, "my ");
            i++;
        } else if (is_op(kids[i], 0xE0) && kids[i]->term == TERM_POP && kids[i]->v && kids[i]->v->kind == V_APP) {
            /* using terms from: the application got and dropped, all its
             * code has of it; the rest of the block in its terms */
            puts_(p->out, "using terms from ");
            put_value(p, kids[i]->v, depth);
            const as_terms *was = p->terms;
            p->terms = as_terms_for_app(kids[i]->v);
            p->indent++;
            statements(p, kids + i + 1, n - i - 1, true, depth + 1);
            p->indent--;
            p->terms = was;
            nl(p);
            puts_(p->out, "end using terms from");
            return;
        }
        statement(p, kids[i], depth + 1);
    }
}

static void block(pctx *p, as_node *b, int depth)
{
    if (!b) {
        pfail(p, "a missing block");
        return;
    }
    if (b->nkids == 1 && is_op(b->kids[0], 0x68) && b->kids[0]->term != TERM_STORE)
        return; /* nothing: AppleScript's value of an empty block */
    statements(p, b->kids, b->nkids, true, depth);
}

/* ---------------------------------------------------------------------- */
/* Handlers and scripts */

static bool event_named(const as_obj *n, const char *cls, const char *id)
{
    return n && n->kind == V_EVENT && n->ev[0] == T(cls) && n->ev[1] == T(id);
}

static void handler_name(pctx *p, as_obj *name)
{
    if (name->kind == V_IDENT) {
        put_ident(p, name);
        return;
    }
    if (name->kind == V_CONST) { /* an AppleScript 1.0 symbol we don't know */
        putf(p->out, "\xC7" "symbol %u\xC8", (unsigned)name->code);
        return;
    }
    const as_term *t = as_terms_by_code(p->terms, TKM(TK_EVENT), name->ev[0], name->ev[1]);
    if (t)
        puts_(p->out, t->shown);
    else {
        char a[10], b[10];
        code4(a, name->ev[0]);
        code4(b, name->ev[1]);
        putf(p->out, "\xC7" "event %s%s\xC8", a, b);
    }
}

static bool same_ident(const as_obj *a, const as_obj *b)
{
    return a && b && a->kind == V_IDENT && b->kind == V_IDENT && a->n == b->n &&
           !strncasecmp((const char *)a->bytes, (const char *)b->bytes, a->n);
}

/* Whether a name is a property of a script the handler is in. */
static bool property_named(pctx *p, const as_obj *name)
{
    for (int l = 0; l < p->nlevels; l++)
        for (uint32_t i = 0; p->levels[l] && i < p->levels[l]->n; i++)
            if (same_ident(p->levels[l]->items[i], name))
                return true;
    return false;
}

/* Globals a handler sets (its PopGlobal names), and those it gets that a
 * property has the name of, declared so the parser makes them globals
 * again. */
static void collect_globals(pctx *p, as_node *n, as_obj **out, uint32_t *nout, uint32_t cap, bool props_only, int depth)
{
    if (!n || depth > 300 || n->k == N_HOLE)
        return;
    if (n->k == N_OP && ((n->op == 0xD0 && !props_only) || ((n->op == 0xC0 || n->op == 0xD0) && property_named(p, n->v))) &&
        n->v && n->v->kind == V_IDENT) {
        for (uint32_t i = 0; i < *nout; i++)
            if (out[i]->n == n->v->n && !strncasecmp((const char *)out[i]->bytes, (const char *)n->v->bytes, n->v->n))
                goto kids;
        if (*nout < cap)
            out[(*nout)++] = n->v;
    }
kids:
    for (uint32_t i = 0; i < n->nkids; i++)
        collect_globals(p, n->kids[i], out, nout, cap, props_only, depth + 1);
}

static void handler_def(pctx *p, as_obj *h, int depth)
{
    sbuf *o = p->out;
    char why[160];
    as_node *t = as_decompile(p->a, h, why, sizeof why);
    if (!t) {
        pfail(p, why);
        return;
    }
    as_obj *name = h->a;
    puts_(o, "on ");
    handler_name(p, name);
    uint32_t nparams = 0;
    as_obj *was_h = p->h;
    p->h = h;
    if (h->i == 1 && !(h->e && (!h->b || !h->b->n))) { /* (a labelled handler's empty list of positional ones) */
        puts_(o, "(");
        uint32_t np = h->b ? h->b->n : 0;
        for (uint32_t i = 0; i < np; i++) {
            if (i)
                puts_(o, ", ");
            put_ident(p, h->b->items[i]);
            nparams += param_locals(h->b->items[i], 0);
        }
        puts_(o, ")");
    } else {
        if (h->i == 2 && h->b && h->b->n) {
            puts_(o, name->kind == V_IDENT ? " of " : " ");
            put_ident(p, h->b->items[0]);
            nparams = 1;
        }
        const as_term *ev = name->kind == V_EVENT ? as_terms_by_code(p->terms, TKM(TK_EVENT), name->ev[0], name->ev[1])
                                                  : NULL;
        for (uint32_t i = 0; h->e && i < h->e->n; i++) {
            as_obj *key = h->e->keys[i];
            puts_(o, " ");
            if (key->kind == V_CONST) {
                const as_term *pt = name->kind == V_EVENT
                                        ? (ev ? as_terms_param(p->terms, ev->code, ev->code2, (uint32_t)key->code) : NULL)
                                        : as_terms_param(p->terms, T("ascr"), T("psbr"), (uint32_t)key->code);
                if (pt)
                    puts_(o, pt->shown);
                else {
                    char c[10];
                    code4(c, (uint32_t)key->code);
                    putf(o, "given \xC7" "class %s\xC8:", c);
                }
                if (pt)
                    puts_(o, " ");
            } else {
                puts_(o, "given ");
                put_ident(p, key);
                puts_(o, ":");
            }
            put_ident(p, h->e->items[i]);
            nparams++;
        }
    }
    p->indent++;
    /* its other locals, in order; then the globals it sets */
    bool first = true;
    for (uint32_t i = nparams; i < h->n; i++) {
        bool labelled = false;
        for (uint32_t k = 0; h->e && k < h->e->n; k++)
            if (names_local(h->e->items[k], h->items[i], 0))
                labelled = true;
        if (labelled)
            continue;
        if (first) {
            nl(p);
            puts_(o, "local ");
            first = false;
        } else {
            puts_(o, ", ");
        }
        local_name(p, (int32_t)i);
    }
    as_obj *globals[256];
    uint32_t ng = 0;
    collect_globals(p, t, globals, &ng, 256, false, 0);
    for (uint32_t i = 0; i < ng; i++) {
        nl(p);
        puts_(o, "global ");
        put_ident(p, globals[i]);
    }
    /* the body; its last Return is the handler's end */
    as_node *body = t->kids[0];
    if (body->nkids && is_op(body->kids[body->nkids - 1], 0x0F) && body->kids[body->nkids - 1]->term == TERM_NONE) {
        as_node *last = body->kids[body->nkids - 1];
        body->kids[body->nkids - 1] = last->kids[0]; /* the tree is ours: written once */
        block(p, body, depth);
        body->kids[body->nkids - 1] = last;
    } else {
        pfail(p, "a handler that doesn't end in a return");
    }
    p->indent--;
    p->h = was_h;
    nl(p);
    puts_(o, "end ");
    if (name->kind == V_IDENT)
        put_ident(p, name);
    else
        handler_name(p, name);
}

static void script_body(pctx *p, as_obj *s, int depth);

/* The locals a run handler has without declaring them, in the order they
 * first appear: repeat variables. */
static void implicit_locals(as_node *n, int32_t *order, uint32_t *count, uint32_t cap, int depth)
{
    if (!n || depth > 300 || n->k == N_HOLE)
        return;
    if (n->k == N_REPEAT && (n->op == 0x1B || n->op == 0x1C)) {
        bool seen = false;
        for (uint32_t i = 0; i < *count; i++)
            seen |= order[i] == n->n1;
        if (!seen && *count < cap)
            order[(*count)++] = n->n1;
    }
    for (uint32_t i = 0; i < n->nkids; i++)
        implicit_locals(n->kids[i], order, count, cap, depth + 1);
}

static bool sets_local(const as_node *n, int depth)
{
    if (!n || depth > 300 || n->k == N_HOLE)
        return false;
    if (n->k == N_OP && n->op == 0xB0)
        return true;
    for (uint32_t i = 0; i < n->nkids; i++)
        if (sets_local(n->kids[i], depth + 1))
            return true;
    return false;
}

/* Whether a run handler can be written as the script's top level: its
 * locals are all repeat variables, met in their order, never set (there
 * `set x to 0` would make a global x), and it takes no parameters. */
static bool implicit_run(pctx *p, as_obj *h)
{
    if (h->i || h->e || h->n > 64)
        return false;
    char why[160];
    as_node *t = as_decompile(p->a, h, why, sizeof why);
    if (!t)
        return false;
    int32_t order[64];
    uint32_t count = 0;
    implicit_locals(t, order, &count, 64, 0);
    if (count != h->n || sets_local(t, 0))
        return false;
    for (uint32_t i = 0; i < count; i++)
        if (order[i] != (int32_t)i)
            return false;
    return true;
}

/* A run handler as the script's top-level statements. */
static void top_level(pctx *p, as_obj *h, int depth)
{
    char why[160];
    as_node *t = as_decompile(p->a, h, why, sizeof why);
    if (!t) {
        pfail(p, why);
        return;
    }
    as_obj *was_h = p->h;
    p->h = h;
    as_node *body = t->kids[0];
    if (body->nkids && is_op(body->kids[body->nkids - 1], 0x0F) && body->kids[body->nkids - 1]->term == TERM_NONE) {
        as_node *last = body->kids[body->nkids - 1];
        body->kids[body->nkids - 1] = last->kids[0];
        /* written at the left margin: nl() indents by p->indent; the
         * globals a property has the name of declared first */
        as_obj *globals[256];
        uint32_t ng = 0;
        collect_globals(p, t, globals, &ng, 256, true, 0);
        for (uint32_t i = 0; i < ng; i++) {
            puts_(p->out, "global ");
            put_ident(p, globals[i]);
            nl(p);
        }
        statements(p, body->kids, body->nkids, false, depth);
        body->kids[body->nkids - 1] = last;
    } else {
        pfail(p, "a run handler that doesn't end in a return");
    }
    p->h = was_h;
}

/* A script object defined in a handler: its definition's properties and
 * handlers. */
static void script_object(pctx *p, as_obj *name, as_obj *init, int depth)
{
    sbuf *o = p->out;
    puts_(o, "script");
    if (name && name->kind == V_IDENT) {
        puts_(o, " ");
        put_ident(p, name);
    }
    char why[160];
    as_node *t = as_decompile(p->a, init, why, sizeof why);
    if (!t) {
        pfail(p, why);
        return;
    }
    /* its properties: the definition's locals; then the handler's locals
     * (the level its handlers find after its own), the scripts after them */
    as_obj names = { .kind = V_VECTOR, .n = init->n, .items = init->items };
    as_obj locals = { .kind = V_VECTOR, .n = p->h ? p->h->n : 0, .items = p->h ? p->h->items : NULL };
    if (p->nlevels >= 14) {
        pfail(p, "script objects nested too deeply");
        return;
    }
    memmove(p->levels + 2, p->levels, (size_t)p->nlevels * sizeof *p->levels);
    p->levels[0] = &names;
    p->levels[1] = &locals;
    p->nlevels += 2;
    as_obj *was_h = p->h;
    p->h = init;
    p->indent++;
    as_node *body = t->kids[0];
    for (uint32_t i = 0; i < body->nkids && !p->bad; i++) {
        as_node *st = body->kids[i];
        if (is_op(st, 0x0F) && i + 1 == body->nkids)
            st = st->kids[0]; /* the definition's end */
        nl(p);
        if (is_store(st) && st->op == 0xB0 && !is_op(st->kids[0], 0x53)) {
            /* a property, its value as it was written (not got) */
            puts_(o, "property ");
            local_name(p, st->n1);
            puts_(o, " : ");
            sub(p, st->kids[0], P_LOW, depth);
        } else {
            statement(p, st, depth);
        }
    }
    p->indent--;
    p->h = was_h;
    p->nlevels -= 2;
    memmove(p->levels, p->levels + 2, (size_t)p->nlevels * sizeof *p->levels);
    nl(p);
    puts_(o, "end script");
}

/* A script's slots in order: properties, script objects, handlers. */
static void script_body(pctx *p, as_obj *s, int depth)
{
    sbuf *o = p->out;
    if (depth > 16) {
        pfail(p, "script objects nested too deeply");
        return;
    }
    if (p->nlevels >= 15) {
        pfail(p, "script objects nested too deeply");
        return;
    }
    memmove(p->levels + 1, p->levels, (size_t)p->nlevels * sizeof *p->levels);
    p->levels[0] = s->a;
    p->nlevels++;
    for (uint32_t i = 0; s->a && i < s->a->n && i < s->b->n && !p->bad; i++) {
        as_obj *nm = s->a->items[i], *v = s->b->items[i];
        if (nm->kind == V_NULL) {
            /* the room AppleScript leaves at the end of the slots */
            for (uint32_t k = i; k < s->a->n; k++)
                if (s->a->items[k]->kind != V_NULL)
                    pfail(p, "a slot without a name among the others");
            break;
        }
        if (i)
            puts_(o, "\r");
        if (i || p->indent)
            nl(p);
        if (v->kind == V_HANDLER && event_named(nm, "aevt", "oapp") && implicit_run(p, v)) {
            top_level(p, v, depth);
        } else if (v->kind == V_HANDLER) {
            handler_def(p, v, depth);
        } else if (v->kind == V_SCRIPT && nm->kind == V_IDENT) {
            puts_(o, "script ");
            put_ident(p, nm);
            p->indent++;
            script_body(p, v, depth + 1);
            p->indent--;
            nl(p);
            puts_(o, "end script");
        } else {
            puts_(o, "property ");
            if (nm->kind == V_CONST && (nm->code == T("pare") || nm->code < 0x10000)) {
                put_code(p, nm->code, TKM(TK_PROP));
            } else if (nm->kind == V_CONST) {
                /* a slot named as a term (a global result or tab the
                 * script set): by its code, or it would be a name */
                char c[10];
                code4(c, (uint32_t)nm->code);
                putf(o, "\xC7" "property %s\xC8", c);
            } else
                put_ident(p, nm);
            puts_(o, " : ");
            put_value(p, v, depth);
        }
    }
    p->nlevels--;
    memmove(p->levels, p->levels + 1, (size_t)p->nlevels * sizeof *p->levels);
}

char *as_source_of(as_obj *v, size_t *len, char *why, size_t whylen, bool partial)
{
    sbuf out = { 0 };
    pctx p = { .out = &out, .terms = as_terms_builtin(), .a = as_arena_new() };
    puts_(&out, "");
    if (v && v->kind == V_SCRIPT)
        script_body(&p, v, 0);
    else if (v)
        put_value(&p, v, 0);
    as_arena_free(p.a);
    if (p.bad) {
        snprintf(why, whylen, "%s", p.why);
        if (partial) {
            *len = out.n;
            return out.b;
        }
        bb_host_free(out.b);
        return NULL;
    }
    *len = out.n;
    return out.b;
}

/* A recorded event as a statement: the command, its direct parameter and
 * the rest, named by the terminology given (bb_host_malloc'd). */
char *as_source_of_command(uint32_t cls, uint32_t id, as_obj *direct, as_obj *params, const as_terms *terms, size_t *len)
{
    sbuf out = { 0 };
    pctx p = { .out = &out, .terms = terms ? terms : as_terms_builtin(), .a = as_arena_new() };
    puts_(&out, "");
    as_node *n = as_node_new(p.a, N_OP);
    n->op = 0x0C;
    const as_term *t = as_terms_by_code(p.terms, TKM(TK_EVENT), cls, id);
    as_obj *ev = as_new(V_EVENT);
    ev->ev[0] = cls;
    ev->ev[1] = id;
    if (t) {
        ev->ev[2] = t->ev[0];
        ev->ev[3] = t->ev[1];
        ev->ev[4] = t->ev[2];
        ev->ev[5] = t->ev[3];
    }
    n->v = ev;
    as_node *dn = as_node_new(p.a, N_OP);
    if (direct) {
        dn->op = 0xE0;
        dn->v = direct;
    } else {
        dn->op = 0x2A;
    }
    as_node_add(p.a, n, dn);
    for (uint32_t i = 0; params && i < params->n; i++) {
        as_node *k = as_node_new(p.a, N_OP), *v = as_node_new(p.a, N_OP);
        k->op = v->op = 0xE0;
        k->v = params->keys[i];
        v->v = params->items[i];
        as_node_add(p.a, n, k);
        as_node_add(p.a, n, v);
    }
    command(&p, n, 0);
    as_arena_free(p.a);
    if (p.bad) {
        bb_host_free(out.b);
        return NULL;
    }
    *len = out.n;
    return out.b;
}

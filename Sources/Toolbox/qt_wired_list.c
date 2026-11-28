/*
 * QuickTime 5's wired lists: a movie and each of its tracks keep a tree of
 * named elements with values, which wired actions build, change, fill
 * from XML and read back (qt_wired.c).  A path names an element from the
 * list's root: names joined by dots, a name's nth like it as name[n] (1 on).
 * XML is read and written as the lists hold it: an element per tag, its
 * text its value, its tags inside its children (attributes kept as they
 * aren't edited here: only by name and value, in order).
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mem.h"
#include "qt_wired_list.h"

struct qlnode {
    char *name, *value;
    qlnode **kid;
    int n;
};

static char *dup(const char *s, size_t n)
{
    char *d = bb_malloc(n + 1, BB_BYTES);
    if (d) {
        memcpy(d, s, n);
        d[n] = 0;
    }
    return d;
}

static qlnode *node_new(const char *name, size_t n)
{
    qlnode *q = bb_calloc(1, sizeof *q, BB_BYTES);
    if (q)
        q->name = dup(name, n);
    return q;
}

static void node_free(qlnode *q)
{
    if (!q)
        return;
    for (int i = 0; i < q->n; i++)
        node_free(q->kid[i]);
    bb_free(q->kid);
    bb_free(q->name);
    bb_free(q->value);
    bb_free(q);
}

static bool insert(qlnode *parent, int at, qlnode *q)
{
    if (!q)
        return false;
    qlnode **k = bb_realloc(parent->kid, (size_t)(parent->n + 1) * sizeof *k, BB_BYTES);
    if (!k)
        return false;
    parent->kid = k;
    if (at < 0 || at > parent->n)
        at = parent->n;
    memmove(k + at + 1, k + at, (size_t)(parent->n - at) * sizeof *k);
    k[at] = q;
    parent->n++;
    return true;
}

/* ---- The lists ---- */

#define MAX_LISTS 32
static struct {
    const void *owner;
    int track;
    qlnode *root;
} lists[MAX_LISTS];

qlnode *ql_list(const void *owner, int track, bool make)
{
    for (int i = 0; i < MAX_LISTS; i++)
        if (lists[i].root && lists[i].owner == owner && lists[i].track == track)
            return lists[i].root;
    if (!make)
        return NULL;
    for (int i = 0; i < MAX_LISTS; i++)
        if (!lists[i].root) {
            lists[i].owner = owner;
            lists[i].track = track;
            lists[i].root = node_new("", 0);
            return lists[i].root;
        }
    return NULL;
}

void ql_forget(const void *owner)
{
    for (int i = 0; i < MAX_LISTS; i++)
        if (lists[i].root && (!owner || lists[i].owner == owner)) {
            node_free(lists[i].root);
            memset(&lists[i], 0, sizeof lists[i]);
        }
}

/* ---- Paths ---- */

qlnode *ql_find(qlnode *root, const char *path)
{
    qlnode *at = root;
    const char *p = path ? path : "";
    while (at && *p) {
        while (*p == '.')
            p++;
        if (!*p)
            break;
        size_t n = strcspn(p, ".[");
        int want = 1;
        const char *next = p + n;
        if (*next == '[') {
            want = atoi(next + 1);
            next = strchr(next, ']');
            next = next ? next + 1 : p + strlen(p);
        }
        qlnode *found = NULL;
        for (int i = 0, k = 0; i < at->n && !found; i++)
            if (strlen(at->kid[i]->name) == n && !memcmp(at->kid[i]->name, p, n) && ++k == want)
                found = at->kid[i];
        at = found;
        p = next;
    }
    return at;
}

int ql_count(const qlnode *q) { return q ? q->n : 0; }
const char *ql_value(const qlnode *q) { return q && q->value ? q->value : ""; }

char *ql_path_by_index(qlnode *root, const char *parent, int index)
{
    qlnode *p = ql_find(root, parent);
    if (!p || index < 1 || index > p->n)
        return dup("", 0);
    const char *name = p->kid[index - 1]->name;
    int k = 0;
    for (int i = 0; i < index; i++)
        k += !strcmp(p->kid[i]->name, name);
    size_t pl = parent ? strlen(parent) : 0, n = pl + strlen(name) + 16;
    char *s = bb_malloc(n, BB_BYTES);
    if (s)
        snprintf(s, n, k > 1 ? "%s%s%s[%d]" : "%s%s%s", pl ? parent : "", pl ? "." : "", name, k);
    return s;
}

bool ql_add(qlnode *root, const char *parent, int index, const char *name)
{
    qlnode *p = ql_find(root, parent);
    return p && insert(p, index >= 1 ? index - 1 : -1, node_new(name, strlen(name)));
}

bool ql_remove(qlnode *root, const char *parent, int from, int to)
{
    qlnode *p = ql_find(root, parent);
    if (!p)
        return false;
    if (from < 1)
        from = 1;
    if (to < from || to > p->n)
        to = p->n;
    int gone = to - from + 1;
    if (gone <= 0)
        return true;
    for (int i = from - 1; i < to; i++)
        node_free(p->kid[i]);
    memmove(p->kid + from - 1, p->kid + to, (size_t)(p->n - to) * sizeof *p->kid);
    p->n -= gone;
    return true;
}

bool ql_set(qlnode *root, const char *path, const char *value)
{
    qlnode *q = ql_find(root, path);
    if (!q || q == root)
        return false;
    bb_free(q->value);
    q->value = dup(value, strlen(value));
    return true;
}

/* ---- XML ---- */

typedef struct {
    const char *p, *end;
} xin;

static void skip(xin *x)
{
    for (;;) {
        while (x->p < x->end && isspace((unsigned char)*x->p))
            x->p++;
        if (x->end - x->p >= 4 && !memcmp(x->p, "<!--", 4)) {
            const char *e = strstr(x->p + 4, "-->");
            x->p = e ? e + 3 : x->end;
        } else if (x->end - x->p >= 2 && (!memcmp(x->p, "<?", 2) || !memcmp(x->p, "<!", 2))) {
            const char *e = memchr(x->p, '>', (size_t)(x->end - x->p));
            x->p = e ? e + 1 : x->end;
        } else {
            return;
        }
    }
}

/* Text with its entities, trimmed. */
static char *text_of(const char *s, size_t n)
{
    while (n && isspace((unsigned char)*s))
        s++, n--;
    while (n && isspace((unsigned char)s[n - 1]))
        n--;
    char *o = bb_malloc(n + 1, BB_BYTES);
    size_t k = 0;
    for (size_t i = 0; o && i < n; i++) {
        static const struct { const char *e; char c; } ents[] = {
            { "&lt;", '<' }, { "&gt;", '>' }, { "&amp;", '&' }, { "&quot;", '"' }, { "&apos;", '\'' } };
        bool done = false;
        for (size_t e = 0; e < 5 && !done && s[i] == '&'; e++) {
            size_t el = strlen(ents[e].e);
            if (i + el <= n && !memcmp(s + i, ents[e].e, el)) {
                o[k++] = ents[e].c;
                i += el - 1;
                done = true;
            }
        }
        if (!done)
            o[k++] = s[i];
    }
    if (o)
        o[k] = 0;
    return o;
}

/* One element at x (after its '<'), into a new node. */
static qlnode *element(xin *x, int depth)
{
    if (x->p >= x->end || *x->p != '<' || depth > 64)
        return NULL;
    x->p++;
    const char *name = x->p;
    while (x->p < x->end && !isspace((unsigned char)*x->p) && *x->p != '>' && *x->p != '/')
        x->p++;
    qlnode *q = node_new(name, (size_t)(x->p - name));
    const char *gt = memchr(x->p, '>', (size_t)(x->end - x->p));
    if (!q || !gt) {
        node_free(q);
        return NULL;
    }
    bool empty = gt > x->p && gt[-1] == '/';
    x->p = gt + 1;
    if (empty)
        return q;
    const char *text = x->p;
    for (;;) {
        const char *lt = memchr(x->p, '<', (size_t)(x->end - x->p));
        if (!lt) {
            x->p = x->end;
            return q;
        }
        if (lt + 1 < x->end && lt[1] == '/') { /* its end */
            if (!q->n) {
                bb_free(q->value);
                q->value = text_of(text, (size_t)(lt - text));
            }
            const char *e = memchr(lt, '>', (size_t)(x->end - lt));
            x->p = e ? e + 1 : x->end;
            return q;
        }
        x->p = lt;
        skip(x);
        if (x->p < x->end && *x->p == '<' && (x->p + 1 >= x->end || x->p[1] != '/')) {
            qlnode *k = element(x, depth + 1);
            if (!k || !insert(q, -1, k)) {
                node_free(k);
                return q;
            }
        }
    }
}

/* The XML's top elements as nodes: count of them in *n (malloc'd array). */
static qlnode **parse(const char *xml, int *n)
{
    *n = 0;
    xin x = { xml, xml + strlen(xml) };
    qlnode **all = NULL;
    for (;;) {
        skip(&x);
        if (x.p >= x.end || *x.p != '<')
            break;
        qlnode *q = element(&x, 0);
        if (!q)
            break;
        qlnode **a = bb_realloc(all, (size_t)(*n + 1) * sizeof *a, BB_BYTES);
        if (!a) {
            node_free(q);
            break;
        }
        all = a;
        all[(*n)++] = q;
    }
    return all;
}

bool ql_paste_xml(qlnode *root, const char *xml, const char *parent, int index)
{
    qlnode *p = ql_find(root, parent);
    if (!p)
        return false;
    int n;
    qlnode **all = parse(xml, &n);
    int at = index >= 1 ? index - 1 : p->n;
    for (int i = 0; i < n; i++)
        if (!insert(p, at < 0 ? -1 : at++, all[i]))
            node_free(all[i]);
    bb_free(all);
    return n > 0;
}

/* An element's values over another's like-named ones, in order. */
static void match(qlnode *into, const qlnode *from)
{
    if (from->value) {
        bb_free(into->value);
        into->value = dup(from->value, strlen(from->value));
    }
    for (int i = 0; i < from->n; i++) {
        int k = 0;
        for (int j = 0; j <= i; j++)
            k += !strcmp(from->kid[j]->name, from->kid[i]->name);
        for (int j = 0, seen = 0; j < into->n; j++)
            if (!strcmp(into->kid[j]->name, from->kid[i]->name) && ++seen == k) {
                match(into->kid[j], from->kid[i]);
                break;
            }
    }
}

bool ql_match_xml(qlnode *root, const char *xml, const char *parent)
{
    qlnode *p = ql_find(root, parent);
    if (!p)
        return false;
    int n;
    qlnode **all = parse(xml, &n);
    qlnode tmp = { (char *)"", NULL, all, n };
    match(p, &tmp);
    for (int i = 0; i < n; i++)
        node_free(all[i]);
    bb_free(all);
    return true;
}

static void out(char **s, size_t *n, size_t *cap, const char *t, size_t tn)
{
    if (*n + tn + 1 > *cap) {
        size_t c = (*cap ? *cap * 2 : 256) + tn;
        char *b = bb_realloc(*s, c, BB_BYTES);
        if (!b)
            return;
        *s = b, *cap = c;
    }
    memcpy(*s + *n, t, tn);
    *n += tn;
    (*s)[*n] = 0;
}

static void write_node(const qlnode *q, char **s, size_t *n, size_t *cap)
{
    out(s, n, cap, "<", 1);
    out(s, n, cap, q->name, strlen(q->name));
    out(s, n, cap, ">", 1);
    for (const char *v = q->value; v && *v; v++) {
        const char *e = *v == '<' ? "&lt;" : *v == '>' ? "&gt;" : *v == '&' ? "&amp;" : NULL;
        out(s, n, cap, e ? e : v, e ? strlen(e) : 1);
    }
    for (int i = 0; i < q->n; i++)
        write_node(q->kid[i], s, n, cap);
    out(s, n, cap, "</", 2);
    out(s, n, cap, q->name, strlen(q->name));
    out(s, n, cap, ">", 1);
}

char *ql_xml(qlnode *root, const char *path)
{
    qlnode *q = ql_find(root, path);
    char *s = NULL;
    size_t n = 0, cap = 0;
    out(&s, &n, &cap, "", 0);
    if (q == root) /* the root's children, it has no tag of its own */
        for (int i = 0; q && i < q->n; i++)
            write_node(q->kid[i], &s, &n, &cap);
    else if (q)
        write_node(q, &s, &n, &cap);
    return s;
}

/*
 * ActionScript as QuickTime 4 and 5's Flash handler ran it: Flash 3's
 * actions (frames, play and stop, URLs, targets), Flash 4's stack
 * machine (variables, properties, strings, maths, clips cloned, dragged
 * and removed, calls of frames) and Flash 5's ActionScript as far as
 * QuickTime 5 played Flash 5 (objects, arrays, functions and their
 * scopes, methods, with, constant pools, registers, enumeration, the
 * built-in objects: Object, Array, String, Number, Boolean, Math, Date,
 * MovieClip, Color, Key, Mouse, Selection and Sound, the global
 * functions).  Names are compared without case, as in players before
 * Flash 7; undefined is "" as a string and 0 as a number.
 *
 * Values are numbers, Booleans, strings and objects by index into pools
 * kept by the player (qt_flash_internal.h), so nothing here points into
 * memory a snapshot would move; the pools are swept after each round of
 * actions, from the global object and the clips' objects.  A movie clip
 * is a value of its own (its index and generation), with its properties
 * (_x, _alpha...), its children by instance name and its variables.
 *
 * What asks the movie to stop, play or go to a frame on the main timeline
 * becomes a request (qt_flash.c) the QuickTime movie carries out; URLs
 * likewise (nothing is fetched here).  loadMovie, loadVariables, XML and
 * sockets find no network.  Sound objects attach, start, stop and mix
 * the SWF's sounds (qt_flash_sound.c).
 */
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "bbmem.h"
#include "log.h"
#include "qt_flash_internal.h"
#include "tb_internal.h"

#define MAX_STACK 4096
#define MAX_CALL_DEPTH 48
#define MAX_OPS 2000000

/* ---- Values ---- */

static as_val undef(void) { return (as_val){ AV_UNDEF, 0, 0 }; }
static as_val null_v(void) { return (as_val){ AV_NULL, 0, 0 }; }
static as_val num(double n) { return (as_val){ AV_NUM, n, 0 }; }
static as_val boolean(bool b) { return (as_val){ AV_BOOL, b, 0 }; }
static as_val objv(int32_t o) { return o >= 0 ? (as_val){ AV_OBJ, 0, o } : undef(); }

static as_val clipv(qt_flash *f, int32_t k)
{
    if (k < 0 || k >= f->nclips || !f->clips[k].used)
        return undef();
    return (as_val){ AV_CLIP, f->clips[k].gen, k };
}

static int32_t clip_of_val(qt_flash *f, as_val v)
{
    if (v.t != AV_CLIP || v.r < 0 || v.r >= f->nclips || !f->clips[v.r].used || f->clips[v.r].gen != (uint32_t)v.n)
        return -1;
    return v.r;
}

/* ---- Strings ---- */

static int32_t str_new(qt_flash *f, const char *s, size_t n)
{
    int32_t k = -1;
    static int32_t hint;
    for (int i = 0; i < f->nstrs; i++) {
        int j = (int)((hint + i) % f->nstrs);
        if (!f->strs[j].used) {
            k = j;
            break;
        }
    }
    if (k < 0) {
        int cap = f->nstrs ? f->nstrs * 2 : 256;
        as_str *g = bb_realloc(f->strs, (size_t)cap * sizeof *g, BB_TAG(as_str));
        if (!g)
            return -1;
        memset(g + f->nstrs, 0, (size_t)(cap - f->nstrs) * sizeof *g);
        f->strs = g;
        k = f->nstrs;
        f->nstrs = cap;
    }
    hint = k + 1;
    as_str *a = &f->strs[k];
    a->s = bb_malloc(n + 1, BB_BYTES);
    if (!a->s)
        return -1;
    memcpy(a->s, s, n);
    a->s[n] = 0;
    a->len = (uint32_t)n;
    a->used = true;
    a->mark = false;
    f->allocs++;
    return k;
}

static const char *str_of(const qt_flash *f, int32_t k)
{
    return k >= 0 && k < f->nstrs && f->strs[k].used ? f->strs[k].s : "";
}

as_val fla_string(qt_flash *f, const char *s)
{
    int32_t k = str_new(f, s ? s : "", s ? strlen(s) : 0);
    return k >= 0 ? (as_val){ AV_STR, 0, k } : undef();
}

static as_val strn(qt_flash *f, const char *s, size_t n)
{
    int32_t k = str_new(f, s, n);
    return k >= 0 ? (as_val){ AV_STR, 0, k } : undef();
}

/* ---- Objects ---- */

int32_t fla_new_object(qt_flash *f, int32_t proto)
{
    int32_t k = -1;
    static int32_t hint;
    for (int i = 0; i < f->nobjs; i++) {
        int j = (int)((hint + i) % f->nobjs);
        if (!f->objs[j].used) {
            k = j;
            break;
        }
    }
    if (k < 0) {
        if (f->nobjs >= 1 << 20)
            return -1;
        int cap = f->nobjs ? f->nobjs * 2 : 256;
        as_obj *g = bb_realloc(f->objs, (size_t)cap * sizeof *g, BB_TAG(as_obj));
        if (!g)
            return -1;
        memset(g + f->nobjs, 0, (size_t)(cap - f->nobjs) * sizeof *g);
        f->objs = g;
        k = f->nobjs;
        f->nobjs = cap;
    }
    hint = k + 1;
    as_obj *o = &f->objs[k];
    memset(o, 0, sizeof *o);
    o->used = true;
    o->proto = proto;
    o->pool = o->scope = o->clip = -1;
    f->allocs++;
    return k;
}

static as_obj *obj(qt_flash *f, int32_t k) { return k >= 0 && k < f->nobjs && f->objs[k].used ? &f->objs[k] : NULL; }

static as_prop *own(qt_flash *f, int32_t k, const char *name)
{
    as_obj *o = obj(f, k);
    for (int i = 0; o && i < o->nprops; i++)
        if (!strcasecmp(str_of(f, o->props[i].name), name))
            return &o->props[i];
    return NULL;
}

static bool is_index(const char *s, long *out)
{
    if (!*s)
        return false;
    char *end;
    long v = strtol(s, &end, 10);
    if (*end || v < 0 || (s[0] == '0' && s[1]))
        return false;
    *out = v;
    return true;
}

static void set_length(qt_flash *f, int32_t k, long n);

as_val fla_obj_get(qt_flash *f, int32_t k, const char *name)
{
    for (int guard = 0; k >= 0 && guard < 32; guard++) {
        as_obj *o = obj(f, k);
        if (!o)
            break;
        if (o->kind == OB_ARRAY) {
            long i;
            if (!strcasecmp(name, "length"))
                return num(o->nel);
            if (is_index(name, &i))
                return i < o->nel ? o->el[i] : undef();
        }
        as_prop *p = own(f, k, name);
        if (p)
            return p->v;
        if (!strcasecmp(name, "__proto__"))
            return objv(o->proto);
        k = o->proto;
    }
    return undef();
}

void fla_obj_set(qt_flash *f, int32_t k, const char *name, as_val v)
{
    as_obj *o = obj(f, k);
    if (!o)
        return;
    if (o->kind == OB_ARRAY) {
        long i;
        if (!strcasecmp(name, "length")) {
            double n = v.t == AV_NUM ? v.n : 0;
            set_length(f, k, n > 0 && n < 1e7 ? (long)n : 0);
            return;
        }
        if (is_index(name, &i) && i < 10000000) {
            if (i >= o->nel)
                set_length(f, k, i + 1);
            o = obj(f, k);
            if (o && i < o->nel)
                o->el[i] = v;
            return;
        }
    }
    if (!strcasecmp(name, "__proto__")) {
        o->proto = v.t == AV_OBJ ? v.r : -1;
        return;
    }
    as_prop *p = own(f, k, name);
    if (p) {
        if (!(p->flags & 4))
            p->v = v;
        return;
    }
    if (o->nprops >= o->cap) {
        int cap = o->cap ? o->cap * 2 : 4;
        as_prop *g = bb_realloc(o->props, (size_t)cap * sizeof *g, BB_TAG(as_prop));
        if (!g)
            return;
        o->props = g;
        o->cap = cap;
    }
    int32_t s = str_new(f, name, strlen(name));
    o = obj(f, k);
    o->props[o->nprops++] = (as_prop){ s, v, 0 };
}

static void set_hidden(qt_flash *f, int32_t k, const char *name, as_val v)
{
    fla_obj_set(f, k, name, v);
    as_prop *p = own(f, k, name);
    if (p)
        p->flags |= 1;
}

static bool obj_delete(qt_flash *f, int32_t k, const char *name)
{
    as_obj *o = obj(f, k);
    for (int i = 0; o && i < o->nprops; i++)
        if (!strcasecmp(str_of(f, o->props[i].name), name)) {
            if (o->props[i].flags & 2)
                return false;
            memmove(&o->props[i], &o->props[i + 1], (size_t)(o->nprops - i - 1) * sizeof *o->props);
            o->nprops--;
            return true;
        }
    return false;
}

static void set_length(qt_flash *f, int32_t k, long n)
{
    as_obj *o = obj(f, k);
    if (!o)
        return;
    if (n > o->capel) {
        int cap = o->capel ? o->capel : 4;
        while (cap < n)
            cap *= 2;
        as_val *g = bb_realloc(o->el, (size_t)cap * sizeof *g, BB_TAG(as_val));
        if (!g)
            return;
        o->el = g;
        o->capel = cap;
    }
    for (long i = o->nel; i < n; i++)
        o->el[i] = undef();
    o->nel = (int)n;
}

static void push_el(qt_flash *f, int32_t k, as_val v)
{
    as_obj *o = obj(f, k);
    if (!o)
        return;
    long n = o->nel;
    set_length(f, k, n + 1);
    o = obj(f, k);
    if (o && o->nel == n + 1)
        o->el[n] = v;
}

static int32_t new_array(qt_flash *f)
{
    int32_t k = fla_new_object(f, f->proto_array);
    if (k >= 0)
        f->objs[k].kind = OB_ARRAY;
    return k;
}

static int32_t new_native(qt_flash *f, int id)
{
    int32_t k = fla_new_object(f, f->proto_function);
    if (k >= 0) {
        f->objs[k].kind = OB_NATIVE;
        f->objs[k].native = id;
    }
    return k;
}

/* ---- Conversions ---- */

static char *dup(const char *s) { return bb_strdup(s ? s : ""); }

static void fmt_num(double n, char *out, size_t sz)
{
    if (isnan(n))
        snprintf(out, sz, "NaN");
    else if (isinf(n))
        snprintf(out, sz, n > 0 ? "Infinity" : "-Infinity");
    else if (n == floor(n) && fabs(n) < 1e15)
        snprintf(out, sz, "%.0f", n == 0 ? 0.0 : n);
    else {
        snprintf(out, sz, "%.15g", n);
        /* as JavaScript writes exponents: 1e+21 */
        char *e = strchr(out, 'e');
        if (e && (e[1] == '+' || e[1] == '-') && e[2] == '0')
            memmove(e + 2, e + 3, strlen(e + 3) + 1);
    }
}

static as_val call_value(qt_flash *f, as_val fn, as_val self, const as_val *args, int nargs);
static as_val member(qt_flash *f, as_val o, const char *name);

static char *clip_path(qt_flash *f, int32_t k, bool slash)
{
    char buf[1024] = "";
    char tmp[1024];
    for (int guard = 0; k > 0 && guard < 64; guard++) {
        snprintf(tmp, sizeof tmp, "%s%s%s", slash ? "/" : ".", f->clips[k].name, buf);
        snprintf(buf, sizeof buf, "%s", tmp);
        k = f->clips[k].parent;
    }
    if (slash)
        return dup(buf[0] ? buf : "/");
    snprintf(tmp, sizeof tmp, "_level0%s", buf);
    return dup(tmp);
}

static char *join(qt_flash *f, int32_t arr, const char *sep);

char *fla_to_cstr(qt_flash *f, as_val v)
{
    char b[64];
    switch (v.t) {
    case AV_UNDEF: return dup("");
    case AV_NULL: return dup("null");
    case AV_BOOL: return dup(v.n ? "true" : "false");
    case AV_NUM: fmt_num(v.n, b, sizeof b); return dup(b);
    case AV_STR: return dup(str_of(f, v.r));
    case AV_CLIP: {
        int32_t k = clip_of_val(f, v);
        return k >= 0 ? clip_path(f, k, false) : dup("");
    }
    case AV_OBJ: {
        as_obj *o = obj(f, v.r);
        if (!o)
            return dup("");
        if (o->kind == OB_ARRAY)
            return join(f, v.r, ",");
        if (o->kind == OB_FUNC || o->kind == OB_NATIVE)
            return dup("[type Function]");
        if (o->kind == OB_BOXED)
            return fla_to_cstr(f, o->prim);
        /* a toString of its own */
        as_val ts = fla_obj_get(f, v.r, "toString");
        as_obj *t = ts.t == AV_OBJ ? obj(f, ts.r) : NULL;
        if (t && (t->kind == OB_FUNC || o->kind == OB_DATE) && f->depth < MAX_CALL_DEPTH) {
            as_val r = call_value(f, ts, v, NULL, 0);
            if (r.t != AV_OBJ)
                return fla_to_cstr(f, r);
        }
        return dup("[object Object]");
    }
    }
    return dup("");
}

static double str_number(const char *s)
{
    while (isspace((unsigned char)*s))
        s++;
    if (!*s)
        return NAN;
    char *end;
    double v;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        v = (double)strtol(s + 2, &end, 16);
    else
        v = strtod(s, &end);
    while (isspace((unsigned char)*end))
        end++;
    if (*end || end == s)
        return NAN;
    return v;
}

static double to_num(qt_flash *f, as_val v)
{
    switch (v.t) {
    case AV_UNDEF: return f->version >= 7 ? NAN : 0;
    case AV_NULL: return 0;
    case AV_BOOL:
    case AV_NUM: return v.n;
    case AV_STR: return str_number(str_of(f, v.r));
    case AV_OBJ: {
        as_obj *o = obj(f, v.r);
        if (o && (o->kind == OB_BOXED || o->kind == OB_DATE))
            return to_num(f, o->prim);
        return NAN;
    }
    default: return NAN;
    }
}

/* Flash 4's: what isn't a number is 0. */
static double to_num4(qt_flash *f, as_val v)
{
    double n = to_num(f, v);
    return isnan(n) ? 0 : n;
}

static bool to_bool(qt_flash *f, as_val v)
{
    switch (v.t) {
    case AV_BOOL:
    case AV_NUM: return v.n != 0 && !isnan(v.n);
    case AV_STR: {
        if (f->version >= 7)
            return f->strs[v.r].len > 0;
        double n = str_number(str_of(f, v.r));
        return n != 0 && !isnan(n);
    }
    case AV_OBJ:
    case AV_CLIP: return clip_of_val(f, v) >= 0 || v.t == AV_OBJ;
    default: return false;
    }
}

static int32_t to_int32(double d)
{
    if (isnan(d) || isinf(d))
        return 0;
    double m = fmod(trunc(d), 4294967296.0);
    if (m < 0)
        m += 4294967296.0;
    return (int32_t)(uint32_t)m;
}

static as_val str_val(qt_flash *f, as_val v)
{
    if (v.t == AV_STR)
        return v;
    char *s = fla_to_cstr(f, v);
    as_val r = fla_string(f, s);
    bb_free(s);
    return r;
}

static const char *type_of(qt_flash *f, as_val v)
{
    switch (v.t) {
    case AV_UNDEF: return "undefined";
    case AV_NULL: return "null";
    case AV_BOOL: return "boolean";
    case AV_NUM: return "number";
    case AV_STR: return "string";
    case AV_CLIP: return "movieclip";
    default: {
        as_obj *o = obj(f, v.r);
        return o && (o->kind == OB_FUNC || o->kind == OB_NATIVE) ? "function" : "object";
    }
    }
}

static bool same(qt_flash *f, as_val a, as_val b)
{
    if (a.t != b.t)
        return false;
    switch (a.t) {
    case AV_UNDEF:
    case AV_NULL: return true;
    case AV_BOOL:
    case AV_NUM: return a.n == b.n;
    case AV_STR: return !strcmp(str_of(f, a.r), str_of(f, b.r));
    case AV_CLIP: return clip_of_val(f, a) == clip_of_val(f, b);
    default: return a.r == b.r;
    }
}

static bool loose_equal(qt_flash *f, as_val a, as_val b)
{
    if (a.t == b.t)
        return same(f, a, b);
    bool an = a.t == AV_UNDEF || a.t == AV_NULL, bn = b.t == AV_UNDEF || b.t == AV_NULL;
    if (an || bn)
        return an && bn;
    if ((a.t == AV_NUM || a.t == AV_BOOL) && (b.t == AV_NUM || b.t == AV_BOOL || b.t == AV_STR))
        return a.n == to_num(f, b);
    if ((b.t == AV_NUM || b.t == AV_BOOL) && a.t == AV_STR)
        return b.n == to_num(f, a);
    if (a.t == AV_OBJ || a.t == AV_CLIP || b.t == AV_OBJ || b.t == AV_CLIP) {
        if ((a.t == AV_OBJ || a.t == AV_CLIP) && (b.t == AV_OBJ || b.t == AV_CLIP))
            return false;
        char *s1 = fla_to_cstr(f, a), *s2 = fla_to_cstr(f, b);
        bool r = !strcmp(s1, s2);
        bb_free(s1), bb_free(s2);
        return r;
    }
    return false;
}

/* ---- The stack ---- */

static void push(qt_flash *f, as_val v)
{
    if (f->sp < MAX_STACK)
        f->stack[f->sp++] = v;
}

static as_val pop(qt_flash *f) { return f->sp > 0 ? f->stack[--f->sp] : undef(); }

static char *pop_str(qt_flash *f) { return fla_to_cstr(f, pop(f)); }

/* ---- Clips' properties ---- */

static const char *const prop_names[] = {
    "_x", "_y", "_xscale", "_yscale", "_currentframe", "_totalframes", "_alpha", "_visible",
    "_width", "_height", "_rotation", "_target", "_framesloaded", "_name", "_droptarget", "_url",
    "_highquality", "_focusrect", "_soundbuftime", "_quality", "_xmouse", "_ymouse",
};
#define NPROPS ((int)(sizeof prop_names / sizeof prop_names[0]))

static int prop_index(const char *name)
{
    for (int i = 0; i < NPROPS; i++)
        if (!strcasecmp(prop_names[i], name))
            return i;
    return -1;
}

static as_val clip_prop(qt_flash *f, int32_t k, int i)
{
    fl_clip *c = &f->clips[k];
    fl_place *p = fl_place_of_clip(f, k);
    fl_matrix m = p ? p->m : (fl_matrix){ 1, 0, 0, 1, 0, 0 };
    switch (i) {
    case 0: return num(m.tx / 20);
    case 1: return num(m.ty / 20);
    case 2: return num(hypot(m.a, m.b) * 100);
    case 3: return num(hypot(m.c, m.d) * 100);
    case 4: return num(c->frame);
    case 5:
    case 12: return num(f->tls[c->tl].nframes);
    case 6: return num(p ? p->cx.mul[3] * 100 : 100);
    case 7: return boolean(p ? p->visible : true);
    case 8:
    case 9: {
        float b[4] = { 1e30f, -1e30f, 1e30f, -1e30f };
        if (!fl_clip_bounds(f, k, m, b))
            return num(0);
        return num(i == 8 ? (b[1] - b[0]) / 20 : (b[3] - b[2]) / 20);
    }
    case 10: return num(atan2(m.b, m.a) * 180 / M_PI);
    case 11: {
        char *s = clip_path(f, k, true);
        as_val v = fla_string(f, s);
        bb_free(s);
        return v;
    }
    case 13: return fla_string(f, c->name);
    case 14: return fla_string(f, "");
    case 15: return fla_string(f, "");
    case 16:
    case 17: return num(1);
    case 18: return num(5);
    case 19: return fla_string(f, "HIGH");
    case 20:
    case 21: {
        fl_matrix inv = fl_invert(fl_clip_world(f, k));
        double x = inv.a * f->mx + inv.c * f->my + inv.tx, y = inv.b * f->mx + inv.d * f->my + inv.ty;
        return num(round((i == 20 ? x : y) / 20));
    }
    }
    return undef();
}

static void set_clip_prop(qt_flash *f, int32_t k, int i, as_val v)
{
    fl_place *p = fl_place_of_clip(f, k);
    double n = to_num(f, v);
    if (i == 13) {
        char *s = fla_to_cstr(f, v);
        snprintf(f->clips[k].name, sizeof f->clips[k].name, "%s", s);
        if (p)
            snprintf(p->name, sizeof p->name, "%s", s);
        bb_free(s);
        return;
    }
    if (!p || (isnan(n) && i != 7))
        return;
    fl_matrix *m = &p->m;
    double sx = hypot(m->a, m->b), sy = hypot(m->c, m->d), rot = atan2(m->b, m->a);
    switch (i) {
    case 0: m->tx = n * 20; break;
    case 1: m->ty = n * 20; break;
    case 2:
        if (sx > 1e-9) {
            m->a *= n / 100 / sx, m->b *= n / 100 / sx;
        } else {
            m->a = n / 100 * cos(rot), m->b = n / 100 * sin(rot);
        }
        break;
    case 3:
        if (sy > 1e-9) {
            m->c *= n / 100 / sy, m->d *= n / 100 / sy;
        } else {
            m->c = -n / 100 * sin(rot), m->d = n / 100 * cos(rot);
        }
        break;
    case 6: p->cx.mul[3] = (float)(n / 100); break;
    case 7: p->visible = to_bool(f, v); break;
    case 8:
    case 9: {
        float b[4] = { 1e30f, -1e30f, 1e30f, -1e30f };
        if (!fl_clip_bounds(f, k, *m, b))
            break;
        double cur = i == 8 ? (b[1] - b[0]) / 20 : (b[3] - b[2]) / 20;
        if (cur <= 0)
            break;
        double s = n / cur;
        if (i == 8)
            m->a *= s, m->b *= s;
        else
            m->c *= s, m->d *= s;
        break;
    }
    case 10: {
        double r = n * M_PI / 180;
        m->a = sx * cos(r), m->b = sx * sin(r);
        m->c = -sy * sin(r), m->d = sy * cos(r);
        break;
    }
    default: return;
    }
    p->scripted = true;
    f->changed = true;
}

/* ---- Contexts ---- */

typedef struct {
    int32_t target, base;
    int32_t scope;          /* the activation, -1 none */
    int32_t with[16];
    int nwith;
    int32_t pool;
    as_val regs[4];
    as_val self;
    as_val ret;
    bool returned;
    int ops;
} ctx;

static void exec(qt_flash *f, ctx *x, uint32_t off, uint32_t len);

int32_t fla_clip_of_path(qt_flash *f, int32_t from, const char *path)
{
    if (!path)
        return -1;
    int32_t k = from;
    const char *p = path;
    if (*p == '/') {
        k = 0;
        p++;
    }
    char seg[64];
    while (*p) {
        size_t n = strcspn(p, "/.:");
        if (n == 0) {
            if (p[0] == '.' && p[1] == '.') {
                k = k >= 0 && f->clips[k].parent >= 0 ? f->clips[k].parent : -1;
                p += 2;
            } else {
                p++;
            }
            if (k < 0)
                return -1;
            continue;
        }
        snprintf(seg, sizeof seg, "%.*s", (int)n, p);
        p += n;
        if (!strcasecmp(seg, "_root") || !strncasecmp(seg, "_level", 6))
            k = 0;
        else if (!strcasecmp(seg, "_parent"))
            k = k >= 0 ? f->clips[k].parent : -1;
        else if (!strcasecmp(seg, "this"))
            ;
        else {
            int32_t c = fl_child_named(f, k, seg);
            if (c < 0) {
                /* a variable naming a clip */
                as_val v = fla_obj_get(f, f->clips[k].vars, seg);
                c = clip_of_val(f, v);
                if (c < 0 && v.t == AV_STR) {
                    char path2[256];
                    snprintf(path2, sizeof path2, "%s", str_of(f, v.r));
                    c = fla_clip_of_path(f, k, path2);
                }
            }
            k = c;
        }
        if (k < 0)
            return -1;
        if (*p == ':')
            break;
    }
    return k;
}

static as_val clip_member(qt_flash *f, int32_t k, const char *name)
{
    int i = prop_index(name);
    if (i >= 0)
        return clip_prop(f, k, i);
    int32_t c = fl_child_named(f, k, name);
    if (c >= 0)
        return clipv(f, c);
    if (!strcasecmp(name, "_parent"))
        return clipv(f, f->clips[k].parent);
    if (!strcasecmp(name, "_root") || !strcasecmp(name, "_level0"))
        return clipv(f, 0);
    return fla_obj_get(f, f->clips[k].vars, name);
}

static int32_t proto_of_prim(qt_flash *f, as_val v)
{
    switch (v.t) {
    case AV_STR: return f->proto_string;
    case AV_NUM: return f->proto_number;
    case AV_BOOL: return f->proto_boolean;
    default: return -1;
    }
}

static as_val member(qt_flash *f, as_val o, const char *name)
{
    if (o.t == AV_CLIP) {
        int32_t k = clip_of_val(f, o);
        return k >= 0 ? clip_member(f, k, name) : undef();
    }
    if (o.t == AV_OBJ) {
        as_obj *ob = obj(f, o.r);
        if (ob && ob->kind == OB_FUNC && !strcasecmp(name, "prototype") && !own(f, o.r, "prototype")) {
            int32_t pr = fla_new_object(f, f->proto_object);
            fla_obj_set(f, o.r, "prototype", objv(pr));
            set_hidden(f, pr, "constructor", o);
        }
        if (ob && ob->kind == OB_BOXED && ob->prim.t == AV_STR && !strcasecmp(name, "length"))
            return num(f->strs[ob->prim.r].len);
        return fla_obj_get(f, o.r, name);
    }
    if (o.t == AV_STR && !strcasecmp(name, "length"))
        return num(f->strs[o.r].len);
    int32_t pr = proto_of_prim(f, o);
    return pr >= 0 ? fla_obj_get(f, pr, name) : undef();
}

static void set_member(qt_flash *f, as_val o, const char *name, as_val v)
{
    if (o.t == AV_CLIP) {
        int32_t k = clip_of_val(f, o);
        if (k < 0)
            return;
        int i = prop_index(name);
        if (i >= 0)
            set_clip_prop(f, k, i, v);
        else {
            fla_obj_set(f, f->clips[k].vars, name, v);
            f->changed = true;
        }
        return;
    }
    if (o.t == AV_OBJ)
        fla_obj_set(f, o.r, name, v);
}

/* A dotted path's object ("a.b.c" without its last part), from the scope. */
static as_val get_var(qt_flash *f, ctx *x, const char *name);

static as_val scope_lookup(qt_flash *f, ctx *x, const char *name, bool *found)
{
    *found = true;
    if (!strcasecmp(name, "this"))
        return x->self.t != AV_UNDEF ? x->self : clipv(f, x->target);
    if (!strcasecmp(name, "_root") || !strcasecmp(name, "_level0"))
        return clipv(f, 0);
    if (!strcasecmp(name, "_global"))
        return objv(f->global);
    if (!strcasecmp(name, "_parent"))
        return x->target >= 0 ? clipv(f, f->clips[x->target].parent) : undef();
    for (int i = x->nwith - 1; i >= 0; i--) {
        as_val w = x->with[i] >= 0 ? objv(x->with[i]) : undef();
        if (x->with[i] < -1)
            w = clipv(f, -x->with[i] - 2);
        if (w.t == AV_CLIP) {
            int32_t k = clip_of_val(f, w);
            if (k >= 0 && (prop_index(name) >= 0 || fl_child_named(f, k, name) >= 0 ||
                           own(f, f->clips[k].vars, name)))
                return clip_member(f, k, name);
        } else if (w.t == AV_OBJ && (own(f, w.r, name) || (obj(f, w.r) && obj(f, w.r)->kind == OB_ARRAY &&
                                                            !strcasecmp(name, "length")))) {
            return fla_obj_get(f, w.r, name);
        }
    }
    for (int32_t s = x->scope, guard = 0; s >= 0 && guard < 64; guard++) {
        if (own(f, s, name))
            return fla_obj_get(f, s, name);
        if (!strcasecmp(name, "arguments") && own(f, s, "arguments"))
            return fla_obj_get(f, s, "arguments");
        s = obj(f, s) ? obj(f, s)->scope : -1;
    }
    if (x->target >= 0 && x->target < f->nclips && f->clips[x->target].used) {
        int32_t k = x->target;
        if (prop_index(name) >= 0 || fl_child_named(f, k, name) >= 0 || own(f, f->clips[k].vars, name))
            return clip_member(f, k, name);
    }
    if (own(f, f->global, name))
        return fla_obj_get(f, f->global, name);
    *found = false;
    return undef();
}

static as_val get_var(qt_flash *f, ctx *x, const char *name)
{
    /* slash paths: "/a/b:v", "a:v", "/a/b" */
    const char *colon = strrchr(name, ':');
    if (colon || name[0] == '/' || (strchr(name, '/') && !strchr(name, '.'))) {
        if (colon) {
            char path[512];
            snprintf(path, sizeof path, "%.*s", (int)(colon - name), name);
            int32_t k = path[0] ? fla_clip_of_path(f, x->target, path) : x->target;
            return k >= 0 ? clip_member(f, k, colon + 1) : undef();
        }
        int32_t k = fla_clip_of_path(f, x->target, name);
        return clipv(f, k);
    }
    /* dot paths: each part a member of the last */
    if (strchr(name, '.') && !(isdigit((unsigned char)name[0]) || name[0] == '.')) {
        char part[256];
        const char *p = name;
        size_t n = strcspn(p, ".");
        snprintf(part, sizeof part, "%.*s", (int)n, p);
        bool found;
        as_val v = scope_lookup(f, x, part, &found);
        p += n;
        while (*p == '.') {
            p++;
            n = strcspn(p, ".");
            snprintf(part, sizeof part, "%.*s", (int)n, p);
            v = member(f, v, part);
            p += n;
        }
        return v;
    }
    bool found;
    return scope_lookup(f, x, name, &found);
}

static void set_var(qt_flash *f, ctx *x, const char *name, as_val v)
{
    const char *colon = strrchr(name, ':');
    if (colon) {
        char path[512];
        snprintf(path, sizeof path, "%.*s", (int)(colon - name), name);
        int32_t k = path[0] ? fla_clip_of_path(f, x->target, path) : x->target;
        if (k >= 0)
            set_member(f, clipv(f, k), colon + 1, v);
        return;
    }
    const char *dot = strrchr(name, '.');
    if (dot && dot != name) {
        char path[512];
        snprintf(path, sizeof path, "%.*s", (int)(dot - name), name);
        as_val o = get_var(f, x, path);
        set_member(f, o, dot + 1, v);
        return;
    }
    for (int i = x->nwith - 1; i >= 0; i--) {
        if (x->with[i] >= 0 && own(f, x->with[i], name)) {
            fla_obj_set(f, x->with[i], name, v);
            return;
        }
        if (x->with[i] < -1) {
            int32_t k = -x->with[i] - 2;
            if (k < f->nclips && f->clips[k].used && (prop_index(name) >= 0 || own(f, f->clips[k].vars, name))) {
                set_member(f, clipv(f, k), name, v);
                return;
            }
        }
    }
    for (int32_t s = x->scope, guard = 0; s >= 0 && guard < 64; guard++) {
        if (own(f, s, name)) {
            fla_obj_set(f, s, name, v);
            return;
        }
        s = obj(f, s) ? obj(f, s)->scope : -1;
    }
    if (x->target >= 0 && x->target < f->nclips && f->clips[x->target].used)
        set_member(f, clipv(f, x->target), name, v);
}

as_val fla_get_path_var(qt_flash *f, int32_t clip, const char *name)
{
    ctx x = { 0 };
    x.target = x.base = clip;
    x.scope = x.pool = -1;
    x.self = clipv(f, clip);
    return get_var(f, &x, name);
}

void fla_set_path_var(qt_flash *f, int32_t clip, const char *name, as_val v)
{
    ctx x = { 0 };
    x.target = x.base = clip;
    x.scope = x.pool = -1;
    x.self = clipv(f, clip);
    set_var(f, &x, name, v);
}

/* ---- Movie control ---- */

static void clip_goto(qt_flash *f, int32_t k, int frame, bool play)
{
    if (k < 0)
        return;
    if (k == 0) {
        fl_request(f, QT_FLASH_GOTO, frame, NULL, NULL);
        fl_request(f, play ? QT_FLASH_PLAY : QT_FLASH_STOP, 0, NULL, NULL);
    }
    fl_clip_goto(f, k, frame, play);
}

static void clip_play(qt_flash *f, int32_t k, bool play)
{
    if (k < 0 || !f->clips[k].used)
        return;
    f->clips[k].playing = play;
    if (k == 0)
        fl_request(f, play ? QT_FLASH_PLAY : QT_FLASH_STOP, 0, NULL, NULL);
}

/* A frame by number (1-based) or label, or "clip:frame". */
static void goto_value(qt_flash *f, ctx *x, as_val v, bool play, int bias)
{
    int32_t k = x->target;
    if (v.t == AV_NUM || v.t == AV_BOOL) {
        clip_goto(f, k, (int)v.n + bias, play);
        return;
    }
    char *s = fla_to_cstr(f, v);
    char *colon = strrchr(s, ':');
    const char *fr = s;
    if (colon) {
        *colon = 0;
        k = fla_clip_of_path(f, x->target, s);
        fr = colon + 1;
    }
    if (k >= 0) {
        double n = str_number(fr);
        int frame = !isnan(n) ? (int)n : fl_frame_of_label(f, f->clips[k].tl, fr);
        if (frame > 0)
            clip_goto(f, k, frame + (isnan(n) ? 0 : bias), play);
    }
    bb_free(s);
}

static void get_url(qt_flash *f, int32_t clip, const char *url, const char *target)
{
    if (!strncasecmp(url, "FSCommand:", 10)) {
        LOGF(LOG_UNIMPL, "Flash: fscommand %s (%s) for the program\n", url + 10, target);
        fl_request(f, QT_FLASH_URL, 0, url, target);
        return;
    }
    if (!strncasecmp(target, "_level", 6) || (target[0] && fla_clip_of_path(f, clip, target) >= 0 &&
                                              strncasecmp(target, "_blank", 6) && strncasecmp(target, "_self", 5))) {
        LOGF(LOG_UNIMPL, "Flash: loadMovie %s into %s not done (no loading of movies)\n", url, target);
        return;
    }
    fl_request(f, QT_FLASH_URL, 0, url, target);
}

/* ---- Calls ---- */

static as_val native(qt_flash *f, int id, as_val self, const as_val *a, int n, bool construct);

static as_val call_value(qt_flash *f, as_val fn, as_val self, const as_val *args, int nargs)
{
    as_obj *o = fn.t == AV_OBJ ? obj(f, fn.r) : NULL;
    if (!o)
        return undef();
    if (o->kind == OB_NATIVE)
        return native(f, o->native, self, args, nargs, false);
    if (o->kind != OB_FUNC || f->depth >= MAX_CALL_DEPTH)
        return undef();
    int32_t act = fla_new_object(f, -1);
    if (act < 0)
        return undef();
    o = obj(f, fn.r);
    f->objs[act].kind = OB_SCOPE;
    f->objs[act].scope = o->scope;
    int32_t args_arr = new_array(f);
    for (int i = 0; i < nargs; i++)
        push_el(f, args_arr, args[i]);
    o = obj(f, fn.r);
    for (int i = 0; i < o->nparams; i++) {
        fla_obj_set(f, act, str_of(f, o->params[i]), i < nargs ? args[i] : undef());
        o = obj(f, fn.r);
    }
    fla_obj_set(f, act, "arguments", objv(args_arr));
    fla_obj_set(f, args_arr, "callee", fn);
    o = obj(f, fn.r);
    ctx x = { 0 };
    int32_t home = o->clip >= 0 && o->clip < f->nclips && f->clips[o->clip].used && f->clips[o->clip].gen == o->clip_gen
                       ? o->clip
                       : 0;
    int32_t sk = clip_of_val(f, self);
    x.target = x.base = sk >= 0 ? sk : home;
    x.scope = act;
    x.pool = o->pool;
    x.self = self;
    uint32_t off = o->off, len = o->len;
    int sp = f->sp;
    f->depth++;
    exec(f, &x, off, len);
    f->depth--;
    f->sp = sp;
    return x.returned ? x.ret : undef();
}

static as_val construct(qt_flash *f, as_val fn, const as_val *args, int nargs)
{
    as_obj *o = fn.t == AV_OBJ ? obj(f, fn.r) : NULL;
    if (!o)
        return undef();
    if (o->kind == OB_NATIVE)
        return native(f, o->native, undef(), args, nargs, true);
    as_val pr = member(f, fn, "prototype");
    int32_t k = fla_new_object(f, pr.t == AV_OBJ ? pr.r : f->proto_object);
    if (k < 0)
        return undef();
    set_hidden(f, k, "constructor", fn);
    as_val r = call_value(f, fn, objv(k), args, nargs);
    return r.t == AV_OBJ ? r : objv(k);
}

static int pop_args(qt_flash *f, as_val *args, int max)
{
    double nd = to_num4(f, pop(f));
    int n = nd > 0 ? (int)nd : 0;
    for (int i = 0; i < n; i++) {
        as_val v = pop(f);
        if (i < max)
            args[i] = v;
    }
    return n < max ? n : max;
}

/* A frame's actions run where it is (Call). */
static void call_frame(qt_flash *f, ctx *x, as_val v)
{
    int32_t k = x->target;
    int frame = 0;
    if (v.t == AV_NUM) {
        frame = (int)v.n;
    } else {
        char *s = fla_to_cstr(f, v);
        char *colon = strrchr(s, ':');
        const char *fr = s;
        if (colon) {
            *colon = 0;
            k = fla_clip_of_path(f, x->target, s);
            fr = colon + 1;
        }
        if (k >= 0) {
            double n = str_number(fr);
            frame = !isnan(n) ? (int)n : fl_frame_of_label(f, f->clips[k].tl, fr);
        }
        bb_free(s);
    }
    if (k < 0 || frame < 1 || frame > f->tls[f->clips[k].tl].nframes || f->depth >= MAX_CALL_DEPTH)
        return;
    const fl_timeline *tl = &f->tls[f->clips[k].tl];
    uint32_t at = tl->frame_off[frame - 1], end = tl->end;
    while (at + 2 <= end) {
        uint16_t h = (uint16_t)(f->swf[at] | f->swf[at + 1] << 8);
        at += 2;
        uint32_t code = h >> 6, len = h & 63;
        if (len == 63 && at + 4 <= end) {
            len = (uint32_t)f->swf[at] | (uint32_t)f->swf[at + 1] << 8 | (uint32_t)f->swf[at + 2] << 16 |
                  (uint32_t)f->swf[at + 3] << 24;
            at += 4;
        }
        if (code == 0 || code == 1 || len > end - at)
            break;
        if (code == 12) {
            ctx y = { 0 };
            y.target = y.base = k;
            y.scope = y.pool = -1;
            y.self = clipv(f, k);
            int sp = f->sp;
            f->depth++;
            exec(f, &y, at, len);
            f->depth--;
            f->sp = sp;
        }
        at += len;
    }
}

/* ---- The interpreter ---- */

static uint16_t rd16le(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32le(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static as_val pool_str(qt_flash *f, ctx *x, int i)
{
    as_obj *p = obj(f, x->pool);
    if (!p || i >= p->nel)
        return undef();
    return p->el[i];
}

static void trace_out(qt_flash *f, const char *s)
{
    LOGF(LOG_DEBUGGER, "Flash trace: %s\n", s);
    size_t n = strlen(s);
    if (f->trace_len + n + 2 > 65536)
        return;
    char *g = bb_realloc(f->trace, f->trace_len + n + 2, BB_BYTES);
    if (!g)
        return;
    f->trace = g;
    memcpy(g + f->trace_len, s, n);
    g[f->trace_len + n] = '\n';
    g[f->trace_len + n + 1] = 0;
    f->trace_len += (uint32_t)n + 1;
}

static double compare(qt_flash *f, as_val a, as_val b)
{
    /* a < b: 1, not: 0, NaN: undefined (-1) */
    if (a.t == AV_STR && b.t == AV_STR)
        return strcmp(str_of(f, a.r), str_of(f, b.r)) < 0;
    double x = to_num(f, a), y = to_num(f, b);
    if (isnan(x) || isnan(y))
        return -1;
    return x < y;
}

static as_val add2(qt_flash *f, as_val a, as_val b)
{
    bool sa = a.t == AV_STR || (a.t == AV_OBJ && !(obj(f, a.r) && obj(f, a.r)->kind == OB_BOXED &&
                                                   obj(f, a.r)->prim.t != AV_STR)) || a.t == AV_CLIP;
    bool sb = b.t == AV_STR || (b.t == AV_OBJ && !(obj(f, b.r) && obj(f, b.r)->kind == OB_BOXED &&
                                                   obj(f, b.r)->prim.t != AV_STR)) || b.t == AV_CLIP;
    if (sa || sb) {
        char *x = fla_to_cstr(f, a), *y = fla_to_cstr(f, b);
        size_t n1 = strlen(x), n2 = strlen(y);
        char *c = bb_malloc(n1 + n2 + 1, BB_BYTES);
        as_val r = undef();
        if (c) {
            memcpy(c, x, n1);
            memcpy(c + n1, y, n2 + 1);
            r = strn(f, c, n1 + n2);
        }
        bb_free(c), bb_free(x), bb_free(y);
        return r;
    }
    return num(to_num(f, a) + to_num(f, b));
}

static as_val flash4_bool(qt_flash *f, bool b) { return f->version >= 5 ? boolean(b) : num(b); }

static as_val define_function(qt_flash *f, ctx *x, const uint8_t *d, uint32_t dl, uint32_t code_at, char *name,
                              size_t nsz, uint32_t *code_len)
{
    uint32_t i = 0;
    size_t k = 0;
    while (i < dl && d[i]) {
        if (k + 1 < nsz)
            name[k++] = (char)d[i];
        i++;
    }
    name[k] = 0;
    i++;
    int np = i + 2 <= dl ? rd16le(d + i) : 0;
    i += 2;
    int32_t fn = fla_new_object(f, f->proto_function);
    if (fn < 0) {
        *code_len = 0;
        return undef();
    }
    int32_t *params = np ? bb_calloc((size_t)np, sizeof *params, BB_BYTES) : NULL;
    for (int p = 0; p < np && i < dl; p++) {
        uint32_t s = i;
        while (i < dl && d[i])
            i++;
        params[p] = str_new(f, (const char *)d + s, i - s);
        i++;
    }
    *code_len = i + 2 <= dl ? rd16le(d + i) : 0;
    as_obj *o = obj(f, fn);
    o->kind = OB_FUNC;
    o->params = params;
    o->nparams = np;
    o->off = code_at;
    o->len = *code_len;
    o->pool = x->pool;
    o->scope = x->scope;
    o->clip = x->target;
    o->clip_gen = x->target >= 0 && x->target < f->nclips ? f->clips[x->target].gen : 0;
    int32_t pr = fla_new_object(f, f->proto_object);
    fla_obj_set(f, fn, "prototype", objv(pr));
    set_hidden(f, pr, "constructor", objv(fn));
    return objv(fn);
}

static void exec(qt_flash *f, ctx *x, uint32_t off, uint32_t len)
{
    const uint8_t *code = f->swf;
    uint32_t pc = off, end = off + len;
    if (end > f->len)
        end = f->len;
    as_val args[64];
    while (pc < end && !x->returned) {
        if (++x->ops > MAX_OPS) {
            LOGF(LOG_UNIMPL, "Flash: a script ran too long and was stopped\n");
            x->returned = true;
            return;
        }
        uint8_t op = code[pc];
        if (!op)
            break;
        uint32_t dl = 0, data = pc + 1;
        if (op & 0x80) {
            if (pc + 3 > end)
                break;
            dl = rd16le(code + pc + 1);
            data = pc + 3;
            if (data + dl > end)
                break;
        }
        uint32_t next = data + dl;
        const uint8_t *d = code + data;
        int32_t tgt = x->target;
        switch (op) {
        /* Flash 3 */
        case 0x04: /* NextFrame */
            if (tgt >= 0)
                clip_goto(f, tgt, f->clips[tgt].frame + 1, false);
            break;
        case 0x05: /* PreviousFrame */
            if (tgt >= 0)
                clip_goto(f, tgt, f->clips[tgt].frame - 1, false);
            break;
        case 0x06: clip_play(f, tgt, true); break;
        case 0x07: clip_play(f, tgt, false); break;
        case 0x08: /* ToggleQuality */
            break;
        case 0x09: /* StopSounds */
            fls_stop(f, -1, -1, true);
            break;
        case 0x81: /* GotoFrame */
            if (dl >= 2)
                clip_goto(f, tgt, rd16le(d) + 1, false);
            break;
        case 0x83: { /* GetURL */
            char url[512], target[128];
            snprintf(url, sizeof url, "%.*s", (int)strnlen((const char *)d, dl), (const char *)d);
            size_t ul = strnlen((const char *)d, dl);
            snprintf(target, sizeof target, "%.*s", ul + 1 < dl ? (int)strnlen((const char *)d + ul + 1, dl - ul - 1) : 0,
                     (const char *)d + ul + 1);
            get_url(f, tgt, url, target);
            break;
        }
        case 0x8A: /* WaitForFrame: everything is loaded */
        case 0x8D: /* WaitForFrame2 */
            if (op == 0x8D)
                pop(f);
            break;
        case 0x8B: { /* SetTarget */
            char name[256];
            snprintf(name, sizeof name, "%.*s", (int)strnlen((const char *)d, dl), (const char *)d);
            x->target = name[0] ? fla_clip_of_path(f, x->base, name) : x->base;
            if (x->target < 0) {
                LOGF(LOG_UNIMPL, "Flash: no target %s\n", name);
                x->target = x->base;
            }
            break;
        }
        case 0x8C: { /* GoToLabel */
            char label[256];
            snprintf(label, sizeof label, "%.*s", (int)strnlen((const char *)d, dl), (const char *)d);
            int fr = tgt >= 0 ? fl_frame_of_label(f, f->clips[tgt].tl, label) : 0;
            if (fr)
                clip_goto(f, tgt, fr, false);
            break;
        }
        /* Flash 4: the stack */
        case 0x96: { /* Push */
            uint32_t i = 0;
            while (i < dl) {
                uint8_t t = d[i++];
                switch (t) {
                case 0: {
                    size_t n = strnlen((const char *)d + i, dl - i);
                    push(f, strn(f, (const char *)d + i, n));
                    i += (uint32_t)n + 1;
                    break;
                }
                case 1: {
                    uint32_t w = i + 4 <= dl ? rd32le(d + i) : 0;
                    float fv;
                    memcpy(&fv, &w, 4);
                    push(f, num(fv));
                    i += 4;
                    break;
                }
                case 2: push(f, null_v()); break;
                case 3: push(f, undef()); break;
                case 4: push(f, i < dl && d[i] < 4 ? x->regs[d[i]] : undef()); i++; break;
                case 5: push(f, boolean(i < dl && d[i])); i++; break;
                case 6: {
                    uint64_t w = i + 8 <= dl ? (uint64_t)rd32le(d + i) << 32 | rd32le(d + i + 4) : 0;
                    double dv;
                    memcpy(&dv, &w, 8);
                    push(f, num(dv));
                    i += 8;
                    break;
                }
                case 7: push(f, num(i + 4 <= dl ? (int32_t)rd32le(d + i) : 0)); i += 4; break;
                case 8: push(f, pool_str(f, x, i < dl ? d[i] : 0)); i++; break;
                case 9: push(f, pool_str(f, x, i + 2 <= dl ? rd16le(d + i) : 0)); i += 2; break;
                default: i = dl; break;
                }
            }
            break;
        }
        case 0x17: pop(f); break;
        case 0x0A: { as_val a = pop(f), b = pop(f); push(f, num(to_num4(f, b) + to_num4(f, a))); break; }
        case 0x0B: { as_val a = pop(f), b = pop(f); push(f, num(to_num4(f, b) - to_num4(f, a))); break; }
        case 0x0C: { as_val a = pop(f), b = pop(f); push(f, num(to_num4(f, b) * to_num4(f, a))); break; }
        case 0x0D: { /* Divide */
            as_val a = pop(f), b = pop(f);
            double y = to_num4(f, a);
            if (y == 0 && f->version < 5)
                push(f, fla_string(f, "#ERROR#"));
            else
                push(f, num(to_num4(f, b) / y));
            break;
        }
        case 0x0E: { as_val a = pop(f), b = pop(f); push(f, flash4_bool(f, to_num4(f, b) == to_num4(f, a))); break; }
        case 0x0F: { as_val a = pop(f), b = pop(f); push(f, flash4_bool(f, to_num4(f, b) < to_num4(f, a))); break; }
        case 0x10: { as_val a = pop(f), b = pop(f); push(f, flash4_bool(f, to_bool(f, b) && to_bool(f, a))); break; }
        case 0x11: { as_val a = pop(f), b = pop(f); push(f, flash4_bool(f, to_bool(f, b) || to_bool(f, a))); break; }
        case 0x12: push(f, flash4_bool(f, !to_bool(f, pop(f)))); break;
        case 0x13: { /* StringEquals */
            char *a = pop_str(f), *b = pop_str(f);
            push(f, flash4_bool(f, !strcmp(a, b)));
            bb_free(a), bb_free(b);
            break;
        }
        case 0x29: { /* StringLess */
            char *a = pop_str(f), *b = pop_str(f);
            push(f, flash4_bool(f, strcmp(b, a) < 0));
            bb_free(a), bb_free(b);
            break;
        }
        case 0x68: { /* StringGreater */
            char *a = pop_str(f), *b = pop_str(f);
            push(f, boolean(strcmp(b, a) > 0));
            bb_free(a), bb_free(b);
            break;
        }
        case 0x14: /* StringLength */
        case 0x31: { /* MBStringLength */
            char *s = pop_str(f);
            push(f, num((double)strlen(s)));
            bb_free(s);
            break;
        }
        case 0x15: /* StringExtract(string, index, count) */
        case 0x35: {
            double cnt = to_num4(f, pop(f)), idx = to_num4(f, pop(f));
            char *s = pop_str(f);
            long n = (long)strlen(s), i0 = (long)idx - 1, c = (long)cnt;
            if (i0 < 0)
                i0 = 0;
            if (i0 > n)
                i0 = n;
            if (c < 0 || i0 + c > n)
                c = n - i0;
            push(f, strn(f, s + i0, (size_t)c));
            bb_free(s);
            break;
        }
        case 0x21: { /* StringAdd */
            as_val a = pop(f), b = pop(f);
            push(f, add2(f, str_val(f, b), str_val(f, a)));
            break;
        }
        case 0x18: { double v = to_num4(f, pop(f)); push(f, num(trunc(v))); break; }
        case 0x32: /* CharToAscii */
        case 0x36: {
            char *s = pop_str(f);
            push(f, num((uint8_t)s[0]));
            bb_free(s);
            break;
        }
        case 0x33: /* AsciiToChar */
        case 0x37: {
            char c = (char)to_int32(to_num4(f, pop(f)));
            push(f, strn(f, &c, c ? 1 : 0));
            break;
        }
        case 0x99: { /* Jump */
            int16_t o = (int16_t)(dl >= 2 ? rd16le(d) : 0);
            next = (uint32_t)((int64_t)next + o);
            break;
        }
        case 0x9D: { /* If */
            int16_t o = (int16_t)(dl >= 2 ? rd16le(d) : 0);
            if (to_bool(f, pop(f)))
                next = (uint32_t)((int64_t)next + o);
            break;
        }
        case 0x9E: call_frame(f, x, pop(f)); break;
        case 0x1C: { /* GetVariable */
            char *name = pop_str(f);
            push(f, get_var(f, x, name));
            bb_free(name);
            break;
        }
        case 0x1D: { /* SetVariable */
            as_val v = pop(f);
            char *name = pop_str(f);
            set_var(f, x, name, v);
            bb_free(name);
            break;
        }
        case 0x9A: { /* GetURL2 */
            uint8_t flags = dl ? d[0] : 0;
            char *target = pop_str(f), *url = pop_str(f);
            if (flags & 0x80) {
                LOGF(LOG_UNIMPL, "Flash: loadVariables %s not done (no network here)\n", url);
            } else if (flags & 0x40) {
                LOGF(LOG_UNIMPL, "Flash: loadMovie %s into %s not done\n", url, target);
            } else {
                get_url(f, tgt, url, target);
            }
            bb_free(target), bb_free(url);
            break;
        }
        case 0x9F: { /* GotoFrame2 */
            uint8_t flags = dl ? d[0] : 0;
            int bias = (flags & 2) && dl >= 3 ? rd16le(d + 1) : 0;
            goto_value(f, x, pop(f), flags & 1, bias);
            break;
        }
        case 0x20: { /* SetTarget2 */
            as_val v = pop(f);
            int32_t k = clip_of_val(f, v);
            if (k < 0) {
                char *s = fla_to_cstr(f, v);
                k = s[0] ? fla_clip_of_path(f, x->base, s) : x->base;
                bb_free(s);
            }
            x->target = k >= 0 ? k : x->base;
            break;
        }
        case 0x22: { /* GetProperty */
            int i = (int)to_num4(f, pop(f));
            as_val t = pop(f);
            int32_t k = clip_of_val(f, t);
            if (k < 0) {
                char *s = fla_to_cstr(f, t);
                k = s[0] ? fla_clip_of_path(f, tgt, s) : tgt;
                bb_free(s);
            }
            push(f, k >= 0 && i >= 0 && i < NPROPS ? clip_prop(f, k, i) : undef());
            break;
        }
        case 0x23: { /* SetProperty */
            as_val v = pop(f);
            int i = (int)to_num4(f, pop(f));
            as_val t = pop(f);
            int32_t k = clip_of_val(f, t);
            if (k < 0) {
                char *s = fla_to_cstr(f, t);
                k = s[0] ? fla_clip_of_path(f, tgt, s) : tgt;
                bb_free(s);
            }
            if (k >= 0 && i >= 0 && i < NPROPS)
                set_clip_prop(f, k, i, v);
            break;
        }
        case 0x24: { /* CloneSprite(source, name, depth) */
            double depth = to_num4(f, pop(f));
            char *name = pop_str(f);
            as_val src = pop(f);
            int32_t k = clip_of_val(f, src);
            if (k < 0) {
                char *s = fla_to_cstr(f, src);
                k = fla_clip_of_path(f, tgt, s);
                bb_free(s);
            }
            if (k > 0)
                fl_duplicate(f, k, name, (int32_t)depth);
            bb_free(name);
            break;
        }
        case 0x25: { /* RemoveSprite */
            as_val t = pop(f);
            int32_t k = clip_of_val(f, t);
            if (k < 0) {
                char *s = fla_to_cstr(f, t);
                k = fla_clip_of_path(f, tgt, s);
                bb_free(s);
            }
            if (k > 0)
                fl_remove_clip(f, k);
            break;
        }
        case 0x27: { /* StartDrag(target, lock, constrain[, x1, y1, x2, y2]) */
            as_val t = pop(f);
            bool lock = to_bool(f, pop(f)), constrain = to_bool(f, pop(f));
            double r[4] = { 0, 0, 0, 0 };
            if (constrain) {
                r[3] = to_num4(f, pop(f)), r[2] = to_num4(f, pop(f));
                r[1] = to_num4(f, pop(f)), r[0] = to_num4(f, pop(f));
            }
            int32_t k = clip_of_val(f, t);
            if (k < 0) {
                char *s = fla_to_cstr(f, t);
                k = s[0] ? fla_clip_of_path(f, tgt, s) : tgt;
                bb_free(s);
            }
            fl_place *p = fl_place_of_clip(f, k);
            if (p) {
                f->drag = k;
                f->drag_gen = f->clips[k].gen;
                f->drag_lock = lock;
                f->drag_constrain = constrain;
                for (int i = 0; i < 4; i++)
                    f->drag_rect[i] = r[i] * 20;
                fl_matrix inv = fl_invert(fl_clip_world(f, f->clips[k].parent));
                double lx = inv.a * f->mx + inv.c * f->my + inv.tx, ly = inv.b * f->mx + inv.d * f->my + inv.ty;
                f->drag_dx = lock ? 0 : p->m.tx - lx;
                f->drag_dy = lock ? 0 : p->m.ty - ly;
            }
            break;
        }
        case 0x28: f->drag = -1; break; /* EndDrag */
        case 0x26: { /* Trace */
            char *s = pop_str(f);
            trace_out(f, s);
            bb_free(s);
            break;
        }
        case 0x34: push(f, num((double)(tb_TickCount() - f->start_ticks) * 1000.0 / 60.0)); break;
        case 0x30: { /* RandomNumber */
            double m = to_num4(f, pop(f));
            f->rand = f->rand * 1103515245u + 12345u;
            push(f, num(m > 0 ? floor((f->rand >> 8) / 16777216.0 * m) : 0));
            break;
        }
        /* Flash 5 */
        case 0x88: { /* ConstantPool */
            int n = dl >= 2 ? rd16le(d) : 0;
            int32_t arr = new_array(f);
            uint32_t i = 2;
            for (int k = 0; k < n && i < dl; k++) {
                size_t sl = strnlen((const char *)d + i, dl - i);
                push_el(f, arr, strn(f, (const char *)d + i, sl));
                i += (uint32_t)sl + 1;
            }
            x->pool = arr;
            break;
        }
        case 0x9B: { /* DefineFunction */
            char name[128];
            uint32_t clen;
            as_val fn = define_function(f, x, d, dl, next, name, sizeof name, &clen);
            if (name[0]) {
                if (x->scope >= 0)
                    fla_obj_set(f, x->scope, name, fn);
                else
                    set_var(f, x, name, fn);
            } else {
                push(f, fn);
            }
            next += clen;
            break;
        }
        case 0x3C: { /* DefineLocal */
            as_val v = pop(f);
            char *name = pop_str(f);
            if (x->scope >= 0)
                fla_obj_set(f, x->scope, name, v);
            else
                set_var(f, x, name, v);
            bb_free(name);
            break;
        }
        case 0x41: { /* DefineLocal2 */
            char *name = pop_str(f);
            if (x->scope >= 0 && !own(f, x->scope, name))
                fla_obj_set(f, x->scope, name, undef());
            bb_free(name);
            break;
        }
        case 0x3A: { /* Delete(object, name) */
            char *name = pop_str(f);
            as_val o = pop(f);
            bool r = false;
            if (o.t == AV_OBJ)
                r = obj_delete(f, o.r, name);
            else if (o.t == AV_CLIP && clip_of_val(f, o) >= 0)
                r = obj_delete(f, f->clips[o.r].vars, name);
            push(f, boolean(r));
            bb_free(name);
            break;
        }
        case 0x3B: { /* Delete2 */
            char *name = pop_str(f);
            bool r = false;
            for (int32_t s = x->scope; s >= 0 && !r; s = obj(f, s) ? obj(f, s)->scope : -1)
                r = obj_delete(f, s, name);
            if (!r && x->target >= 0)
                r = obj_delete(f, f->clips[x->target].vars, name);
            push(f, boolean(r));
            bb_free(name);
            break;
        }
        case 0x46: /* Enumerate */
        case 0x55: { /* Enumerate2 */
            as_val o;
            if (op == 0x46) {
                char *name = pop_str(f);
                o = get_var(f, x, name);
                bb_free(name);
            } else {
                o = pop(f);
            }
            push(f, null_v());
            int32_t k = o.t == AV_OBJ ? o.r : clip_of_val(f, o) >= 0 ? f->clips[o.r].vars : -1;
            as_obj *ob = obj(f, k);
            if (ob && ob->kind == OB_ARRAY)
                for (int i = ob->nel - 1; i >= 0; i--) {
                    char b[16];
                    snprintf(b, sizeof b, "%d", i);
                    push(f, fla_string(f, b));
                }
            ob = obj(f, k);
            for (int i = 0; ob && i < ob->nprops; i++) {
                if (!(ob->props[i].flags & 1))
                    push(f, (as_val){ AV_STR, 0, ob->props[i].name });
                ob = obj(f, k);
            }
            if (o.t == AV_CLIP && clip_of_val(f, o) >= 0) {
                fl_clip *c = &f->clips[o.r];
                for (int i = 0; i < c->ndl; i++)
                    if (c->dl[i].clip >= 0 && c->dl[i].name[0]) {
                        push(f, fla_string(f, c->dl[i].name));
                        c = &f->clips[o.r];
                    }
            }
            break;
        }
        case 0x49: { as_val a = pop(f), b = pop(f); push(f, boolean(loose_equal(f, b, a))); break; }
        case 0x66: { as_val a = pop(f), b = pop(f); push(f, boolean(same(f, b, a))); break; }
        case 0x4E: { /* GetMember */
            as_val name = pop(f), o = pop(f);
            char *s = fla_to_cstr(f, name);
            push(f, member(f, o, s));
            bb_free(s);
            break;
        }
        case 0x4F: { /* SetMember */
            as_val v = pop(f), name = pop(f), o = pop(f);
            char *s = fla_to_cstr(f, name);
            set_member(f, o, s, v);
            bb_free(s);
            break;
        }
        case 0x42: { /* InitArray */
            int n = (int)to_num4(f, pop(f));
            int32_t arr = new_array(f);
            for (int i = 0; i < n; i++)
                push_el(f, arr, pop(f));
            push(f, objv(arr));
            break;
        }
        case 0x43: { /* InitObject */
            int n = (int)to_num4(f, pop(f));
            int32_t o = fla_new_object(f, f->proto_object);
            for (int i = 0; i < n; i++) {
                as_val v = pop(f);
                char *name = pop_str(f);
                fla_obj_set(f, o, name, v);
                bb_free(name);
            }
            push(f, objv(o));
            break;
        }
        case 0x3D: { /* CallFunction */
            char *name = pop_str(f);
            int n = pop_args(f, args, 64);
            as_val fn = get_var(f, x, name);
            as_val r = undef();
            if (fn.t == AV_OBJ)
                r = call_value(f, fn, undef(), args, n);
            else
                LOGF(LOG_UNIMPL, "Flash: no function %s\n", name);
            push(f, r);
            bb_free(name);
            break;
        }
        case 0x52: /* CallMethod */
        case 0x53: { /* NewMethod */
            as_val name = pop(f), o = pop(f);
            int n = pop_args(f, args, 64);
            char *s = name.t == AV_UNDEF ? dup("") : fla_to_cstr(f, name);
            as_val fn = s[0] ? member(f, o, s) : o;
            as_val r = undef();
            if (op == 0x53)
                r = construct(f, fn, args, n);
            else if (fn.t == AV_OBJ)
                r = call_value(f, fn, s[0] ? o : undef(), args, n);
            else
                LOGF(LOG_UNIMPL, "Flash: no method %s\n", s);
            push(f, r);
            bb_free(s);
            break;
        }
        case 0x40: { /* NewObject */
            char *name = pop_str(f);
            int n = pop_args(f, args, 64);
            as_val fn = get_var(f, x, name);
            push(f, construct(f, fn, args, n));
            bb_free(name);
            break;
        }
        case 0x45: { /* TargetPath */
            as_val v = pop(f);
            int32_t k = clip_of_val(f, v);
            if (k >= 0) {
                char *s = clip_path(f, k, false);
                push(f, fla_string(f, s));
                bb_free(s);
            } else {
                push(f, undef());
            }
            break;
        }
        case 0x94: { /* With */
            uint16_t size = dl >= 2 ? rd16le(d) : 0;
            as_val o = pop(f);
            if (x->nwith < 16 && (o.t == AV_OBJ || clip_of_val(f, o) >= 0)) {
                x->with[x->nwith++] = o.t == AV_OBJ ? o.r : -o.r - 2;
                exec(f, x, next, size);
                x->nwith--;
            }
            next += size;
            break;
        }
        case 0x4A: push(f, num(to_num(f, pop(f)))); break;
        case 0x4B: push(f, str_val(f, pop(f))); break;
        case 0x44: push(f, fla_string(f, type_of(f, pop(f)))); break;
        case 0x47: { as_val a = pop(f), b = pop(f); push(f, add2(f, b, a)); break; }
        case 0x48: { /* Less2 */
            as_val a = pop(f), b = pop(f);
            double r = compare(f, b, a);
            push(f, r < 0 ? undef() : boolean(r));
            break;
        }
        case 0x67: { /* Greater */
            as_val a = pop(f), b = pop(f);
            double r = compare(f, a, b);
            push(f, r < 0 ? undef() : boolean(r));
            break;
        }
        case 0x3F: { as_val a = pop(f), b = pop(f); push(f, num(fmod(to_num(f, b), to_num(f, a)))); break; }
        case 0x60: { int32_t a = to_int32(to_num(f, pop(f))), b = to_int32(to_num(f, pop(f))); push(f, num(b & a)); break; }
        case 0x61: { int32_t a = to_int32(to_num(f, pop(f))), b = to_int32(to_num(f, pop(f))); push(f, num(b | a)); break; }
        case 0x62: { int32_t a = to_int32(to_num(f, pop(f))), b = to_int32(to_num(f, pop(f))); push(f, num(b ^ a)); break; }
        case 0x63: { int32_t a = to_int32(to_num(f, pop(f))), b = to_int32(to_num(f, pop(f))); push(f, num((int32_t)((uint32_t)b << (a & 31)))); break; }
        case 0x64: { int32_t a = to_int32(to_num(f, pop(f))), b = to_int32(to_num(f, pop(f))); push(f, num(b >> (a & 31))); break; }
        case 0x65: { int32_t a = to_int32(to_num(f, pop(f))), b = to_int32(to_num(f, pop(f))); push(f, num((uint32_t)b >> (a & 31))); break; }
        case 0x50: push(f, num(to_num(f, pop(f)) + 1)); break;
        case 0x51: push(f, num(to_num(f, pop(f)) - 1)); break;
        case 0x4C: { as_val v = pop(f); push(f, v); push(f, v); break; }
        case 0x4D: { as_val a = pop(f), b = pop(f); push(f, a); push(f, b); break; }
        case 0x87: /* StoreRegister */
            if (dl >= 1 && d[0] < 4)
                x->regs[d[0]] = f->sp > 0 ? f->stack[f->sp - 1] : undef();
            break;
        case 0x3E: /* Return */
            x->ret = pop(f);
            x->returned = true;
            break;
        case 0x54: { /* InstanceOf */
            as_val c = pop(f), o = pop(f);
            as_val pr = member(f, c, "prototype");
            bool r = false;
            int32_t k = o.t == AV_OBJ && obj(f, o.r) ? obj(f, o.r)->proto : -1;
            for (int guard = 0; k >= 0 && guard < 32 && !r; guard++) {
                r = pr.t == AV_OBJ && pr.r == k;
                k = obj(f, k) ? obj(f, k)->proto : -1;
            }
            push(f, boolean(r));
            break;
        }
        default:
            LOGF(LOG_UNIMPL, "Flash: action 0x%02X passed by\n", op);
            break;
        }
        if (next < off || next > end) /* a jump out of the list ends it */
            break;
        pc = next;
    }
}

void fla_run(qt_flash *f, int32_t clip, uint32_t off, uint32_t len)
{
    ctx x = { 0 };
    x.target = x.base = clip;
    x.scope = x.pool = -1;
    x.self = clipv(f, clip);
    f->sp = 0;
    exec(f, &x, off, len);
    f->sp = 0;
    f->changed = true;
}

/* ---- Built-in objects ---- */

enum {
    /* global functions */
    N_ESCAPE = 1, N_UNESCAPE, N_PARSEINT, N_PARSEFLOAT, N_ISNAN, N_ISFINITE, N_GETTIMER, N_GETVERSION, N_NUMBER,
    N_STRING, N_BOOLEAN, N_OBJECT, N_ARRAY, N_DATE, N_COLOR, N_SOUND, N_XML, N_FUNCTION, N_UPDATE, N_ASSETPROPFLAGS,
    N_NOOP, N_FALSE, N_NULL, N_TARGETPATH,
    /* Math */
    N_ABS, N_ACOS, N_ASIN, N_ATAN, N_ATAN2, N_CEIL, N_COS, N_EXP, N_FLOOR, N_LOG, N_MAX, N_MIN, N_POW, N_RANDOM,
    N_ROUND, N_SIN, N_SQRT, N_TAN,
    /* Object, Function */
    N_OBJ_TOSTRING, N_OBJ_VALUEOF, N_OBJ_HASOWN, N_FN_CALL, N_FN_APPLY,
    /* String */
    N_CHARAT, N_CHARCODEAT, N_CONCAT, N_INDEXOF, N_LASTINDEXOF, N_SLICE, N_SPLIT, N_SUBSTR, N_SUBSTRING, N_TOLOWER,
    N_TOUPPER, N_STR_TOSTRING, N_FROMCHARCODE,
    /* Number, Boolean */
    N_NUM_TOSTRING, N_PRIM_VALUEOF,
    /* Array */
    N_PUSH, N_POP, N_SHIFT, N_UNSHIFT, N_JOIN, N_REVERSE, N_ASLICE, N_SPLICE, N_ACONCAT, N_SORT, N_ATOSTRING,
    /* Date */
    N_GETTIME, N_GETFULLYEAR, N_GETYEAR, N_GETMONTH, N_GETDATE, N_GETDAY, N_GETHOURS, N_GETMINUTES, N_GETSECONDS,
    N_GETMS, N_GETTZ, N_SETTIME, N_DATE_TOSTRING,
    /* MovieClip */
    N_MC_PLAY, N_MC_STOP, N_MC_GOTOPLAY, N_MC_GOTOSTOP, N_MC_NEXT, N_MC_PREV, N_MC_DUP, N_MC_REMOVE, N_MC_LOADED,
    N_MC_TOTAL, N_MC_HITTEST, N_MC_BOUNDS, N_MC_G2L, N_MC_L2G, N_MC_SWAP, N_MC_DRAG, N_MC_STOPDRAG, N_MC_ATTACH,
    N_MC_GETURL, N_MC_LOADMOVIE, N_MC_DEPTH,
    /* Color */
    N_SETRGB, N_GETRGB, N_SETTRANSFORM, N_GETTRANSFORM,
    /* Key, Mouse */
    N_ISDOWN, N_GETCODE, N_GETASCII,
    /* Sound */
    N_SND_ATTACH, N_SND_START, N_SND_STOP, N_SND_SETVOL, N_SND_GETVOL, N_SND_SETPAN, N_SND_GETPAN, N_SND_SETTR,
    N_SND_GETTR,
};

static as_val arg(const as_val *a, int n, int i) { return i < n ? a[i] : undef(); }

static char *join(qt_flash *f, int32_t arr, const char *sep)
{
    as_obj *o = obj(f, arr);
    if (!o)
        return dup("");
    size_t cap = 64, len = 0;
    char *out = bb_malloc(cap, BB_BYTES);
    if (!out)
        return dup("");
    out[0] = 0;
    for (int i = 0; o && i < o->nel; i++) {
        char *s = o->el[i].t == AV_UNDEF || o->el[i].t == AV_NULL ? dup("") : fla_to_cstr(f, o->el[i]);
        size_t need = len + strlen(s) + strlen(sep) + 1;
        if (need > cap) {
            while (cap < need)
                cap *= 2;
            char *g = bb_realloc(out, cap, BB_BYTES);
            if (!g) {
                bb_free(s);
                break;
            }
            out = g;
        }
        if (i)
            len += (size_t)sprintf(out + len, "%s", sep);
        len += (size_t)sprintf(out + len, "%s", s);
        bb_free(s);
        o = obj(f, arr);
    }
    return out;
}

static as_val this_str(qt_flash *f, as_val self)
{
    if (self.t == AV_OBJ && obj(f, self.r) && obj(f, self.r)->kind == OB_BOXED)
        return str_val(f, obj(f, self.r)->prim);
    return str_val(f, self);
}

static double date_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (double)ts.tv_sec * 1000 + ts.tv_nsec / 1e6;
}

static int sort_flags;
static qt_flash *sort_f;
static as_val sort_fn;

static int sort_cmp(const void *a, const void *b)
{
    const as_val *x = a, *y = b;
    if (sort_fn.t == AV_OBJ) {
        as_val args[2] = { *x, *y };
        return (int)to_num(sort_f, call_value(sort_f, sort_fn, undef(), args, 2));
    }
    if (sort_flags & 16) { /* NUMERIC */
        double p = to_num(sort_f, *x), q = to_num(sort_f, *y);
        return p < q ? -1 : p > q;
    }
    char *p = fla_to_cstr(sort_f, *x), *q = fla_to_cstr(sort_f, *y);
    int r = (sort_flags & 1) ? strcasecmp(p, q) : strcmp(p, q);
    bb_free(p), bb_free(q);
    return r;
}

static int32_t self_clip(qt_flash *f, as_val self) { return clip_of_val(f, self); }

static as_val native(qt_flash *f, int id, as_val self, const as_val *a, int n, bool construct_call)
{
    as_val a0 = arg(a, n, 0), a1 = arg(a, n, 1);
    switch (id) {
    case N_ESCAPE:
    case N_UNESCAPE: {
        char *s = fla_to_cstr(f, a0);
        size_t l = strlen(s);
        char *o = bb_malloc(l * 3 + 1, BB_BYTES);
        size_t k = 0;
        for (size_t i = 0; o && i < l; i++) {
            unsigned char c = (unsigned char)s[i];
            if (id == N_ESCAPE) {
                if (isalnum(c) || strchr("@*_+-./", c))
                    o[k++] = (char)c;
                else
                    k += (size_t)sprintf(o + k, "%%%02X", c);
            } else if (c == '%' && i + 2 < l && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) {
                char hx[3] = { s[i + 1], s[i + 2], 0 };
                o[k++] = (char)strtol(hx, NULL, 16);
                i += 2;
            } else {
                o[k++] = (char)c;
            }
        }
        as_val r = o ? strn(f, o, k) : undef();
        bb_free(o), bb_free(s);
        return r;
    }
    case N_PARSEINT: {
        char *s = fla_to_cstr(f, a0);
        int radix = n > 1 ? (int)to_num(f, a1) : 0;
        const char *p = s;
        while (isspace((unsigned char)*p))
            p++;
        if (!radix && p[0] == '0' && (p[1] == 'x' || p[1] == 'X'))
            radix = 16, p += 2;
        else if (!radix && p[0] == '0' && p[1])
            radix = 8;
        char *end;
        long v = strtol(p, &end, radix ? radix : 10);
        as_val r = end == p ? num(NAN) : num((double)v);
        bb_free(s);
        return r;
    }
    case N_PARSEFLOAT: {
        char *s = fla_to_cstr(f, a0), *end;
        double v = strtod(s, &end);
        as_val r = end == s ? num(NAN) : num(v);
        bb_free(s);
        return r;
    }
    case N_ISNAN: return boolean(isnan(to_num(f, a0)));
    case N_ISFINITE: return boolean(isfinite(to_num(f, a0)));
    case N_GETTIMER: return num((double)(tb_TickCount() - f->start_ticks) * 1000.0 / 60.0);
    case N_GETVERSION: return fla_string(f, "MAC 5,0,30,0");
    case N_NUMBER:
    case N_STRING:
    case N_BOOLEAN: {
        as_val p = id == N_NUMBER ? num(n ? to_num(f, a0) : 0)
                   : id == N_STRING ? (n ? str_val(f, a0) : fla_string(f, ""))
                                    : boolean(to_bool(f, a0));
        if (!construct_call)
            return p;
        int32_t o = fla_new_object(f, id == N_NUMBER ? f->proto_number : id == N_STRING ? f->proto_string
                                                                                        : f->proto_boolean);
        if (o >= 0) {
            f->objs[o].kind = OB_BOXED;
            f->objs[o].prim = p;
        }
        return objv(o);
    }
    case N_OBJECT:
        if (a0.t == AV_OBJ)
            return a0;
        return objv(fla_new_object(f, f->proto_object));
    case N_ARRAY: {
        int32_t arr = new_array(f);
        if (n == 1 && a0.t == AV_NUM)
            set_length(f, arr, a0.n > 0 && a0.n < 1e6 ? (long)a0.n : 0);
        else
            for (int i = 0; i < n; i++)
                push_el(f, arr, a[i]);
        return objv(arr);
    }
    case N_DATE: {
        if (!construct_call) {
            char b[64];
            time_t t = time(NULL);
            strftime(b, sizeof b, "%a %b %d %H:%M:%S %Y", localtime(&t));
            return fla_string(f, b);
        }
        int32_t o = fla_new_object(f, f->proto_date);
        if (o < 0)
            return undef();
        f->objs[o].kind = OB_DATE;
        double t = date_now();
        if (n == 1) {
            t = to_num(f, a0);
        } else if (n >= 2) {
            struct tm tm = { 0 };
            tm.tm_year = (int)to_num(f, a0);
            if (tm.tm_year >= 100)
                tm.tm_year -= 1900;
            tm.tm_mon = (int)to_num(f, a1);
            tm.tm_mday = n > 2 ? (int)to_num(f, a[2]) : 1;
            tm.tm_hour = n > 3 ? (int)to_num(f, a[3]) : 0;
            tm.tm_min = n > 4 ? (int)to_num(f, a[4]) : 0;
            tm.tm_sec = n > 5 ? (int)to_num(f, a[5]) : 0;
            tm.tm_isdst = -1;
            t = (double)mktime(&tm) * 1000 + (n > 6 ? to_num(f, a[6]) : 0);
        }
        f->objs[o].prim = num(t);
        return objv(o);
    }
    case N_COLOR:
    case N_SOUND: {
        int32_t o = fla_new_object(f, id == N_COLOR ? f->proto_color : f->proto_sound);
        if (o < 0)
            return undef();
        f->objs[o].kind = id == N_COLOR ? OB_COLOR : OB_SOUND;
        int32_t k = clip_of_val(f, a0);
        if (k < 0 && a0.t == AV_STR)
            k = fla_clip_of_path(f, 0, str_of(f, a0.r));
        f->objs[o].prim = clipv(f, k);
        return objv(o);
    }
    case N_XML: {
        int32_t o = fla_new_object(f, f->proto_object);
        fla_obj_set(f, o, "loaded", boolean(false));
        fla_obj_set(f, o, "load", objv(new_native(f, N_FALSE)));
        fla_obj_set(f, o, "send", objv(new_native(f, N_FALSE)));
        fla_obj_set(f, o, "sendAndLoad", objv(new_native(f, N_FALSE)));
        fla_obj_set(f, o, "connect", objv(new_native(f, N_FALSE)));
        return objv(o);
    }
    case N_FUNCTION: return objv(fla_new_object(f, f->proto_function));
    case N_UPDATE: f->changed = true; return undef();
    case N_ASSETPROPFLAGS:
    case N_NOOP: return undef();
    case N_FALSE: return boolean(false);
    case N_NULL: return null_v();
    case N_TARGETPATH: {
        int32_t k = clip_of_val(f, a0);
        if (k < 0)
            return undef();
        char *s = clip_path(f, k, false);
        as_val r = fla_string(f, s);
        bb_free(s);
        return r;
    }
    /* Math */
    case N_ABS: return num(fabs(to_num(f, a0)));
    case N_ACOS: return num(acos(to_num(f, a0)));
    case N_ASIN: return num(asin(to_num(f, a0)));
    case N_ATAN: return num(atan(to_num(f, a0)));
    case N_ATAN2: return num(atan2(to_num(f, a0), to_num(f, a1)));
    case N_CEIL: return num(ceil(to_num(f, a0)));
    case N_COS: return num(cos(to_num(f, a0)));
    case N_EXP: return num(exp(to_num(f, a0)));
    case N_FLOOR: return num(floor(to_num(f, a0)));
    case N_LOG: return num(log(to_num(f, a0)));
    case N_MAX:
    case N_MIN: {
        if (!n)
            return num(id == N_MAX ? -INFINITY : INFINITY);
        double r = to_num(f, a0);
        for (int i = 1; i < n; i++) {
            double v = to_num(f, a[i]);
            if (isnan(v))
                return num(NAN);
            r = id == N_MAX ? fmax(r, v) : fmin(r, v);
        }
        return num(r);
    }
    case N_POW: return num(pow(to_num(f, a0), to_num(f, a1)));
    case N_RANDOM:
        f->rand = f->rand * 1103515245u + 12345u;
        return num((f->rand >> 8) / 16777216.0);
    case N_ROUND: return num(floor(to_num(f, a0) + 0.5));
    case N_SIN: return num(sin(to_num(f, a0)));
    case N_SQRT: return num(sqrt(to_num(f, a0)));
    case N_TAN: return num(tan(to_num(f, a0)));
    /* Object, Function */
    case N_OBJ_TOSTRING:
        if (self.t == AV_OBJ && obj(f, self.r) && obj(f, self.r)->kind == OB_BOXED)
            return str_val(f, obj(f, self.r)->prim);
        return fla_string(f, self.t == AV_CLIP ? "" : "[object Object]");
    case N_OBJ_VALUEOF:
    case N_PRIM_VALUEOF:
        if (self.t == AV_OBJ && obj(f, self.r) && (obj(f, self.r)->kind == OB_BOXED || obj(f, self.r)->kind == OB_DATE))
            return obj(f, self.r)->prim;
        return self;
    case N_OBJ_HASOWN: {
        char *s = fla_to_cstr(f, a0);
        bool r = self.t == AV_OBJ && own(f, self.r, s);
        bb_free(s);
        return boolean(r);
    }
    case N_FN_CALL: return call_value(f, self, a0, a + (n > 0), n > 0 ? n - 1 : 0);
    case N_FN_APPLY: {
        as_val list[64];
        int k = 0;
        as_obj *o = a1.t == AV_OBJ ? obj(f, a1.r) : NULL;
        for (int i = 0; o && o->kind == OB_ARRAY && i < o->nel && k < 64; i++)
            list[k++] = o->el[i];
        return call_value(f, self, a0, list, k);
    }
    /* String */
    case N_CHARAT:
    case N_CHARCODEAT: {
        as_val s = this_str(f, self);
        const char *p = str_of(f, s.r);
        long i = (long)to_num4(f, a0), l = (long)strlen(p);
        if (id == N_CHARAT)
            return i >= 0 && i < l ? strn(f, p + i, 1) : fla_string(f, "");
        return i >= 0 && i < l ? num((uint8_t)p[i]) : num(NAN);
    }
    case N_CONCAT: {
        as_val r = this_str(f, self);
        for (int i = 0; i < n; i++)
            r = add2(f, r, str_val(f, a[i]));
        return r;
    }
    case N_INDEXOF:
    case N_LASTINDEXOF: {
        as_val s = this_str(f, self);
        char *needle = fla_to_cstr(f, a0);
        const char *p = str_of(f, s.r);
        long l = (long)strlen(p), nl = (long)strlen(needle), from = n > 1 ? (long)to_num4(f, a1) : (id == N_INDEXOF ? 0 : l);
        long r = -1;
        if (id == N_INDEXOF) {
            for (long i = from < 0 ? 0 : from; i + nl <= l; i++)
                if (!strncmp(p + i, needle, (size_t)nl)) {
                    r = i;
                    break;
                }
        } else {
            for (long i = from + nl > l ? l - nl : from; i >= 0; i--)
                if (!strncmp(p + i, needle, (size_t)nl)) {
                    r = i;
                    break;
                }
        }
        bb_free(needle);
        return num((double)r);
    }
    case N_SLICE:
    case N_SUBSTRING:
    case N_SUBSTR: {
        as_val s = this_str(f, self);
        const char *p = str_of(f, s.r);
        long l = (long)strlen(p);
        long st = (long)to_num4(f, a0), en;
        if (id == N_SUBSTR) {
            if (st < 0)
                st = l + st < 0 ? 0 : l + st;
            long c = n > 1 ? (long)to_num4(f, a1) : l - st;
            if (st > l)
                st = l;
            if (c < 0)
                c = 0;
            if (st + c > l)
                c = l - st;
            return strn(f, p + st, (size_t)c);
        }
        en = n > 1 ? (long)to_num4(f, a1) : l;
        if (id == N_SLICE) {
            if (st < 0)
                st += l;
            if (en < 0)
                en += l;
        } else {
            if (st > en) {
                long t = st;
                st = en, en = t;
            }
        }
        st = st < 0 ? 0 : st > l ? l : st;
        en = en < 0 ? 0 : en > l ? l : en;
        return en > st ? strn(f, p + st, (size_t)(en - st)) : fla_string(f, "");
    }
    case N_SPLIT: {
        as_val s = this_str(f, self);
        int32_t arr = new_array(f);
        char *src = dup(str_of(f, s.r));
        if (a0.t == AV_UNDEF) {
            push_el(f, arr, fla_string(f, src));
        } else {
            char *sep = fla_to_cstr(f, a0);
            size_t sl = strlen(sep);
            const char *p = src;
            if (!sl) {
                for (; *p; p++)
                    push_el(f, arr, strn(f, p, 1));
            } else {
                for (;;) {
                    const char *q = strstr(p, sep);
                    if (!q) {
                        push_el(f, arr, fla_string(f, p));
                        break;
                    }
                    push_el(f, arr, strn(f, p, (size_t)(q - p)));
                    p = q + sl;
                }
            }
            bb_free(sep);
        }
        bb_free(src);
        return objv(arr);
    }
    case N_TOLOWER:
    case N_TOUPPER: {
        as_val s = this_str(f, self);
        char *p = dup(str_of(f, s.r));
        for (char *q = p; *q; q++)
            *q = (char)(id == N_TOLOWER ? tolower((unsigned char)*q) : toupper((unsigned char)*q));
        as_val r = fla_string(f, p);
        bb_free(p);
        return r;
    }
    case N_STR_TOSTRING: return this_str(f, self);
    case N_FROMCHARCODE: {
        char b[256];
        int k = 0;
        for (int i = 0; i < n && k < 255; i++)
            b[k++] = (char)to_int32(to_num(f, a[i]));
        return strn(f, b, (size_t)k);
    }
    case N_NUM_TOSTRING: {
        double v = self.t == AV_OBJ && obj(f, self.r) && obj(f, self.r)->kind == OB_BOXED ? to_num(f, obj(f, self.r)->prim)
                                                                                          : to_num(f, self);
        int radix = n ? (int)to_num(f, a0) : 10;
        if (radix != 10 && radix >= 2 && radix <= 36 && isfinite(v)) {
            char b[80];
            int k = 79;
            b[k] = 0;
            long long iv = (long long)v;
            bool neg = iv < 0;
            unsigned long long u = (unsigned long long)(neg ? -iv : iv);
            do {
                b[--k] = "0123456789abcdefghijklmnopqrstuvwxyz"[u % (unsigned)radix];
                u /= (unsigned)radix;
            } while (u && k > 1);
            if (neg)
                b[--k] = '-';
            return fla_string(f, b + k);
        }
        return str_val(f, num(v));
    }
    /* Array */
    case N_PUSH:
        if (self.t == AV_OBJ) {
            for (int i = 0; i < n; i++)
                push_el(f, self.r, a[i]);
            return num(obj(f, self.r) ? obj(f, self.r)->nel : 0);
        }
        return undef();
    case N_POP:
    case N_SHIFT: {
        as_obj *o = self.t == AV_OBJ ? obj(f, self.r) : NULL;
        if (!o || o->kind != OB_ARRAY || !o->nel)
            return undef();
        as_val v;
        if (id == N_POP) {
            v = o->el[o->nel - 1];
        } else {
            v = o->el[0];
            memmove(o->el, o->el + 1, (size_t)(o->nel - 1) * sizeof *o->el);
        }
        o->nel--;
        return v;
    }
    case N_UNSHIFT: {
        as_obj *o = self.t == AV_OBJ ? obj(f, self.r) : NULL;
        if (!o || o->kind != OB_ARRAY)
            return undef();
        int old = o->nel;
        set_length(f, self.r, old + n);
        o = obj(f, self.r);
        if (o->nel == old + n) {
            memmove(o->el + n, o->el, (size_t)old * sizeof *o->el);
            for (int i = 0; i < n; i++)
                o->el[i] = a[i];
        }
        return num(o->nel);
    }
    case N_JOIN:
    case N_ATOSTRING: {
        if (self.t != AV_OBJ)
            return fla_string(f, "");
        char *sep = id == N_JOIN && n ? fla_to_cstr(f, a0) : dup(",");
        char *s = join(f, self.r, sep);
        as_val r = fla_string(f, s);
        bb_free(s), bb_free(sep);
        return r;
    }
    case N_REVERSE: {
        as_obj *o = self.t == AV_OBJ ? obj(f, self.r) : NULL;
        for (int i = 0; o && i < o->nel / 2; i++) {
            as_val t = o->el[i];
            o->el[i] = o->el[o->nel - 1 - i];
            o->el[o->nel - 1 - i] = t;
        }
        return self;
    }
    case N_ASLICE:
    case N_SPLICE:
    case N_ACONCAT: {
        as_obj *o = self.t == AV_OBJ ? obj(f, self.r) : NULL;
        int32_t arr = new_array(f);
        o = self.t == AV_OBJ ? obj(f, self.r) : NULL;
        if (!o || o->kind != OB_ARRAY)
            return objv(arr);
        int l = o->nel;
        if (id == N_ACONCAT) {
            for (int i = 0; i < l; i++)
                push_el(f, arr, obj(f, self.r)->el[i]);
            for (int i = 0; i < n; i++) {
                as_obj *b = a[i].t == AV_OBJ ? obj(f, a[i].r) : NULL;
                if (b && b->kind == OB_ARRAY)
                    for (int j = 0; j < b->nel; j++)
                        push_el(f, arr, obj(f, a[i].r)->el[j]);
                else
                    push_el(f, arr, a[i]);
            }
            return objv(arr);
        }
        int st = (int)to_num4(f, a0);
        if (st < 0)
            st += l;
        st = st < 0 ? 0 : st > l ? l : st;
        int en;
        if (id == N_ASLICE) {
            en = n > 1 ? (int)to_num4(f, a1) : l;
            if (en < 0)
                en += l;
        } else {
            en = n > 1 ? st + (int)to_num4(f, a1) : l;
        }
        en = en < st ? st : en > l ? l : en;
        for (int i = st; i < en; i++)
            push_el(f, arr, obj(f, self.r)->el[i]);
        if (id == N_SPLICE) {
            int ins = n > 2 ? n - 2 : 0, del = en - st;
            o = obj(f, self.r);
            int nl = l - del + ins;
            as_val *tmp = bb_malloc((size_t)(nl ? nl : 1) * sizeof *tmp, BB_TAG(as_val));
            if (tmp) {
                int k = 0;
                for (int i = 0; i < st; i++)
                    tmp[k++] = o->el[i];
                for (int i = 0; i < ins; i++)
                    tmp[k++] = a[2 + i];
                for (int i = en; i < l; i++)
                    tmp[k++] = o->el[i];
                set_length(f, self.r, nl);
                o = obj(f, self.r);
                if (o->nel == nl)
                    memcpy(o->el, tmp, (size_t)nl * sizeof *tmp);
                bb_free(tmp);
            }
        }
        return objv(arr);
    }
    case N_SORT: {
        as_obj *o = self.t == AV_OBJ ? obj(f, self.r) : NULL;
        if (!o || o->kind != OB_ARRAY || o->nel < 2)
            return self;
        sort_f = f;
        sort_fn = a0.t == AV_OBJ ? a0 : undef();
        sort_flags = a0.t == AV_NUM ? (int)a0.n : n > 1 ? (int)to_num(f, a1) : 0;
        size_t cnt = (size_t)o->nel;
        as_val *tmp = bb_malloc(cnt * sizeof *tmp, BB_TAG(as_val));
        if (tmp) {
            memcpy(tmp, o->el, cnt * sizeof *tmp);
            qsort(tmp, cnt, sizeof *tmp, sort_cmp);
            sort_f = NULL;
            sort_fn = undef();
            o = obj(f, self.r);
            if (o && (size_t)o->nel == cnt)
                memcpy(o->el, tmp, cnt * sizeof *tmp);
            bb_free(tmp);
        }
        if (sort_flags & 2) { /* DESCENDING */
            o = obj(f, self.r);
            for (int i = 0; o && i < o->nel / 2; i++) {
                as_val t = o->el[i];
                o->el[i] = o->el[o->nel - 1 - i];
                o->el[o->nel - 1 - i] = t;
            }
        }
        return self;
    }
    /* Date */
    case N_GETTIME:
    case N_GETFULLYEAR:
    case N_GETYEAR:
    case N_GETMONTH:
    case N_GETDATE:
    case N_GETDAY:
    case N_GETHOURS:
    case N_GETMINUTES:
    case N_GETSECONDS:
    case N_GETMS:
    case N_GETTZ:
    case N_DATE_TOSTRING: {
        as_obj *o = self.t == AV_OBJ ? obj(f, self.r) : NULL;
        double t = o && o->kind == OB_DATE ? o->prim.n : date_now();
        time_t s = (time_t)floor(t / 1000);
        struct tm tm;
        localtime_r(&s, &tm);
        switch (id) {
        case N_GETTIME: return num(t);
        case N_GETFULLYEAR: return num(tm.tm_year + 1900);
        case N_GETYEAR: return num(tm.tm_year);
        case N_GETMONTH: return num(tm.tm_mon);
        case N_GETDATE: return num(tm.tm_mday);
        case N_GETDAY: return num(tm.tm_wday);
        case N_GETHOURS: return num(tm.tm_hour);
        case N_GETMINUTES: return num(tm.tm_min);
        case N_GETSECONDS: return num(tm.tm_sec);
        case N_GETMS: return num(fmod(t, 1000));
        case N_GETTZ: return num(-tm.tm_gmtoff / 60);
        default: {
            char b[64];
            strftime(b, sizeof b, "%a %b %d %H:%M:%S %Y", &tm);
            return fla_string(f, b);
        }
        }
    }
    case N_SETTIME: {
        as_obj *o = self.t == AV_OBJ ? obj(f, self.r) : NULL;
        if (o && o->kind == OB_DATE)
            o->prim = num(to_num(f, a0));
        return num(to_num(f, a0));
    }
    /* MovieClip */
    case N_MC_PLAY:
    case N_MC_STOP: clip_play(f, self_clip(f, self), id == N_MC_PLAY); return undef();
    case N_MC_GOTOPLAY:
    case N_MC_GOTOSTOP: {
        int32_t k = self_clip(f, self);
        if (k >= 0) {
            ctx x = { 0 };
            x.target = x.base = k;
            x.scope = x.pool = -1;
            goto_value(f, &x, a0, id == N_MC_GOTOPLAY, 0);
        }
        return undef();
    }
    case N_MC_NEXT:
    case N_MC_PREV: {
        int32_t k = self_clip(f, self);
        if (k >= 0)
            clip_goto(f, k, f->clips[k].frame + (id == N_MC_NEXT ? 1 : -1), false);
        return undef();
    }
    case N_MC_DUP: {
        int32_t k = self_clip(f, self);
        char *name = fla_to_cstr(f, a0);
        int32_t c = k > 0 ? fl_duplicate(f, k, name, (int32_t)to_num4(f, a1)) : -1;
        bb_free(name);
        return clipv(f, c);
    }
    case N_MC_REMOVE: {
        int32_t k = self_clip(f, self);
        if (k > 0)
            fl_remove_clip(f, k);
        return undef();
    }
    case N_MC_LOADED:
    case N_MC_TOTAL: return num(f->len);
    case N_MC_HITTEST: {
        int32_t k = self_clip(f, self);
        if (k < 0)
            return boolean(false);
        if (n >= 2) {
            double x = to_num(f, a0) * 20, y = to_num(f, a1) * 20;
            return boolean(fl_hit_clip(f, k, x, y, n > 2 && to_bool(f, a[2])));
        }
        int32_t o = clip_of_val(f, a0);
        if (o < 0 && a0.t == AV_STR)
            o = fla_clip_of_path(f, k, str_of(f, a0.r));
        if (o < 0)
            return boolean(false);
        float b1[4] = { 1e30f, -1e30f, 1e30f, -1e30f }, b2[4] = { 1e30f, -1e30f, 1e30f, -1e30f };
        if (!fl_clip_bounds(f, k, fl_clip_world(f, k), b1) || !fl_clip_bounds(f, o, fl_clip_world(f, o), b2))
            return boolean(false);
        return boolean(b1[0] <= b2[1] && b2[0] <= b1[1] && b1[2] <= b2[3] && b2[2] <= b1[3]);
    }
    case N_MC_BOUNDS: {
        int32_t k = self_clip(f, self);
        int32_t r = fla_new_object(f, f->proto_object);
        if (k < 0 || r < 0)
            return objv(r);
        int32_t space = clip_of_val(f, a0);
        if (space < 0)
            space = k;
        fl_matrix m = fl_mul(fl_invert(fl_clip_world(f, space)), fl_clip_world(f, k));
        float b[4] = { 1e30f, -1e30f, 1e30f, -1e30f };
        if (!fl_clip_bounds(f, k, m, b))
            b[0] = b[1] = b[2] = b[3] = 0;
        fla_obj_set(f, r, "xMin", num(b[0] / 20));
        fla_obj_set(f, r, "xMax", num(b[1] / 20));
        fla_obj_set(f, r, "yMin", num(b[2] / 20));
        fla_obj_set(f, r, "yMax", num(b[3] / 20));
        return objv(r);
    }
    case N_MC_G2L:
    case N_MC_L2G: {
        int32_t k = self_clip(f, self);
        if (k < 0 || a0.t != AV_OBJ)
            return undef();
        fl_matrix m = fl_clip_world(f, k);
        if (id == N_MC_G2L)
            m = fl_invert(m);
        double x = to_num(f, fla_obj_get(f, a0.r, "x")) * 20, y = to_num(f, fla_obj_get(f, a0.r, "y")) * 20;
        fla_obj_set(f, a0.r, "x", num((m.a * x + m.c * y + m.tx) / 20));
        fla_obj_set(f, a0.r, "y", num((m.b * x + m.d * y + m.ty) / 20));
        return undef();
    }
    case N_MC_SWAP: {
        int32_t k = self_clip(f, self);
        fl_place *p = fl_place_of_clip(f, k);
        if (!p)
            return undef();
        int32_t parent = f->clips[k].parent;
        int32_t depth;
        int32_t other = clip_of_val(f, a0);
        if (other >= 0) {
            fl_place *q = fl_place_of_clip(f, other);
            if (!q || f->clips[other].parent != parent)
                return undef();
            depth = q->depth;
            q->depth = p->depth;
        } else {
            depth = (int32_t)to_num4(f, a0);
            fl_place *q = fl_place_at(f, parent, depth);
            if (q)
                q->depth = p->depth;
        }
        p->depth = depth;
        p->scripted = true;
        /* the list in depth order again */
        fl_clip *c = &f->clips[parent];
        for (int i = 1; i < c->ndl; i++)
            for (int j = i; j > 0 && c->dl[j - 1].depth > c->dl[j].depth; j--) {
                fl_place t = c->dl[j];
                c->dl[j] = c->dl[j - 1];
                c->dl[j - 1] = t;
            }
        f->changed = true;
        return undef();
    }
    case N_MC_DRAG: {
        int32_t k = self_clip(f, self);
        fl_place *p = fl_place_of_clip(f, k);
        if (!p)
            return undef();
        f->drag = k;
        f->drag_gen = f->clips[k].gen;
        f->drag_lock = to_bool(f, a0);
        f->drag_constrain = n >= 5;
        for (int i = 0; i < 4 && n >= 5; i++)
            f->drag_rect[i] = to_num(f, a[i + 1]) * 20;
        fl_matrix inv = fl_invert(fl_clip_world(f, f->clips[k].parent));
        double lx = inv.a * f->mx + inv.c * f->my + inv.tx, ly = inv.b * f->mx + inv.d * f->my + inv.ty;
        f->drag_dx = f->drag_lock ? 0 : p->m.tx - lx;
        f->drag_dy = f->drag_lock ? 0 : p->m.ty - ly;
        return undef();
    }
    case N_MC_STOPDRAG: f->drag = -1; return undef();
    case N_MC_ATTACH: {
        char *link = fla_to_cstr(f, a0), *name = fla_to_cstr(f, a1);
        int32_t c = fl_attach(f, self_clip(f, self), link, name, (int32_t)to_num4(f, arg(a, n, 2)));
        bb_free(link), bb_free(name);
        return clipv(f, c);
    }
    case N_MC_GETURL: {
        char *url = fla_to_cstr(f, a0), *target = fla_to_cstr(f, a1);
        get_url(f, self_clip(f, self), url, target);
        bb_free(url), bb_free(target);
        return undef();
    }
    case N_MC_LOADMOVIE: {
        char *url = fla_to_cstr(f, a0);
        LOGF(LOG_UNIMPL, "Flash: loadMovie/loadVariables %s not done\n", url);
        bb_free(url);
        return undef();
    }
    case N_MC_DEPTH: {
        fl_place *p = fl_place_of_clip(f, self_clip(f, self));
        return p ? num(p->depth) : undef();
    }
    /* Color */
    case N_SETRGB:
    case N_GETRGB:
    case N_SETTRANSFORM:
    case N_GETTRANSFORM: {
        as_obj *o = self.t == AV_OBJ ? obj(f, self.r) : NULL;
        int32_t k = o ? clip_of_val(f, o->prim) : -1;
        fl_place *p = fl_place_of_clip(f, k);
        if (!p)
            return undef();
        if (id == N_SETRGB) {
            uint32_t rgb = (uint32_t)to_int32(to_num(f, a0));
            for (int i = 0; i < 3; i++) {
                p->cx.mul[i] = 0;
                p->cx.add[i] = (float)(rgb >> (16 - 8 * i) & 255);
            }
            f->changed = true;
            return undef();
        }
        if (id == N_GETRGB)
            return num((double)((uint32_t)p->cx.add[0] << 16 | (uint32_t)p->cx.add[1] << 8 | (uint32_t)p->cx.add[2]));
        static const char *const keys[8] = { "ra", "ga", "ba", "aa", "rb", "gb", "bb", "ab" };
        if (id == N_SETTRANSFORM) {
            if (a0.t != AV_OBJ)
                return undef();
            for (int i = 0; i < 8; i++) {
                as_val v = fla_obj_get(f, a0.r, keys[i]);
                if (v.t == AV_UNDEF)
                    continue;
                if (i < 4)
                    p->cx.mul[i] = (float)(to_num(f, v) / 100);
                else
                    p->cx.add[i - 4] = (float)to_num(f, v);
            }
            f->changed = true;
            return undef();
        }
        int32_t r = fla_new_object(f, f->proto_object);
        p = fl_place_of_clip(f, k);
        for (int i = 0; p && i < 8; i++)
            fla_obj_set(f, r, keys[i], num(i < 4 ? p->cx.mul[i] * 100 : p->cx.add[i - 4]));
        return objv(r);
    }
    case N_SND_ATTACH:
    case N_SND_START:
    case N_SND_STOP:
    case N_SND_SETVOL:
    case N_SND_GETVOL:
    case N_SND_SETPAN:
    case N_SND_GETPAN:
    case N_SND_SETTR:
    case N_SND_GETTR: {
        /* a Sound: its clip's sounds (none: every sound) */
        as_obj *o = self.t == AV_OBJ ? obj(f, self.r) : NULL;
        if (!o || o->kind != OB_SOUND)
            return undef();
        int32_t k = clip_of_val(f, o->prim);
        if (id == N_SND_ATTACH) {
            char *name = fla_to_cstr(f, a0);
            int32_t snd = fls_export(f, name);
            bb_free(name);
            o = obj(f, self.r);
            if (o && snd >= 0)
                o->sound1 = snd + 1;
            return undef();
        }
        if (id == N_SND_START) {
            if (o->sound1)
                fls_play(f, o->sound1 - 1, k, n > 0 ? to_num(f, a0) : 0, n > 1 ? (int)to_num(f, a1) : 1);
            return undef();
        }
        if (id == N_SND_STOP) {
            int32_t snd = -1;
            if (n > 0) {
                char *name = fla_to_cstr(f, a0);
                snd = fls_export(f, name);
                bb_free(name);
                if (snd < 0)
                    return undef();
            }
            fls_stop(f, snd, k, k < 0);
            return undef();
        }
        fl_sndtr *t = fls_transform(f, k);
        switch (id) {
        case N_SND_SETVOL: t->vol = (float)to_num(f, a0); return undef();
        case N_SND_GETVOL: return num(t->vol);
        case N_SND_SETPAN: t->pan = (float)fmax(-100, fmin(100, to_num(f, a0))); return undef();
        case N_SND_GETPAN: return num(t->pan);
        case N_SND_SETTR: {
            if (a0.t != AV_OBJ)
                return undef();
            static const char *const keys[4] = { "ll", "lr", "rr", "rl" };
            float *dst[4] = { &t->ll, &t->lr, &t->rr, &t->rl };
            for (int i = 0; i < 4; i++) {
                as_val v = fla_obj_get(f, a0.r, keys[i]);
                if (v.t != AV_UNDEF)
                    *dst[i] = (float)to_num(f, v);
            }
            return undef();
        }
        default: {
            float vals[4] = { t->ll, t->lr, t->rr, t->rl };
            int32_t r = fla_new_object(f, f->proto_object);
            static const char *const keys[4] = { "ll", "lr", "rr", "rl" };
            for (int i = 0; i < 4; i++)
                fla_obj_set(f, r, keys[i], num(vals[i]));
            return objv(r);
        }
        }
    }
    case N_ISDOWN: return boolean(f->last_key && (int)to_num(f, a0) == f->last_key);
    case N_GETCODE:
    case N_GETASCII: return num(f->last_key);
    }
    return undef();
}

/* ---- Setting up ---- */

typedef struct {
    const char *name;
    int id;
} nat;

static void methods(qt_flash *f, int32_t o, const nat *list, int n)
{
    for (int i = 0; i < n; i++)
        set_hidden(f, o, list[i].name, objv(new_native(f, list[i].id)));
}

static int32_t ctor(qt_flash *f, const char *name, int id, int32_t proto)
{
    int32_t c = new_native(f, id);
    if (proto >= 0) {
        set_hidden(f, c, "prototype", objv(proto));
        set_hidden(f, proto, "constructor", objv(c));
    }
    set_hidden(f, f->global, name, objv(c));
    return c;
}

void fla_init(qt_flash *f)
{
    f->stack = bb_calloc(MAX_STACK, sizeof *f->stack, BB_TAG(as_val));
    f->start_ticks = tb_TickCount();
    f->proto_object = fla_new_object(f, -1);
    f->proto_function = fla_new_object(f, f->proto_object);
    f->global = fla_new_object(f, f->proto_object);
    f->proto_array = fla_new_object(f, f->proto_object);
    f->proto_string = fla_new_object(f, f->proto_object);
    f->proto_number = fla_new_object(f, f->proto_object);
    f->proto_boolean = fla_new_object(f, f->proto_object);
    f->proto_date = fla_new_object(f, f->proto_object);
    f->proto_color = fla_new_object(f, f->proto_object);
    f->proto_sound = fla_new_object(f, f->proto_object);
    f->proto_clip = fla_new_object(f, f->proto_object);
    static const nat globals[] = {
        { "escape", N_ESCAPE }, { "unescape", N_UNESCAPE }, { "parseInt", N_PARSEINT },
        { "parseFloat", N_PARSEFLOAT }, { "isNaN", N_ISNAN }, { "isFinite", N_ISFINITE },
        { "getTimer", N_GETTIMER }, { "getVersion", N_GETVERSION }, { "updateAfterEvent", N_UPDATE },
        { "ASSetPropFlags", N_ASSETPROPFLAGS }, { "XML", N_XML }, { "XMLSocket", N_XML }, { "LoadVars", N_XML },
        { "targetPath", N_TARGETPATH }, { "setInterval", N_NOOP }, { "clearInterval", N_NOOP },
    };
    methods(f, f->global, globals, (int)(sizeof globals / sizeof globals[0]));
    static const nat obj_m[] = { { "toString", N_OBJ_TOSTRING }, { "valueOf", N_OBJ_VALUEOF },
                                 { "hasOwnProperty", N_OBJ_HASOWN }, { "addProperty", N_FALSE },
                                 { "watch", N_FALSE }, { "unwatch", N_FALSE } };
    methods(f, f->proto_object, obj_m, (int)(sizeof obj_m / sizeof obj_m[0]));
    static const nat fn_m[] = { { "call", N_FN_CALL }, { "apply", N_FN_APPLY } };
    methods(f, f->proto_function, fn_m, 2);
    static const nat str_m[] = {
        { "charAt", N_CHARAT }, { "charCodeAt", N_CHARCODEAT }, { "concat", N_CONCAT }, { "indexOf", N_INDEXOF },
        { "lastIndexOf", N_LASTINDEXOF }, { "slice", N_SLICE }, { "split", N_SPLIT }, { "substr", N_SUBSTR },
        { "substring", N_SUBSTRING }, { "toLowerCase", N_TOLOWER }, { "toUpperCase", N_TOUPPER },
        { "toString", N_STR_TOSTRING }, { "valueOf", N_STR_TOSTRING },
    };
    methods(f, f->proto_string, str_m, (int)(sizeof str_m / sizeof str_m[0]));
    static const nat num_m[] = { { "toString", N_NUM_TOSTRING }, { "valueOf", N_PRIM_VALUEOF } };
    methods(f, f->proto_number, num_m, 2);
    static const nat bool_m[] = { { "toString", N_OBJ_TOSTRING }, { "valueOf", N_PRIM_VALUEOF } };
    methods(f, f->proto_boolean, bool_m, 2);
    static const nat arr_m[] = {
        { "push", N_PUSH }, { "pop", N_POP }, { "shift", N_SHIFT }, { "unshift", N_UNSHIFT }, { "join", N_JOIN },
        { "reverse", N_REVERSE }, { "slice", N_ASLICE }, { "splice", N_SPLICE }, { "concat", N_ACONCAT },
        { "sort", N_SORT }, { "toString", N_ATOSTRING },
    };
    methods(f, f->proto_array, arr_m, (int)(sizeof arr_m / sizeof arr_m[0]));
    static const nat date_m[] = {
        { "getTime", N_GETTIME }, { "getFullYear", N_GETFULLYEAR }, { "getYear", N_GETYEAR },
        { "getMonth", N_GETMONTH }, { "getDate", N_GETDATE }, { "getDay", N_GETDAY }, { "getHours", N_GETHOURS },
        { "getMinutes", N_GETMINUTES }, { "getSeconds", N_GETSECONDS }, { "getMilliseconds", N_GETMS },
        { "getTimezoneOffset", N_GETTZ }, { "setTime", N_SETTIME }, { "toString", N_DATE_TOSTRING },
        { "valueOf", N_GETTIME },
    };
    methods(f, f->proto_date, date_m, (int)(sizeof date_m / sizeof date_m[0]));
    static const nat mc_m[] = {
        { "play", N_MC_PLAY }, { "stop", N_MC_STOP }, { "gotoAndPlay", N_MC_GOTOPLAY },
        { "gotoAndStop", N_MC_GOTOSTOP }, { "nextFrame", N_MC_NEXT }, { "prevFrame", N_MC_PREV },
        { "duplicateMovieClip", N_MC_DUP }, { "removeMovieClip", N_MC_REMOVE }, { "getBytesLoaded", N_MC_LOADED },
        { "getBytesTotal", N_MC_TOTAL }, { "hitTest", N_MC_HITTEST }, { "getBounds", N_MC_BOUNDS },
        { "globalToLocal", N_MC_G2L }, { "localToGlobal", N_MC_L2G }, { "swapDepths", N_MC_SWAP },
        { "startDrag", N_MC_DRAG }, { "stopDrag", N_MC_STOPDRAG }, { "attachMovie", N_MC_ATTACH },
        { "getURL", N_MC_GETURL }, { "loadMovie", N_MC_LOADMOVIE }, { "loadVariables", N_MC_LOADMOVIE },
        { "unloadMovie", N_NOOP }, { "getDepth", N_MC_DEPTH },
    };
    methods(f, f->proto_clip, mc_m, (int)(sizeof mc_m / sizeof mc_m[0]));
    static const nat color_m[] = { { "setRGB", N_SETRGB }, { "getRGB", N_GETRGB }, { "setTransform", N_SETTRANSFORM },
                                   { "getTransform", N_GETTRANSFORM } };
    methods(f, f->proto_color, color_m, 4);
    static const nat sound_m[] = {
        { "attachSound", N_SND_ATTACH }, { "start", N_SND_START },     { "stop", N_SND_STOP },
        { "setVolume", N_SND_SETVOL },   { "getVolume", N_SND_GETVOL }, { "setPan", N_SND_SETPAN },
        { "getPan", N_SND_GETPAN },      { "setTransform", N_SND_SETTR }, { "getTransform", N_SND_GETTR },
    };
    methods(f, f->proto_sound, sound_m, (int)(sizeof sound_m / sizeof sound_m[0]));
    ctor(f, "Object", N_OBJECT, f->proto_object);
    ctor(f, "Function", N_FUNCTION, f->proto_function);
    ctor(f, "Array", N_ARRAY, f->proto_array);
    int32_t sc = ctor(f, "String", N_STRING, f->proto_string);
    set_hidden(f, sc, "fromCharCode", objv(new_native(f, N_FROMCHARCODE)));
    int32_t nc = ctor(f, "Number", N_NUMBER, f->proto_number);
    set_hidden(f, nc, "MAX_VALUE", num(1.7976931348623157e308));
    set_hidden(f, nc, "MIN_VALUE", num(5e-324));
    set_hidden(f, nc, "NaN", num(NAN));
    set_hidden(f, nc, "POSITIVE_INFINITY", num(INFINITY));
    set_hidden(f, nc, "NEGATIVE_INFINITY", num(-INFINITY));
    ctor(f, "Boolean", N_BOOLEAN, f->proto_boolean);
    ctor(f, "Date", N_DATE, f->proto_date);
    ctor(f, "Color", N_COLOR, f->proto_color);
    ctor(f, "Sound", N_SOUND, f->proto_sound);
    ctor(f, "MovieClip", N_NOOP, f->proto_clip);
    set_hidden(f, f->global, "NaN", num(NAN));
    set_hidden(f, f->global, "Infinity", num(INFINITY));
    int32_t math = fla_new_object(f, f->proto_object);
    static const nat math_m[] = {
        { "abs", N_ABS }, { "acos", N_ACOS }, { "asin", N_ASIN }, { "atan", N_ATAN }, { "atan2", N_ATAN2 },
        { "ceil", N_CEIL }, { "cos", N_COS }, { "exp", N_EXP }, { "floor", N_FLOOR }, { "log", N_LOG },
        { "max", N_MAX }, { "min", N_MIN }, { "pow", N_POW }, { "random", N_RANDOM }, { "round", N_ROUND },
        { "sin", N_SIN }, { "sqrt", N_SQRT }, { "tan", N_TAN },
    };
    methods(f, math, math_m, (int)(sizeof math_m / sizeof math_m[0]));
    static const struct {
        const char *name;
        double v;
    } consts[] = { { "E", M_E }, { "LN10", M_LN10 }, { "LN2", M_LN2 }, { "LOG10E", M_LOG10E }, { "LOG2E", M_LOG2E },
                   { "PI", M_PI }, { "SQRT1_2", M_SQRT1_2 }, { "SQRT2", M_SQRT2 } };
    for (size_t i = 0; i < sizeof consts / sizeof consts[0]; i++)
        set_hidden(f, math, consts[i].name, num(consts[i].v));
    set_hidden(f, f->global, "Math", objv(math));
    int32_t key = fla_new_object(f, f->proto_object);
    static const nat key_m[] = { { "isDown", N_ISDOWN }, { "getCode", N_GETCODE }, { "getAscii", N_GETASCII },
                                 { "isToggled", N_FALSE } };
    methods(f, key, key_m, 4);
    static const struct {
        const char *name;
        int v;
    } keys[] = { { "BACKSPACE", 8 }, { "CAPSLOCK", 20 }, { "CONTROL", 17 }, { "DELETEKEY", 46 }, { "DOWN", 40 },
                 { "END", 35 }, { "ENTER", 13 }, { "ESCAPE", 27 }, { "HOME", 36 }, { "INSERT", 45 }, { "LEFT", 37 },
                 { "PGDN", 34 }, { "PGUP", 33 }, { "RIGHT", 39 }, { "SHIFT", 16 }, { "SPACE", 32 }, { "TAB", 9 },
                 { "UP", 38 } };
    for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++)
        set_hidden(f, key, keys[i].name, num(keys[i].v));
    set_hidden(f, f->global, "Key", objv(key));
    int32_t mouse = fla_new_object(f, f->proto_object);
    static const nat mouse_m[] = { { "show", N_NOOP }, { "hide", N_NOOP } };
    methods(f, mouse, mouse_m, 2);
    set_hidden(f, f->global, "Mouse", objv(mouse));
    int32_t sel = fla_new_object(f, f->proto_object);
    static const nat sel_m[] = { { "getFocus", N_NULL }, { "setFocus", N_FALSE }, { "getBeginIndex", N_NULL },
                                 { "getEndIndex", N_NULL }, { "getCaretIndex", N_NULL }, { "setSelection", N_NOOP } };
    methods(f, sel, sel_m, 6);
    set_hidden(f, f->global, "Selection", objv(sel));
    f->allocs = 0;
}

void fla_free(qt_flash *f)
{
    for (int i = 0; i < f->nobjs; i++)
        if (f->objs[i].used) {
            bb_free(f->objs[i].props);
            bb_free(f->objs[i].el);
            bb_free(f->objs[i].params);
        }
    bb_free(f->objs);
    for (int i = 0; i < f->nstrs; i++)
        if (f->strs[i].used)
            bb_free(f->strs[i].s);
    bb_free(f->strs);
    bb_free(f->stack);
    bb_free(f->trace);
}

/* ---- Sweeping ---- */

static void mark_val(qt_flash *f, as_val v);

static void mark_obj(qt_flash *f, int32_t k)
{
    /* iteratively along prototypes and scopes, recursively into values */
    for (int guard = 0; k >= 0 && k < f->nobjs && f->objs[k].used && !f->objs[k].mark && guard < 100000; guard++) {
        as_obj *o = &f->objs[k];
        o->mark = true;
        for (int i = 0; i < o->nprops; i++) {
            if (o->props[i].name >= 0 && o->props[i].name < f->nstrs)
                f->strs[o->props[i].name].mark = true;
            mark_val(f, o->props[i].v);
            o = &f->objs[k];
        }
        for (int i = 0; i < o->nel; i++) {
            mark_val(f, o->el[i]);
            o = &f->objs[k];
        }
        for (int i = 0; i < o->nparams; i++)
            if (o->params[i] >= 0 && o->params[i] < f->nstrs)
                f->strs[o->params[i]].mark = true;
        mark_val(f, o->prim);
        if (o->pool >= 0)
            mark_obj(f, o->pool);
        if (o->scope >= 0)
            mark_obj(f, o->scope);
        k = f->objs[k].proto;
    }
}

static void mark_val(qt_flash *f, as_val v)
{
    if (v.t == AV_STR && v.r >= 0 && v.r < f->nstrs)
        f->strs[v.r].mark = true;
    else if (v.t == AV_OBJ)
        mark_obj(f, v.r);
}

void fla_collect(qt_flash *f)
{
    if (f->allocs < 20000 || f->depth)
        return;
    f->allocs = 0;
    for (int i = 0; i < f->nobjs; i++)
        f->objs[i].mark = false;
    for (int i = 0; i < f->nstrs; i++)
        f->strs[i].mark = false;
    int32_t roots[] = { f->global, f->proto_object, f->proto_array, f->proto_function, f->proto_string,
                        f->proto_number, f->proto_boolean, f->proto_date, f->proto_color, f->proto_sound,
                        f->proto_clip };
    for (size_t i = 0; i < sizeof roots / sizeof roots[0]; i++)
        mark_obj(f, roots[i]);
    for (int i = 0; i < f->nclips; i++)
        if (f->clips[i].used)
            mark_obj(f, f->clips[i].vars);
    for (int i = 0; i < f->sp; i++)
        mark_val(f, f->stack[i]);
    for (int i = 0; i < f->nobjs; i++) {
        as_obj *o = &f->objs[i];
        if (o->used && !o->mark) {
            bb_free(o->props);
            bb_free(o->el);
            bb_free(o->params);
            memset(o, 0, sizeof *o);
        }
    }
    for (int i = 0; i < f->nstrs; i++) {
        as_str *s = &f->strs[i];
        if (s->used && !s->mark) {
            bb_free(s->s);
            memset(s, 0, sizeof *s);
        }
    }
}

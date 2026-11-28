/*
 * Wired sprites (QuickTime 3 and 4): actions a sprite track's samples
 * attach to events, run as the movie plays.
 *
 * A sprite atom (or the sample's root) holds 'evnt' atoms whose IDs are
 * the events ('clik' mouse down on the sprite, 'cend' its mouse up,
 * 'entr', 'exit' and 'move' as the mouse comes and goes, 'idle' at the
 * track's idle frequency, 'fram' when the sample is shown).  Each holds
 * 'actn' atoms: 'whic' the action, 'parm' 1..n its parameters (data, or an
 * 'expr' to evaluate), 'targ' what it acts on (a sprite, a track, the
 * movie) and 'flag' whether a value is a change from the current one.
 * Expressions are 'oprn' operands (constants, variables, the movie's,
 * tracks' and sprites' properties, the mouse, maths) and 'oper' operators
 * over operands; kActionCase and kActionWhile run 'list's of actions on
 * 'test's.  Values are floats, as QuickTime's were.
 *
 * QuickTime 4 and 5's actions beyond the sprites': on text tracks (the
 * text media's properties: pasting, the box, styles, colours, highlight,
 * drop shadow, finding, hypertext faces and colours; their links,
 * 'htxt' samples' 'wtxt' ranges, take clicks and the mouse coming and
 * going), Flash tracks (their media handler: the view, frames and labels,
 * variables), QuickTime VR (angles, nodes, the default view, hot spots),
 * music tracks (notes and controllers on the movie's synthesizer, a part
 * to the channel it gets in turn; delay and duration in ticks, our
 * reading), wired lists (qt_wired_list.c; from XML, and from local files:
 * nothing is fetched or sent over the network), strings (string
 * variables and operands), GoToURL (the program's filter, then a movie on
 * this machine in this one's place, else the host's handler), status
 * strings, app messages, pushed and popped times, and scripts (the
 * program's mcActionDoScript, else an AppleScript run here).
 *
 * Flash tracks' own buttons take the mouse (qt_flash.c), and what their
 * actions ask of the movie (stop, play, a frame, a URL) is done to it
 * here.  Child movies (movie tracks) are the targets 'moti', 'mtix',
 * 'motn', 'momi' and 'momn' name: the movie actions on them set their own
 * rate and time, and LoadChildMovie loads another of the track's data
 * references.  Custom action handlers (kActionOpenCustomActionHandler)
 * are opened as the components they describe and kept with the movie;
 * an action Blue Box doesn't know goes to the program's action filter as
 * mcActionExecuteOneActionForQTEvent, where a program's own handler takes
 * it, using the controller's mcActionPerformActionList,
 * mcActionEvaluateExpression and mcActionFetchParameterAs to run lists,
 * evaluate expressions and fetch parameters (qt_wired_controller_action).
 */
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "qd_internal.h"
#include "qt_atoms.h"
#include "qt_errors.h"
#include "qt_flash.h"
#include "qt_movie_internal.h"
#include "qt_native.h"
#include "qt_sprite.h"
#include "qt_wired.h"
#include "qt_wired_list.h"
#include "qt_text.h"
#include "qt_comp.h"
#include "qt_music.h"
#include "qt_vr_internal.h"
#include "applescript.h"
#include "machine.h"
#include "tb_internal.h"

static uint32_t four(const char *s) { return (uint32_t)s[0] << 24 | (uint32_t)s[1] << 16 | (uint32_t)s[2] << 8 | (uint8_t)s[3]; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v; }
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8), p[1] = (uint8_t)v; }

typedef struct {
    qtm_movie *mv;
    gaddr movie;
    qt_native *native;
    int track;            /* the sprite track's place in the movie */
    qt_sprite *s;
    uint32_t sprite;      /* the sprite whose handler runs (0: the track's) */
    const uint8_t *c;     /* the sample's atoms */
    size_t n;
    double mx, my;        /* the mouse, in the track */
    int depth;
    bool changed;         /* sprites changed: the track is drawn again */
    /* a track that isn't a sprite track keeps its variables here (s NULL) */
    float *vv;
    uint32_t *vid;
    int *nv, maxv;
    uint32_t handlers;    /* the atom whose 'evnt's run (a text link), 0: the sprite's or the root's */
} wctx;

static double get_var(const wctx *x, uint32_t id)
{
    if (x->s)
        return qt_sprite_var(x->s, id);
    for (int i = 0; x->nv && i < *x->nv; i++)
        if (x->vid[i] == id)
            return x->vv[i];
    return 0;
}

static void set_var(wctx *x, uint32_t id, double v)
{
    if (x->s) {
        qt_sprite_set_var(x->s, id, v);
        return;
    }
    if (!x->nv)
        return;
    for (int i = 0; i < *x->nv; i++)
        if (x->vid[i] == id) {
            x->vv[i] = (float)v;
            return;
        }
    if (*x->nv < x->maxv)
        x->vid[*x->nv] = id, x->vv[(*x->nv)++] = (float)v;
}

static void run_list(wctx *x, uint32_t parent);
static double eval_expr(wctx *x, uint32_t expr);

/* ---- Atoms ---- */

static const uint8_t *leaf(const wctx *x, uint32_t atom, uint32_t *len)
{
    *len = 0;
    return atom ? qta_data(x->c, x->n, atom, len) : NULL;
}

static uint32_t child(const wctx *x, uint32_t parent, uint32_t type, uint32_t id)
{
    if (!parent)
        return 0;
    return id ? qta_find(x->c, x->n, parent, type, id) : qta_index(x->c, x->n, parent, type, 1, NULL);
}

/* A number from leaf data of a kind: 'h' short, 'l' long, 'f' Fixed, 'b' Boolean, 'F' float. */
static double num(const uint8_t *d, uint32_t len, char kind)
{
    if (!d)
        return 0;
    switch (kind) {
    case 'h': return len >= 2 ? (int16_t)be16(d) : len ? (int8_t)d[0] : 0;
    case 'l': return len >= 4 ? (int32_t)be32(d) : len >= 2 ? (int16_t)be16(d) : 0;
    case 'f': return len >= 4 ? (int32_t)be32(d) / 65536.0 : 0;
    case 'b': return len >= 2 && d[0] == 0 ? d[1] != 0 : len ? d[0] != 0 : 0;
    case 'F':
        if (len >= 8) {
            uint64_t w = (uint64_t)be32(d) << 32 | be32(d + 4);
            double v;
            memcpy(&v, &w, 8);
            return v;
        }
        if (len >= 4) {
            uint32_t w = be32(d);
            float v;
            memcpy(&v, &w, 4);
            return v;
        }
        return 0;
    }
    return 0;
}

/* Parameter index of an action (or an operand): an expression's value, or its data. */
static double param(wctx *x, uint32_t a, uint32_t index, char kind)
{
    uint32_t p = child(x, a, four("parm"), index);
    if (!p)
        return 0;
    uint32_t e = child(x, p, four("expr"), 0);
    if (e)
        return eval_expr(x, e);
    uint32_t len;
    const uint8_t *d = leaf(x, p, &len);
    return num(d, len, kind);
}

static const uint8_t *param_data(wctx *x, uint32_t a, uint32_t index, uint32_t *len)
{
    return leaf(x, child(x, a, four("parm"), index), len);
}

/* ---- Targets ---- */

/* The sprite an action or operand is for: its target's, else the handler's. */
static uint32_t target_sprite(wctx *x, uint32_t a)
{
    if (!x->s)
        return 0;
    uint32_t t = child(x, a, four("targ"), 0);
    if (!t)
        return x->sprite;
    uint32_t len, k;
    const uint8_t *d;
    if ((k = child(x, t, four("spid"), 0))) {
        uint32_t e = child(x, k, four("expr"), 0);
        if (e)
            return (uint32_t)eval_expr(x, e);
        d = leaf(x, k, &len);
        return (uint32_t)num(d, len, 'l');
    }
    if ((k = child(x, t, four("spin"), 0))) {
        uint32_t e = child(x, k, four("expr"), 0);
        d = leaf(x, k, &len);
        int index = e ? (int)eval_expr(x, e) : (int)num(d, len, 'h');
        return qt_sprite_id(x->s, index);
    }
    if ((k = child(x, t, four("spna"), 0))) { /* a sprite named so in the key frame */
        d = leaf(x, k, &len);
        uint32_t klen;
        const uint8_t *key = qt_sprite_key_data(x->s, &klen);
        if (!d || !key)
            return 0;
        size_t nl = d[0] && d[0] < len ? d[0] : strnlen((const char *)d, len);
        const uint8_t *name = d[0] && d[0] < len ? d + 1 : d;
        for (int i = 1; i <= qta_count(key, klen, 0, four("sprt")); i++) {
            uint32_t id, sp = qta_index(key, klen, 0, four("sprt"), i, &id);
            uint32_t na = qta_find(key, klen, sp, four("name"), 1), nn;
            const uint8_t *nd = na ? qta_data(key, klen, na, &nn) : NULL;
            if (nd && nn >= nl && !memcmp(nd, name, nl))
                return id;
        }
        return 0;
    }
    return x->sprite;
}

/* The track an action or operand is for: its target's, else the sprite track. */
static qtm_track *target_track(wctx *x, uint32_t a)
{
    uint32_t t = child(x, a, four("targ"), 0), k, len;
    qtm_movie *mv = x->mv;
    if (t) {
        if ((k = child(x, t, four("trid"), 0)))
            return qtm_track_by_id(mv, (uint32_t)num(leaf(x, k, &len), len, 'l'));
        if ((k = child(x, t, four("trin"), 0))) {
            int i = (int)num(leaf(x, k, &len), len, 'l');
            return i >= 1 && i <= mv->ntracks ? mv->tracks[i - 1] : NULL;
        }
        if ((k = child(x, t, four("trty"), 0))) { /* a type, then an index among that type */
            const uint8_t *d = leaf(x, k, &len);
            uint32_t type = d && len >= 4 ? be32(d) : 0;
            int want = d && len >= 8 ? (int)be32(d + 4) : 1, n = 0;
            for (int i = 0; i < mv->ntracks; i++)
                if (mv->tracks[i]->media && mv->tracks[i]->media->type == type && ++n == want)
                    return mv->tracks[i];
            return NULL;
        }
    }
    return x->track >= 0 && x->track < mv->ntracks ? mv->tracks[x->track] : NULL;
}

/* ---- Sprite properties ---- */

static bool sprite_matrix(wctx *x, uint32_t id, double m[6])
{
    uint8_t b[36];
    uint32_t n;
    if (!qt_sprite_get(x->s, id, 1, b, &n))
        return false;
    m[0] = (int32_t)be32(b) / 65536.0, m[1] = (int32_t)be32(b + 4) / 65536.0;
    m[2] = (int32_t)be32(b + 12) / 65536.0, m[3] = (int32_t)be32(b + 16) / 65536.0;
    m[4] = (int32_t)be32(b + 24) / 65536.0, m[5] = (int32_t)be32(b + 28) / 65536.0;
    return true;
}

static void set_matrix(wctx *x, uint32_t id, const double m[6])
{
    uint8_t b[36] = { 0 };
    put32(b, (uint32_t)(int32_t)lround(m[0] * 65536)), put32(b + 4, (uint32_t)(int32_t)lround(m[1] * 65536));
    put32(b + 12, (uint32_t)(int32_t)lround(m[2] * 65536)), put32(b + 16, (uint32_t)(int32_t)lround(m[3] * 65536));
    put32(b + 24, (uint32_t)(int32_t)lround(m[4] * 65536)), put32(b + 28, (uint32_t)(int32_t)lround(m[5] * 65536));
    put32(b + 32, 0x40000000);
    qt_sprite_set(x->s, id, 1, b, 36);
    x->changed = true;
}

static double sprite_short(wctx *x, uint32_t id, uint32_t prop)
{
    uint8_t b[36];
    uint32_t n;
    return qt_sprite_get(x->s, id, prop, b, &n) && n >= 2 ? (int16_t)be16(b) : 0;
}

static void set_short(wctx *x, uint32_t id, uint32_t prop, double v)
{
    uint8_t b[2];
    put16(b, (uint16_t)(int16_t)lround(v));
    qt_sprite_set(x->s, id, prop, b, 2);
    x->changed = true;
}

/* An action's value with its flags: a change from the current one, a
 * toggle, wrapping between 'minv' and 'maxv'. */
static double flagged(wctx *x, uint32_t a, double v, double current)
{
    uint32_t len;
    const uint8_t *f = leaf(x, child(x, a, four("flag"), 0), &len);
    uint32_t flags = f && len >= 4 ? be32(f) : 0;
    if (flags & (1 << 3))
        return current ? 0 : 1;
    if (!(flags & (1 << 1)))
        return v;
    v += current;
    uint32_t lo = child(x, a, four("minv"), 0), hi = child(x, a, four("maxv"), 0);
    if (lo || hi) {
        double mn = lo ? num(leaf(x, lo, &len), len, len >= 4 ? 'l' : 'h') : -1e30;
        double mx = hi ? num(leaf(x, hi, &len), len, len >= 4 ? 'l' : 'h') : 1e30;
        if (flags & (1 << 2)) {
            if (v > mx)
                v = mn + (v - mx - 1);
            if (v < mn)
                v = mx - (mn - v - 1);
        } else {
            v = v < mn ? mn : v > mx ? mx : v;
        }
    }
    return v;
}

/* ---- Expressions ---- */

static double movie_time(const wctx *x) { return tb_GetMovieTime((int32_t)x->movie, 0); }

static char *operand_str(wctx *x, uint32_t oprn);
static bool more_operand(wctx *x, uint32_t o, uint32_t type, double *v);

static double operand(wctx *x, uint32_t oprn)
{
    uint32_t o = qta_index(x->c, x->n, oprn, 0, 1, NULL);
    if (!o)
        return 0;
    uint32_t type = qta_type(x->c, o), len;
    const uint8_t *d;
    qtm_track *t;
    uint32_t sp;
    int r[4];
    if (!x->s && type >= 3072 && type < 4096 && type != 3079 && type != 3082)
        return 0; /* a sprite's, in a track without sprites */
    switch (type) {
    case 1: { uint32_t e = child(x, o, four("expr"), 0); return e ? eval_expr(x, e) : 0; } /* kOperandExpression */
    case 2: d = leaf(x, o, &len); return num(d, len, 'F');                                  /* kOperandConstant */
    case 6: return 10000;                         /* kOperandConnectionSpeed: a fast network */
    case 7: case 8: case 9: case 10: case 11: case 12:
    case 13: case 14: case 15: case 16: case 17: case 18: {
        time_t now = (time_t)machine_unix_now();
        struct tm tm;
        if (type <= 12)
            gmtime_r(&now, &tm);
        else
            localtime_r(&now, &tm);
        switch ((type - 7) % 6) {
        case 0: return tm.tm_mday;
        case 1: return tm.tm_mon + 1;
        case 2: return tm.tm_year + 1900;
        case 3: return tm.tm_hour;
        case 4: return tm.tm_min;
        default: return tm.tm_sec;
        }
    }
    case 19: case 29: return 0;                   /* not registered for QuickTime Pro */
    case 20: return 1;                            /* kOperandPlatformRunningOn: the Mac OS */
    case 21: return (double)0x04128000u;          /* kOperandQuickTimeVersion */
    case 24: return (double)tb_TickCount();
    case 25: return tb_GetMovieDuration((int32_t)x->movie);
    case 27: return 64.0 * 1024 * 1024;           /* kOperandFreeMemory */
    case 28: return 1;                            /* kOperandNetworkStatus: connected */
    case 30: return 0x0910;                       /* kOperandSystemVersion */
    case 1024: return tb_GetMovieVolume(x->movie);
    case 1025: return (int32_t)tb_GetMovieRate((int32_t)x->movie) / 65536.0;
    case 1026: return x->mv->play_hints & 2 ? 1 : 0;
    case 1027: return x->mv->play_hints & 4 ? 1 : 0;
    case 1028: return movie_time(x);
    case 1029: return tb_GetMovieDuration((int32_t)x->movie);
    case 1030: return x->mv->scale;
    case 1031: case 1032: {
        gaddr box = tb_NewPtr(8, false, true);
        tb_GetMovieBox(x->movie, box);
        double v = type == 1031 ? (int16_t)rd16(box + 6) - (int16_t)rd16(box + 2) : (int16_t)rd16(box + 4) - (int16_t)rd16(box);
        tb_DisposePtr(box);
        return v;
    }
    case 1033: return 100000;                     /* kOperandMovieLoadState: complete */
    case 1034: return x->mv->ntracks;
    case 1035: return 1;
    case 2048: t = target_track(x, o); return t ? t->volume : 0;
    case 2050: t = target_track(x, o); return t ? (t->flags & 1) != 0 : 0;
    case 2051: t = target_track(x, o); return t ? t->layer : 0;
    case 2052: t = target_track(x, o); return t ? t->width / 65536.0 : 0;
    case 2053: t = target_track(x, o); return t ? t->height / 65536.0 : 0;
    case 2054: t = target_track(x, o); return t ? (double)qtm_track_duration(t) : 0;
    case 2056: t = target_track(x, o); return t ? t->id : 0;
    case 2057: { uint32_t *m; return x->s ? *qt_sprite_idle(x->s, &m) : 0; }
    case 3072: case 3073: case 3074: case 3075:   /* bounds */
        sp = target_sprite(x, o);
        if (!qt_sprite_bounds(x->s, sp, r))
            return 0;
        return type == 3072 ? r[1] : type == 3073 ? r[0] : type == 3074 ? r[3] : r[2];
    case 3076: return sprite_short(x, target_sprite(x, o), 100);
    case 3077: return sprite_short(x, target_sprite(x, o), 4);
    case 3078: return sprite_short(x, target_sprite(x, o), 5);
    case 3079: return get_var(x, (uint32_t)param(x, o, 1, 'l')); /* a string's number is kept with it */
    case 3080: return qt_sprite_count(x->s);
    case 3081: return qt_sprite_image_count(x->s);
    case 3082: return target_sprite(x, o);
    case 3083: return qt_sprite_index(x->s, target_sprite(x, o));
    case 3084: case 3085: case 3086: case 3087: case 3088: case 3089: case 3090: case 3091: {
        sp = target_sprite(x, o);
        double m[6];
        int idx = qt_sprite_index(x->s, sp), w = 0, h = 0;
        double rx = 0, ry = 0;
        uint8_t ib[2];
        uint32_t n2;
        if (!sprite_matrix(x, sp, m) || !idx || !qt_sprite_get(x->s, sp, 100, ib, &n2))
            return 0;
        qt_sprite_image_info(x->s, be16(ib), &w, &h, &rx, &ry);
        int corner = (int)(type - 3084) / 2;
        double px = (corner == 1 || corner == 2 ? w : 0) - rx, py = (corner >= 2 ? h : 0) - ry;
        return (type - 3084) % 2 ? m[1] * px + m[3] * py + m[5] : m[0] * px + m[2] * py + m[4];
    }
    case 3094: return qt_sprite_hit(x->s, param(x, o, 1, 'h'), param(x, o, 2, 'h'), true, false);
    case 5120: return x->mx;
    case 5121: return x->my;
    case 5122: { /* kOperandKeyIsDown: the key code in its parameter */
        gaddr keys = tb_NewPtr(16, false, true);
        tb_GetKeys(keys);
        int code = (int)param(x, o, 2, 'h');
        double down = code >= 0 && code < 128 ? (rd8(keys + (uint32_t)code / 8) >> (code % 8)) & 1 : 0;
        tb_DisposePtr(keys);
        return down;
    }
    case 5123: { /* kOperandRandom: between its two parameters (headless, the same each run) */
        double lo = param(x, o, 1, 'h'), hi = param(x, o, 2, 'h');
        return lo + (double)(machine_random() % (uint32_t)(hi - lo + 1 > 0 ? hi - lo + 1 : 1));
    }
    case 5124: case 5125: return 0;
    case 8192: return sin(param(x, o, 1, 'F'));
    case 8193: return cos(param(x, o, 1, 'F'));
    case 8194: return tan(param(x, o, 1, 'F'));
    case 8195: return atan(param(x, o, 1, 'F'));
    case 8197: return param(x, o, 1, 'F') * M_PI / 180;
    case 8198: return param(x, o, 1, 'F') * 180 / M_PI;
    case 8199: return sqrt(param(x, o, 1, 'F'));
    case 8200: return exp(param(x, o, 1, 'F'));
    case 8201: return log(param(x, o, 1, 'F'));
    }
    double v;
    if (more_operand(x, o, type, &v))
        return v;
    char *str = operand_str(x, oprn); /* a string operand, as a number */
    if (str) {
        v = atof(str);
        bb_free(str);
        return v;
    }
    LOGF(LOG_UNIMPL, "wired sprites: operand %u not evaluated\n", type);
    return 0;
}

static double eval_expr(wctx *x, uint32_t expr)
{
    if (++x->depth > 64) {
        x->depth--;
        return 0;
    }
    double v = 0;
    uint32_t o = qta_index(x->c, x->n, expr, 0, 1, NULL);
    if (o && qta_type(x->c, o) == four("oprn")) {
        v = operand(x, o);
    } else if (o && qta_type(x->c, o) == four("oper")) {
        uint32_t op = qta_id(x->c, o);
        int count = qta_count(x->c, x->n, o, four("oprn"));
        double a[8] = { 0 };
        for (int i = 0; i < count && i < 8; i++)
            a[i] = operand(x, qta_find(x->c, x->n, o, four("oprn"), (uint32_t)i + 1));
        if (op == four("add ")) {
            for (int i = 0; i < count && i < 8; i++)
                v += a[i];
        } else if (op == four("mult")) {
            v = 1;
            for (int i = 0; i < count && i < 8; i++)
                v *= a[i];
        } else if (op == four("sub ")) v = a[0] - a[1];
        else if (op == four("div ")) v = a[1] ? a[0] / a[1] : 0;
        else if (op == four("idiv")) v = a[1] ? trunc(a[0] / a[1]) : 0;
        else if (op == four("mod ")) v = (int64_t)a[1] ? (double)((int64_t)a[0] % (int64_t)a[1]) : 0;
        else if (op == four("or  ")) v = a[0] || a[1];
        else if (op == four("and ")) v = a[0] && a[1];
        else if (op == four("not ")) v = !a[0];
        else if (op == four("<   ")) v = a[0] < a[1];
        else if (op == four("<=  ")) v = a[0] <= a[1];
        else if (op == four("=   ")) v = a[0] == a[1];
        else if (op == four("!=  ")) v = a[0] != a[1];
        else if (op == four(">   ")) v = a[0] > a[1];
        else if (op == four(">=  ")) v = a[0] >= a[1];
        else if (op == four("abs ")) v = fabs(a[0]);
        else if (op == four("neg ")) v = -a[0];
    }
    x->depth--;
    return v;
}

/* ---- Strings (QuickTime 5): string variables, string operands ---- */

#define MAX_SVARS 128
typedef struct {
    const qtm_movie *mv;
    int track;
    uint32_t id;
    char *s;
} svar_t;
static svar_t svars[MAX_SVARS];

static char *sdup(const char *s)
{
    size_t n = strlen(s);
    char *d = bb_malloc(n + 1, BB_BYTES);
    if (d)
        memcpy(d, s, n + 1);
    return d;
}

static char *num_str(double v)
{
    char b[64];
    if (v == floor(v) && fabs(v) < 1e15)
        snprintf(b, sizeof b, "%.0f", v);
    else
        snprintf(b, sizeof b, "%g", v);
    return sdup(b);
}

static int svar_slot(const wctx *x, uint32_t id)
{
    for (int i = 0; i < MAX_SVARS; i++)
        if (svars[i].s && svars[i].mv == x->mv && svars[i].track == x->track && svars[i].id == id)
            return i;
    return -1;
}

static const char *svar(const wctx *x, uint32_t id)
{
    int i = svar_slot(x, id);
    return i >= 0 ? svars[i].s : NULL;
}

static void clear_svar(const wctx *x, uint32_t id)
{
    int i = svar_slot(x, id);
    if (i >= 0) {
        bb_free(svars[i].s);
        memset(&svars[i], 0, sizeof svars[i]);
    }
}

static void set_svar(wctx *x, uint32_t id, const char *s)
{
    int i = svar_slot(x, id);
    for (int k = 0; i < 0 && k < MAX_SVARS; k++)
        if (!svars[k].s)
            i = k;
    if (i < 0)
        return;
    bb_free(svars[i].s);
    svars[i] = (svar_t){ x->mv, x->track, id, sdup(s) };
    set_var(x, id, atof(s)); /* its number too, for expressions */
}

static char *operand_str(wctx *x, uint32_t oprn);

/* An expression as a string: a string operand's, else its number. */
static char *expr_str(wctx *x, uint32_t expr)
{
    uint32_t o = qta_index(x->c, x->n, expr, 0, 1, NULL);
    char *s = o && qta_type(x->c, o) == four("oprn") ? operand_str(x, o) : NULL;
    return s ? s : num_str(eval_expr(x, expr));
}

/* A parameter as a string: an expression's, or its data as a C string. */
static char *param_str(wctx *x, uint32_t a, uint32_t index)
{
    uint32_t p = child(x, a, four("parm"), index);
    if (!p)
        return sdup("");
    uint32_t e = child(x, p, four("expr"), 0);
    if (e)
        return expr_str(x, e);
    uint32_t len;
    const uint8_t *d = leaf(x, p, &len);
    size_t n = d ? strnlen((const char *)d, len) : 0;
    char *s = bb_malloc(n + 1, BB_BYTES);
    if (s) {
        if (n)
            memcpy(s, d, n);
        s[n] = 0;
    }
    return s;
}

/* A Str255 parameter (a C string where the length byte doesn't fit). */
static char *param_pstr(wctx *x, uint32_t a, uint32_t index)
{
    uint32_t len;
    const uint8_t *d = param_data(x, a, index, &len);
    if (d && len && d[0] < len && (d[0] + 1u == len || !d[d[0] + 1u])) {
        char *s = bb_malloc((size_t)d[0] + 1, BB_BYTES);
        if (s) {
            memcpy(s, d + 1, d[0]);
            s[d[0]] = 0;
        }
        return s;
    }
    return param_str(x, a, index);
}

/* ---- Other tracks' and the movie's state for wired actions ---- */

#define MAX_TSTATE 16
typedef struct {
    const qtm_movie *mv;
    int track;
    bool used, editable;
    int32_t sel[2];
    uint32_t hover;                 /* the hypertext link the mouse is over (1 on), 0 none */
    float vv[32];                   /* the track's variables */
    uint32_t vid[32];
    int nv;
} tstate_t;
static tstate_t tstate[MAX_TSTATE];

static tstate_t *text_state(const qtm_movie *mv, int track)
{
    for (int i = 0; i < MAX_TSTATE; i++)
        if (tstate[i].used && tstate[i].mv == mv && tstate[i].track == track)
            return &tstate[i];
    for (int i = 0; i < MAX_TSTATE; i++)
        if (!tstate[i].used) {
            memset(&tstate[i], 0, sizeof tstate[i]);
            tstate[i].used = true, tstate[i].mv = mv, tstate[i].track = track;
            return &tstate[i];
        }
    return &tstate[0];
}

/* The times kActionPushCurrentTime keeps, with their labels. */
#define MAX_TIMES 32
static struct {
    const qtm_movie *mv;
    int32_t time;
    char label[64];
} times[MAX_TIMES];
static int ntimes;

static void qt_wired_more_forget(const qtm_movie *mv)
{
    for (int i = 0; i < MAX_TSTATE; i++)
        if (tstate[i].used && (!mv || tstate[i].mv == mv))
            tstate[i].used = false;
    int k = 0;
    for (int i = 0; i < ntimes; i++)
        if (mv && times[i].mv != mv)
            times[k++] = times[i];
    ntimes = k;
}

static int track_place(const wctx *x, const qtm_track *t)
{
    for (int i = 0; t && i < x->mv->ntracks; i++)
        if (x->mv->tracks[i] == t)
            return i;
    return -1;
}

/* A track's media handler (its instance). */
static uint32_t handler_of(const qtm_track *t)
{
    return t && t->media ? (uint32_t)tb_GetMediaHandler((int32_t)t->media->token) : 0;
}

static int32_t media_time_now(const wctx *x, const qtm_track *t)
{
    return tb_TrackTimeToMediaTime((int32_t)movie_time(x), (int32_t)t->token);
}

/* TextMediaSetTextProperty / GetTextProperty on a text track, now. */
static int32_t text_property(const wctx *x, qtm_track *t, bool set, int32_t prop, gaddr data, int32_t size)
{
    uint32_t mh = handler_of(t);
    if (!mh)
        return paramErr;
    uint32_t args[4] = { (uint32_t)media_time_now(x, t), (uint32_t)prop, data, (uint32_t)size };
    return qtc_call_named(mh, set ? "TextMediaSetTextProperty" : "TextMediaGetTextProperty", args);
}

/* The text showing now on a text track (malloc'd C string). */
static char *text_now(const wctx *x, qtm_track *t)
{
    gaddr h = tb_NewHandle(0, false, false);
    char *s = NULL;
    if (h && text_property(x, t, false, 1 /* kTextTextHandle */, h, 4) == noErr) {
        int32_t n = tb_GetHandleSize(h);
        s = bb_malloc((size_t)(n > 0 ? n : 0) + 1, BB_BYTES);
        if (s) {
            if (n > 0)
                gget(s, rd32(h), (uint32_t)n);
            s[n > 0 ? n : 0] = 0;
        }
    }
    if (h)
        tb_DisposeHandle(h);
    return s ? s : sdup("");
}

static qt_text *text_drawing(const wctx *x, const qtm_track *t)
{
    int place = track_place(x, t);
    return place >= 0 ? qt_native_text(x->native, place) : NULL;
}

static gaddr guest_bytes(const void *p, uint32_t n)
{
    gaddr g = tb_NewPtr((int32_t)(n ? n : 1), false, true);
    if (g && n)
        gput(g, p, n);
    return g;
}

static void set_text_prop_bytes(const wctx *x, qtm_track *t, int32_t prop, const void *b, uint32_t n)
{
    gaddr g = guest_bytes(b, n);
    text_property(x, t, true, prop, g, (int32_t)n);
    tb_DisposePtr(g);
}

static void text_action(wctx *x, uint32_t which, uint32_t a)
{
    qtm_track *t = target_track(x, a);
    if (!t || !t->media || t->media->type != four("text"))
        return;
    uint8_t b[16];
    uint32_t len;
    const uint8_t *d;
    tstate_t *st = text_state(x->mv, track_place(x, t));
    switch (which) {
    case 12288: { /* PasteText(C string, start, end): the range replaced */
        char *add = param_str(x, a, 1), *now = text_now(x, t);
        size_t n = strlen(now);
        long s0 = (long)param(x, a, 2, 'l'), s1 = (long)param(x, a, 3, 'l');
        s0 = s0 < 0 ? 0 : (size_t)s0 > n ? (long)n : s0;
        s1 = s1 < s0 ? s0 : (size_t)s1 > n ? (long)n : s1;
        size_t an = strlen(add), out = (size_t)s0 + an + (n - (size_t)s1);
        char *nt = bb_malloc(out + 1, BB_BYTES);
        if (nt) {
            memcpy(nt, now, (size_t)s0);
            memcpy(nt + s0, add, an);
            memcpy(nt + s0 + an, now + s1, n - (size_t)s1);
            set_text_prop_bytes(x, t, 2, nt, (uint32_t)out);
            st->sel[0] = st->sel[1] = (int32_t)(s0 + (long)an);
        }
        bb_free(nt);
        bb_free(add);
        bb_free(now);
        break;
    }
    case 12291: /* SetTextBox(left, top, right, bottom) */
        put16(b, (uint16_t)(int16_t)param(x, a, 2, 'h')), put16(b + 2, (uint16_t)(int16_t)param(x, a, 1, 'h'));
        put16(b + 4, (uint16_t)(int16_t)param(x, a, 4, 'h')), put16(b + 6, (uint16_t)(int16_t)param(x, a, 3, 'h'));
        set_text_prop_bytes(x, t, 20, b, 8);
        break;
    case 12292: /* SetTextStyle(TextStyle) */
        if ((d = param_data(x, a, 1, &len)) && len >= 12)
            set_text_prop_bytes(x, t, 3, d, 12);
        break;
    case 12293: /* SetSelection(start, end) */
        st->sel[0] = (int32_t)param(x, a, 1, 'l'), st->sel[1] = (int32_t)param(x, a, 2, 'l');
        put32(b, (uint32_t)st->sel[0]), put32(b + 4, (uint32_t)st->sel[1]);
        set_text_prop_bytes(x, t, 4, b, 8);
        break;
    case 12294: /* SetBackgroundColor(ModifierTrackGraphicsModeRecord) */
    case 12295: /* SetForegroundColor */
        if ((d = param_data(x, a, 1, &len)) && len >= 10)
            set_text_prop_bytes(x, t, which == 12294 ? 5 : 6, d + 4, 6);
        break;
    case 12296: text_property(x, t, true, 7, (gaddr)(uint32_t)param(x, a, 1, 'l'), 4); break; /* SetFace */
    case 12297: text_property(x, t, true, 8, (gaddr)(uint32_t)param(x, a, 1, 'l'), 4); break; /* SetFont */
    case 12298: text_property(x, t, true, 9, (gaddr)(uint32_t)param(x, a, 1, 'l'), 4); break; /* SetSize */
    case 12299: /* SetAlignment(short) */
        put16(b, (uint16_t)(int16_t)param(x, a, 1, 'h'));
        set_text_prop_bytes(x, t, 10, b, 2);
        break;
    case 12300: /* SetHilite(start, end, graphics mode record) */
        put32(b, (uint32_t)(int32_t)param(x, a, 1, 'l')), put32(b + 4, (uint32_t)(int32_t)param(x, a, 2, 'l'));
        memset(b + 8, 0, 6);
        if ((d = param_data(x, a, 3, &len)) && len >= 10)
            memcpy(b + 8, d + 4, 6);
        set_text_prop_bytes(x, t, 11, b, 14);
        break;
    case 12301: /* SetDropShadow(Point, short translucency) */
        if ((d = param_data(x, a, 1, &len)) && len >= 4) {
            memcpy(b, d, 4);
            put16(b + 4, (uint16_t)(int16_t)param(x, a, 2, 'h'));
            set_text_prop_bytes(x, t, 12, b, 6);
        }
        break;
    case 12302: text_property(x, t, true, 13, (gaddr)(uint32_t)param(x, a, 1, 'l'), 4); break; /* SetDisplayFlags */
    case 12304: { /* RelativeScroll(dx, dy): the text box moved */
        qt_text *tx = text_drawing(x, t);
        if (tx) {
            int16_t r[4];
            qt_text_box(tx, r);
            int dx = (int)param(x, a, 1, 'h'), dy = (int)param(x, a, 2, 'h');
            r[0] = (int16_t)(r[0] + dy), r[2] = (int16_t)(r[2] + dy), r[1] = (int16_t)(r[1] + dx), r[3] = (int16_t)(r[3] + dx);
            for (int k = 0; k < 4; k++)
                put16(b + k * 2, (uint16_t)r[k]);
            set_text_prop_bytes(x, t, 20, b, 8);
        }
        break;
    }
    case 12305: { /* FindText(flags, Str255, colour): the next match highlighted */
        int32_t flags = (int32_t)param(x, a, 1, 'l');
        char *want = param_pstr(x, a, 2), *now = text_now(x, t);
        size_t wl = strlen(want);
        const char *hit = NULL;
        for (const char *p = now + (st->sel[1] > 0 && (size_t)st->sel[1] <= strlen(now) ? st->sel[1] : 0); wl && *p; p++)
            if (flags & 4 /* findTextCaseSensitive */ ? !strncmp(p, want, wl) : !strncasecmp(p, want, wl)) {
                hit = p;
                break;
            }
        if (hit) {
            st->sel[0] = (int32_t)(hit - now), st->sel[1] = st->sel[0] + (int32_t)wl;
            put32(b, (uint32_t)st->sel[0]), put32(b + 4, (uint32_t)st->sel[1]);
            memset(b + 8, 0, 6);
            if ((d = param_data(x, a, 3, &len)) && len >= 10)
                memcpy(b + 8, d + 4, 6);
            set_text_prop_bytes(x, t, 11, b, 14);
        }
        bb_free(want);
        bb_free(now);
        break;
    }
    case 12306: /* SetHyperTextFace(index, face) */
    case 12307: /* SetHyperTextColor(index, graphics mode record) */
        put16(b, (uint16_t)(int16_t)param(x, a, 1, 'h'));
        if (which == 12306)
            put32(b + 2, (uint32_t)(int32_t)param(x, a, 2, 'l'));
        else if ((d = param_data(x, a, 2, &len)) && len >= 10)
            memcpy(b + 2, d + 4, 6);
        set_text_prop_bytes(x, t, which == 12306 ? 16 : 17, b, which == 12306 ? 6 : 8);
        break;
    case 12310: /* SetEditable(short) */
        st->editable = param(x, a, 1, 'h') != 0;
        break;
    case 12303: /* SetScroll(delay), KeyEntered, MouseDown: no scrolling or typing in a movie here */
    case 12308:
    case 12309:
        LOGF(LOG_UNIMPL, "wired text: action %u passed by\n", which);
        break;
    }
    qt_movie_redraw(x->mv);
}

static double text_operand(wctx *x, uint32_t type, uint32_t o)
{
    qtm_track *t = target_track(x, o);
    if (!t || !t->media || t->media->type != four("text"))
        return 0;
    tstate_t *st = text_state(x->mv, track_place(x, t));
    qt_text *tx = text_drawing(x, t);
    int16_t r[4] = { 0, 0, 0, 0 };
    if (tx)
        qt_text_box(tx, r);
    switch (type) {
    case 6144: return st->editable;
    case 6146: return st->sel[0];
    case 6147: return st->sel[1];
    case 6148: return r[1];
    case 6149: return r[0];
    case 6150: return r[3];
    case 6151: return r[2];
    case 6152: {
        char *s = text_now(x, t);
        double n = (double)strlen(s);
        bb_free(s);
        return n;
    }
    }
    return 0;
}

/* ---- QuickTime VR ---- */

static void vr_action(wctx *x, uint32_t which, uint32_t a)
{
    vr *v = vr_for_movie(x->movie, false);
    if (!v)
        return;
    switch (which) {
    case 4096: vr_set_angle(v, VR_PAN, (float)flagged(x, a, param(x, a, 1, 'F'), v->pan)); break;
    case 4097: vr_set_angle(v, VR_TILT, (float)flagged(x, a, param(x, a, 1, 'F'), v->tilt)); break;
    case 4098: vr_set_angle(v, VR_FOV, (float)flagged(x, a, param(x, a, 1, 'F'), v->fov)); break;
    case 4099: vr_show_default(v); break;
    case 4100: vr_go_to_node(v, (int32_t)param(x, a, 1, 'l')); break;
    case 4101: { /* EnableHotSpot(ID, enable) */
        uint32_t id = (uint32_t)param(x, a, 1, 'l');
        bool on = param(x, a, 2, 'b') != 0;
        int k = 0;
        while (k < v->noff_ids && v->off_ids[k] != id)
            k++;
        if (on && k < v->noff_ids)
            v->off_ids[k] = v->off_ids[--v->noff_ids];
        else if (!on && k == v->noff_ids && v->noff_ids < VR_MAX_DISABLED)
            v->off_ids[v->noff_ids++] = id;
        break;
    }
    case 4102: v->hots_visible = param(x, a, 1, 'b') != 0; break; /* ShowHotSpots */
    case 4103: { /* TranslateObject(x, y): the view centre moved */
        vr_set_center(v, v->vch + (float)param(x, a, 1, 'F'), v->vcv + (float)param(x, a, 2, 'F'));
        break;
    }
    case 4109: /* SetViewState(type, state) */
        if ((int32_t)param(x, a, 1, 'l') == 1 /* kQTVRCurrentState */)
            v->cur_state = (uint32_t)param(x, a, 2, 'h');
        break;
    default:
        LOGF(LOG_UNIMPL, "wired QuickTime VR: action %u passed by\n", which);
        return;
    }
    vr_update(v, true);
}

static double vr_operand(wctx *x, uint32_t type)
{
    vr *v = vr_for_movie(x->movie, false);
    if (!v)
        return 0;
    switch (type) {
    case 4096: return v->pan;
    case 4097: return v->tilt;
    case 4098: return v->fov;
    case 4099: return v->cur >= 0 ? v->nodes[v->cur].id : 0;
    case 4100: return v->hots_visible;
    case 4101: return v->vch;
    case 4102: return v->vcv;
    case 4103: return v->view_states;
    case 4104: return v->cur_state;
    }
    return 0;
}

/* ---- Music: notes and controllers on the movie's synthesizer ---- */

static int part_channel(int part)
{
    /* the parts in turn, drums on channel 10 */
    int c = part - 1;
    return c < 9 ? (c < 0 ? 0 : c) : c + 1 > 15 ? 15 : c + 1;
}

static void music_action(wctx *x, uint32_t which, uint32_t a)
{
    int ch = part_channel((int)param(x, a, 2, 'l'));
    int32_t delay = (int32_t)(param(x, a, 3, 'l') * 1000 / 60); /* ticks */
    machine_midi_event e[2];
    if (which == 5120) { /* PlayNote(desc, part, delay, pitch, velocity, duration) */
        int pitch = (int)param(x, a, 4, 'l') & 127, vel = (int)param(x, a, 5, 'l');
        int32_t dur = (int32_t)(param(x, a, 6, 'l') * 1000 / 60);
        e[0] = (machine_midi_event){ delay, (uint8_t)(0x90 | ch), (uint8_t)pitch, (uint8_t)(vel < 1 ? 1 : vel > 127 ? 127 : vel) };
        e[1] = (machine_midi_event){ delay + (dur > 0 ? dur : 1), (uint8_t)(0x80 | ch), (uint8_t)pitch, 0 };
        qt_movie_midi(x->movie, e, 2);
    } else if (which == 5121) { /* SetController(desc, part, delay, controller, value 8.8) */
        uint8_t m[3];
        if (qt_music_controller(ch, (uint32_t)param(x, a, 4, 'l'), (int16_t)param(x, a, 5, 'l'), m)) {
            e[0] = (machine_midi_event){ delay, m[0], m[1], m[2] };
            qt_movie_midi(x->movie, e, 1);
        }
    }
}

/* ---- Flash: through its media handler ---- */

static void flash_action(wctx *x, uint32_t which, uint32_t a)
{
    qtm_track *t = target_track(x, a);
    uint32_t mh = t && t->media && t->media->type == four("flsh") ? handler_of(t) : 0;
    if (!mh)
        return;
    switch (which) {
    case 10240: { /* SetPan(x%, y%) */
        uint32_t args[2] = { (uint32_t)(int16_t)param(x, a, 1, 'h'), (uint32_t)(int16_t)param(x, a, 2, 'h') };
        qtc_call_named(mh, "FlashMediaSetPan", args);
        break;
    }
    case 10241: { /* SetZoom(factor) */
        uint32_t args[1] = { (uint32_t)(int16_t)param(x, a, 1, 'h') };
        qtc_call_named(mh, "FlashMediaSetZoom", args);
        break;
    }
    case 10242: { /* SetZoomRect(l, t, r, b) */
        uint32_t args[4];
        for (int i = 0; i < 4; i++)
            args[i] = (uint32_t)(int32_t)param(x, a, (uint32_t)i + 1, 'l');
        qtc_call_named(mh, "FlashMediaSetZoomRect", args);
        break;
    }
    case 10243: /* GotoFrameNumber(frame) */
    case 10244: { /* GotoFrameLabel(label) */
        gaddr out = tb_NewPtr(4, false, true), label = 0;
        uint32_t args[2] = { (uint32_t)(int32_t)param(x, a, 1, 'l'), out };
        if (which == 10244) {
            char *s = param_str(x, a, 1);
            args[0] = label = guest_bytes(s, (uint32_t)strlen(s) + 1);
            bb_free(s);
        }
        if (qtc_call_named(mh, which == 10243 ? "FlashMediaFrameNumberToMovieTime" : "FlashMediaFrameLabelToMovieTime",
                           args) == noErr)
            tb_SetMovieTimeValue((int32_t)x->movie, (int32_t)rd32(out));
        tb_DisposePtr(out);
        if (label)
            tb_DisposePtr(label);
        break;
    }
    case 10245: { /* SetFlashVariable(path, name, value, updateFocus) */
        char *p = param_str(x, a, 1), *n = param_str(x, a, 2), *v = param_str(x, a, 3);
        gaddr gp = guest_bytes(p, (uint32_t)strlen(p) + 1), gn = guest_bytes(n, (uint32_t)strlen(n) + 1),
              gv = guest_bytes(v, (uint32_t)strlen(v) + 1);
        uint32_t args[4] = { gp, gn, gv, (uint32_t)param(x, a, 4, 'b') };
        qtc_call_named(mh, "FlashMediaSetFlashVariable", args);
        tb_DisposePtr(gp), tb_DisposePtr(gn), tb_DisposePtr(gv);
        bb_free(p), bb_free(n), bb_free(v);
        break;
    }
    case 10246: { /* DoButtonActions(path, buttonID, transition) */
        char *p = param_str(x, a, 1);
        gaddr gp = guest_bytes(p, (uint32_t)strlen(p) + 1);
        uint32_t args[3] = { gp, (uint32_t)(int32_t)param(x, a, 2, 'l'), (uint32_t)(int32_t)param(x, a, 3, 'l') };
        qtc_call_named(mh, "FlashMediaDoButtonActions", args);
        tb_DisposePtr(gp);
        bb_free(p);
        break;
    }
    }
}

static char *flash_variable(wctx *x, uint32_t o)
{
    qtm_track *t = target_track(x, o);
    uint32_t mh = t && t->media && t->media->type == four("flsh") ? handler_of(t) : 0;
    if (!mh)
        return sdup("");
    char *p = param_str(x, o, 1), *n = param_str(x, o, 2);
    gaddr gp = guest_bytes(p, (uint32_t)strlen(p) + 1), gn = guest_bytes(n, (uint32_t)strlen(n) + 1);
    gaddr out = tb_NewPtr(4, false, true);
    uint32_t args[3] = { gp, gn, out };
    char *s = NULL;
    if (qtc_call_named(mh, "FlashMediaGetFlashVariable", args) == noErr && rd32(out) && rd32(rd32(out))) {
        int32_t len = tb_GetHandleSize(rd32(out));
        s = bb_malloc((size_t)len + 1, BB_BYTES);
        if (s) {
            gget(s, rd32(rd32(out)), (uint32_t)len);
            s[len] = 0;
        }
    }
    if (rd32(out))
        tb_DisposeHandle(rd32(out));
    tb_DisposePtr(out), tb_DisposePtr(gp), tb_DisposePtr(gn);
    bb_free(p), bb_free(n);
    return s ? s : sdup("");
}

/* ---- Lists (QuickTime 5): the movie's, or a track's ---- */

static qlnode *list_of(wctx *x, uint32_t a, bool make)
{
    uint32_t t = child(x, a, four("targ"), 0);
    bool track = t && (child(x, t, four("trid"), 0) || child(x, t, four("trin"), 0) || child(x, t, four("trty"), 0) ||
                       child(x, t, four("trna"), 0));
    return ql_list(x->mv, track ? track_place(x, target_track(x, a)) : -1, make);
}

/* XML from a local file (a path beside the movie, or file:); nothing from the network. */
static char *local_xml(wctx *x, const char *url)
{
    if (strstr(url, "://") && strncmp(url, "file://", 7)) {
        LOGF(LOG_UNIMPL, "wired lists: %s not fetched (no network here)\n", url);
        return NULL;
    }
    const char *u = !strncmp(url, "file://", 7) ? url + 7 : !strncmp(url, "file:", 5) ? url + 5 : url;
    char path[2048];
    const char *here = qt_movie_file(x->mv);
    const char *slash = here ? strrchr(here, '/') : NULL;
    if (*u == '/' || !slash)
        snprintf(path, sizeof path, "%s", u);
    else
        snprintf(path, sizeof path, "%.*s/%s", (int)(slash - here), here, u);
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    char *s = bb_malloc(1 << 20, BB_BYTES);
    size_t n = s ? fread(s, 1, (1 << 20) - 1, f) : 0;
    fclose(f);
    if (s)
        s[n] = 0;
    return s;
}

static void list_action(wctx *x, uint32_t which, uint32_t a)
{
    qlnode *l = list_of(x, a, true);
    if (!l)
        return;
    char *p1 = param_str(x, a, 1), *p2 = NULL, *p3 = NULL;
    switch (which) {
    case 13312: /* AddElement(parent, index, name) */
        p3 = param_str(x, a, 3);
        ql_add(l, p1, (int)param(x, a, 2, 'l'), p3);
        break;
    case 13313: ql_remove(l, p1, (int)param(x, a, 2, 'l'), (int)param(x, a, 3, 'l')); break;
    case 13314: p2 = param_str(x, a, 2), ql_set(l, p1, p2); break;                 /* SetElementValue */
    case 13315: p2 = param_str(x, a, 2), ql_paste_xml(l, p1, p2, (int)param(x, a, 3, 'l')); break; /* PasteFromXML */
    case 13316: p2 = param_str(x, a, 2), ql_match_xml(l, p1, p2); break;           /* SetMatchingFromXML */
    case 13317: { /* SetFromURL(url, parent): the parent's children are the file's */
        p2 = param_str(x, a, 2);
        char *xml = local_xml(x, p1);
        if (xml) {
            ql_remove(l, p2, 1, -1);
            ql_paste_xml(l, xml, p2, -1);
        }
        bb_free(xml);
        break;
    }
    case 13318: /* ExchangeLists, ServerQuery: a server's; nothing is sent from here */
    case 13319:
        LOGF(LOG_UNIMPL, "wired lists: %s to %s not sent (no network here)\n", which == 13318 ? "exchange" : "query", p1);
        break;
    }
    bb_free(p1), bb_free(p2), bb_free(p3);
}

/* ---- The movie's controller: URLs, status, scripts, messages ---- */

static void system_action(wctx *x, uint32_t which, uint32_t a)
{
    switch (which) {
    case 6146: { /* GoToURL(C string) */
        char *u = param_str(x, a, 1);
        if (!qt_movie_go_to_url(x->movie, u))
            LOGF(LOG_UNIMPL, "wired: GoToURL %s went nowhere\n", u);
        bb_free(u);
        break;
    }
    case 6148: { /* DebugStr(Str255) */
        char *s = param_pstr(x, a, 1);
        LOGF(LOG_DEBUGGER, "wired DebugStr: %s\n", s);
        bb_free(s);
        break;
    }
    case 6149: /* PushCurrentTime, with a label */
    case 6150:
        if (ntimes < MAX_TIMES) {
            char *s = which == 6150 ? param_pstr(x, a, 1) : sdup("");
            times[ntimes].mv = x->mv;
            times[ntimes].time = (int32_t)movie_time(x);
            snprintf(times[ntimes].label, sizeof times[ntimes].label, "%s", s ? s : "");
            ntimes++;
            bb_free(s);
        }
        break;
    case 6151: /* PopAndGotoTopTime */
    case 6152: { /* PopAndGotoLabeledTime(label) */
        char *s = which == 6152 ? param_pstr(x, a, 1) : NULL;
        for (int i = ntimes - 1; i >= 0; i--)
            if (times[i].mv == x->mv && (!s || !strcmp(times[i].label, s))) {
                tb_SetMovieTimeValue((int32_t)x->movie, times[i].time);
                memmove(&times[i], &times[i + 1], (size_t)(ntimes - i - 1) * sizeof times[0]);
                ntimes--;
                break;
            }
        bb_free(s);
        break;
    }
    case 6153: { /* StatusString(C string, flags): mcActionShowStatusString */
        char *s = param_str(x, a, 1);
        gaddr str = guest_bytes(s, (uint32_t)strlen(s) + 1), rec = tb_NewPtr(8, false, true);
        wr32(rec, (uint32_t)(int32_t)param(x, a, 2, 'l'));
        wr32(rec + 4, str);
        qt_movie_mc_action(x->movie, 69, rec);
        tb_DisposePtr(rec), tb_DisposePtr(str);
        bb_free(s);
        break;
    }
    case 6158: { /* DoScript(flags, command, arguments): mcActionDoScript, else AppleScript run here */
        int32_t flags = (int32_t)param(x, a, 1, 'l');
        char *cmd = param_str(x, a, 2), *args = param_str(x, a, 3);
        gaddr gc = guest_bytes(cmd, (uint32_t)strlen(cmd) + 1), ga = guest_bytes(args, (uint32_t)strlen(args) + 1);
        gaddr rec = tb_NewPtr(12, false, true);
        wr32(rec, (uint32_t)flags), wr32(rec + 4, gc), wr32(rec + 8, ga);
        bool taken = qt_movie_mc_action(x->movie, 78, rec);
        if (!taken && (flags & 32)) { /* kScriptIsAppleScript */
            uint32_t id = 0, result = 0;
            size_t n = strlen(cmd);
            if (as_compile_script((const uint8_t *)cmd, n, &id) == noErr) {
                as_run_script(id, &result);
                as_dispose(id);
                if (result)
                    as_dispose(result);
            }
        } else if (!taken) {
            LOGF(LOG_UNIMPL, "wired: script \"%s\" (flags %d) for the program, which didn't take it\n", cmd, flags);
        }
        tb_DisposePtr(rec), tb_DisposePtr(gc), tb_DisposePtr(ga);
        bb_free(cmd), bb_free(args);
        break;
    }
    case 6160: /* SendAppMessage(long): mcActionAppMessageReceived */
        qt_movie_mc_action(x->movie, 85, (gaddr)(uint32_t)param(x, a, 1, 'l'));
        break;
    case 8192: { /* ApplicationNumberAndString(long, Str255): for the program, as an app message */
        qt_movie_mc_action(x->movie, 85, (gaddr)(uint32_t)param(x, a, 1, 'l'));
        break;
    }
    default:
        LOGF(LOG_UNIMPL, "wired: action %u passed by\n", which);
    }
}

/* ---- String operands ---- */

static char *operand_str(wctx *x, uint32_t oprn)
{
    uint32_t o = qta_index(x->c, x->n, oprn, 0, 1, NULL);
    if (!o)
        return NULL;
    uint32_t type = qta_type(x->c, o);
    switch (type) {
    case 3079: { /* a variable: its string, if it holds one */
        const char *s = svar(x, (uint32_t)param(x, o, 1, 'l'));
        return s ? sdup(s) : NULL;
    }
    case 6145: { /* the text track's text */
        qtm_track *t = target_track(x, o);
        return t && t->media && t->media->type == four("text") ? text_now(x, t) : sdup("");
    }
    case 7169: case 7170: case 7171: { /* a list's element path by index, value, XML */
        qlnode *l = list_of(x, o, false);
        char *p = param_str(x, o, 1), *s;
        if (!l)
            s = sdup("");
        else if (type == 7169)
            s = ql_path_by_index(l, p, (int)param(x, o, 2, 'l'));
        else if (type == 7170)
            s = sdup(ql_value(ql_find(l, p)));
        else
            s = ql_xml(l, p);
        bb_free(p);
        return s;
    }
    case 9216: return flash_variable(x, o);
    case 10242: { /* SubString(s, offset (1 on), length) */
        char *s = param_str(x, o, 1);
        long off = (long)param(x, o, 2, 'l') - 1, n = (long)param(x, o, 3, 'l'), l = (long)strlen(s);
        off = off < 0 ? 0 : off > l ? l : off;
        n = n < 0 ? 0 : off + n > l ? l - off : n;
        memmove(s, s + off, (size_t)n);
        s[n] = 0;
        return s;
    }
    case 10243: { /* StringConcat(a, b) */
        char *a = param_str(x, o, 1), *b = param_str(x, o, 2);
        size_t an = strlen(a), bn = strlen(b);
        char *s = bb_malloc(an + bn + 1, BB_BYTES);
        if (s) {
            memcpy(s, a, an);
            memcpy(s + an, b, bn + 1);
        }
        bb_free(a), bb_free(b);
        return s;
    }
    case 1036: { /* the movie's name */
        const char *path = qt_movie_file(x->mv);
        const char *slash = path ? strrchr(path, '/') : NULL;
        return sdup(slash ? slash + 1 : path ? path : "");
    }
    }
    return NULL;
}

/* Numbers from the string operands, and the newer operands' numbers. */
static bool more_operand(wctx *x, uint32_t o, uint32_t type, double *v)
{
    if ((type >= 4096 && type <= 4104)) {
        *v = vr_operand(x, type);
        return true;
    }
    if (type >= 6144 && type <= 6152 && type != 6145) {
        *v = text_operand(x, type, o);
        return true;
    }
    if (type == 7168) { /* the count of a list element's children */
        qlnode *l = list_of(x, o, false);
        char *p = param_str(x, o, 1);
        *v = l ? ql_count(ql_find(l, p)) : 0;
        bb_free(p);
        return true;
    }
    if (type == 10240) { /* StringLength */
        char *s = param_str(x, o, 1);
        *v = (double)strlen(s);
        bb_free(s);
        return true;
    }
    if (type == 10241) { /* StringCompare(a, b, case sensitive, diacritical sensitive): equal */
        char *a = param_str(x, o, 1), *b = param_str(x, o, 2);
        *v = param(x, o, 3, 'b') ? !strcmp(a, b) : !strcasecmp(a, b);
        bb_free(a), bb_free(b);
        return true;
    }
    return false;
}

/* The strings a movie held, gone with it (and every one at a run's start). */
static void close_handlers(const qtm_movie *mv);

void qt_wired_forget(const qtm_movie *mv)
{
    for (int i = 0; i < MAX_SVARS; i++)
        if (svars[i].s && (!mv || svars[i].mv == mv)) {
            bb_free(svars[i].s);
            memset(&svars[i], 0, sizeof svars[i]);
        }
    ql_forget(mv);
    qt_wired_more_forget(mv);
    close_handlers(mv);
}


/* ---- Actions ---- */

/* A child movie an action is for: its movie track's place, -1 none. */
static int child_target(wctx *x, uint32_t a)
{
    uint32_t t = child(x, a, four("targ"), 0), k, len;
    if (!t || !x->native)
        return -1;
    qtm_movie *mv = x->mv;
    static const char *const kinds[] = { "moti", "mtix", "motn", "momi", "momn" };
    for (int kind = 0; kind < 5; kind++) {
        if (!(k = child(x, t, four(kinds[kind]), 0)))
            continue;
        uint32_t e = child(x, k, four("expr"), 0);
        const uint8_t *d = leaf(x, k, &len);
        double v = e ? eval_expr(x, e) : num(d, len, 'l');
        int n = 0;
        for (int i = 0; i < mv->ntracks; i++) {
            qtm_track *tr = mv->tracks[i];
            if (!tr->media || tr->media->type != four("moov"))
                continue;
            n++;
            if ((kind == 0 && tr->id == (uint32_t)v) || (kind == 1 && n == (int)v) || kind >= 2)
                return i; /* by name: the first (names aren't kept apart here) */
        }
        return -1;
    }
    return -1;
}

static void child_action(wctx *x, int track, uint32_t which, uint32_t a)
{
    qt_native *p = x->native;
    switch (which) {
    case 1025: qt_native_child_control(p, track, 0, param(x, a, 1, 'f') * 65536); break;
    case 1027: qt_native_child_control(p, track, 1, param(x, a, 1, 'l')); break;
    case 1029: qt_native_child_control(p, track, 2, -1); break;
    case 1030: qt_native_child_control(p, track, 2, -2); break;
    case 1038:
        qt_native_child_control(p, track, 1, param(x, a, 1, 'l'));
        qt_native_child_control(p, track, 0, 65536);
        break;
    default: LOGF(LOG_UNIMPL, "wired: movie action %u on a child movie passed by\n", which);
    }
    x->changed = true;
}

static void movie_action(wctx *x, uint32_t which, uint32_t a)
{
    int32_t m = (int32_t)x->movie;
    int ct = child_target(x, a);
    if (ct >= 0) {
        child_action(x, ct, which, a);
        return;
    }
    switch (which) {
    case 1024: tb_SetMovieVolume(m, (int16_t)flagged(x, a, param(x, a, 1, 'h'), tb_GetMovieVolume(x->movie))); break;
    case 1025: tb_SetMovieRate(m, (int32_t)lround(flagged(x, a, param(x, a, 1, 'f'), tb_GetMovieRate(m) / 65536.0) * 65536)); break;
    case 1026: { /* looping flags: loopTimeBase 1, palindromeLoopTimeBase 2 */
        int32_t f = (int32_t)param(x, a, 1, 'l');
        tb_SetMoviePlayHints(m, (f & 1 ? 2 : 0) | (f & 2 ? 4 : 0), 6);
        break;
    }
    case 1027: tb_SetMovieTimeValue(m, (int32_t)flagged(x, a, param(x, a, 1, 'l'), movie_time(x))); break;
    case 1028: { /* to a chapter by name */
        uint32_t len;
        const uint8_t *d = param_data(x, a, 1, &len);
        if (d && len) {
            gaddr name = tb_NewPtr(256, false, true), tr = tb_NewPtr(16, false, true);
            gput(name, d, len > 256 ? 256 : len);
            if (qt_chapter_time(x->mv, name, tr))
                tb_SetMovieTimeValue(m, (int32_t)rd32(tr + 4));
            tb_DisposePtr(name);
            tb_DisposePtr(tr);
        }
        break;
    }
    case 1029: tb_GoToBeginningOfMovie(x->movie); break;
    case 1030: tb_GoToEndOfMovie(m); break;
    case 1031: case 1032: { /* a frame: the movie's time scale over 15 */
        int32_t step = x->mv->scale / 15 > 0 ? x->mv->scale / 15 : 1;
        tb_SetMovieTimeValue(m, (int32_t)movie_time(x) + (which == 1031 ? step : -step));
        break;
    }
    case 1033: {
        int32_t s0 = (int32_t)param(x, a, 1, 'l'), s1 = (int32_t)param(x, a, 2, 'l');
        tb_SetMovieSelection(m, s0, s1 > s0 ? s1 - s0 : 0);
        break;
    }
    case 1035: break; /* play the selection only: our movies play whole */
    case 1036: tb_SetMovieLanguage(m, (int32_t)param(x, a, 1, 'l')); break;
    case 1037: qt_movie_touch(x->mv); break;
    case 1038:
        tb_SetMovieTimeValue(m, (int32_t)param(x, a, 1, 'l'));
        tb_SetMovieRate(m, x->mv->pref_rate ? x->mv->pref_rate : 0x10000);
        break;
    default:
        LOGF(LOG_UNIMPL, "wired sprites: movie action %u passed by\n", which);
    }
}

static void track_action(wctx *x, uint32_t which, uint32_t a)
{
    qtm_track *t = target_track(x, a);
    if (!t)
        return;
    int32_t tt = (int32_t)t->token;
    uint32_t len;
    const uint8_t *d;
    switch (which) {
    case 2048: tb_SetTrackVolume(tt, (int16_t)flagged(x, a, param(x, a, 1, 'h'), t->volume)); break;
    case 2050: tb_SetTrackEnabled(tt, (int8_t)flagged(x, a, param(x, a, 1, 'b'), (t->flags & 1) != 0)); break;
    case 2051:
        if ((d = param_data(x, a, 1, &len)) && len >= 36) {
            gaddr mm = tb_NewPtr(36, false, true);
            gput(mm, d, 36);
            tb_SetTrackMatrix(tt, mm);
            tb_DisposePtr(mm);
        }
        break;
    case 2052: tb_SetTrackLayer(tt, (int16_t)flagged(x, a, param(x, a, 1, 'h'), t->layer)); break;
    case 2056: {
        uint32_t *mark;
        if (x->s && x->track >= 0 && t == x->mv->tracks[x->track])
            *qt_sprite_idle(x->s, &mark) = (int32_t)param(x, a, 1, 'l');
        break;
    }
    default:
        LOGF(LOG_UNIMPL, "wired sprites: track action %u passed by\n", which);
    }
    qt_movie_touch(x->mv);
}

static void sprite_action(wctx *x, uint32_t which, uint32_t a)
{
    uint32_t id = x->s ? target_sprite(x, a) : 0, len;
    if (!id || !qt_sprite_index(x->s, id))
        return;
    double m[6];
    const uint8_t *d;
    switch (which) {
    case 3072: /* SetMatrix */
        if ((d = param_data(x, a, 1, &len)) && len >= 36) {
            qt_sprite_set(x->s, id, 1, d, 36);
            x->changed = true;
        }
        break;
    case 3073: set_short(x, id, 100, flagged(x, a, param(x, a, 1, 'h'), sprite_short(x, id, 100))); break;
    case 3074: set_short(x, id, 4, flagged(x, a, param(x, a, 1, 'h'), sprite_short(x, id, 4))); break;
    case 3075: set_short(x, id, 5, flagged(x, a, param(x, a, 1, 'h'), sprite_short(x, id, 5))); break;
    case 3076:
        if ((d = param_data(x, a, 1, &len)) && len >= 10) {
            qt_sprite_set(x->s, id, 6, d, 10);
            x->changed = true;
        }
        break;
    case 3080: /* Translate (x, y, relative) */
        if (sprite_matrix(x, id, m)) {
            double tx = param(x, a, 1, 'f'), ty = param(x, a, 2, 'f');
            if (param(x, a, 3, 'b'))
                m[4] += tx, m[5] += ty;
            else
                m[4] = tx, m[5] = ty;
            set_matrix(x, id, m);
        }
        break;
    case 3081: /* Scale (x, y) */
        if (sprite_matrix(x, id, m)) {
            double sx = param(x, a, 1, 'f'), sy = param(x, a, 2, 'f');
            m[0] *= sx, m[2] *= sx, m[1] *= sy, m[3] *= sy;
            set_matrix(x, id, m);
        }
        break;
    case 3082: /* Rotate (degrees), about the sprite's place */
        if (sprite_matrix(x, id, m)) {
            double r = param(x, a, 1, 'f') * M_PI / 180, c = cos(r), s = sin(r);
            double a0 = m[0], b0 = m[1], c0 = m[2], d0 = m[3];
            m[0] = c * a0 - s * b0, m[1] = s * a0 + c * b0;
            m[2] = c * c0 - s * d0, m[3] = s * c0 + c * d0;
            set_matrix(x, id, m);
        }
        break;
    case 3083: { /* Stretch to four corners: the first three's affine map */
        int w = 0, h = 0;
        double rx = 0, ry = 0;
        uint8_t ib[2];
        uint32_t n2;
        if (!qt_sprite_get(x->s, id, 100, ib, &n2) || !qt_sprite_image_info(x->s, be16(ib), &w, &h, &rx, &ry) || !w || !h)
            break;
        double x1 = param(x, a, 1, 'f'), y1 = param(x, a, 2, 'f'), x2 = param(x, a, 3, 'f'), y2 = param(x, a, 4, 'f');
        double x4 = param(x, a, 7, 'f'), y4 = param(x, a, 8, 'f');
        m[0] = (x2 - x1) / w, m[1] = (y2 - y1) / w;
        m[2] = (x4 - x1) / h, m[3] = (y4 - y1) / h;
        m[4] = x1 + m[0] * rx + m[2] * ry, m[5] = y1 + m[1] * rx + m[3] * ry;
        set_matrix(x, id, m);
        break;
    }
    default:
        LOGF(LOG_UNIMPL, "wired sprites: sprite action %u passed by\n", which);
    }
}

/* Case: the first 'test' (in ID order) whose expression holds runs its list. */
/* ---- Movie tracks: child movies ---- */

static void movie_track_action(wctx *x, uint32_t which, uint32_t a)
{
    int track = child_target(x, a);
    if (track < 0) {
        qtm_track *t = target_track(x, a);
        track = t && t->media && t->media->type == four("moov") ? qt_track_index(x->mv, t) : -1;
    }
    if (track < 0)
        for (int i = 0; i < x->mv->ntracks && track < 0; i++)
            if (x->mv->tracks[i]->media && x->mv->tracks[i]->media->type == four("moov"))
                track = i;
    switch (which) {
    case 11265: /* LoadChildMovie(id) */
    case 11266: /* LoadChildMovieWithQTListParams(id, XML): the parameters aren't passed on */
        if (track >= 0 && qt_native_child_load(x->native, track, (uint32_t)param(x, a, 1, 'l')))
            x->changed = true;
        break;
    default: LOGF(LOG_UNIMPL, "wired: movie track action %u passed by\n", which);
    }
}

/* ---- Custom action handlers ---- */

#define MAX_HANDLERS 16
static struct {
    const qtm_movie *mv;
    uint32_t id, ci;
} handlers[MAX_HANDLERS];

/* OpenCustomActionHandler(handlerID, ComponentDescription): the component
 * opened and kept with the movie. */
static void open_custom_handler(wctx *x, uint32_t a)
{
    uint32_t id = (uint32_t)param(x, a, 1, 'l'), len;
    const uint8_t *d = param_data(x, a, 2, &len);
    if (!d || len < 12)
        return;
    for (int i = 0; i < MAX_HANDLERS; i++)
        if (handlers[i].ci && handlers[i].mv == x->mv && handlers[i].id == id)
            return;
    uint32_t cid = components_find_next(0, be32(d), be32(d + 4), be32(d + 8));
    int16_t err = 0;
    uint32_t ci = cid ? components_open_component(cid, &err) : 0;
    if (!ci) {
        LOGF(LOG_UNIMPL, "wired: no custom action handler '%.4s' '%.4s'\n", (const char *)d, (const char *)d + 4);
        return;
    }
    for (int i = 0; i < MAX_HANDLERS; i++)
        if (!handlers[i].ci) {
            handlers[i].mv = x->mv;
            handlers[i].id = id;
            handlers[i].ci = ci;
            return;
        }
    components_close(ci);
}

static void close_handlers(const qtm_movie *mv)
{
    for (int i = 0; i < MAX_HANDLERS; i++)
        if (handlers[i].ci && (!mv || handlers[i].mv == mv)) {
            if (mv)
                components_close(handlers[i].ci);
            memset(&handlers[i], 0, sizeof handlers[i]);
        }
}

/* An action Blue Box doesn't run: the program's (its custom handler's)
 * through mcActionExecuteOneActionForQTEvent, a ResolvedQTEventSpec of
 * the action's atom in a copy of the container, the target track and 0. */
static bool custom_action(wctx *x, uint32_t a)
{
    if (!x->movie || !x->c || x->n < 12)
        return false;
    gaddr h = tb_NewHandle((int32_t)x->n, false, false);
    gaddr spec = tb_NewPtr(16, false, true);
    if (!h || !rd32(h) || !spec) {
        if (h)
            tb_DisposeHandle(h);
        if (spec)
            tb_DisposePtr(spec);
        return false;
    }
    gput(rd32(h), x->c, (uint32_t)x->n);
    qtm_track *t = target_track(x, a);
    wr32(spec, h);
    wr32(spec + 4, a);
    wr32(spec + 8, t ? t->token : 0);
    bool taken = qt_movie_mc_action(x->movie, 64, spec);
    tb_DisposePtr(spec);
    tb_DisposeHandle(h);
    return taken;
}

static void run_case(wctx *x, uint32_t a)
{
    uint32_t p = child(x, a, four("parm"), 1);
    int n = qta_count(x->c, x->n, p, four("test"));
    for (int i = 1; i <= n; i++) {
        uint32_t t = qta_index(x->c, x->n, p, four("test"), i, NULL);
        uint32_t e = child(x, t, four("expr"), 0);
        if (!e || eval_expr(x, e)) {
            run_list(x, child(x, t, four("list"), 0));
            return;
        }
    }
}

static void run_while(wctx *x, uint32_t a)
{
    uint32_t p = child(x, a, four("parm"), 1);
    uint32_t t = child(x, p, four("test"), 0);
    uint32_t e = child(x, t, four("expr"), 0);
    for (int guard = 0; e && guard < 100000 && eval_expr(x, e); guard++)
        run_list(x, child(x, t, four("list"), 0));
}

static void run_action(wctx *x, uint32_t a)
{
    uint32_t len;
    const uint8_t *w = leaf(x, child(x, a, four("whic"), 0), &len);
    if (!w || len < 4)
        return;
    uint32_t which = be32(w);
    if (which >= 1024 && which < 2048)
        movie_action(x, which, a);
    else if (which >= 2048 && which < 3072)
        track_action(x, which, a);
    else if (which >= 3072 && which < 4096)
        sprite_action(x, which, a);
    else if (which == 6144)
        run_case(x, a);
    else if (which == 6157)
        open_custom_handler(x, a);
    else if (which == 6145)
        run_while(x, a);
    else if (which == 7168) { /* SetVariable (ID, value) */
        uint32_t id = (uint32_t)param(x, a, 1, 'l');
        double v = flagged(x, a, param(x, a, 2, 'F'), get_var(x, id));
        clear_svar(x, id);
        set_var(x, id, v);
    } else if (which == 7171) { /* SetVariableToString (ID, C string) */
        char *str = param_str(x, a, 2);
        set_svar(x, (uint32_t)param(x, a, 1, 'l'), str);
        bb_free(str);
    } else if (which == 7172) { /* ConcatVariables (first, second, result) */
        uint32_t i1 = (uint32_t)param(x, a, 1, 'l'), i2 = (uint32_t)param(x, a, 2, 'l');
        const char *s1 = svar(x, i1), *s2 = svar(x, i2);
        char *a1 = s1 ? sdup(s1) : num_str(get_var(x, i1)), *a2 = s2 ? sdup(s2) : num_str(get_var(x, i2));
        size_t n1 = strlen(a1), n2 = strlen(a2);
        char *cat = bb_malloc(n1 + n2 + 1, BB_BYTES);
        if (cat) {
            memcpy(cat, a1, n1);
            memcpy(cat + n1, a2, n2 + 1);
            set_svar(x, (uint32_t)param(x, a, 3, 'l'), cat);
        }
        bb_free(cat), bb_free(a1), bb_free(a2);
    } else if (which == 7173 || which == 7174) { /* SetVariableToMovieURL, ...BaseURL */
        const char *path = qt_movie_file(x->mv);
        char url[2048];
        snprintf(url, sizeof url, "file://%s", path ? path : "");
        if (which == 7174) {
            char *slash = strrchr(url, '/');
            if (slash)
                slash[1] = 0;
        }
        set_svar(x, (uint32_t)param(x, a, 1, 'l'), url);
    }
    else if (which == 6147) { /* SendQTEventToSprite: the target sprite's handlers for an event */
        uint32_t ev = (uint32_t)param(x, a, 2, 'l');
        const uint8_t *d = param_data(x, a, 2, &len);
        if (d && len >= 4)
            ev = be32(d);
        uint32_t target = target_sprite(x, a);
        if (x->s)
            qt_wired_sprite_event(x->mv, x->movie, x->native, x->track, x->s, target, ev ? ev : four("clik"));
    } else if (which >= 4096 && which < 5120) {
        vr_action(x, which, a);
    } else if (which == 5120 || which == 5121) {
        music_action(x, which, a);
    } else if ((which >= 6146 && which < 7168) || which == 8192) {
        system_action(x, which, a);
    } else if (which >= 10240 && which < 11264) {
        flash_action(x, which, a);
    } else if (which >= 11264 && which < 12288) {
        movie_track_action(x, which, a);
    } else if (which >= 12288 && which < 13312) {
        text_action(x, which, a);
    } else if (which >= 13312 && which < 14336) {
        list_action(x, which, a);
    } else if (!custom_action(x, a)) {
        LOGF(LOG_UNIMPL, "wired sprites: action %u passed by\n", which);
    }
}

static void run_list(wctx *x, uint32_t parent)
{
    if (!parent || ++x->depth > 32) {
        if (parent)
            x->depth--;
        return;
    }
    int n = qta_count(x->c, x->n, parent, four("actn"));
    for (int i = 1; i <= n; i++)
        run_action(x, qta_index(x->c, x->n, parent, four("actn"), i, NULL));
    x->depth--;
}

/* The handlers for an event: the sprite's (in the container), else the root's. */
static bool run_event(wctx *x, uint32_t event)
{
    uint32_t root = qta_root(x->c, x->n), at = 0;
    if (!root)
        return false;
    if (x->handlers) {
        at = qta_find(x->c, x->n, x->handlers, four("evnt"), event);
        if (at)
            run_list(x, at);
        return at != 0;
    }
    if (x->sprite) {
        uint32_t sp = qta_find(x->c, x->n, 0, four("sprt"), x->sprite);
        at = sp ? qta_find(x->c, x->n, sp, four("evnt"), event) : 0;
    }
    if (!at && !x->sprite)
        at = qta_find(x->c, x->n, 0, four("evnt"), event);
    if (!at)
        return false;
    run_list(x, at);
    return true;
}

static void finish(wctx *x)
{
    if (x->changed && x->native) {
        qt_native_redraw(x->native, x->track);
        qt_movie_redraw(x->mv);
    }
}

bool qt_wired_sprite_event(qtm_movie *mv, gaddr movie, qt_native *native, int track, qt_sprite *s, uint32_t sprite,
                           uint32_t event)
{
    uint32_t len;
    const uint8_t *key = qt_sprite_key_data(s, &len);
    if (!key)
        return false;
    wctx x = { mv, movie, native, track, s, sprite, key, len, 0, 0, 0, false };
    bool ran = run_event(&x, event);
    finish(&x);
    return ran;
}

bool qt_wired_execute(qtm_movie *mv, gaddr movie, qt_native *native, int track, const uint8_t *atoms, uint32_t len,
                      uint32_t action, float *vars, uint32_t *ids, int *nvars, int maxvars)
{
    if (!mv || !atoms || !action || track < 0 || track >= mv->ntracks)
        return false;
    qtm_track *t = mv->tracks[track];
    qt_sprite *s = native && t->media && t->media->type == four("sprt") ? qt_native_sprite(native, track) : NULL;
    wctx x = { mv, movie, native, track, s, 0, atoms, len, 0, 0, 0, false, vars, ids, nvars, maxvars };
    run_action(&x, action);
    finish(&x);
    return true;
}

/* ---- What the movie gives: clicks, the mouse, idle time ---- */

/* A point of the movie's box in a track's own coordinates. */
static bool track_point(qtm_movie *mv, qtm_track *t, qrect box, int h, int v, double *tx, double *ty)
{
    int16_t top = 0x7FFF, left = 0x7FFF, bottom = -0x8000, right = -0x8000;
    for (int i = 0; i < mv->ntracks; i++) {
        int16_t a, b, c, d;
        if (!mv->tracks[i]->width || !mv->tracks[i]->height)
            continue;
        qtm_track_bounds(mv->tracks[i], &a, &b, &c, &d);
        top = a < top ? a : top, left = b < left ? b : left, bottom = c > bottom ? c : bottom, right = d > right ? d : right;
    }
    int16_t a, b, c, d;
    qtm_track_bounds(t, &a, &b, &c, &d);
    if (right <= left || bottom <= top || c <= a || d <= b || box.right <= box.left || box.bottom <= box.top)
        return false;
    double mx = left + (h - box.left + 0.5) * (right - left) / (box.right - box.left);
    double my = top + (v - box.top + 0.5) * (bottom - top) / (box.bottom - box.top);
    *tx = (mx - b) * (t->width / 65536.0) / (d - b);
    *ty = (my - a) * (t->height / 65536.0) / (c - a);
    return true;
}

/* ---- Hypertext: a text sample's links ('htxt': 'wtxt' atoms, each its
 * range, 'strt' and 'end ', and its event handlers) ---- */

/* The sample's 'htxt' atom container (malloc'd), NULL without one. */
static uint8_t *links_of(const uint8_t *d, uint32_t len, uint32_t *cn)
{
    if (len < 2)
        return NULL;
    uint32_t at = 2 + (uint32_t)be16(d);
    while (at + 8 <= len) {
        uint32_t n = be32(d + at);
        if (n < 8 || n > len - at)
            break;
        if (!memcmp(d + at + 4, "htxt", 4)) {
            const uint8_t *b = d + at + 8;
            uint32_t bn = n - 8;
            uint8_t *c;
            if (qta_root(b, bn)) {
                c = bb_malloc(bn, BB_BYTES);
                if (c)
                    memcpy(c, b, bn), *cn = bn;
                return c;
            }
            /* atoms without the container's header and root */
            c = bb_calloc(1, bn + 32, BB_BYTES);
            if (!c)
                return NULL;
            int kids = 0;
            for (uint32_t k = 0; k + 20 <= bn;) {
                uint32_t an = be32(b + k);
                if (an < 20 || an > bn - k)
                    break;
                kids++, k += an;
            }
            put32(c + 12, bn + 20);
            memcpy(c + 16, "sean", 4);
            c[23] = 1;
            put16(c + 26, (uint32_t)kids);
            memcpy(c + 32, b, bn);
            *cn = bn + 32;
            return c;
        }
        at += n;
    }
    return NULL;
}

/* The link whose range holds a character: its atom, and its index (1 on). */
static uint32_t link_at(const uint8_t *c, uint32_t cn, int off, uint32_t *index)
{
    int n = qta_count(c, cn, 0, four("wtxt"));
    for (int i = 1; off >= 0 && i <= n; i++) {
        uint32_t w = qta_index(c, cn, 0, four("wtxt"), i, NULL), l1, l2;
        const uint8_t *s0 = qta_data(c, cn, qta_index(c, cn, w, four("strt"), 1, NULL), &l1);
        const uint8_t *s1 = qta_data(c, cn, qta_index(c, cn, w, four("end "), 1, NULL), &l2);
        if (s0 && s1 && l1 >= 4 && l2 >= 4 && off >= (int32_t)be32(s0) && off < (int32_t)be32(s1)) {
            *index = (uint32_t)i;
            return w;
        }
    }
    *index = 0;
    return 0;
}

static bool track_point(qtm_movie *mv, qtm_track *t, qrect box, int h, int v, double *tx, double *ty);

/* The link of a text track under a point of the movie's box: its sample's
 * links (*links, malloc'd) and the link's atom and index; false if none. */
static bool text_link(qtm_movie *mv, qt_native *native, int track, qrect box, int h, int v, uint8_t **links,
                      uint32_t *ln, uint32_t *atom, uint32_t *index)
{
    *links = NULL;
    qtm_track *t = mv->tracks[track];
    qt_text *tx = t->media && t->media->type == four("text") && (t->flags & 1) ? qt_native_text(native, track) : NULL;
    double x, y;
    if (!tx || !track_point(mv, t, box, h, v, &x, &y))
        return false;
    uint32_t len;
    uint8_t *sample = qt_native_text_sample(native, track, &len);
    if (!sample)
        return false;
    *links = links_of(sample, len, ln);
    int off = *links ? qt_text_offset_at(tx, sample, len, (int)x, (int)y) : -1;
    bb_free(sample);
    *atom = *links ? link_at(*links, *ln, off, index) : 0;
    if (!*atom) {
        bb_free(*links);
        *links = NULL;
    }
    return *atom != 0;
}

static wctx text_ctx(qtm_movie *mv, gaddr movie, qt_native *native, int track, const uint8_t *c, uint32_t n)
{
    tstate_t *st = text_state(mv, track);
    wctx w = { mv, movie, native, track, NULL, 0, c, n, 0, 0, 0, false, st->vv, st->vid, &st->nv, 32 };
    return w;
}

/* ---- Flash tracks: the mouse, and what their actions ask ---- */

/* What a Flash track's actions asked of the movie: stopped, played, at a
 * frame (its main timeline's), a URL. */
static void flash_requests(qtm_movie *mv, gaddr movie, qt_native *native, int track)
{
    qt_flash *f = qt_native_flash(native, track);
    qtm_track *t = track >= 0 && track < mv->ntracks ? mv->tracks[track] : NULL;
    qt_flash_request r;
    while (f && t && qt_flash_request_next(f, &r)) {
        int32_t m = (int32_t)movie;
        int frame = r.kind == QT_FLASH_STOP ? qt_flash_current(f) : r.frame;
        if (r.kind == QT_FLASH_GOTO || r.kind == QT_FLASH_STOP) {
            uint32_t mh = handler_of(t);
            gaddr out = tb_NewPtr(4, false, true);
            uint32_t args[2] = { (uint32_t)frame, out };
            if (mh && frame > 0 && qtc_call_named(mh, "FlashMediaFrameNumberToMovieTime", args) == noErr &&
                (r.kind == QT_FLASH_GOTO || tb_GetMovieTime(m, 0) != (int32_t)rd32(out)))
                tb_SetMovieTimeValue(m, (int32_t)rd32(out));
            tb_DisposePtr(out);
        }
        if (r.kind == QT_FLASH_STOP && tb_GetMovieRate(m))
            tb_SetMovieRate(m, 0);
        if (r.kind == QT_FLASH_PLAY && !tb_GetMovieRate(m))
            tb_SetMovieRate(m, mv->pref_rate ? mv->pref_rate : 0x10000);
        if (r.kind == QT_FLASH_URL) {
            char text[700];
            snprintf(text, sizeof text, "<%s>%s%s%s", r.url, r.target[0] ? " T<" : "", r.target,
                     r.target[0] ? ">" : "");
            if (!qt_movie_go_to_url(movie, text))
                LOGF(LOG_UNIMPL, "Flash: getURL %s went nowhere\n", r.url);
        }
    }
}

/* The mouse over (or pressed on) a Flash track, a point of the movie's box. */
static bool flash_mouse(qtm_movie *mv, gaddr movie, qt_native *native, int track, qrect box, int h, int v,
                        bool click)
{
    qtm_track *t = mv->tracks[track];
    qt_flash *f = qt_native_flash(native, track);
    double x, y, sx, sy;
    if (!f || !(t->flags & 1) || !track_point(mv, t, box, h, v, &x, &y) ||
        !qt_native_flash_point(native, track, x, y, &sx, &sy))
        return false;
    bool hit = qt_flash_mouse(f, sx, sy, click);
    if (click)
        hit |= qt_flash_mouse(f, sx, sy, false);
    flash_requests(mv, movie, native, track);
    return hit;
}

bool qt_wired_click(qtm_movie *mv, gaddr movie, qt_native *native, qrect box, int h, int v)
{
    if (!native)
        return false;
    /* a Flash track's buttons */
    for (int i = mv->ntracks - 1; i >= 0; i--)
        if (mv->tracks[i]->media && mv->tracks[i]->media->type == four("flsh") &&
            flash_mouse(mv, movie, native, i, box, h, v, true))
            return true;
    /* the front-most sprite track first: the lowest layer */
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < mv->ntracks; i++) {
            qtm_track *t = mv->tracks[i];
            qt_sprite *s = t->media && t->media->type == four("sprt") && (t->flags & 1) ? qt_native_sprite(native, i) : NULL;
            double x, y;
            if (!s || !track_point(mv, t, box, h, v, &x, &y))
                continue;
            uint32_t id = qt_sprite_hit(s, x, y, true, false);
            if (!id)
                continue;
            uint32_t len;
            const uint8_t *key = qt_sprite_key_data(s, &len);
            wctx w = { mv, movie, native, i, s, id, key, len, x, y, 0, false };
            if (!key)
                continue;
            bool ran = run_event(&w, four("clik"));
            ran |= run_event(&w, four("cend"));
            finish(&w);
            if (ran)
                return true;
        }
    /* a text track's link */
    for (int i = 0; i < mv->ntracks; i++) {
        uint8_t *links;
        uint32_t ln, atom, index;
        if (!text_link(mv, native, i, box, h, v, &links, &ln, &atom, &index))
            continue;
        wctx w = text_ctx(mv, movie, native, i, links, ln);
        w.handlers = atom;
        bool ran = run_event(&w, four("clik"));
        ran |= run_event(&w, four("cend"));
        finish(&w);
        bb_free(links);
        if (ran)
            return true;
    }
    return false;
}

void qt_wired_task(qtm_movie *mv, gaddr movie, qt_native *native, gaddr port, qrect box)
{
    if (!native)
        return;
    gaddr pt = 0;
    /* Flash tracks: the mouse over their buttons, what their actions asked */
    for (int i = 0; i < mv->ntracks; i++) {
        qtm_track *t = mv->tracks[i];
        if (!t->media || t->media->type != four("flsh") || !qt_native_flash(native, i))
            continue;
        if (port) {
            if (!pt)
                pt = tb_NewPtr(8, false, true);
            gaddr saved = pt + 4;
            tb_GetPort(saved);
            tb_SetPort(port);
            tb_GetMouse(pt);
            tb_SetPort(rd32(saved));
            int mh = (int16_t)rd16(pt + 2), mvv = (int16_t)rd16(pt);
            if (mh >= box.left && mh < box.right && mvv >= box.top && mvv < box.bottom)
                flash_mouse(mv, movie, native, i, box, mh, mvv, false);
        }
        flash_requests(mv, movie, native, i);
        qt_movie_update(mv); /* stopped: its clips play on */
    }
    for (int i = 0; i < mv->ntracks; i++) {
        qtm_track *t = mv->tracks[i];
        if (!t->media || t->media->type != four("sprt"))
            continue;
        qt_sprite *s = qt_native_sprite(native, i);
        if (!s)
            continue;
        /* samples shown: their frame-loaded handlers */
        uint8_t *data;
        uint32_t len;
        while (qt_sprite_take_frame(s, &data, &len)) {
            wctx w = { mv, movie, native, i, s, 0, data, len, 0, 0, 0, false };
            run_event(&w, four("fram"));
            for (int k = 1; k <= qt_sprite_count(s); k++) {
                w.sprite = qt_sprite_id(s, k);
                run_event(&w, four("fram"));
            }
            finish(&w);
            bb_free(data);
        }
        uint32_t klen;
        const uint8_t *key = qt_sprite_key_data(s, &klen);
        if (!key || !(t->flags & 1))
            continue;
        /* the mouse: where it is over the track */
        double x = -1, y = -1;
        if (port) {
            if (!pt)
                pt = tb_NewPtr(8, false, true);
            gaddr saved = pt + 4;
            tb_GetPort(saved);
            tb_SetPort(port);
            tb_GetMouse(pt);
            tb_SetPort(rd32(saved));
            int mh = (int16_t)rd16(pt + 2), mvv = (int16_t)rd16(pt);
            if (mh < box.left || mh >= box.right || mvv < box.top || mvv >= box.bottom ||
                !track_point(mv, t, box, mh, mvv, &x, &y))
                x = y = -1;
        }
        uint32_t over = x >= 0 ? qt_sprite_hit(s, x, y, true, false) : 0;
        uint32_t *hover = qt_sprite_hover(s);
        wctx w = { mv, movie, native, i, s, 0, key, klen, x, y, 0, false };
        if (over != *hover) {
            if (*hover) {
                w.sprite = *hover;
                run_event(&w, four("exit"));
            }
            if (over) {
                w.sprite = over;
                run_event(&w, four("entr"));
            }
            *hover = over;
        } else if (over) {
            w.sprite = over;
            run_event(&w, four("move"));
        }
        /* idle events, every so many ticks */
        uint32_t *mark;
        int32_t freq = *qt_sprite_idle(s, &mark);
        uint32_t now = (uint32_t)tb_TickCount();
        if (freq >= 0 && now - *mark >= (uint32_t)freq) {
            *mark = now;
            for (int k = 1; k <= qt_sprite_count(s); k++) {
                w.sprite = qt_sprite_id(s, k);
                run_event(&w, four("idle"));
            }
        }
        finish(&w);
    }
    /* the mouse coming to and leaving text tracks' links */
    for (int i = 0; port && i < mv->ntracks; i++) {
        qtm_track *t = mv->tracks[i];
        if (!t->media || t->media->type != four("text") || !qt_native_text(native, i))
            continue;
        if (!pt)
            pt = tb_NewPtr(8, false, true);
        gaddr saved = pt + 4;
        tb_GetPort(saved);
        tb_SetPort(port);
        tb_GetMouse(pt);
        tb_SetPort(rd32(saved));
        int mh = (int16_t)rd16(pt + 2), mvv = (int16_t)rd16(pt);
        uint8_t *links = NULL;
        uint32_t ln = 0, atom = 0, index = 0;
        bool in = mh >= box.left && mh < box.right && mvv >= box.top && mvv < box.bottom;
        if (in)
            text_link(mv, native, i, box, mh, mvv, &links, &ln, &atom, &index);
        tstate_t *st = text_state(mv, i);
        if (index != st->hover) {
            if (st->hover) { /* the link left: its sample's links again */
                uint32_t len, cn, k;
                uint8_t *sample = qt_native_text_sample(native, i, &len), *c = sample ? links_of(sample, len, &cn) : NULL;
                uint32_t old = c ? qta_index(c, cn, 0, four("wtxt"), (int)st->hover, &k) : 0;
                if (old) {
                    wctx w = text_ctx(mv, movie, native, i, c, cn);
                    w.handlers = old;
                    run_event(&w, four("exit"));
                    finish(&w);
                }
                bb_free(c);
                bb_free(sample);
            }
            st = text_state(mv, i);
            st->hover = index;
            if (atom) {
                wctx w = text_ctx(mv, movie, native, i, links, ln);
                w.handlers = atom;
                run_event(&w, four("entr"));
                finish(&w);
            }
        }
        bb_free(links);
    }
    if (pt)
        tb_DisposePtr(pt);
}

/* ---- The controller's services to custom action handlers ---- */

/* A QTAtomSpec's container (a Handle) copied, and its atom. */
static uint8_t *spec_container(gaddr spec, uint32_t *n, uint32_t *atom)
{
    gaddr h = spec ? rd32(spec) : 0;
    if (!h || !rd32(h))
        return NULL;
    int32_t len = tb_GetHandleSize(h);
    uint8_t *c = len > 0 ? bb_malloc((size_t)len, BB_BYTES) : NULL;
    if (!c)
        return NULL;
    gget(c, rd32(h), (uint32_t)len);
    *n = (uint32_t)len;
    *atom = rd32(spec + 4);
    return c;
}

static int track_of_token(qtm_movie *mv, uint32_t token)
{
    for (int i = 0; token && i < mv->ntracks; i++)
        if (mv->tracks[i]->token == token)
            return i;
    return 0;
}

bool qt_wired_controller_action(qtm_movie *mv, gaddr movie, qt_native *native, int16_t action, gaddr params)
{
    if (!mv || !params)
        return false;
    uint32_t n = 0, atom = 0;
    uint8_t *c = spec_container(params, &n, &atom);
    if (!c)
        return false;
    int track = action == 63 || action == 64 ? track_of_token(mv, rd32(params + 8)) : 0;
    qtm_track *t = track < mv->ntracks ? mv->tracks[track] : NULL;
    qt_sprite *s = native && t && t->media && t->media->type == four("sprt") ? qt_native_sprite(native, track) : NULL;
    float vv[32];
    uint32_t vid[32];
    int nv = 0;
    wctx x = { mv, movie, native, track, s, 0, c, n, 0, 0, 0, false, vv, vid, &nv, 32 };
    bool ok = true;
    switch (action) {
    case 63: /* mcActionExecuteAllActionsForQTEvent: an event's actions */
    case 72: /* mcActionPerformActionList */
        run_list(&x, atom);
        break;
    case 64: /* mcActionExecuteOneActionForQTEvent */
        run_action(&x, atom);
        break;
    case 73: { /* mcActionEvaluateExpression(QTEvaluateExpressionRecord: spec, float *result) */
        float r = (float)eval_expr(&x, atom);
        uint32_t w;
        memcpy(&w, &r, 4);
        if (rd32(params + 8))
            wr32(rd32(params + 8), w);
        break;
    }
    case 74: { /* mcActionFetchParameterAs(spec, index, type, allocFlags, *flags, *data, dataSize) */
        uint32_t index = rd32(params + 8), type = rd32(params + 12);
        gaddr flags = rd32(params + 20), data = rd32(params + 24);
        uint32_t size = rd32(params + 28);
        uint32_t p = child(&x, atom, four("parm"), index), len;
        const uint8_t *d = p && !child(&x, p, four("expr"), 0) ? leaf(&x, p, &len) : NULL;
        double v = param(&x, atom, index, type == 8 ? 'F' : type == 12 ? 'f' : type == 1 ? 'b' : type == 2 ? 'h' : 'l');
        if (flags) {
            uint32_t fa = child(&x, atom, four("flag"), index), fl;
            const uint8_t *fd = leaf(&x, fa, &fl);
            wr32(flags, fd && fl >= 4 ? be32(fd) : 0);
        }
        if (!data)
            break;
        switch (type) {
        case 1: if (size >= 1) wr8(data, v != 0); break;                          /* Boolean */
        case 2: if (size >= 2) wr16(data, (uint16_t)(int16_t)v); break;           /* short */
        case 3: if (size >= 4) wr32(data, (uint32_t)(int32_t)v); break;           /* long */
        case 8: { float fv = (float)v; uint32_t w; memcpy(&w, &fv, 4); if (size >= 4) wr32(data, w); break; }
        case 12: if (size >= 4) wr32(data, (uint32_t)(int32_t)lround(v * 65536)); break; /* Fixed */
        case 7:                                                                     /* Str255 */
        case 16: {                                                                  /* C string */
            char *str = param_str(&x, atom, index);
            size_t l = strlen(str);
            if (type == 7) {
                l = l > 255 ? 255 : l;
                if (size >= l + 1) {
                    wr8(data, (uint8_t)l);
                    gput(data + 1, str, (uint32_t)l);
                }
            } else if (size >= l + 1) {
                gput(data, str, (uint32_t)l + 1);
            }
            bb_free(str);
            break;
        }
        default: /* the data as it is: a point, a matrix, a description */
            if (d && size)
                gput(data, d, len < size ? len : size);
            else
                ok = false;
        }
        break;
    }
    default: ok = false;
    }
    finish(&x);
    bb_free(c);
    return ok;
}

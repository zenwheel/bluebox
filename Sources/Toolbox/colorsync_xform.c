/*
 * ColorSync's color matching (colorsync.h): reading ICC profiles, the
 * transforms of color worlds made from them, the conversions between
 * color spaces, the profiles Blue Box makes for itself and the PostScript
 * forms of a profile.
 *
 * A world is a chain of stages, each a profile used one way: a device's
 * colors to the profile connection space (XYZ or L*a*b* for the D50 white)
 * or back.  A stage is a profile's matrix and tone curves (RGB displays
 * and scanners), its gray tone curve, or its lookup table (lut8 and lut16,
 * or ICC 4's lutAtoB and lutBtoA: printers, CMYK, abstract profiles and
 * device links).  Colors go through
 * as doubles, in their space's units: 0..1 for device channels, L*a*b* as
 * they are, XYZ with Y 1 for the white.  Relative colorimetric matching:
 * the white of each end is the PCS's white.
 */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bbmem.h"
#include "colorsync.h"

const double cs_d50[3] = { 0.9642, 1.0, 0.8249 };

enum {
    SIG_XYZ = CS_SIG('X', 'Y', 'Z', ' '),
    SIG_LAB = CS_SIG('L', 'a', 'b', ' '),
    SIG_LUV = CS_SIG('L', 'u', 'v', ' '),
    SIG_YXY = CS_SIG('Y', 'x', 'y', ' '),
    SIG_RGB = CS_SIG('R', 'G', 'B', ' '),
    SIG_GRAY = CS_SIG('G', 'R', 'A', 'Y'),
    SIG_HSV = CS_SIG('H', 'S', 'V', ' '),
    SIG_HLS = CS_SIG('H', 'L', 'S', ' '),
    SIG_CMYK = CS_SIG('C', 'M', 'Y', 'K'),
    SIG_CMY = CS_SIG('C', 'M', 'Y', ' '),
};

/* ---- Reading profiles ---- */

bool cs_blob_valid(cs_blob b)
{
    if (!b.p || b.n < 132 || cs_be32(b.p + 36) != CS_SIG('a', 'c', 's', 'p'))
        return false;
    return cs_be32(b.p + 128) <= (b.n - 132) / 12;
}

bool cs_blob_tag(cs_blob b, uint32_t sig, cs_blob *out)
{
    if (!cs_blob_valid(b))
        return false;
    uint32_t count = cs_be32(b.p + 128);
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *e = b.p + 132 + 12 * i;
        if (cs_be32(e) != sig)
            continue;
        uint32_t off = cs_be32(e + 4), size = cs_be32(e + 8);
        if (off > b.n || size > b.n - off || size < 8)
            return false;
        out->p = b.p + off;
        out->n = size;
        return true;
    }
    return false;
}

int cs_space_channels(uint32_t sig)
{
    switch (sig) {
    case SIG_GRAY: return 1;
    case SIG_CMYK: return 4;
    case SIG_XYZ: case SIG_LAB: case SIG_LUV: case SIG_YXY: case SIG_RGB: case SIG_HSV: case SIG_HLS: case SIG_CMY:
    case CS_SIG('Y', 'C', 'b', 'r'):
        return 3;
    }
    /* 'nCLR' (2 to 15 channels, n a hex digit) and 'MCHn' (5 to 8) */
    int d = (int)(sig >> 24);
    if ((sig & 0xFFFFFF) == CS_SIG(0, 'C', 'L', 'R')) {
        int n = d >= '2' && d <= '9' ? d - '0' : d >= 'A' && d <= 'F' ? d - 'A' + 10 : 0;
        return n;
    }
    if ((sig & 0xFFFFFF00) == CS_SIG('M', 'C', 'H', 0)) {
        int n = (int)(sig & 0xFF);
        return n >= '5' && n <= '8' ? n - '0' : 0;
    }
    return 0;
}

static double clamp01(double v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static double s15f16(const uint8_t *p) { return (int32_t)cs_be32(p) / 65536.0; }

/* ---- Tone curves ('curv', 'para') ---- */

enum { CURVE_IDENTITY, CURVE_GAMMA, CURVE_TABLE, CURVE_PARA };
enum { INV_SAMPLES = 4096 };

typedef struct {
    int kind;
    double g, a, b, c, d, e, f;
    int ptype;
    const uint8_t *table;
    uint32_t n;
    float *fw; /* the curve sampled, for its inverse */
    uint32_t nfw;
} curve;

static bool curve_parse(cs_blob t, curve *c)
{
    memset(c, 0, sizeof *c);
    uint32_t sig = cs_be32(t.p);
    if (sig == CS_SIG('c', 'u', 'r', 'v') && t.n >= 12) {
        uint32_t n = cs_be32(t.p + 8);
        if (n > (t.n - 12) / 2)
            return false;
        if (n == 0)
            c->kind = CURVE_IDENTITY;
        else if (n == 1) {
            c->kind = CURVE_GAMMA;
            c->g = cs_be16(t.p + 12) / 256.0;
        } else {
            c->kind = CURVE_TABLE;
            c->table = t.p + 12;
            c->n = n;
        }
        return true;
    }
    if (sig == CS_SIG('p', 'a', 'r', 'a') && t.n >= 16) {
        static const int nparams[5] = { 1, 3, 4, 5, 7 };
        int type = cs_be16(t.p + 8);
        if (type > 4 || t.n < 12 + 4 * (uint32_t)nparams[type])
            return false;
        double p[7] = { 0 };
        for (int i = 0; i < nparams[type]; i++)
            p[i] = s15f16(t.p + 12 + 4 * i);
        c->kind = CURVE_PARA;
        c->ptype = type;
        c->g = p[0];
        c->a = p[1], c->b = p[2], c->c = p[3], c->d = p[4], c->e = p[5], c->f = p[6];
        if (type == 0)
            c->kind = CURVE_GAMMA;
        return true;
    }
    return false;
}

static double safe_pow(double x, double g) { return x <= 0 ? 0 : pow(x, g); }

static double curve_eval(const curve *c, double x)
{
    x = clamp01(x);
    switch (c->kind) {
    case CURVE_GAMMA: return safe_pow(x, c->g);
    case CURVE_TABLE: {
        double pos = x * (c->n - 1);
        uint32_t i = (uint32_t)pos;
        if (i >= c->n - 1)
            return cs_be16(c->table + 2 * (c->n - 1)) / 65535.0;
        double f = pos - i;
        return (cs_be16(c->table + 2 * i) * (1 - f) + cs_be16(c->table + 2 * i + 2) * f) / 65535.0;
    }
    case CURVE_PARA:
        switch (c->ptype) {
        case 1: return c->a != 0 && x >= -c->b / c->a ? safe_pow(c->a * x + c->b, c->g) : 0;
        case 2: return (c->a != 0 && x >= -c->b / c->a ? safe_pow(c->a * x + c->b, c->g) : 0) + c->c;
        case 3: return x >= c->d ? safe_pow(c->a * x + c->b, c->g) : c->c * x;
        case 4: return x >= c->d ? safe_pow(c->a * x + c->b, c->g) + c->e : c->c * x + c->f;
        }
        return x;
    }
    return x;
}

/* The curve sampled for its inverse: a table's own entries, a parametric
 * curve at INV_SAMPLES points. */
static bool curve_prepare_inverse(curve *c)
{
    if (c->kind == CURVE_IDENTITY || c->kind == CURVE_GAMMA || c->fw)
        return true;
    uint32_t n = c->kind == CURVE_TABLE ? c->n : INV_SAMPLES;
    c->fw = bb_host_malloc(n * sizeof(float));
    if (!c->fw)
        return false;
    c->nfw = n;
    for (uint32_t i = 0; i < n; i++)
        c->fw[i] = c->kind == CURVE_TABLE ? (float)(cs_be16(c->table + 2 * i) / 65535.0)
                                          : (float)curve_eval(c, (double)i / (n - 1));
    return true;
}

static double curve_inverse(const curve *c, double y)
{
    switch (c->kind) {
    case CURVE_IDENTITY: return clamp01(y);
    case CURVE_GAMMA: return c->g > 0 ? safe_pow(clamp01(y), 1 / c->g) : clamp01(y);
    }
    const float *t = c->fw;
    uint32_t n = c->nfw;
    if (!t || n < 2)
        return clamp01(y);
    bool rising = t[n - 1] >= t[0];
    double lo_v = rising ? t[0] : t[n - 1], hi_v = rising ? t[n - 1] : t[0];
    if (y <= lo_v)
        return rising ? 0 : 1;
    if (y >= hi_v)
        return rising ? 1 : 0;
    uint32_t lo = 0, hi = n - 1; /* t[lo] and t[hi] either side of y */
    while (hi - lo > 1) {
        uint32_t mid = (lo + hi) / 2;
        if ((t[mid] <= y) == rising)
            lo = mid;
        else
            hi = mid;
    }
    double d = t[hi] - t[lo];
    double f = d != 0 ? (y - t[lo]) / d : 0;
    return clamp01((lo + f) / (n - 1));
}

static void curve_free(curve *c)
{
    bb_host_free(c->fw);
    c->fw = NULL;
}

/* ---- Lookup tables (lut8 'mft1', lut16 'mft2') ---- */

typedef struct {
    bool is16;
    int in, out, grid;
    double mat[9];
    uint32_t in_n, out_n;
    const uint8_t *in_t, *clut, *out_t;
    uint32_t in_space, out_space; /* how its ends are encoded */
} lut;

static bool lut_parse(cs_blob t, uint32_t in_space, uint32_t out_space, lut *l)
{
    memset(l, 0, sizeof *l);
    uint32_t sig = cs_be32(t.p);
    if ((sig != CS_SIG('m', 'f', 't', '1') && sig != CS_SIG('m', 'f', 't', '2')) || t.n < 52)
        return false;
    l->is16 = sig == CS_SIG('m', 'f', 't', '2');
    l->in = t.p[8], l->out = t.p[9], l->grid = t.p[10];
    if (l->in < 1 || l->in > 8 || l->out < 1 || l->out > CS_MAX_CHANNELS || l->grid < 1)
        return false;
    for (int i = 0; i < 9; i++)
        l->mat[i] = s15f16(t.p + 12 + 4 * i);
    uint32_t esize = l->is16 ? 2 : 1;
    if (l->is16) {
        l->in_n = cs_be16(t.p + 48), l->out_n = cs_be16(t.p + 50);
        l->in_t = t.p + 52;
    } else {
        l->in_n = l->out_n = 256;
        l->in_t = t.p + 48;
    }
    if (l->in_n < 2 || l->out_n < 2)
        return false;
    uint64_t points = 1;
    for (int i = 0; i < l->in; i++)
        points *= (uint64_t)l->grid;
    uint64_t in_bytes = (uint64_t)l->in * l->in_n * esize;
    uint64_t clut_bytes = points * (uint64_t)l->out * esize;
    uint64_t out_bytes = (uint64_t)l->out * l->out_n * esize;
    uint64_t start = (uint64_t)(l->in_t - t.p);
    if (start + in_bytes + clut_bytes + out_bytes > t.n)
        return false;
    l->clut = l->in_t + in_bytes;
    l->out_t = l->clut + clut_bytes;
    l->in_space = in_space, l->out_space = out_space;
    return true;
}

static double lut_sample(const lut *l, const uint8_t *table, uint32_t i)
{
    return l->is16 ? cs_be16(table + 2 * i) / 65535.0 : table[i] / 255.0;
}

/* A 1-D table of n entries at x. */
static double table_eval(const lut *l, const uint8_t *table, uint32_t n, double x)
{
    double pos = clamp01(x) * (n - 1);
    uint32_t i = (uint32_t)pos;
    if (i >= n - 1)
        return lut_sample(l, table, n - 1);
    double f = pos - i;
    return lut_sample(l, table, i) * (1 - f) + lut_sample(l, table, i + 1) * f;
}

/* A space's values to a table's 0..1 and back: the connection spaces as
 * the ICC encodes them in lut8 and lut16; device channels as they are. */
static void lut_encode(uint32_t space, bool is16, const double *v, double *n, int count)
{
    if (space == SIG_LAB && count >= 3) {
        if (is16) {
            n[0] = v[0] / 100 * 65280 / 65535;
            n[1] = (v[1] + 128) * 256 / 65535;
            n[2] = (v[2] + 128) * 256 / 65535;
        } else {
            n[0] = v[0] / 100;
            n[1] = (v[1] + 128) / 255;
            n[2] = (v[2] + 128) / 255;
        }
        for (int i = 3; i < count; i++)
            n[i] = v[i];
    } else if (space == SIG_XYZ) {
        for (int i = 0; i < count; i++)
            n[i] = v[i] * 32768 / 65535;
    } else
        for (int i = 0; i < count; i++)
            n[i] = v[i];
}

static void lut_decode(uint32_t space, bool is16, const double *n, double *v, int count)
{
    if (space == SIG_LAB && count >= 3) {
        if (is16) {
            v[0] = n[0] * 65535 / 65280 * 100;
            v[1] = n[1] * 65535 / 256 - 128;
            v[2] = n[2] * 65535 / 256 - 128;
        } else {
            v[0] = n[0] * 100;
            v[1] = n[1] * 255 - 128;
            v[2] = n[2] * 255 - 128;
        }
        for (int i = 3; i < count; i++)
            v[i] = n[i];
    } else if (space == SIG_XYZ) {
        for (int i = 0; i < count; i++)
            v[i] = n[i] * 65535 / 32768;
    } else
        for (int i = 0; i < count; i++)
            v[i] = n[i];
}

static void lut_eval(const lut *l, const double *in, double *out)
{
    double x[8], y[CS_MAX_CHANNELS];
    lut_encode(l->in_space, l->is16, in, x, l->in);
    if (l->in_space == SIG_XYZ && l->in == 3) { /* the matrix is for XYZ input only */
        double m0 = l->mat[0] * x[0] + l->mat[1] * x[1] + l->mat[2] * x[2];
        double m1 = l->mat[3] * x[0] + l->mat[4] * x[1] + l->mat[5] * x[2];
        double m2 = l->mat[6] * x[0] + l->mat[7] * x[1] + l->mat[8] * x[2];
        x[0] = m0, x[1] = m1, x[2] = m2;
    }
    int n = l->in, g = l->grid, o = l->out;
    for (int k = 0; k < n; k++)
        x[k] = table_eval(l, l->in_t + (uint32_t)k * l->in_n * (l->is16 ? 2 : 1), l->in_n, x[k]);
    /* The grid, interpolated between the 2^n points around x. */
    int base[8];
    double fr[8];
    uint32_t stride[8];
    for (int k = 0; k < n; k++) {
        double p = clamp01(x[k]) * (g - 1);
        int i = (int)p;
        if (i > g - 2)
            i = g >= 2 ? g - 2 : 0;
        base[k] = i;
        fr[k] = g >= 2 ? p - i : 0;
    }
    stride[n - 1] = (uint32_t)o;
    for (int k = n - 2; k >= 0; k--)
        stride[k] = stride[k + 1] * (uint32_t)g;
    for (int c = 0; c < o; c++)
        y[c] = 0;
    for (uint32_t corner = 0; corner < (1u << n); corner++) {
        double w = 1;
        uint32_t idx = 0;
        for (int k = 0; k < n && w != 0; k++) {
            int bit = (int)(corner >> (n - 1 - k)) & 1;
            w *= bit ? fr[k] : 1 - fr[k];
            idx += (uint32_t)(base[k] + bit) * stride[k];
        }
        if (w == 0)
            continue;
        for (int c = 0; c < o; c++)
            y[c] += w * lut_sample(l, l->clut, idx + (uint32_t)c);
    }
    for (int c = 0; c < o; c++)
        y[c] = table_eval(l, l->out_t + (uint32_t)c * l->out_n * (l->is16 ? 2 : 1), l->out_n, y[c]);
    lut_decode(l->out_space, l->is16, y, out, o);
}

/* ---- Multi-process element tables (ICC 4: lutAtoB 'mAB ', lutBtoA 'mBA ') ----
 *
 * ICC.1:2004-10, 10.10 and 10.11.  After the signature, reserved word and
 * the channels in and out (a byte each, two reserved), five offsets from
 * the tag's start, each 0 for an element left out: the B curves, the
 * matrix, the M curves, the CLUT and the A curves.  A to B goes A curves,
 * CLUT, M curves, matrix, B curves (device to PCS); B to A the reverse
 * order.  The B, M and matrix side is the PCS's (or, in a device link,
 * the output device's; the matrix only for three channels); the A curves
 * are the input device's.  Curves are 'curv' or 'para', each padded to a
 * four-byte boundary; the matrix is twelve s15Fixed16s, a 3x3 then the
 * offsets; the CLUT sixteen bytes of grid points a dimension (those of
 * the inputs used), its precision (1 or 2 bytes), three reserved, then
 * its points, the first input varying slowest.  The PCS ends are encoded
 * as lut8 encodes them (L* over 100, a* and b* +128 over 255; XYZ over
 * 1+32767/32768). */

typedef struct {
    int in, out;
    bool has_a, has_b, has_m, has_mat, has_clut;
    curve a[CS_MAX_CHANNELS], b[CS_MAX_CHANNELS], m[CS_MAX_CHANNELS];
    double mat[12];
    uint8_t grid[16];
    int prec;
    const uint8_t *clut;
    bool b2a;
    uint32_t in_space, out_space;
} mab;

/* The curves at an offset: n of them, each padded to four bytes. */
static bool mab_curves(cs_blob t, uint32_t off, int n, curve *c)
{
    for (int i = 0; i < n; i++) {
        if (off >= t.n || t.n - off < 12)
            return false;
        cs_blob one = { t.p + off, t.n - off };
        if (!curve_parse(one, &c[i]))
            return false;
        uint32_t size;
        if (cs_be32(one.p) == CS_SIG('c', 'u', 'r', 'v'))
            size = 12 + 2 * cs_be32(one.p + 8);
        else {
            static const uint32_t nparams[5] = { 1, 3, 4, 5, 7 };
            size = 12 + 4 * nparams[cs_be16(one.p + 8)];
        }
        off += (size + 3) & ~3u;
    }
    return true;
}

static bool mab_parse(cs_blob t, uint32_t in_space, uint32_t out_space, mab *m)
{
    memset(m, 0, sizeof *m);
    uint32_t sig = cs_be32(t.p);
    if ((sig != CS_SIG('m', 'A', 'B', ' ') && sig != CS_SIG('m', 'B', 'A', ' ')) || t.n < 32)
        return false;
    m->b2a = sig == CS_SIG('m', 'B', 'A', ' ');
    m->in = t.p[8], m->out = t.p[9];
    if (m->in < 1 || m->in > CS_MAX_CHANNELS || m->out < 1 || m->out > CS_MAX_CHANNELS)
        return false;
    uint32_t ob = cs_be32(t.p + 12), om = cs_be32(t.p + 16), oM = cs_be32(t.p + 20), oc = cs_be32(t.p + 24),
             oa = cs_be32(t.p + 28);
    int pcs_n = m->b2a ? m->in : m->out, dev_n = m->b2a ? m->out : m->in;
    if (ob) {
        if (!mab_curves(t, ob, pcs_n, m->b))
            return false;
        m->has_b = true;
    }
    if (om) {
        if (pcs_n != 3 || om > t.n || t.n - om < 48)
            return false;
        for (int i = 0; i < 12; i++)
            m->mat[i] = s15f16(t.p + om + 4 * i);
        m->has_mat = true;
    }
    if (oM) {
        if (!mab_curves(t, oM, pcs_n, m->m))
            return false;
        m->has_m = true;
    }
    if (oa) {
        if (!mab_curves(t, oa, dev_n, m->a))
            return false;
        m->has_a = true;
    }
    if (oc) {
        if (m->in > 8 || oc > t.n || t.n - oc < 20)
            return false;
        memcpy(m->grid, t.p + oc, 16);
        m->prec = t.p[oc + 16];
        if (m->prec != 1 && m->prec != 2)
            return false;
        uint64_t points = 1;
        for (int i = 0; i < m->in; i++) {
            if (m->grid[i] < 1)
                return false;
            points *= m->grid[i];
        }
        if (points * (uint64_t)m->out * (uint64_t)m->prec > t.n - oc - 20)
            return false;
        m->clut = t.p + oc + 20;
        m->has_clut = true;
    } else if (m->in != m->out)
        return false; /* without a CLUT the channels go through as they are */
    m->in_space = in_space, m->out_space = out_space;
    return true;
}

/* The CLUT at x (in its 0..1), interpolated between the 2^n points around. */
static void mab_clut(const mab *m, const double *x, double *y)
{
    int n = m->in, o = m->out, base[8];
    double fr[8];
    uint32_t stride[8];
    for (int k = 0; k < n; k++) {
        int g = m->grid[k];
        double p = clamp01(x[k]) * (g - 1);
        int i = (int)p;
        if (i > g - 2)
            i = g >= 2 ? g - 2 : 0;
        base[k] = i;
        fr[k] = g >= 2 ? p - i : 0;
    }
    stride[n - 1] = (uint32_t)o;
    for (int k = n - 2; k >= 0; k--)
        stride[k] = stride[k + 1] * m->grid[k + 1];
    for (int c = 0; c < o; c++)
        y[c] = 0;
    for (uint32_t corner = 0; corner < (1u << n); corner++) {
        double w = 1;
        uint32_t idx = 0;
        for (int k = 0; k < n && w != 0; k++) {
            int bit = (int)(corner >> (n - 1 - k)) & 1;
            w *= bit ? fr[k] : 1 - fr[k];
            idx += (uint32_t)(base[k] + bit) * stride[k];
        }
        if (w == 0)
            continue;
        for (int c = 0; c < o; c++) {
            uint32_t at = idx + (uint32_t)c;
            y[c] += w * (m->prec == 2 ? cs_be16(m->clut + 2 * at) / 65535.0 : m->clut[at] / 255.0);
        }
    }
}

/* The PCS side's B curves, matrix and M curves, toward the CLUT (B to A)
 * or from it (A to B). */
static void mab_pcs_side(const mab *m, double *v)
{
    int n = m->b2a ? m->in : m->out;
    if (m->b2a && m->has_b)
        for (int c = 0; c < n; c++)
            v[c] = curve_eval(&m->b[c], v[c]);
    if (!m->b2a && m->has_m)
        for (int c = 0; c < n; c++)
            v[c] = curve_eval(&m->m[c], v[c]);
    if (m->has_mat) {
        double r[3];
        for (int i = 0; i < 3; i++)
            r[i] = clamp01(m->mat[3 * i] * v[0] + m->mat[3 * i + 1] * v[1] + m->mat[3 * i + 2] * v[2] + m->mat[9 + i]);
        memcpy(v, r, sizeof r);
    }
    if (m->b2a && m->has_m)
        for (int c = 0; c < n; c++)
            v[c] = curve_eval(&m->m[c], v[c]);
    if (!m->b2a && m->has_b)
        for (int c = 0; c < n; c++)
            v[c] = curve_eval(&m->b[c], v[c]);
}

static void mab_eval(const mab *m, const double *in, double *out)
{
    double x[CS_MAX_CHANNELS], y[CS_MAX_CHANNELS];
    lut_encode(m->in_space, false, in, x, m->in);
    if (m->b2a)
        mab_pcs_side(m, x);
    else if (m->has_a)
        for (int c = 0; c < m->in; c++)
            x[c] = curve_eval(&m->a[c], x[c]);
    if (m->has_clut)
        mab_clut(m, x, y);
    else
        memcpy(y, x, (size_t)m->out * sizeof *y);
    if (!m->b2a)
        mab_pcs_side(m, y);
    else if (m->has_a)
        for (int c = 0; c < m->out; c++)
            y[c] = curve_eval(&m->a[c], y[c]);
    lut_decode(m->out_space, false, y, out, m->out);
}

/* ---- Multi-process elements (ICC.1:2010, 10.14: the 'mpet' type) ----
 *
 * The DToBn 'D2Bn' and BToDn 'B2Dn' tags (n the rendering intent, 3 for
 * absolute colorimetric) carry a multiProcessElementsType, a higher
 * precision form that takes precedence over AToBn/BToAn when present.  The
 * tag is the signature, a reserved word, the input and output channels
 * (words), the number of elements (a long) and that many offset/size pairs
 * from the tag's start.  Each element is a curve set 'cvst' (one segmented
 * curve a channel), a matrix 'matf' (output-by-input float32s then the
 * output offsets), a CLUT 'clut' (sixteen grid points, then float32
 * points) or a bracket marker 'bACS'/'eACS' (an identity).  All values are
 * big-endian float32.  The connection space is as a float: L* over 100,
 * a* and b* +128 over 255; XYZ as it is (1.0 the white). */

enum { MPE_MAX = 8, MPE_SEG = 8 };
enum { MPE_CURVES = 1, MPE_MATRIX, MPE_CLUT, MPE_IDENTITY };
enum { SEG_FORMULA, SEG_SAMPLED };

static double f32be(const uint8_t *p)
{
    uint32_t u = cs_be32(p);
    float f;
    memcpy(&f, &u, 4);
    return (double)f;
}

/* One segment of a segmented curve 'curf', over its input range. */
typedef struct {
    int kind;
    int ftype;           /* a formula segment's function type (0..2) */
    double p[5];         /* its parameters */
    const uint8_t *samp; /* a sampled segment's float32 values */
    uint32_t nsamp;
    double x0, x1;       /* the segment's input range */
} mseg;

typedef struct {
    int nseg;
    mseg seg[MPE_SEG];
} mcurve;

typedef struct {
    int kind;
    int in, out;
    mcurve curve[CS_MAX_CHANNELS]; /* a curve set's */
    const uint8_t *mat;            /* a matrix's out*in values, then out offsets */
    uint8_t grid[16];              /* a CLUT's grid points a dimension */
    const uint8_t *clut;           /* its float32 points */
} mpe;

typedef struct {
    int in, out, n;
    mpe e[MPE_MAX];
    uint32_t in_space, out_space;
} mpet;

static void mpet_encode(uint32_t space, const double *v, double *n, int count)
{
    if (space == SIG_LAB && count >= 3) {
        n[0] = v[0] / 100;
        n[1] = (v[1] + 128) / 255;
        n[2] = (v[2] + 128) / 255;
        for (int i = 3; i < count; i++)
            n[i] = v[i];
    } else /* XYZ as it is, device channels as they are */
        for (int i = 0; i < count; i++)
            n[i] = v[i];
}

static void mpet_decode(uint32_t space, const double *n, double *v, int count)
{
    if (space == SIG_LAB && count >= 3) {
        v[0] = n[0] * 100;
        v[1] = n[1] * 255 - 128;
        v[2] = n[2] * 255 - 128;
        for (int i = 3; i < count; i++)
            v[i] = n[i];
    } else
        for (int i = 0; i < count; i++)
            v[i] = n[i];
}

/* The bytes a curve segment at `off` takes, or 0 for a bad one. */
static uint32_t seg_size(cs_blob t, uint32_t off)
{
    if (off > t.n || t.n - off < 12)
        return 0;
    uint32_t sig = cs_be32(t.p + off);
    if (sig == CS_SIG('p', 'a', 'r', 'f')) {
        uint16_t ft = cs_be16(t.p + off + 8);
        if (ft > 2)
            return 0;
        return 12 + 4u * (ft == 0 ? 4 : 5);
    }
    if (sig == CS_SIG('s', 'a', 'm', 'f')) {
        uint32_t cnt = cs_be32(t.p + off + 8);
        if (cnt < 1 || cnt > (t.n - off - 12) / 4)
            return 0;
        return 12 + 4u * cnt;
    }
    return 0;
}

static bool curf_parse(cs_blob t, uint32_t off, mcurve *c)
{
    if (off > t.n || t.n - off < 12 || cs_be32(t.p + off) != CS_SIG('c', 'u', 'r', 'f'))
        return false;
    uint32_t nseg = cs_be16(t.p + off + 8);
    if (nseg < 1 || nseg > MPE_SEG)
        return false;
    uint32_t brk_at = off + 12, seg_at = brk_at + 4 * (nseg - 1);
    if (seg_at > t.n)
        return false;
    double brk[MPE_SEG];
    for (uint32_t i = 0; i + 1 < nseg; i++)
        brk[i] = f32be(t.p + brk_at + 4 * i);
    c->nseg = (int)nseg;
    uint32_t p = seg_at;
    for (uint32_t i = 0; i < nseg; i++) {
        uint32_t sz = seg_size(t, p);
        if (!sz || sz > t.n - p)
            return false;
        mseg *s = &c->seg[i];
        memset(s, 0, sizeof *s);
        s->x0 = i == 0 ? 0.0 : brk[i - 1];
        s->x1 = i == nseg - 1 ? 1.0 : brk[i];
        if (cs_be32(t.p + p) == CS_SIG('p', 'a', 'r', 'f')) {
            s->kind = SEG_FORMULA;
            s->ftype = cs_be16(t.p + p + 8);
            int np = s->ftype == 0 ? 4 : 5;
            for (int k = 0; k < np; k++)
                s->p[k] = f32be(t.p + p + 12 + 4 * k);
        } else {
            s->kind = SEG_SAMPLED;
            s->nsamp = cs_be32(t.p + p + 8);
            s->samp = t.p + p + 12;
        }
        p += sz;
    }
    return true;
}

static uint32_t curf_size(cs_blob t, uint32_t off)
{
    if (off > t.n || t.n - off < 12 || cs_be32(t.p + off) != CS_SIG('c', 'u', 'r', 'f'))
        return 0;
    uint32_t nseg = cs_be16(t.p + off + 8);
    if (nseg < 1 || nseg > MPE_SEG)
        return 0;
    uint32_t p = off + 12 + 4 * (nseg - 1);
    for (uint32_t i = 0; i < nseg; i++) {
        uint32_t s = seg_size(t, p);
        if (!s || s > t.n - p)
            return 0;
        p += s;
    }
    return p - off;
}

static double mseg_eval(const mseg *s, double x)
{
    if (s->kind == SEG_SAMPLED) {
        if (s->nsamp == 1)
            return f32be(s->samp);
        double span = s->x1 - s->x0;
        double pos = span > 0 ? (x - s->x0) / span * (s->nsamp - 1) : 0;
        if (pos <= 0)
            return f32be(s->samp);
        if (pos >= s->nsamp - 1)
            return f32be(s->samp + 4 * (s->nsamp - 1));
        uint32_t i = (uint32_t)pos;
        double f = pos - i;
        return f32be(s->samp + 4 * i) * (1 - f) + f32be(s->samp + 4 * (i + 1)) * f;
    }
    const double *p = s->p;
    switch (s->ftype) {
    case 0: return safe_pow(p[1] * x + p[2], p[0]) + p[3];
    case 1: {
        double v = p[2] * safe_pow(x, p[0]) + p[3];
        return p[1] * (v > 0 ? log10(v) : 0) + p[4];
    }
    case 2: return p[0] * (p[1] > 0 ? pow(p[1], p[2] * x + p[3]) : 0) + p[4];
    }
    return x;
}

static double mcurve_eval(const mcurve *c, double x)
{
    x = clamp01(x);
    int i = 0;
    while (i < c->nseg - 1 && x > c->seg[i].x1)
        i++;
    return mseg_eval(&c->seg[i], x);
}

/* The CLUT at x (its 0..1), interpolated between the 2^n points around. */
static void mpe_clut(const mpe *e, const double *x, double *y)
{
    int n = e->in, o = e->out, base[16];
    double fr[16];
    uint32_t stride[16];
    for (int k = 0; k < n; k++) {
        int g = e->grid[k];
        double p = clamp01(x[k]) * (g - 1);
        int i = (int)p;
        if (i > g - 2)
            i = g >= 2 ? g - 2 : 0;
        base[k] = i;
        fr[k] = g >= 2 ? p - i : 0;
    }
    stride[n - 1] = (uint32_t)o;
    for (int k = n - 2; k >= 0; k--)
        stride[k] = stride[k + 1] * e->grid[k + 1];
    for (int c = 0; c < o; c++)
        y[c] = 0;
    for (uint32_t corner = 0; corner < (1u << n); corner++) {
        double w = 1;
        uint32_t idx = 0;
        for (int k = 0; k < n && w != 0; k++) {
            int bit = (int)(corner >> (n - 1 - k)) & 1;
            w *= bit ? fr[k] : 1 - fr[k];
            idx += (uint32_t)(base[k] + bit) * stride[k];
        }
        if (w == 0)
            continue;
        for (int c = 0; c < o; c++)
            y[c] += w * f32be(e->clut + 4 * (idx + (uint32_t)c));
    }
}

static void mpe_eval(const mpe *e, const double *in, double *out)
{
    switch (e->kind) {
    case MPE_CURVES:
        for (int c = 0; c < e->in; c++)
            out[c] = mcurve_eval(&e->curve[c], in[c]);
        break;
    case MPE_MATRIX:
        for (int i = 0; i < e->out; i++) {
            double s = f32be(e->mat + 4 * ((uint32_t)e->out * e->in + i)); /* the offset */
            for (int j = 0; j < e->in; j++)
                s += f32be(e->mat + 4 * ((uint32_t)i * e->in + j)) * in[j];
            out[i] = s;
        }
        break;
    case MPE_CLUT:
        mpe_clut(e, in, out);
        break;
    default: /* a bracket marker: the channels unchanged */
        memcpy(out, in, (size_t)e->in * sizeof *out);
    }
}

static bool mpe_parse(cs_blob t, uint32_t off, uint32_t size, int cur_in, mpe *e)
{
    memset(e, 0, sizeof *e);
    if (off > t.n || size < 12 || size > t.n - off)
        return false;
    uint32_t sig = cs_be32(t.p + off);
    int in = cs_be16(t.p + off + 8), out = cs_be16(t.p + off + 10);
    if (in < 1 || in > CS_MAX_CHANNELS || out < 1 || out > CS_MAX_CHANNELS || in != cur_in)
        return false;
    e->in = in, e->out = out;
    if (sig == CS_SIG('c', 'v', 's', 't')) {
        if (in != out)
            return false;
        e->kind = MPE_CURVES;
        uint32_t p = off + 12;
        for (int c = 0; c < in; c++) {
            uint32_t cs = curf_size(t, p);
            if (!cs || p - off > size || size - (p - off) < cs)
                return false;
            if (!curf_parse(t, p, &e->curve[c]))
                return false;
            p += (cs + 3) & ~3u;
        }
        return true;
    }
    if (sig == CS_SIG('m', 'a', 't', 'f')) {
        e->kind = MPE_MATRIX;
        uint64_t need = 4ull * ((uint64_t)out * in + out);
        if (12 + need > size)
            return false;
        e->mat = t.p + off + 12;
        return true;
    }
    if (sig == CS_SIG('c', 'l', 'u', 't')) {
        if (in > 8 || size < 28)
            return false;
        e->kind = MPE_CLUT;
        memcpy(e->grid, t.p + off + 12, 16);
        uint64_t pts = 1;
        for (int i = 0; i < in; i++) {
            if (e->grid[i] < 1)
                return false;
            pts *= e->grid[i];
        }
        if (28 + pts * (uint64_t)out * 4 > size)
            return false;
        e->clut = t.p + off + 28;
        return true;
    }
    if (sig == CS_SIG('b', 'A', 'C', 'S') || sig == CS_SIG('e', 'A', 'C', 'S')) {
        if (in != out)
            return false;
        e->kind = MPE_IDENTITY;
        return true;
    }
    return false;
}

static bool mpet_parse(cs_blob t, uint32_t in_space, uint32_t out_space, mpet *m)
{
    memset(m, 0, sizeof *m);
    if (t.n < 16 || cs_be32(t.p) != CS_SIG('m', 'p', 'e', 't'))
        return false;
    int p = cs_be16(t.p + 8), q = cs_be16(t.p + 10);
    uint32_t n = cs_be32(t.p + 12);
    if (p < 1 || p > CS_MAX_CHANNELS || q < 1 || q > CS_MAX_CHANNELS || n < 1 || n > MPE_MAX)
        return false;
    if (16 + 8ull * n > t.n)
        return false;
    int cur = p;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t off = cs_be32(t.p + 16 + 8 * i), size = cs_be32(t.p + 16 + 8 * i + 4);
        if (!mpe_parse(t, off, size, cur, &m->e[i]))
            return false;
        cur = m->e[i].out;
    }
    if (cur != q)
        return false;
    m->in = p, m->out = q, m->n = (int)n, m->in_space = in_space, m->out_space = out_space;
    return true;
}

static void mpet_eval(const mpet *m, const double *in, double *out)
{
    double a[CS_MAX_CHANNELS], b[CS_MAX_CHANNELS];
    mpet_encode(m->in_space, in, a, m->in);
    int cur = m->in;
    for (int i = 0; i < m->n; i++) {
        mpe_eval(&m->e[i], a, b);
        cur = m->e[i].out;
        memcpy(a, b, (size_t)cur * sizeof *a);
    }
    mpet_decode(m->out_space, a, out, m->out);
}

/* ---- Color space conversions ---- */

static double lab_f(double t)
{
    const double e = 216.0 / 24389;
    return t > e ? cbrt(t) : (24389.0 / 27 * t + 16) / 116;
}

static double lab_finv(double f)
{
    double t = f * f * f;
    return t > 216.0 / 24389 ? t : (116 * f - 16) * 27 / 24389;
}

void cs_xyz_to_lab(const double *xyz, const double *white, double *lab)
{
    double fx = lab_f(xyz[0] / white[0]), fy = lab_f(xyz[1] / white[1]), fz = lab_f(xyz[2] / white[2]);
    lab[0] = 116 * fy - 16;
    lab[1] = 500 * (fx - fy);
    lab[2] = 200 * (fy - fz);
}

void cs_lab_to_xyz(const double *lab, const double *white, double *xyz)
{
    double fy = (lab[0] + 16) / 116, fx = fy + lab[1] / 500, fz = fy - lab[2] / 200;
    xyz[0] = lab_finv(fx) * white[0];
    xyz[1] = lab_finv(fy) * white[1];
    xyz[2] = lab_finv(fz) * white[2];
}

static void uv_prime(const double *xyz, double *u, double *v)
{
    double d = xyz[0] + 15 * xyz[1] + 3 * xyz[2];
    *u = d > 0 ? 4 * xyz[0] / d : 0;
    *v = d > 0 ? 9 * xyz[1] / d : 0;
}

void cs_xyz_to_luv(const double *xyz, const double *white, double *luv)
{
    double u, v, un, vn;
    uv_prime(xyz, &u, &v);
    uv_prime(white, &un, &vn);
    double l = 116 * lab_f(xyz[1] / white[1]) - 16;
    luv[0] = l;
    luv[1] = 13 * l * (u - un);
    luv[2] = 13 * l * (v - vn);
}

void cs_luv_to_xyz(const double *luv, const double *white, double *xyz)
{
    double un, vn;
    uv_prime(white, &un, &vn);
    double y = lab_finv((luv[0] + 16) / 116) * white[1];
    if (luv[0] <= 0) {
        xyz[0] = xyz[1] = xyz[2] = 0;
        return;
    }
    double u = luv[1] / (13 * luv[0]) + un, v = luv[2] / (13 * luv[0]) + vn;
    xyz[1] = y;
    xyz[0] = v != 0 ? y * 9 * u / (4 * v) : 0;
    xyz[2] = v != 0 ? y * (12 - 3 * u - 20 * v) / (4 * v) : 0;
}

void cs_rgb_to_hsv(const double *rgb, double *hsv)
{
    double mx = fmax(rgb[0], fmax(rgb[1], rgb[2])), mn = fmin(rgb[0], fmin(rgb[1], rgb[2])), d = mx - mn;
    double h = 0;
    if (d > 0) {
        if (mx == rgb[0])
            h = fmod((rgb[1] - rgb[2]) / d + 6, 6);
        else if (mx == rgb[1])
            h = (rgb[2] - rgb[0]) / d + 2;
        else
            h = (rgb[0] - rgb[1]) / d + 4;
    }
    hsv[0] = h / 6;
    hsv[1] = mx > 0 ? d / mx : 0;
    hsv[2] = mx;
}

static void hue_to_rgb(double h, double c, double m, double *rgb)
{
    h = fmod(h, 1);
    if (h < 0)
        h += 1;
    double hp = h * 6, x = c * (1 - fabs(fmod(hp, 2) - 1));
    double r = 0, g = 0, b = 0;
    switch ((int)hp) {
    case 0: r = c, g = x; break;
    case 1: r = x, g = c; break;
    case 2: g = c, b = x; break;
    case 3: g = x, b = c; break;
    case 4: r = x, b = c; break;
    default: r = c, b = x; break;
    }
    rgb[0] = r + m, rgb[1] = g + m, rgb[2] = b + m;
}

void cs_hsv_to_rgb(const double *hsv, double *rgb)
{
    double c = hsv[2] * hsv[1];
    hue_to_rgb(hsv[0], c, hsv[2] - c, rgb);
}

void cs_rgb_to_hls(const double *rgb, double *hls)
{
    double mx = fmax(rgb[0], fmax(rgb[1], rgb[2])), mn = fmin(rgb[0], fmin(rgb[1], rgb[2])), d = mx - mn;
    double hsv[3];
    cs_rgb_to_hsv(rgb, hsv);
    double l = (mx + mn) / 2;
    hls[0] = hsv[0];
    hls[1] = l;
    hls[2] = d == 0 ? 0 : d / (1 - fabs(2 * l - 1));
}

void cs_hls_to_rgb(const double *hls, double *rgb)
{
    double c = (1 - fabs(2 * hls[1] - 1)) * hls[2];
    hue_to_rgb(hls[0], c, hls[1] - c / 2, rgb);
}

/* CMColor's encodings (CMApplication.h): L* 0..100 and a*, b* (u*, v*)
 * -128..128 over 0..65535, XYZ as 1.15 fixed point, the rest 0..1. */
void cs_decode16(uint32_t space, const uint16_t *v, int n, double *out)
{
    if ((space == SIG_LAB || space == SIG_LUV) && n >= 3) {
        out[0] = v[0] * 100.0 / 65535;
        out[1] = v[1] / 256.0 - 128;
        out[2] = v[2] / 256.0 - 128;
        return;
    }
    for (int i = 0; i < n; i++)
        out[i] = space == SIG_XYZ ? v[i] / 32768.0 : v[i] / 65535.0;
}

static uint16_t round16(double v) { return v <= 0 ? 0 : v >= 65535 ? 65535 : (uint16_t)(v + 0.5); }

void cs_encode16(uint32_t space, const double *in, int n, uint16_t *v)
{
    if ((space == SIG_LAB || space == SIG_LUV) && n >= 3) {
        v[0] = round16(in[0] * 65535 / 100);
        v[1] = round16((in[1] + 128) * 256);
        v[2] = round16((in[2] + 128) * 256);
        return;
    }
    for (int i = 0; i < n; i++)
        v[i] = round16(space == SIG_XYZ ? in[i] * 32768 : in[i] * 65535);
}

/* ---- Conversions without profiles ---- */

/* sRGB's matrix for D50, and its tone curve: what a color of a space no
 * profile describes is taken as (the identity world's conversions). */
static const double srgb_m[9] = { 0.4360747, 0.3850649, 0.1430804, 0.2225045, 0.7168786,
                                  0.0606169, 0.0139322, 0.0971045, 0.7141733 };

static double srgb_lin(double x) { return x <= 0.04045 ? x / 12.92 : pow((x + 0.055) / 1.055, 2.4); }
static double srgb_enc(double y)
{
    y = clamp01(y);
    return y <= 0.0031308 ? y * 12.92 : 1.055 * pow(y, 1 / 2.4) - 0.055;
}

static void xyz_to_rgb(const double *xyz, double *rgb)
{
    static const double mi[9] = { 3.1338561, -1.6168667, -0.4906146, -0.9787684, 1.9161415,
                                  0.0334540, 0.0719453,  -0.2289914, 1.4052427 }; /* srgb_m's inverse */
    for (int r = 0; r < 3; r++)
        rgb[r] = srgb_enc(mi[3 * r] * xyz[0] + mi[3 * r + 1] * xyz[1] + mi[3 * r + 2] * xyz[2]);
}

static void rgb_to_xyz(const double *rgb, double *xyz)
{
    double l[3] = { srgb_lin(clamp01(rgb[0])), srgb_lin(clamp01(rgb[1])), srgb_lin(clamp01(rgb[2])) };
    for (int r = 0; r < 3; r++)
        xyz[r] = srgb_m[3 * r] * l[0] + srgb_m[3 * r + 1] * l[1] + srgb_m[3 * r + 2] * l[2];
}

static bool to_rgb(uint32_t sp, const double *in, double *rgb)
{
    double xyz[3];
    switch (sp) {
    case SIG_RGB: memcpy(rgb, in, 3 * sizeof *in); return true;
    case SIG_GRAY: rgb[0] = rgb[1] = rgb[2] = in[0]; return true;
    case SIG_CMYK:
        for (int i = 0; i < 3; i++)
            rgb[i] = (1 - clamp01(in[i])) * (1 - clamp01(in[3]));
        return true;
    case SIG_CMY:
        for (int i = 0; i < 3; i++)
            rgb[i] = 1 - in[i];
        return true;
    case SIG_HSV: cs_hsv_to_rgb(in, rgb); return true;
    case SIG_HLS: cs_hls_to_rgb(in, rgb); return true;
    case SIG_XYZ: xyz_to_rgb(in, rgb); return true;
    case SIG_LAB: cs_lab_to_xyz(in, cs_d50, xyz); xyz_to_rgb(xyz, rgb); return true;
    case SIG_LUV: cs_luv_to_xyz(in, cs_d50, xyz); xyz_to_rgb(xyz, rgb); return true;
    case SIG_YXY:
        xyz[1] = in[0];
        xyz[0] = in[2] > 0 ? in[1] * in[0] / in[2] : 0;
        xyz[2] = in[2] > 0 ? (1 - in[1] - in[2]) * in[0] / in[2] : 0;
        xyz_to_rgb(xyz, rgb);
        return true;
    }
    return false;
}

static bool from_rgb(uint32_t sp, const double *rgb, double *out)
{
    double xyz[3], k;
    switch (sp) {
    case SIG_RGB: memcpy(out, rgb, 3 * sizeof *out); return true;
    case SIG_GRAY: out[0] = 0.299 * rgb[0] + 0.587 * rgb[1] + 0.114 * rgb[2]; return true;
    case SIG_CMYK:
        k = 1 - fmax(rgb[0], fmax(rgb[1], rgb[2]));
        for (int i = 0; i < 3; i++)
            out[i] = k < 1 ? (1 - rgb[i] - k) / (1 - k) : 0;
        out[3] = k;
        return true;
    case SIG_CMY:
        for (int i = 0; i < 3; i++)
            out[i] = 1 - rgb[i];
        return true;
    case SIG_HSV: cs_rgb_to_hsv(rgb, out); return true;
    case SIG_HLS: cs_rgb_to_hls(rgb, out); return true;
    case SIG_XYZ: rgb_to_xyz(rgb, out); return true;
    case SIG_LAB: rgb_to_xyz(rgb, xyz); cs_xyz_to_lab(xyz, cs_d50, out); return true;
    case SIG_LUV: rgb_to_xyz(rgb, xyz); cs_xyz_to_luv(xyz, cs_d50, out); return true;
    case SIG_YXY: {
        rgb_to_xyz(rgb, xyz);
        double sum = xyz[0] + xyz[1] + xyz[2];
        out[0] = xyz[1];
        out[1] = sum > 0 ? xyz[0] / sum : 0;
        out[2] = sum > 0 ? xyz[1] / sum : 0;
        return true;
    }
    }
    return false;
}

void cs_naive_convert(uint32_t from, const double *in, uint32_t to, double *out)
{
    int nf = cs_space_channels(from), nt = cs_space_channels(to);
    if (nt < 1)
        nt = 3;
    double rgb[3];
    if (from != to && to_rgb(from, in, rgb) && from_rgb(to, rgb, out))
        return;
    for (int i = 0; i < nt; i++)
        out[i] = i < nf ? in[i] : 0;
}

/* ---- Transforms ---- */

enum { ST_MATRIX, ST_GRAY, ST_LUT, ST_MAB, ST_MPET, ST_PCS };
enum { CS_INTENT_ABSOLUTE = 3 }; /* cmAbsoluteColorimetric */

typedef struct {
    int kind;
    bool to_pcs;     /* device to PCS, or PCS to device */
    uint32_t space;  /* the device end's space */
    uint32_t pcs;    /* the PCS end's (for a link, the other device's) */
    double m[9], mi[9];
    curve trc[3];
    lut table;
    mab mtable;      /* ST_MAB's */
    mpet mptable;    /* ST_MPET's */
    bool absolute;   /* scale the PCS to/from the media white (absolute colorimetric) */
    double white[3]; /* its media white point */
    bool gamut;      /* the last stage: its 'gamt' table, when it has one */
    bool gamut_mab;  /* (an ICC 4 one) */
    lut gamt;
    mab mgamt;
} stage;

struct cs_xform {
    int n;
    stage st[CS_MAX_STEPS * 2];
    uint32_t in_space, out_space;
};

static bool is_pcs(uint32_t s) { return s == SIG_XYZ || s == SIG_LAB; }

static bool read_xyz(cs_blob b, uint32_t sig, double *xyz)
{
    cs_blob t;
    if (!cs_blob_tag(b, sig, &t) || t.n < 20 || cs_be32(t.p) != CS_SIG('X', 'Y', 'Z', ' '))
        return false;
    for (int i = 0; i < 3; i++)
        xyz[i] = s15f16(t.p + 8 + 4 * i);
    return true;
}

static bool invert3(const double *m, double *r)
{
    double det = m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) + m[2] * (m[3] * m[7] - m[4] * m[6]);
    if (fabs(det) < 1e-12)
        return false;
    r[0] = (m[4] * m[8] - m[5] * m[7]) / det;
    r[1] = (m[2] * m[7] - m[1] * m[8]) / det;
    r[2] = (m[1] * m[5] - m[2] * m[4]) / det;
    r[3] = (m[5] * m[6] - m[3] * m[8]) / det;
    r[4] = (m[0] * m[8] - m[2] * m[6]) / det;
    r[5] = (m[2] * m[3] - m[0] * m[5]) / det;
    r[6] = (m[3] * m[7] - m[4] * m[6]) / det;
    r[7] = (m[1] * m[6] - m[0] * m[7]) / det;
    r[8] = (m[0] * m[4] - m[1] * m[3]) / det;
    return true;
}

/* A profile's matrix and tone curves (rXYZ..bXYZ, rTRC..bTRC). */
static bool matrix_parse(cs_blob b, stage *s)
{
    static const uint32_t cols[3] = { CS_SIG('r', 'X', 'Y', 'Z'), CS_SIG('g', 'X', 'Y', 'Z'), CS_SIG('b', 'X', 'Y', 'Z') };
    static const uint32_t trcs[3] = { CS_SIG('r', 'T', 'R', 'C'), CS_SIG('g', 'T', 'R', 'C'), CS_SIG('b', 'T', 'R', 'C') };
    for (int i = 0; i < 3; i++) {
        double xyz[3];
        cs_blob t;
        if (!read_xyz(b, cols[i], xyz) || !cs_blob_tag(b, trcs[i], &t) || !curve_parse(t, &s->trc[i]))
            return false;
        s->m[i] = xyz[0], s->m[3 + i] = xyz[1], s->m[6 + i] = xyz[2];
    }
    return invert3(s->m, s->mi);
}

/* The A2B or B2A table for an intent, or the perceptual one (0). */
static bool table_for(cs_blob b, bool a2b, uint32_t intent, cs_blob *t)
{
    uint32_t base = a2b ? CS_SIG('A', '2', 'B', '0') : CS_SIG('B', '2', 'A', '0');
    if (intent <= 2 && cs_blob_tag(b, base + intent, t))
        return true;
    return cs_blob_tag(b, base, t);
}

/* The DToB (device to PCS) or BToD table for an intent, or the base one;
 * the intent-3 ones (D2B3/B2D3) are absolute colorimetric.  ICC 4's higher
 * precision tables, which take precedence over A2B/B2A. */
static bool mpet_table_for(cs_blob b, bool to_pcs, uint32_t intent, cs_blob *t, bool *is_abs)
{
    uint32_t base = to_pcs ? CS_SIG('D', '2', 'B', '0') : CS_SIG('B', '2', 'D', '0');
    *is_abs = false;
    if (intent <= 3 && cs_blob_tag(b, base + intent, t)) {
        *is_abs = intent == CS_INTENT_ABSOLUTE;
        return true;
    }
    return cs_blob_tag(b, base, t);
}

/* The media white point ('wtpt'), or D50 when there is none. */
static void stage_white(cs_blob b, stage *s)
{
    for (int i = 0; i < 3; i++)
        s->white[i] = cs_d50[i];
    read_xyz(b, CS_SIG('w', 't', 'p', 't'), s->white);
}

/* One stage: the profile used toward the PCS or from it. */
static bool stage_make(cs_blob b, bool to_pcs, uint32_t intent, stage *s)
{
    memset(s, 0, sizeof *s);
    if (!cs_blob_valid(b))
        return false;
    uint32_t space = cs_be32(b.p + 16), pcs = cs_be32(b.p + 20), cls = cs_be32(b.p + 12);
    s->to_pcs = to_pcs;
    s->space = space;
    s->pcs = pcs;
    /* Absolute colorimetric scales a device profile's colors to its media
     * white; the intent-3 mpet tables carry it instead.  Not for device
     * links or abstract profiles, which work in the PCS. */
    bool want_abs = intent == CS_INTENT_ABSOLUTE && cls != CS_SIG('l', 'i', 'n', 'k') &&
                    cls != CS_SIG('a', 'b', 's', 't');
    stage_white(b, s);
    if (cls == CS_SIG('l', 'i', 'n', 'k')) { /* device link: its own A2B0 only */
        cs_blob t;
        if (!to_pcs || !cs_blob_tag(b, CS_SIG('A', '2', 'B', '0'), &t))
            return false;
        if (lut_parse(t, space, pcs, &s->table))
            s->kind = ST_LUT;
        else if (mab_parse(t, space, pcs, &s->mtable))
            s->kind = ST_MAB;
        else
            return false;
        return true;
    }
    cs_blob t;
    bool mpet_abs;
    if ((cls == CS_SIG('a', 'b', 's', 't') ? false : mpet_table_for(b, to_pcs, intent, &t, &mpet_abs))) {
        uint32_t tin = to_pcs ? space : pcs, tout = to_pcs ? pcs : space;
        if (mpet_parse(t, tin, tout, &s->mptable)) {
            s->kind = ST_MPET;
            s->absolute = want_abs && !mpet_abs;
            if (!to_pcs && cs_blob_tag(b, CS_SIG('g', 'a', 'm', 't'), &t)) {
                if (lut_parse(t, pcs, CS_SIG('G', 'R', 'A', 'Y'), &s->gamt))
                    s->gamut = s->gamt.out == 1;
                else if (mab_parse(t, pcs, CS_SIG('G', 'R', 'A', 'Y'), &s->mgamt))
                    s->gamut = s->gamut_mab = s->mgamt.out == 1;
            }
            return true;
        }
    }
    if (table_for(b, to_pcs, intent, &t)) {
        uint32_t tin = to_pcs ? space : pcs, tout = to_pcs ? pcs : space;
        bool ok = false;
        if (lut_parse(t, tin, tout, &s->table))
            s->kind = ST_LUT, ok = true;
        else if (mab_parse(t, tin, tout, &s->mtable))
            s->kind = ST_MAB, ok = true;
        if (ok) {
            s->absolute = want_abs;
            if (!to_pcs && cs_blob_tag(b, CS_SIG('g', 'a', 'm', 't'), &t)) {
                if (lut_parse(t, pcs, CS_SIG('G', 'R', 'A', 'Y'), &s->gamt))
                    s->gamut = s->gamt.out == 1;
                else if (mab_parse(t, pcs, CS_SIG('G', 'R', 'A', 'Y'), &s->mgamt))
                    s->gamut = s->gamut_mab = s->mgamt.out == 1;
            }
            return true;
        }
        /* a table of a kind not read here: the matrix or the gray curve
         * if it has them, as ColorSync took them */
    }
    if (space == SIG_RGB && matrix_parse(b, s)) {
        s->kind = ST_MATRIX;
        s->pcs = SIG_XYZ;
        s->absolute = want_abs;
        if (!to_pcs)
            for (int i = 0; i < 3; i++)
                if (!curve_prepare_inverse(&s->trc[i]))
                    return false;
        return true;
    }
    if (space == SIG_GRAY && cs_blob_tag(b, CS_SIG('k', 'T', 'R', 'C'), &t) && curve_parse(t, &s->trc[0])) {
        s->kind = ST_GRAY;
        s->pcs = SIG_XYZ;
        s->absolute = want_abs;
        return to_pcs || curve_prepare_inverse(&s->trc[0]);
    }
    if (is_pcs(space)) { /* a profile of a connection space itself */
        s->kind = ST_PCS;
        s->pcs = space;
        return true;
    }
    return false;
}

static void stage_free(stage *s)
{
    for (int i = 0; i < 3; i++)
        curve_free(&s->trc[i]);
}

/* A connection-space value from one encoding to the other. */
static void pcs_convert(uint32_t from, const double *in, uint32_t to, double *out)
{
    if (from == to || !is_pcs(from) || !is_pcs(to)) {
        memcpy(out, in, 3 * sizeof *in);
        return;
    }
    if (from == SIG_LAB)
        cs_lab_to_xyz(in, cs_d50, out);
    else
        cs_xyz_to_lab(in, cs_d50, out);
}

cs_xform *cs_xform_new(const cs_step *steps, int nsteps)
{
    if (nsteps < 1 || nsteps > CS_MAX_STEPS)
        return NULL;
    cs_xform *x = bb_host_calloc(1, sizeof *x);
    if (!x)
        return NULL;
    bool ok = true;
    uint32_t cur = 0;
    for (int i = 0; i < nsteps && ok; i++) {
        const cs_step *p = &steps[i];
        bool dirs[2];
        int nd = 0;
        switch (p->kind) {
        case CS_STEP_TO_PCS: case CS_STEP_PCS_PCS: case CS_STEP_LINK: dirs[nd++] = true; break;
        case CS_STEP_FROM_PCS: dirs[nd++] = false; break;
        case CS_STEP_PROOF: dirs[nd++] = false, dirs[nd++] = true; break;
        default: ok = false;
        }
        for (int d = 0; d < nd && ok; d++) {
            stage *s = &x->st[x->n];
            if (!stage_make(p->blob, dirs[d], p->intent, s)) {
                stage_free(s);
                ok = false;
                break;
            }
            x->n++;
            uint32_t in = s->to_pcs ? s->space : s->pcs, out = s->to_pcs ? s->pcs : s->space;
            if (x->n == 1)
                x->in_space = in;
            else if (in != cur && !(is_pcs(in) && is_pcs(cur)))
                ok = false; /* the chain's spaces don't meet */
            cur = out;
        }
    }
    x->out_space = cur;
    if (!ok || !x->n) {
        cs_xform_free(x);
        return NULL;
    }
    return x;
}

void cs_xform_free(cs_xform *x)
{
    if (!x)
        return;
    for (int i = 0; i < x->n; i++)
        stage_free(&x->st[i]);
    bb_host_free(x);
}

uint32_t cs_xform_in_space(const cs_xform *x) { return x->in_space; }
uint32_t cs_xform_out_space(const cs_xform *x) { return x->out_space; }

bool cs_xform_checks_gamut(const cs_xform *x)
{
    const stage *s = &x->st[x->n - 1];
    return !s->to_pcs && (s->kind == ST_MATRIX || s->kind == ST_GRAY || s->gamut);
}

/* The PCS value scaled to (or back from) absolute colorimetric, in XYZ:
 * by the ratio of the media white point to the PCS white (D50), so each
 * end's white keeps its measured color rather than mapping to the PCS's. */
static void absolute_scale(double *pcs, uint32_t space, const double *white, bool to_abs)
{
    double xyz[3];
    if (space == SIG_LAB)
        cs_lab_to_xyz(pcs, cs_d50, xyz);
    else
        memcpy(xyz, pcs, sizeof xyz);
    for (int i = 0; i < 3; i++) {
        double f = cs_d50[i] != 0 ? white[i] / cs_d50[i] : 1;
        if (f != 0)
            xyz[i] *= to_abs ? f : 1 / f;
    }
    if (space == SIG_LAB)
        cs_xyz_to_lab(xyz, cs_d50, pcs);
    else
        memcpy(pcs, xyz, sizeof xyz);
}

bool cs_xform_run(const cs_xform *x, const double *in, double *out)
{
    double v[CS_MAX_CHANNELS], w[CS_MAX_CHANNELS];
    uint32_t cur = x->in_space;
    int nch = cs_space_channels(cur);
    if (nch < 1)
        nch = 3;
    memcpy(v, in, (size_t)nch * sizeof *v);
    bool outside = false;
    const double eps = 1.0 / 512;
    for (int i = 0; i < x->n; i++) {
        const stage *s = &x->st[i];
        uint32_t want = s->to_pcs ? s->space : s->pcs;
        if (want != cur && is_pcs(want) && is_pcs(cur)) {
            pcs_convert(cur, v, want, w);
            memcpy(v, w, 3 * sizeof *v);
        }
        if (!s->to_pcs && s->absolute) /* the incoming PCS is absolute */
            absolute_scale(v, s->pcs, s->white, false);
        switch (s->kind) {
        case ST_MATRIX:
            if (s->to_pcs) {
                double l[3];
                for (int c = 0; c < 3; c++)
                    l[c] = curve_eval(&s->trc[c], v[c]);
                for (int r = 0; r < 3; r++)
                    w[r] = s->m[3 * r] * l[0] + s->m[3 * r + 1] * l[1] + s->m[3 * r + 2] * l[2];
            } else {
                for (int r = 0; r < 3; r++) {
                    double l = s->mi[3 * r] * v[0] + s->mi[3 * r + 1] * v[1] + s->mi[3 * r + 2] * v[2];
                    if (l < -eps || l > 1 + eps)
                        outside = true;
                    w[r] = curve_inverse(&s->trc[r], l);
                }
            }
            break;
        case ST_GRAY:
            if (s->to_pcs) {
                double y = curve_eval(&s->trc[0], v[0]);
                for (int c = 0; c < 3; c++)
                    w[c] = y * cs_d50[c];
            } else {
                if (v[1] < -eps || v[1] > 1 + eps)
                    outside = true;
                w[0] = curve_inverse(&s->trc[0], v[1]);
            }
            break;
        case ST_LUT:
        case ST_MAB:
        case ST_MPET:
            if (s->gamut) {
                double g;
                if (s->gamut_mab)
                    mab_eval(&s->mgamt, v, &g);
                else
                    lut_eval(&s->gamt, v, &g);
                if (g > 0.5)
                    outside = true;
            }
            if (s->kind == ST_MAB)
                mab_eval(&s->mtable, v, w);
            else if (s->kind == ST_MPET)
                mpet_eval(&s->mptable, v, w);
            else
                lut_eval(&s->table, v, w);
            break;
        default: /* a connection space's own profile */
            memcpy(w, v, 3 * sizeof *w);
            break;
        }
        if (s->to_pcs && s->absolute) /* hand the next stage an absolute PCS */
            absolute_scale(w, s->pcs, s->white, true);
        cur = s->to_pcs ? s->pcs : s->space;
        int n = cs_space_channels(cur);
        memcpy(v, w, (size_t)(n > 0 ? n : 3) * sizeof *v);
    }
    int n = cs_space_channels(x->out_space);
    memcpy(out, v, (size_t)(n > 0 ? n : 3) * sizeof *v);
    return outside;
}

/* ---- Profiles Blue Box makes ---- */

typedef struct {
    uint8_t *p;
    uint32_t n, cap;
    bool failed;
} buf;

static void put(buf *b, const void *data, uint32_t n)
{
    if (b->failed)
        return;
    if (b->n + n > b->cap) {
        uint32_t cap = (b->n + n) * 2 + 256;
        uint8_t *p = bb_host_realloc(b->p, cap);
        if (!p) {
            b->failed = true;
            return;
        }
        b->p = p, b->cap = cap;
    }
    if (data)
        memcpy(b->p + b->n, data, n);
    else
        memset(b->p + b->n, 0, n);
    b->n += n;
}

static void put32(buf *b, uint32_t v)
{
    uint8_t x[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    put(b, x, 4);
}

static void put16(buf *b, uint16_t v)
{
    uint8_t x[2] = { (uint8_t)(v >> 8), (uint8_t)v };
    put(b, x, 2);
}

static void set32(buf *b, uint32_t at, uint32_t v)
{
    if (b->failed || at + 4 > b->n)
        return;
    b->p[at] = (uint8_t)(v >> 24), b->p[at + 1] = (uint8_t)(v >> 16), b->p[at + 2] = (uint8_t)(v >> 8), b->p[at + 3] = (uint8_t)v;
}

static uint32_t fixed(double v) { return (uint32_t)(int32_t)lround(v * 65536); }

typedef struct {
    uint32_t sig;
    int data; /* index of the tag data, shared between tags */
} tag_entry;

typedef struct {
    buf b[10];
} tag_data;

static void text_desc(buf *b, const char *s)
{
    uint32_t len = (uint32_t)strlen(s) + 1;
    put32(b, CS_SIG('d', 'e', 's', 'c'));
    put32(b, 0);
    put32(b, len);
    put(b, s, len);
    put32(b, 0); /* Unicode: language, count */
    put32(b, 0);
    put16(b, 0); /* Macintosh script: code, count, 67 bytes */
    put(b, NULL, 1 + 67);
}

static void text(buf *b, const char *s)
{
    put32(b, CS_SIG('t', 'e', 'x', 't'));
    put32(b, 0);
    put(b, s, (uint32_t)strlen(s) + 1);
}

static void xyz(buf *b, double x, double y, double z)
{
    put32(b, CS_SIG('X', 'Y', 'Z', ' '));
    put32(b, 0);
    put32(b, fixed(x));
    put32(b, fixed(y));
    put32(b, fixed(z));
}

/* A profile of the tags given (several may share one datum), its header
 * as ColorSync 2.1 wrote one. */
static uint8_t *assemble(uint32_t cls, uint32_t space, uint32_t pcs, const tag_entry *tags, int ntags, tag_data *d,
                         int ndata, uint32_t *size)
{
    buf out = { 0 };
    put32(&out, 0);                         /* size, below */
    put32(&out, 0);                         /* preferred CMM: none */
    put32(&out, 0x02100000);                /* version 2.1 */
    put32(&out, cls);
    put32(&out, space);
    put32(&out, pcs);
    static const uint16_t date[6] = { 1999, 5, 10, 0, 0, 0 };
    for (int i = 0; i < 6; i++)
        put16(&out, date[i]);
    put32(&out, CS_SIG('a', 'c', 's', 'p'));
    put32(&out, CS_SIG('A', 'P', 'P', 'L'));
    put(&out, NULL, 4 + 4 + 4 + 8);         /* flags, manufacturer, model, attributes */
    put32(&out, 0);                         /* perceptual */
    put32(&out, fixed(cs_d50[0]));
    put32(&out, fixed(cs_d50[1]));
    put32(&out, fixed(cs_d50[2]));
    put32(&out, 0);                         /* creator */
    put(&out, NULL, 44);
    put32(&out, (uint32_t)ntags);
    uint32_t table = out.n;
    put(&out, NULL, 12 * (uint32_t)ntags);
    uint32_t offs[10];
    for (int i = 0; i < ndata; i++) {
        while (out.n & 3)
            put(&out, NULL, 1);
        offs[i] = out.n;
        put(&out, d->b[i].p, d->b[i].n);
    }
    for (int i = 0; i < ntags; i++) {
        set32(&out, table + 12 * (uint32_t)i, tags[i].sig);
        set32(&out, table + 12 * (uint32_t)i + 4, offs[tags[i].data]);
        set32(&out, table + 12 * (uint32_t)i + 8, d->b[tags[i].data].n);
    }
    set32(&out, 0, out.n);
    for (int i = 0; i < ndata; i++)
        bb_host_free(d->b[i].p);
    if (out.failed) {
        bb_host_free(out.p);
        return NULL;
    }
    *size = out.n;
    return out.p;
}

static const char copyright[] = "Made by Blue Box; no copyright, use freely";

/* sRGB (IEC 61966-2.1): its primaries adapted to D50 (Bradford), its own
 * white, and its tone curve, sampled. */
uint8_t *cs_make_srgb(uint32_t *size)
{
    tag_data d = { 0 };
    text_desc(&d.b[0], "sRGB Profile");
    text(&d.b[1], copyright);
    xyz(&d.b[2], 0.9504559, 1.0, 1.0890578);
    xyz(&d.b[3], 0.4360747, 0.2225045, 0.0139322);
    xyz(&d.b[4], 0.3850649, 0.7168786, 0.0971045);
    xyz(&d.b[5], 0.1430804, 0.0606169, 0.7141733);
    buf *c = &d.b[6];
    put32(c, CS_SIG('c', 'u', 'r', 'v'));
    put32(c, 0);
    put32(c, 1024);
    for (int i = 0; i < 1024; i++) {
        double x = i / 1023.0;
        double y = x <= 0.04045 ? x / 12.92 : pow((x + 0.055) / 1.055, 2.4);
        put16(c, (uint16_t)lround(y * 65535));
    }
    static const tag_entry tags[] = {
        { CS_SIG('d', 'e', 's', 'c'), 0 }, { CS_SIG('c', 'p', 'r', 't'), 1 }, { CS_SIG('w', 't', 'p', 't'), 2 },
        { CS_SIG('r', 'X', 'Y', 'Z'), 3 }, { CS_SIG('g', 'X', 'Y', 'Z'), 4 }, { CS_SIG('b', 'X', 'Y', 'Z'), 5 },
        { CS_SIG('r', 'T', 'R', 'C'), 6 }, { CS_SIG('g', 'T', 'R', 'C'), 6 }, { CS_SIG('b', 'T', 'R', 'C'), 6 },
    };
    return assemble(CS_SIG('m', 'n', 't', 'r'), SIG_RGB, SIG_XYZ, tags, 9, &d, 7, size);
}

/* Gray of gamma 2.2, D50 white. */
uint8_t *cs_make_gray(uint32_t *size)
{
    tag_data d = { 0 };
    text_desc(&d.b[0], "Generic Gray Profile");
    text(&d.b[1], copyright);
    xyz(&d.b[2], cs_d50[0], cs_d50[1], cs_d50[2]);
    put32(&d.b[3], CS_SIG('c', 'u', 'r', 'v'));
    put32(&d.b[3], 0);
    put32(&d.b[3], 1);
    put16(&d.b[3], 0x0233); /* 2.2, 8.8 fixed point */
    static const tag_entry tags[] = {
        { CS_SIG('d', 'e', 's', 'c'), 0 },
        { CS_SIG('c', 'p', 'r', 't'), 1 },
        { CS_SIG('w', 't', 'p', 't'), 2 },
        { CS_SIG('k', 'T', 'R', 'C'), 3 },
    };
    return assemble(CS_SIG('m', 'n', 't', 'r'), SIG_GRAY, SIG_XYZ, tags, 4, &d, 4, size);
}

/* A device link of a world: its transform sampled on a lut16's grid
 * (17 points a channel, 9 for four), or the conversion without profiles
 * when the world has none. */
uint8_t *cs_make_link(const cs_xform *x, uint32_t in_space, uint32_t out_space, uint32_t *size)
{
    int in = cs_space_channels(in_space), out = cs_space_channels(out_space);
    if (in < 1 || in > 4 || out < 1 || out > CS_MAX_CHANNELS)
        return NULL;
    int g = in <= 3 ? 17 : 9;
    tag_data d = { 0 };
    text_desc(&d.b[0], "Linked Profile");
    text(&d.b[1], copyright);
    buf *t = &d.b[2];
    put32(t, CS_SIG('m', 'f', 't', '2'));
    put32(t, 0);
    uint8_t dims[4] = { (uint8_t)in, (uint8_t)out, (uint8_t)g, 0 };
    put(t, dims, 4);
    for (int i = 0; i < 9; i++)
        put32(t, i % 4 == 0 ? 0x10000 : 0);
    put16(t, 2);
    put16(t, 2);
    for (int i = 0; i < in; i++)
        put16(t, 0), put16(t, 0xFFFF);
    uint32_t points = 1;
    for (int i = 0; i < in; i++)
        points *= (uint32_t)g;
    for (uint32_t p = 0; p < points; p++) {
        double n[4], v[CS_MAX_CHANNELS], o[CS_MAX_CHANNELS], e[CS_MAX_CHANNELS];
        uint32_t rest = p;
        for (int k = in - 1; k >= 0; k--) {
            n[k] = (double)(rest % (uint32_t)g) / (g - 1);
            rest /= (uint32_t)g;
        }
        lut_decode(in_space, true, n, v, in);
        if (x)
            cs_xform_run(x, v, o);
        else
            cs_naive_convert(in_space, v, out_space, o);
        lut_encode(out_space, true, o, e, out);
        for (int c = 0; c < out; c++)
            put16(t, (uint16_t)lround(clamp01(e[c]) * 65535));
    }
    for (int i = 0; i < out; i++)
        put16(t, 0), put16(t, 0xFFFF);
    static const tag_entry tags[] = {
        { CS_SIG('d', 'e', 's', 'c'), 0 },
        { CS_SIG('c', 'p', 'r', 't'), 1 },
        { CS_SIG('A', '2', 'B', '0'), 2 },
    };
    return assemble(CS_SIG('l', 'i', 'n', 'k'), in_space, out_space, tags, 3, &d, 3, size);
}

/* ---- ColorSync 1.0's profiles ----
 *
 * A CMProfile (CMICCProfile.h): the CMHeader (its size, CMM, version
 * $0100, data space, device class, manufacturer, model, attributes, the
 * name's and custom data's offsets, flags, the matching option, the white
 * and black as CMXYZColors, 1.15 fixed point), the chromaticities of
 * red, green, blue, cyan, magenta and yellow, then the responses: nine
 * counts (gray, red, green, blue, cyan, magenta, yellow, under-colour
 * removal, black generation) and each curve's values, device to linear
 * over 0..65535; then the name (a CMIString) and the custom data.  As
 * Apple's 1.0 display profiles have it, the white is the display's own
 * and the primaries are those under it, summing to it, where an ICC
 * profile's are adapted to D50. */

/* Bradford's cone response, and colours adapted from one white to another
 * through it. */
static const double bradford[9] = { 0.8951, 0.2664, -0.1614, -0.7502, 1.7135, 0.0367, 0.0389, -0.0685, 1.0296 };

static void mat_mul(const double *a, const double *b, double *r)
{
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            r[3 * i + j] = a[3 * i] * b[j] + a[3 * i + 1] * b[3 + j] + a[3 * i + 2] * b[6 + j];
}

static void adapt_matrix(const double *from, const double *to, double *m)
{
    double bi[9], cf[3], ct[3], d[9] = { 0 }, t[9];
    invert3(bradford, bi);
    for (int i = 0; i < 3; i++) {
        cf[i] = bradford[3 * i] * from[0] + bradford[3 * i + 1] * from[1] + bradford[3 * i + 2] * from[2];
        ct[i] = bradford[3 * i] * to[0] + bradford[3 * i + 1] * to[1] + bradford[3 * i + 2] * to[2];
        d[4 * i] = cf[i] != 0 ? ct[i] / cf[i] : 1;
    }
    mat_mul(d, bradford, t);
    mat_mul(bi, t, m);
}

static uint16_t cs1_xyz(double v) { return (uint16_t)(v <= 0 ? 0 : v >= 65535.0 / 32768 ? 65535 : lround(v * 32768)); }

uint8_t *cs_make_cs1(cs_blob b, const uint8_t *name, int16_t script, uint32_t *size)
{
    if (!cs_blob_valid(b))
        return NULL;
    uint32_t cls = cs_be32(b.p + 12), space = cs_be32(b.p + 16);
    stage s;
    if (!stage_make(b, true, 0, &s))
        return NULL;
    if (s.kind != ST_MATRIX && s.kind != ST_GRAY) { /* 1.0's had no tables */
        stage_free(&s);
        return NULL;
    }
    double white[3] = { cs_d50[0], cs_d50[1], cs_d50[2] }, black[3] = { 0, 0, 0 };
    read_xyz(b, CS_SIG('w', 't', 'p', 't'), white);
    read_xyz(b, CS_SIG('b', 'k', 'p', 't'), black);
    enum { N = 256 };
    buf out = { 0 };
    put32(&out, 0); /* size, below */
    uint32_t cmm = cs_be32(b.p + 4);
    put32(&out, cmm ? cmm : CS_SIG('a', 'p', 'p', 'l'));
    put32(&out, 0x0100);
    put32(&out, space);
    put32(&out, cls == CS_SIG('s', 'c', 'n', 'r') || cls == CS_SIG('p', 'r', 't', 'r') ? cls : CS_SIG('m', 'n', 't', 'r'));
    put32(&out, cs_be32(b.p + 48));
    put32(&out, cs_be32(b.p + 52));
    put32(&out, cs_be32(b.p + 56));
    put32(&out, cs_be32(b.p + 60));
    put32(&out, 0); /* the name's offset, below */
    put32(&out, 0); /* the custom data's */
    put32(&out, 0); /* flags */
    uint32_t intent = cs_be32(b.p + 64);
    put32(&out, intent == 2 ? 2 : intent == 0 ? 0 : 1); /* perceptual, colorimetric, saturation */
    for (int i = 0; i < 3; i++)
        put16(&out, cs1_xyz(white[i]));
    for (int i = 0; i < 3; i++)
        put16(&out, cs1_xyz(black[i]));
    /* the primaries under the profile's own white */
    double adapt[9];
    adapt_matrix(cs_d50, white, adapt);
    for (int c = 0; c < 6; c++) {
        double xyz[3] = { 0, 0, 0 };
        if (s.kind == ST_MATRIX && c < 3)
            for (int i = 0; i < 3; i++)
                xyz[i] = adapt[3 * i] * s.m[c] + adapt[3 * i + 1] * s.m[3 + c] + adapt[3 * i + 2] * s.m[6 + c];
        for (int i = 0; i < 3; i++)
            put16(&out, cs1_xyz(xyz[i]));
    }
    for (int r = 0; r < 9; r++)
        put16(&out, (uint16_t)((s.kind == ST_GRAY ? r == 0 : r >= 1 && r <= 3) ? N : 0));
    for (int c = 0; c < (s.kind == ST_GRAY ? 1 : 3); c++)
        for (int i = 0; i < N; i++)
            put16(&out, (uint16_t)lround(clamp01(curve_eval(&s.trc[c], (double)i / (N - 1))) * 65535));
    stage_free(&s);
    uint32_t name_at = out.n;
    put16(&out, (uint16_t)script);
    uint8_t str[64] = { 0 };
    memcpy(str, name, name[0] > 63 ? 64 : (size_t)name[0] + 1);
    if (str[0] > 63)
        str[0] = 63;
    put(&out, str, 64);
    set32(&out, 0, out.n);
    set32(&out, 36, name_at);
    set32(&out, 40, out.n); /* no custom data */
    if (out.failed) {
        bb_host_free(out.p);
        return NULL;
    }
    *size = out.n;
    return out.p;
}

bool cs_is_cs1(const uint8_t *p, uint32_t n)
{
    return n >= 118 && cs_be32(p) <= n && cs_be32(p + 8) == 0x0100;
}

/* A 1.0 profile as an ICC one (to match with): its primaries adapted to
 * D50, its responses as tone curves, its name as the description. */
uint8_t *cs_icc_of_cs1(const uint8_t *p, uint32_t n, uint32_t *size)
{
    if (!cs_is_cs1(p, n))
        return NULL;
    uint32_t space = cs_be32(p + 12), cls = cs_be32(p + 16);
    double white[3], black[3], prim[3][3];
    for (int i = 0; i < 3; i++) {
        white[i] = cs_be16(p + 52 + 2 * i) / 32768.0;
        black[i] = cs_be16(p + 58 + 2 * i) / 32768.0;
        for (int c = 0; c < 3; c++)
            prim[c][i] = cs_be16(p + 64 + 6 * c + 2 * i) / 32768.0;
    }
    if (white[1] <= 0)
        memcpy(white, cs_d50, sizeof white);
    uint32_t counts[9], at = 118;
    const uint8_t *curves[9];
    for (int r = 0; r < 9; r++) {
        counts[r] = cs_be16(p + 100 + 2 * r);
        curves[r] = p + at;
        at += 2 * counts[r];
    }
    if (at > n)
        return NULL;
    bool gray = space == SIG_GRAY;
    if (!gray && (space != SIG_RGB || counts[1] < 2 || counts[2] < 2 || counts[3] < 2))
        return NULL;
    if (gray && counts[0] < 2)
        return NULL;
    char name[64] = "ColorSync 1.0 Profile";
    uint32_t name_at = cs_be32(p + 36);
    if (name_at && name_at + 3 <= n && p[name_at + 2] && name_at + 3 + p[name_at + 2] <= n) {
        uint32_t len = p[name_at + 2] < 63 ? p[name_at + 2] : 63;
        memcpy(name, p + name_at + 3, len);
        name[len] = 0;
    }
    tag_data d = { 0 };
    text_desc(&d.b[0], name);
    text(&d.b[1], copyright);
    xyz(&d.b[2], white[0], white[1], white[2]);
    xyz(&d.b[3], black[0], black[1], black[2]);
    double adapt[9];
    adapt_matrix(white, cs_d50, adapt);
    for (int c = 0; c < (gray ? 1 : 3); c++) {
        buf *t = &d.b[4 + c];
        int r = gray ? 0 : c + 1;
        put32(t, CS_SIG('c', 'u', 'r', 'v'));
        put32(t, 0);
        put32(t, counts[r]);
        put(t, curves[r], 2 * counts[r]);
        if (!gray) {
            double v[3];
            for (int i = 0; i < 3; i++)
                v[i] = adapt[3 * i] * prim[c][0] + adapt[3 * i + 1] * prim[c][1] + adapt[3 * i + 2] * prim[c][2];
            xyz(&d.b[7 + c], v[0], v[1], v[2]);
        }
    }
    uint32_t dev = cls == CS_SIG('s', 'c', 'n', 'r') || cls == CS_SIG('p', 'r', 't', 'r') ? cls : CS_SIG('m', 'n', 't', 'r');
    if (gray) {
        static const tag_entry tags[] = {
            { CS_SIG('d', 'e', 's', 'c'), 0 }, { CS_SIG('c', 'p', 'r', 't'), 1 }, { CS_SIG('w', 't', 'p', 't'), 2 },
            { CS_SIG('b', 'k', 'p', 't'), 3 }, { CS_SIG('k', 'T', 'R', 'C'), 4 },
        };
        return assemble(dev, SIG_GRAY, SIG_XYZ, tags, 5, &d, 5, size);
    }
    static const tag_entry tags[] = {
        { CS_SIG('d', 'e', 's', 'c'), 0 }, { CS_SIG('c', 'p', 'r', 't'), 1 }, { CS_SIG('w', 't', 'p', 't'), 2 },
        { CS_SIG('b', 'k', 'p', 't'), 3 }, { CS_SIG('r', 'T', 'R', 'C'), 4 }, { CS_SIG('g', 'T', 'R', 'C'), 5 },
        { CS_SIG('b', 'T', 'R', 'C'), 6 }, { CS_SIG('r', 'X', 'Y', 'Z'), 7 }, { CS_SIG('g', 'X', 'Y', 'Z'), 8 },
        { CS_SIG('b', 'X', 'Y', 'Z'), 9 },
    };
    return assemble(dev, SIG_RGB, SIG_XYZ, tags, 10, &d, 10, size);
}

/* The named colors of an 'ncl2' tag: their number and device channels,
 * and one's root name and PCS value. */
bool cs_named_info(cs_blob t, uint32_t *count, uint32_t *channels)
{
    if (t.n < 84 || cs_be32(t.p) != CS_SIG('n', 'c', 'l', '2'))
        return false;
    *count = cs_be32(t.p + 12);
    *channels = cs_be32(t.p + 16);
    if (*channels > CS_MAX_CHANNELS)
        return false;
    uint64_t each = 32 + 6 + 2 * (uint64_t)*channels;
    if (84 + each * *count > t.n)
        *count = (uint32_t)((t.n - 84) / each);
    return true;
}

const uint8_t *cs_named_entry(cs_blob t, uint32_t index)
{
    uint32_t count, channels;
    if (!cs_named_info(t, &count, &channels) || index >= count)
        return NULL;
    return t.p + 84 + (32 + 6 + 2 * channels) * index;
}

/* ---- PostScript ---- */

typedef struct {
    char *p;
    size_t n, cap;
    bool failed;
} text_buf;

static void tprintf(text_buf *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static void tprintf(text_buf *t, const char *fmt, ...)
{
    if (t->failed)
        return;
    va_list ap;
    va_start(ap, fmt);
    char line[512];
    int len = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (len < 0)
        return;
    if ((size_t)len >= sizeof line)
        len = sizeof line - 1;
    if (t->n + (size_t)len + 1 > t->cap) {
        size_t cap = (t->n + (size_t)len + 1) * 2;
        char *p = bb_host_realloc(t->p, cap);
        if (!p) {
            bb_host_free(t->p);
            t->p = NULL;
            t->failed = true;
            return;
        }
        t->p = p, t->cap = cap;
    }
    memcpy(t->p + t->n, line, (size_t)len + 1);
    t->n += (size_t)len;
}

/* The gamma a tone curve is nearest at its middle, for PostScript's exp. */
static double curve_gamma(const curve *c)
{
    if (c->kind == CURVE_GAMMA)
        return c->g;
    if (c->kind == CURVE_IDENTITY)
        return 1;
    double y = curve_eval(c, 0.5);
    return y > 0 && y < 1 ? log(y) / log(0.5) : 1;
}

char *cs_ps_color_space(cs_blob b)
{
    stage s;
    if (!stage_make(b, true, 0, &s))
        return NULL;
    text_buf t = { 0 };
    if (s.kind == ST_MATRIX) {
        tprintf(&t, "[/CIEBasedABC <<\n/DecodeABC [{%.4f exp} bind {%.4f exp} bind {%.4f exp} bind]\n",
                curve_gamma(&s.trc[0]), curve_gamma(&s.trc[1]), curve_gamma(&s.trc[2]));
        tprintf(&t, "/MatrixABC [%.6f %.6f %.6f %.6f %.6f %.6f %.6f %.6f %.6f]\n", s.m[0], s.m[3], s.m[6], s.m[1], s.m[4],
                s.m[7], s.m[2], s.m[5], s.m[8]);
    } else if (s.kind == ST_GRAY) {
        tprintf(&t, "[/CIEBasedA <<\n/DecodeA {%.4f exp} bind\n/MatrixA [%.4f %.4f %.4f]\n", curve_gamma(&s.trc[0]),
                cs_d50[0], cs_d50[1], cs_d50[2]);
    } else if (s.kind == ST_PCS && s.space == SIG_LAB) {
        tprintf(&t, "[/CIEBasedABC <<\n/RangeABC [0 100 -128 127 -128 127]\n"
                    "/DecodeABC [{16 add 116 div} bind {500 div} bind {200 div} bind]\n"
                    "/MatrixABC [1 1 1 1 0 0 0 0 -1]\n");
        static const char *const f = "dup 6 29 div ge {dup dup mul mul} {4 29 div sub 108 841 div mul} ifelse";
        tprintf(&t, "/DecodeLMN [{%s %.4f mul} bind {%s} bind {%s %.4f mul} bind]\n", f, cs_d50[0], f, f, cs_d50[2]);
    } else if (s.kind == ST_PCS) {
        tprintf(&t, "[/CIEBasedABC <<\n/RangeABC [0 2 0 2 0 2]\n");
    } else {
        stage_free(&s);
        return NULL;
    }
    tprintf(&t, "/WhitePoint [%.4f %.4f %.4f]\n>>]\n", cs_d50[0], cs_d50[1], cs_d50[2]);
    stage_free(&s);
    return t.p;
}

/* A color rendering dictionary for an RGB or gray destination (its
 * matrix and curves inverted), the source being the PCS. */
char *cs_ps_rendering(cs_blob src, cs_blob dst)
{
    (void)src;
    stage s;
    if (!stage_make(dst, true, 0, &s))
        return NULL;
    text_buf t = { 0 };
    tprintf(&t, "<<\n/ColorRenderingType 1\n/WhitePoint [%.4f %.4f %.4f]\n", cs_d50[0], cs_d50[1], cs_d50[2]);
    if (s.kind == ST_MATRIX) {
        tprintf(&t, "/MatrixABC [%.6f %.6f %.6f %.6f %.6f %.6f %.6f %.6f %.6f]\n", s.mi[0], s.mi[3], s.mi[6], s.mi[1],
                s.mi[4], s.mi[7], s.mi[2], s.mi[5], s.mi[8]);
        tprintf(&t, "/EncodeABC [{0 max 1 min %.4f exp} bind {0 max 1 min %.4f exp} bind {0 max 1 min %.4f exp} bind]\n",
                1 / curve_gamma(&s.trc[0]), 1 / curve_gamma(&s.trc[1]), 1 / curve_gamma(&s.trc[2]));
        tprintf(&t, "/RangeABC [0 1 0 1 0 1]\n");
    } else if (s.kind == ST_GRAY) {
        double g = 1 / curve_gamma(&s.trc[0]);
        tprintf(&t, "/MatrixABC [0 1 0 0 1 0 0 1 0]\n");
        tprintf(&t, "/EncodeABC [{0 max 1 min %.4f exp} bind {0 max 1 min %.4f exp} bind {0 max 1 min %.4f exp} bind]\n",
                g, g, g);
        tprintf(&t, "/RangeABC [0 1 0 1 0 1]\n");
    } else {
        stage_free(&s);
        bb_host_free(t.p);
        return NULL;
    }
    tprintf(&t, ">>\n");
    stage_free(&s);
    return t.p;
}

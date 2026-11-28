/*
 * Mac OS 9's vecLib (vecLib 1.0 to 2.x, Universal Interfaces 3.4.1's
 * 251 exports): vDSP's FFTs, convolutions and vector arithmetic, vBLAS's
 * CBLAS and fixed-size matrix products, vectorOps' BLAS on arrays of
 * vectors, and vfp's maths on vector floats (here), with vBasicOps and
 * vBigNum (veclib_int.c).
 *
 * The batches (an FFT, a convolution, a matrix product) are gathered out
 * of guest memory into host floats, done by the host's Accelerate on
 * macOS or by Blue Box's own C elsewhere (veclib_host), and put back.
 * The C is the reference the tests hold Accelerate to: every routine is
 * written out from its definition here, and Accelerate only does the
 * same sums faster.  vfp's four lanes at a time are the C library's.
 *
 * The PowerPC calls: integers and pointers in r3 on, floats in f1 on
 * (each taking a GPR slot too), vectors in v2 on (no GPR slot), results
 * in r3, f1 or v2.  A stride counts floats, and may be negative (vDSP's
 * convolution runs its filter backwards that way); a BLAS increment is
 * BLAS's, a negative one starting from the far end.
 *
 * Layouts: a DSPSplitComplex is two pointers (real parts, imaginary
 * parts).  A real FFT's input is the signal split even/odd into those
 * two arrays (ctoz); its output is packed: element 0 holds the DC and
 * Nyquist terms (both real), the rest the spectrum's first half, all
 * twice the mathematical values.  A 2D real FFT does each row so, then
 * the columns: the complex ones as complex FFTs, the two real columns
 * (the rows' DC and Nyquist terms) as real FFTs packed down the column
 * the same way.  Inverses are unscaled (a round trip multiplies by n,
 * or 2n for a real one).  vectorOps' matrices are row-major arrays of
 * floats, m by n; a "T" form takes the transpose.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "log.h"
#include "machine.h"
#include "ppc_bridge.h"
#include "tb_internal.h"
#include "veclib.h"
#include "veclib_accel.h"

extern const ppc_export veclib_int_exports[];
extern const unsigned veclib_int_export_count;

#ifdef __APPLE__
BB_HOST bool veclib_host = true;
#else
BB_HOST bool veclib_host = false;
#endif

/* The program's BLAS parameter error handler (SetBLASParamErrorProc), or
 * 0 for the default: say so and stop the program. */
static gaddr blas_error_proc;

/* ---- Arguments ---- */

static uint32_t arg(const ppc_cpu *c, unsigned n) { return n < 8 ? c->gpr[3 + n] : rd32(c->gpr[1] + 24 + 4 * n); }
static int32_t iarg(const ppc_cpu *c, unsigned n) { return (int32_t)arg(c, n); }
static float farg(const ppc_cpu *c, int n) { return (float)ppc_fpr(c, 1 + n); }
static void ret(ppc_cpu *c, uint32_t v)
{
    c->gpr[3] = v;
    c->pc = c->lr;
}
static void ret_f(ppc_cpu *c, float v)
{
    ppc_set_fpr(c, 1, (double)v);
    c->pc = c->lr;
}
static void done(ppc_cpu *c) { c->pc = c->lr; }

static float rdf(gaddr a)
{
    uint32_t w = rd32(a);
    float f;
    memcpy(&f, &w, 4);
    return f;
}

static void wrf(gaddr a, float f)
{
    uint32_t w;
    memcpy(&w, &f, 4);
    wr32(a, w);
}

/* n floats from p, a stride apart, into a host array, and back. */
static float *gather(gaddr p, int32_t stride, uint32_t n)
{
    float *h = bb_host_malloc(((size_t)n + 4) * sizeof *h);
    if (!h)
        return NULL;
    for (uint32_t i = 0; i < n; i++)
        h[i] = rdf(p + (gaddr)((int64_t)i * stride * 4));
    return h;
}

static void scatter(gaddr p, int32_t stride, uint32_t n, const float *h)
{
    for (uint32_t i = 0; i < n; i++)
        wrf(p + (gaddr)((int64_t)i * stride * 4), h[i]);
}

/* A split complex array's two halves. */
typedef struct {
    float *re, *im;
} split;

static split gather_z(gaddr z, int32_t stride, uint32_t n)
{
    split s = { gather(rd32(z), stride, n), gather(rd32(z + 4), stride, n) };
    return s;
}

static void scatter_z(gaddr z, int32_t stride, uint32_t n, split s)
{
    scatter(rd32(z), stride, n, s.re);
    scatter(rd32(z + 4), stride, n, s.im);
}

static void free_z(split s)
{
    bb_host_free(s.re);
    bb_host_free(s.im);
}

/* ---- FFTs ---- */


/* In place, n = 2^log2n, unscaled; dir 1 forward (e^-i), -1 inverse. */
static void cfft(float *re, float *im, uint32_t log2n, int32_t dir)
{
    uint32_t n = 1u << log2n;
    if (n < 2)
        return;
#ifdef __APPLE__
    if (veclib_host)
        return vh_fft_zip(re, im, log2n, dir);
#endif
    double *a = bb_host_malloc(2 * n * sizeof *a);
    if (!a)
        return;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t j = 0;
        for (uint32_t b = 0; b < log2n; b++)
            j |= ((i >> b) & 1) << (log2n - 1 - b);
        a[2 * j] = re[i];
        a[2 * j + 1] = im[i];
    }
    for (uint32_t len = 2; len <= n; len <<= 1) {
        double ang = (dir > 0 ? -2 : 2) * M_PI / len;
        for (uint32_t k = 0; k < len / 2; k++) {
            double wr = cos(ang * k), wi = sin(ang * k);
            for (uint32_t s = 0; s < n; s += len) {
                double *u = a + 2 * (s + k), *v = a + 2 * (s + k + len / 2);
                double tr = v[0] * wr - v[1] * wi, ti = v[0] * wi + v[1] * wr;
                v[0] = u[0] - tr, v[1] = u[1] - ti;
                u[0] += tr, u[1] += ti;
            }
        }
    }
    for (uint32_t i = 0; i < n; i++) {
        re[i] = (float)a[2 * i];
        im[i] = (float)a[2 * i + 1];
    }
    bb_host_free(a);
}

/* A real FFT of n = 2^log2n reals split even/odd into n/2 complex, in
 * place, packed as vDSP packs it. */
static void rfft(float *re, float *im, uint32_t log2n, int32_t dir)
{
    if (log2n < 1)
        return;
#ifdef __APPLE__
    if (veclib_host)
        return vh_fft_zrip(re, im, log2n, dir);
#endif
    uint32_t h = 1u << (log2n - 1), n = 2 * h;
    double *zr = bb_host_malloc(2 * h * sizeof *zr);
    if (!zr)
        return;
    double *zi = zr + h;
    if (dir > 0) {
        cfft(re, im, log2n - 1, 1);
        for (uint32_t k = 0; k < h; k++)
            zr[k] = re[k], zi[k] = im[k];
        re[0] = (float)(2 * (zr[0] + zi[0]));
        im[0] = (float)(2 * (zr[0] - zi[0]));
        for (uint32_t k = 1; k < h; k++) {
            /* X[k] = E + W O, E = (Z[k] + Z*[h-k]) / 2, O = (Z[k] - Z*[h-k]) / 2i */
            double er = (zr[k] + zr[h - k]) / 2, ei = (zi[k] - zi[h - k]) / 2;
            double or_ = (zi[k] + zi[h - k]) / 2, oi = -(zr[k] - zr[h - k]) / 2;
            double ang = -2 * M_PI * k / n, wr = cos(ang), wi = sin(ang);
            re[k] = (float)(2 * (er + or_ * wr - oi * wi));
            im[k] = (float)(2 * (ei + or_ * wi + oi * wr));
        }
    } else {
        /* The packed spectrum back to Z, then an inverse half-size FFT. */
        double x0 = re[0], xn = im[0];
        zr[0] = (x0 + xn) / 2, zi[0] = (x0 - xn) / 2;
        for (uint32_t k = 1; k < h; k++) {
            double ar = re[k], ai = im[k], br = re[h - k], bi = -im[h - k]; /* X[k], X*[h-k] */
            double er = (ar + br) / 2, ei = (ai + bi) / 2;
            double dr = (ar - br) / 2, di = (ai - bi) / 2;
            double ang = 2 * M_PI * k / n, wr = cos(ang), wi = sin(ang);
            double or_ = dr * wr - di * wi, oi = dr * wi + di * wr;
            zr[k] = er - oi, zi[k] = ei + or_;
        }
        for (uint32_t k = 0; k < h; k++)
            re[k] = (float)(2 * zr[k]), im[k] = (float)(2 * zi[k]);
        cfft(re, im, log2n - 1, -1);
    }
    bb_host_free(zr);
}

/* A guest FFTSetup: 'FFTs', the largest log2n and the radix. */
enum { SETUP_MAGIC = 0x46465473 };

static void v_create_fftsetup(ppc_cpu *c)
{
    uint32_t log2n = arg(c, 0), radix = arg(c, 1);
    if (log2n > 24 || radix > 2)
        return ret(c, 0);
    gaddr s = tb_NewPtr(12, false, true);
    if (s) {
        wr32(s, SETUP_MAGIC);
        wr32(s + 4, log2n);
        wr32(s + 8, radix);
    }
    ret(c, s);
}

static void v_destroy_fftsetup(ppc_cpu *c)
{
    gaddr s = arg(c, 0);
    if (s && rd32(s) == SETUP_MAGIC) {
        wr32(s, 0);
        tb_DisposePtr(s);
    }
    done(c);
}

/* The 1D FFTs: in place (zip, zrip) or out of place (zop, zrop), with or
 * without a temporary buffer (ignored: the host has its own). */
static void fft1(ppc_cpu *c, bool real, bool out, bool temp)
{
    unsigned a = 1;
    gaddr sig = arg(c, a++);
    int32_t sstride = iarg(c, a++);
    gaddr res = sig;
    int32_t rstride = sstride;
    if (out) {
        res = arg(c, a++);
        rstride = iarg(c, a++);
    }
    if (temp)
        a++;
    uint32_t log2n = arg(c, a++);
    int32_t dir = iarg(c, a);
    if (!sig || !res || log2n > 24 || (real && log2n < 1))
        return done(c);
    uint32_t n = real ? 1u << (log2n - 1) : 1u << log2n;
    split z = gather_z(sig, sstride, n);
    if (z.re && z.im) {
        if (real)
            rfft(z.re, z.im, log2n, dir);
        else
            cfft(z.re, z.im, log2n, dir);
        scatter_z(res, rstride, n, z);
    }
    free_z(z);
    done(c);
}

static void v_fft_zip(ppc_cpu *c) { fft1(c, false, false, false); }
static void v_fft_zipt(ppc_cpu *c) { fft1(c, false, false, true); }
static void v_fft_zop(ppc_cpu *c) { fft1(c, false, true, false); }
static void v_fft_zopt(ppc_cpu *c) { fft1(c, false, true, true); }
static void v_fft_zrip(ppc_cpu *c) { fft1(c, true, false, false); }
static void v_fft_zript(ppc_cpu *c) { fft1(c, true, false, true); }
static void v_fft_zrop(ppc_cpu *c) { fft1(c, true, true, false); }
static void v_fft_zropt(ppc_cpu *c) { fft1(c, true, true, true); }

/* A 2D FFT on rows by cols complex elements, row-major in host memory:
 * the rows, then the columns. */
static void cfft2(float *re, float *im, uint32_t l2cols, uint32_t l2rows, int32_t dir)
{
    uint32_t cols = 1u << l2cols, rows = 1u << l2rows;
    for (uint32_t r = 0; r < rows; r++)
        cfft(re + r * cols, im + r * cols, l2cols, dir);
    float *tr = bb_host_malloc(2 * rows * sizeof *tr);
    if (!tr)
        return;
    float *ti = tr + rows;
    for (uint32_t k = 0; k < cols; k++) {
        for (uint32_t r = 0; r < rows; r++)
            tr[r] = re[r * cols + k], ti[r] = im[r * cols + k];
        cfft(tr, ti, l2rows, dir);
        for (uint32_t r = 0; r < rows; r++)
            re[r * cols + k] = tr[r], im[r * cols + k] = ti[r];
    }
    bb_host_free(tr);
}

/* A real column (rows reals, one a row) as a real FFT packed down the
 * column: row 2k holds element k's real part, 2k + 1 its imaginary part.
 * Forward it is halved, so the whole 2D transform is doubled once. */
static void rfft_column(float *col, uint32_t stride, uint32_t l2rows, int32_t dir)
{
    uint32_t rows = 1u << l2rows, h = rows / 2;
    float *zr = bb_host_malloc(rows * sizeof *zr);
    if (!zr)
        return;
    float *zi = zr + h;
    for (uint32_t k = 0; k < h; k++)
        zr[k] = col[2 * k * stride], zi[k] = col[(2 * k + 1) * stride];
    rfft(zr, zi, l2rows, dir);
    for (uint32_t k = 0; k < h; k++) {
        float s = dir > 0 ? 0.5f : 1;
        col[2 * k * stride] = zr[k] * s;
        col[(2 * k + 1) * stride] = zi[k] * s;
    }
    bb_host_free(zr);
}

/* A 2D real FFT of rows by 2^l2cols reals, split into rows by cols/2. */
static void rfft2(float *re, float *im, uint32_t l2cols, uint32_t l2rows, int32_t dir)
{
    uint32_t h = 1u << (l2cols - 1), rows = 1u << l2rows;
    float *tr = bb_host_malloc(2 * rows * sizeof *tr);
    if (!tr)
        return;
    float *ti = tr + rows;
    if (dir > 0)
        for (uint32_t r = 0; r < rows; r++)
            rfft(re + r * h, im + r * h, l2cols, dir);
    if (rows > 1) {
        for (uint32_t k = 1; k < h; k++) {
            for (uint32_t r = 0; r < rows; r++)
                tr[r] = re[r * h + k], ti[r] = im[r * h + k];
            cfft(tr, ti, l2rows, dir);
            for (uint32_t r = 0; r < rows; r++)
                re[r * h + k] = tr[r], im[r * h + k] = ti[r];
        }
        rfft_column(re, h, l2rows, dir); /* the rows' DC terms */
        rfft_column(im, h, l2rows, dir); /* and their Nyquist terms */
    }
    if (dir < 0)
        for (uint32_t r = 0; r < rows; r++)
            rfft(re + r * h, im + r * h, l2cols, dir);
    bb_host_free(tr);
}

/* The 2D FFTs: element (row r, column k) at r * strideInCol + k *
 * strideInRow floats, strideInCol 0 meaning a row's own length. */
static void fft2(ppc_cpu *c, bool real, bool out, bool temp)
{
    unsigned a = 1;
    gaddr sig = arg(c, a++);
    int32_t s_row = iarg(c, a++), s_col = iarg(c, a++);
    gaddr res = sig;
    int32_t r_row = s_row, r_col = s_col;
    if (out) {
        res = arg(c, a++);
        r_row = iarg(c, a++);
        r_col = iarg(c, a++);
    }
    if (temp)
        a++;
    uint32_t l2cols = arg(c, a++), l2rows = arg(c, a++);
    int32_t dir = iarg(c, a);
    if (!sig || !res || l2cols > 20 || l2rows > 20 || l2cols + l2rows > 24 || (real && l2cols < 1))
        return done(c);
    uint32_t cols = real ? 1u << (l2cols - 1) : 1u << l2cols, rows = 1u << l2rows;
    if (!s_col)
        s_col = s_row * (int32_t)cols;
    if (!r_col)
        r_col = r_row * (int32_t)cols;
    size_t n = (size_t)rows * cols;
    float *re = bb_host_malloc(n * sizeof *re), *im = bb_host_malloc(n * sizeof *im);
    gaddr sr = rd32(sig), si = rd32(sig + 4), dr = rd32(res), di = rd32(res + 4);
    if (re && im) {
        for (uint32_t r = 0; r < rows; r++)
            for (uint32_t k = 0; k < cols; k++) {
                int64_t o = 4 * ((int64_t)r * s_col + (int64_t)k * s_row);
                re[r * cols + k] = rdf(sr + (gaddr)o);
                im[r * cols + k] = rdf(si + (gaddr)o);
            }
        if (real)
            rfft2(re, im, l2cols, l2rows, dir);
        else
            cfft2(re, im, l2cols, l2rows, dir);
        for (uint32_t r = 0; r < rows; r++)
            for (uint32_t k = 0; k < cols; k++) {
                int64_t o = 4 * ((int64_t)r * r_col + (int64_t)k * r_row);
                wrf(dr + (gaddr)o, re[r * cols + k]);
                wrf(di + (gaddr)o, im[r * cols + k]);
            }
    }
    bb_host_free(re);
    bb_host_free(im);
    done(c);
}

static void v_fft2d_zip(ppc_cpu *c) { fft2(c, false, false, false); }
static void v_fft2d_zipt(ppc_cpu *c) { fft2(c, false, false, true); }
static void v_fft2d_zop(ppc_cpu *c) { fft2(c, false, true, false); }
static void v_fft2d_zopt(ppc_cpu *c) { fft2(c, false, true, true); }
static void v_fft2d_zrip(ppc_cpu *c) { fft2(c, true, false, false); }
static void v_fft2d_zript(ppc_cpu *c) { fft2(c, true, false, true); }
static void v_fft2d_zrop(ppc_cpu *c) { fft2(c, true, true, false); }
static void v_fft2d_zropt(ppc_cpu *c) { fft2(c, true, true, true); }

/* ctoz(C, strideC, Z, strideZ, n): interleaved pairs (strideC floats
 * apart, 2 for packed) to split; ztoc back. */
static void v_ctoz(ppc_cpu *c)
{
    gaddr cx = arg(c, 0), z = arg(c, 2);
    int32_t sc = iarg(c, 1), sz = iarg(c, 3);
    uint32_t n = arg(c, 4);
    gaddr zr = rd32(z), zi = rd32(z + 4);
    for (uint32_t i = 0; i < n; i++) {
        gaddr from = cx + (gaddr)((int64_t)i * sc * 4), to = (gaddr)((int64_t)i * sz * 4);
        uint32_t r = rd32(from), m = rd32(from + 4);
        wr32(zr + to, r);
        wr32(zi + to, m);
    }
    done(c);
}

static void v_ztoc(ppc_cpu *c)
{
    gaddr z = arg(c, 0), cx = arg(c, 2);
    int32_t sz = iarg(c, 1), sc = iarg(c, 3);
    uint32_t n = arg(c, 4);
    gaddr zr = rd32(z), zi = rd32(z + 4);
    for (uint32_t i = 0; i < n; i++) {
        gaddr from = (gaddr)((int64_t)i * sz * 4), to = cx + (gaddr)((int64_t)i * sc * 4);
        uint32_t r = rd32(zr + from), m = rd32(zi + from);
        wr32(to, r);
        wr32(to + 4, m);
    }
    done(c);
}

/* ---- vDSP's vector arithmetic ---- */

/* conv(signal, ss, filter, fs, result, rs, lenResult, lenFilter):
 * result[n] = sum over p of signal[n + p] filter[p]. */
static void conv_real(const float *a, const float *f, float *r, uint32_t nr, uint32_t nf)
{
#ifdef __APPLE__
    if (veclib_host)
        return vh_conv(a, f, r, nr, nf);
#endif
    for (uint32_t n = 0; n < nr; n++) {
        double s = 0;
        for (uint32_t p = 0; p < nf; p++)
            s += (double)a[n + p] * f[p];
        r[n] = (float)s;
    }
}

static void v_conv(ppc_cpu *c)
{
    int32_t nr = iarg(c, 6), nf = iarg(c, 7);
    if (nr <= 0 || nf <= 0)
        return done(c);
    float *a = gather(arg(c, 0), iarg(c, 1), (uint32_t)(nr + nf - 1)), *f = gather(arg(c, 2), iarg(c, 3), (uint32_t)nf);
    float *r = bb_host_malloc((size_t)nr * sizeof *r);
    if (a && f && r) {
        conv_real(a, f, r, (uint32_t)nr, (uint32_t)nf);
        scatter(arg(c, 4), iarg(c, 5), (uint32_t)nr, r);
    }
    bb_host_free(a), bb_host_free(f), bb_host_free(r);
    done(c);
}

/* Two inputs and a result (vadd, vsub, vmul): (A, sA, B, sB, C, sC, n). */
static void binary(ppc_cpu *c, int op)
{
    uint32_t n = arg(c, 6);
    float *a = gather(arg(c, 0), iarg(c, 1), n), *b = gather(arg(c, 2), iarg(c, 3), n);
    float *r = bb_host_malloc(((size_t)n + 1) * sizeof *r);
    if (a && b && r) {
#ifdef __APPLE__
        if (veclib_host)
            vh_binary(op, a, b, r, n);
        else
#endif
            for (uint32_t i = 0; i < n; i++)
                r[i] = op == 0 ? a[i] + b[i] : op == 1 ? b[i] - a[i] : a[i] * b[i];
        scatter(arg(c, 4), iarg(c, 5), n, r);
    }
    bb_host_free(a), bb_host_free(b), bb_host_free(r);
    done(c);
}

static void v_vadd(ppc_cpu *c) { binary(c, 0); }
static void v_vsub(ppc_cpu *c) { binary(c, 1); }
static void v_vmul(ppc_cpu *c) { binary(c, 2); }

/* vsmul(A, sA, &scalar, C, sC, n). */
static void v_vsmul(ppc_cpu *c)
{
    uint32_t n = arg(c, 5);
    float k = rdf(arg(c, 2));
    float *a = gather(arg(c, 0), iarg(c, 1), n);
    if (a) {
#ifdef __APPLE__
        if (veclib_host)
            vh_vsmul(a, k, n);
        else
#endif
            for (uint32_t i = 0; i < n; i++)
                a[i] *= k;
        scatter(arg(c, 3), iarg(c, 4), n, a);
    }
    bb_host_free(a);
    done(c);
}

/* vsq: squares; vssq: signed squares (x |x|).  (A, sA, C, sC, n). */
static void squares(ppc_cpu *c, bool sgn)
{
    uint32_t n = arg(c, 4);
    float *a = gather(arg(c, 0), iarg(c, 1), n);
    if (a) {
#ifdef __APPLE__
        if (veclib_host)
            vh_squares(a, n, sgn);
        else
#endif
            for (uint32_t i = 0; i < n; i++)
                a[i] = a[i] * (sgn ? fabsf(a[i]) : a[i]);
        scatter(arg(c, 2), iarg(c, 3), n, a);
    }
    bb_host_free(a);
    done(c);
}

static void v_vsq(ppc_cpu *c) { squares(c, false); }
static void v_vssq(ppc_cpu *c) { squares(c, true); }

/* dotpr(A, sA, B, sB, &result, n). */
static void v_dotpr(ppc_cpu *c)
{
    uint32_t n = arg(c, 5);
    float *a = gather(arg(c, 0), iarg(c, 1), n), *b = gather(arg(c, 2), iarg(c, 3), n);
    float r = 0;
    if (a && b) {
#ifdef __APPLE__
        if (veclib_host)
            r = vh_dotpr(a, b, n);
        else
#endif
        {
            double s = 0;
            for (uint32_t i = 0; i < n; i++)
                s += (double)a[i] * b[i];
            r = (float)s;
        }
        wrf(arg(c, 4), r);
    }
    bb_host_free(a), bb_host_free(b);
    done(c);
}

/* vam(A, sA, B, sB, C, sC, D, sD, n): D = (A + B) C. */
static void v_vam(ppc_cpu *c)
{
    uint32_t n = arg(c, 8);
    float *a = gather(arg(c, 0), iarg(c, 1), n), *b = gather(arg(c, 2), iarg(c, 3), n),
          *m = gather(arg(c, 4), iarg(c, 5), n);
    if (a && b && m) {
#ifdef __APPLE__
        if (veclib_host)
            vh_vam(a, b, m, n);
        else
#endif
            for (uint32_t i = 0; i < n; i++)
                a[i] = (a[i] + b[i]) * m[i];
        scatter(arg(c, 6), iarg(c, 7), n, a);
    }
    bb_host_free(a), bb_host_free(b), bb_host_free(m);
    done(c);
}

/* ---- vDSP's complex arithmetic ---- */

static bool ok_z(split s) { return s.re && s.im; }

/* zconv(signal, ss, filter, fs, result, rs, lenResult, lenFilter). */
static void v_zconv(ppc_cpu *c)
{
    int32_t nr = iarg(c, 6), nf = iarg(c, 7);
    if (nr <= 0 || nf <= 0)
        return done(c);
    split a = gather_z(arg(c, 0), iarg(c, 1), (uint32_t)(nr + nf - 1)), f = gather_z(arg(c, 2), iarg(c, 3), (uint32_t)nf);
    split r = { bb_host_malloc((size_t)nr * 4), bb_host_malloc((size_t)nr * 4) };
    if (ok_z(a) && ok_z(f) && ok_z(r)) {
#ifdef __APPLE__
        if (veclib_host)
            vh_zconv(a.re, a.im, f.re, f.im, r.re, r.im, (uint32_t)nr, (uint32_t)nf);
        else
#endif
            for (int32_t n = 0; n < nr; n++) {
                double sr = 0, si = 0;
                for (int32_t p = 0; p < nf; p++) {
                    sr += (double)a.re[n + p] * f.re[p] - (double)a.im[n + p] * f.im[p];
                    si += (double)a.re[n + p] * f.im[p] + (double)a.im[n + p] * f.re[p];
                }
                r.re[n] = (float)sr, r.im[n] = (float)si;
            }
        scatter_z(arg(c, 4), iarg(c, 5), (uint32_t)nr, r);
    }
    free_z(a), free_z(f), free_z(r);
    done(c);
}

/* zvadd, zvsub (A - B), zvmul (with conjugate -1, conj(A) B):
 * (A, sA, B, sB, C, sC, n[, conjugate]). */
static void zbinary(ppc_cpu *c, int op)
{
    uint32_t n = arg(c, 6);
    int32_t conj = op == 2 ? iarg(c, 7) : 1;
    split a = gather_z(arg(c, 0), iarg(c, 1), n), b = gather_z(arg(c, 2), iarg(c, 3), n);
    if (ok_z(a) && ok_z(b)) {
#ifdef __APPLE__
        if (veclib_host)
            vh_zbinary(op, a.re, a.im, b.re, b.im, n, conj);
        else
#endif
            for (uint32_t i = 0; i < n; i++) {
                float ar = a.re[i], ai = a.im[i], br = b.re[i], bi = b.im[i];
                if (op == 0) {
                    a.re[i] = ar + br, a.im[i] = ai + bi;
                } else if (op == 1) {
                    a.re[i] = ar - br, a.im[i] = ai - bi;
                } else {
                    if (conj < 0)
                        ai = -ai;
                    a.re[i] = ar * br - ai * bi, a.im[i] = ar * bi + ai * br;
                }
            }
        scatter_z(arg(c, 4), iarg(c, 5), n, a);
    }
    free_z(a), free_z(b);
    done(c);
}

static void v_zvadd(ppc_cpu *c) { zbinary(c, 0); }
static void v_zvsub(ppc_cpu *c) { zbinary(c, 1); }
static void v_zvmul(ppc_cpu *c) { zbinary(c, 2); }

/* zdotpr: sum A B; zidotpr: sum conj(A) B; (A, sA, B, sB, &C, n). */
static void zdot(ppc_cpu *c, bool conj)
{
    uint32_t n = arg(c, 5);
    split a = gather_z(arg(c, 0), iarg(c, 1), n), b = gather_z(arg(c, 2), iarg(c, 3), n);
    if (ok_z(a) && ok_z(b)) {
        float rr = 0, ri = 0;
#ifdef __APPLE__
        if (veclib_host)
            vh_zdot(conj, a.re, a.im, b.re, b.im, n, &rr, &ri);
        else
#endif
        {
            double sr = 0, si = 0;
            for (uint32_t i = 0; i < n; i++) {
                double ar = a.re[i], ai = conj ? -a.im[i] : a.im[i];
                sr += ar * b.re[i] - ai * b.im[i];
                si += ar * b.im[i] + ai * b.re[i];
            }
            rr = (float)sr, ri = (float)si;
        }
        gaddr out = arg(c, 4);
        wrf(rd32(out), rr);
        wrf(rd32(out + 4), ri);
    }
    free_z(a), free_z(b);
    done(c);
}

static void v_zdotpr(ppc_cpu *c) { zdot(c, false); }
static void v_zidotpr(ppc_cpu *c) { zdot(c, true); }

/* zrdotpr(A complex, sA, B real, sB, &C, n). */
static void v_zrdotpr(ppc_cpu *c)
{
    uint32_t n = arg(c, 5);
    split a = gather_z(arg(c, 0), iarg(c, 1), n);
    float *b = gather(arg(c, 2), iarg(c, 3), n);
    if (ok_z(a) && b) {
        float rr = 0, ri = 0;
#ifdef __APPLE__
        if (veclib_host)
            vh_zrdotpr(a.re, a.im, b, n, &rr, &ri);
        else
#endif
        {
            double sr = 0, si = 0;
            for (uint32_t i = 0; i < n; i++)
                sr += (double)a.re[i] * b[i], si += (double)a.im[i] * b[i];
            rr = (float)sr, ri = (float)si;
        }
        gaddr out = arg(c, 4);
        wrf(rd32(out), rr);
        wrf(rd32(out + 4), ri);
    }
    free_z(a), bb_host_free(b);
    done(c);
}

/* zvcma(A, sA, B, sB, C, sC, D, sD, n): D = conj(A) B + C. */
static void v_zvcma(ppc_cpu *c)
{
    uint32_t n = arg(c, 8);
    split a = gather_z(arg(c, 0), iarg(c, 1), n), b = gather_z(arg(c, 2), iarg(c, 3), n),
          m = gather_z(arg(c, 4), iarg(c, 5), n);
    if (ok_z(a) && ok_z(b) && ok_z(m)) {
#ifdef __APPLE__
        if (veclib_host)
            vh_zvcma(a.re, a.im, b.re, b.im, m.re, m.im, n);
        else
#endif
            for (uint32_t i = 0; i < n; i++) {
                float ar = a.re[i], ai = -a.im[i];
                m.re[i] += ar * b.re[i] - ai * b.im[i];
                m.im[i] += ar * b.im[i] + ai * b.re[i];
            }
        scatter_z(arg(c, 6), iarg(c, 7), n, m);
    }
    free_z(a), free_z(b), free_z(m);
    done(c);
}

/* zrvadd, zrvsub, zrvmul: a complex vector and a real one. */
static void zrbinary(ppc_cpu *c, int op)
{
    uint32_t n = arg(c, 6);
    split a = gather_z(arg(c, 0), iarg(c, 1), n);
    float *b = gather(arg(c, 2), iarg(c, 3), n);
    if (ok_z(a) && b) {
#ifdef __APPLE__
        if (veclib_host)
            vh_zrbinary(op, a.re, a.im, b, n);
        else
#endif
            for (uint32_t i = 0; i < n; i++) {
                if (op == 0)
                    a.re[i] += b[i];
                else if (op == 1)
                    a.re[i] -= b[i];
                else
                    a.re[i] *= b[i], a.im[i] *= b[i];
            }
        scatter_z(arg(c, 4), iarg(c, 5), n, a);
    }
    free_z(a), bb_host_free(b);
    done(c);
}

static void v_zrvadd(ppc_cpu *c) { zrbinary(c, 0); }
static void v_zrvsub(ppc_cpu *c) { zrbinary(c, 1); }
static void v_zrvmul(ppc_cpu *c) { zrbinary(c, 2); }

/* ---- The BLAS ---- */

enum { RowMajor = 101, ColMajor = 102, NoTrans = 111, Trans = 112, ConjTrans = 113 };

static gaddr guest_cstring(const char *s)
{
    size_t n = strlen(s) + 1;
    gaddr p = tb_NewPtr((int32_t)n, false, false);
    for (size_t i = 0; p && i < n; i++)
        wr8(p + (gaddr)i, (uint8_t)s[i]);
    return p;
}

/* A parameter error: the program's handler, or the default (BLAS's
 * message, and the program stops, as exit(EXIT_FAILURE) stopped it). */
static void blas_error(ppc_cpu *c, const char *fn, const char *param, int pos, int value)
{
    if (blas_error_proc) {
        gaddr f = guest_cstring(fn), p = guest_cstring(param), ints = tb_NewPtr(8, false, false);
        if (f && p && ints) {
            wr32(ints, (uint32_t)pos);
            wr32(ints + 4, (uint32_t)value);
            uint32_t args[4] = { f, p, ints, ints + 4 };
            ppc_call(blas_error_proc, args, 4);
        }
        if (f)
            tb_DisposePtr(f);
        if (p)
            tb_DisposePtr(p);
        if (ints)
            tb_DisposePtr(ints);
        return;
    }
    log_printf("vecLib: parameter %d (%s) to %s had an illegal value %d\n", pos, param, fn, value);
    ppc_halt(c, "%s: parameter %d (%s) had an illegal value %d", fn, pos, param, value);
}

static void v_SetBLASParamErrorProc(ppc_cpu *c)
{
    blas_error_proc = arg(c, 0);
    done(c);
}

/* A BLAS vector: n elements inc apart, a negative inc from the end. */
static gaddr blas_at(gaddr x, int32_t n, int32_t inc, int32_t i)
{
    int64_t k = inc >= 0 ? (int64_t)i * inc : (int64_t)(i - (n - 1)) * inc;
    return x + (gaddr)(k * 4);
}

static float *blas_gather(gaddr x, int32_t n, int32_t inc)
{
    float *h = bb_host_malloc(((size_t)(n > 0 ? n : 0) + 4) * sizeof *h);
    for (int32_t i = 0; h && i < n; i++)
        h[i] = rdf(blas_at(x, n, inc, i));
    return h;
}

static void blas_scatter(gaddr x, int32_t n, int32_t inc, const float *h)
{
    for (int32_t i = 0; i < n; i++)
        wrf(blas_at(x, n, inc, i), h[i]);
}

static void v_cblas_sdot(ppc_cpu *c)
{
    int32_t n = iarg(c, 0);
    float r = 0;
    if (n > 0) {
        float *x = blas_gather(arg(c, 1), n, iarg(c, 2)), *y = blas_gather(arg(c, 3), n, iarg(c, 4));
        if (x && y) {
#ifdef __APPLE__
            if (veclib_host)
                r = vh_sdot(n, x, y);
            else
#endif
            {
                double s = 0;
                for (int32_t i = 0; i < n; i++)
                    s += (double)x[i] * y[i];
                r = (float)s;
            }
        }
        bb_host_free(x), bb_host_free(y);
    }
    ret_f(c, r);
}

/* snrm2, sasum: the increment must be positive (BLAS gives 0 otherwise). */
static void v_cblas_snrm2(ppc_cpu *c)
{
    int32_t n = iarg(c, 0), inc = iarg(c, 2);
    float r = 0;
    if (n > 0 && inc > 0) {
        float *x = blas_gather(arg(c, 1), n, inc);
        if (x) {
#ifdef __APPLE__
            if (veclib_host)
                r = vh_snrm2(n, x);
            else
#endif
            {
                double s = 0;
                for (int32_t i = 0; i < n; i++)
                    s += (double)x[i] * x[i];
                r = (float)sqrt(s);
            }
        }
        bb_host_free(x);
    }
    ret_f(c, r);
}

static void v_cblas_sasum(ppc_cpu *c)
{
    int32_t n = iarg(c, 0), inc = iarg(c, 2);
    float r = 0;
    if (n > 0 && inc > 0) {
        float *x = blas_gather(arg(c, 1), n, inc);
        if (x) {
#ifdef __APPLE__
            if (veclib_host)
                r = vh_sasum(n, x);
            else
#endif
            {
                double s = 0;
                for (int32_t i = 0; i < n; i++)
                    s += fabs((double)x[i]);
                r = (float)s;
            }
        }
        bb_host_free(x);
    }
    ret_f(c, r);
}

/* The first element of largest magnitude, counted from 0; 0 for none. */
static void v_cblas_isamax(ppc_cpu *c)
{
    int32_t n = iarg(c, 0), inc = iarg(c, 2), best = 0;
    if (n > 0 && inc > 0) {
        float *x = blas_gather(arg(c, 1), n, inc);
        for (int32_t i = 1; x && i < n; i++)
            if (fabsf(x[i]) > fabsf(x[best]))
                best = i;
        bb_host_free(x);
    }
    ret(c, (uint32_t)best);
}

static void v_cblas_sswap(ppc_cpu *c)
{
    int32_t n = iarg(c, 0);
    if (n > 0) {
        float *x = blas_gather(arg(c, 1), n, iarg(c, 2)), *y = blas_gather(arg(c, 3), n, iarg(c, 4));
        if (x && y) {
            blas_scatter(arg(c, 1), n, iarg(c, 2), y);
            blas_scatter(arg(c, 3), n, iarg(c, 4), x);
        }
        bb_host_free(x), bb_host_free(y);
    }
    done(c);
}

static void v_cblas_scopy(ppc_cpu *c)
{
    int32_t n = iarg(c, 0);
    if (n > 0) {
        float *x = blas_gather(arg(c, 1), n, iarg(c, 2));
        if (x)
            blas_scatter(arg(c, 3), n, iarg(c, 4), x);
        bb_host_free(x);
    }
    done(c);
}

/* saxpy(N, alpha, X, incX, Y, incY): alpha in f1, GPR slot 1. */
static void v_cblas_saxpy(ppc_cpu *c)
{
    int32_t n = iarg(c, 0);
    float alpha = farg(c, 0);
    if (n > 0) {
        float *x = blas_gather(arg(c, 2), n, iarg(c, 3)), *y = blas_gather(arg(c, 4), n, iarg(c, 5));
        if (x && y) {
#ifdef __APPLE__
            if (veclib_host)
                vh_saxpy(n, alpha, x, y);
            else
#endif
                for (int32_t i = 0; i < n; i++)
                    y[i] += alpha * x[i];
            blas_scatter(arg(c, 4), n, iarg(c, 5), y);
        }
        bb_host_free(x), bb_host_free(y);
    }
    done(c);
}

/* srot(N, X, incX, Y, incY, c, s): x' = c x + s y, y' = c y - s x. */
static void v_cblas_srot(ppc_cpu *c)
{
    int32_t n = iarg(c, 0);
    float co = farg(c, 0), si = farg(c, 1);
    if (n > 0) {
        float *x = blas_gather(arg(c, 1), n, iarg(c, 2)), *y = blas_gather(arg(c, 3), n, iarg(c, 4));
        if (x && y) {
#ifdef __APPLE__
            if (veclib_host)
                vh_srot(n, x, y, co, si);
            else
#endif
                for (int32_t i = 0; i < n; i++) {
                    float a = x[i], b = y[i];
                    x[i] = co * a + si * b;
                    y[i] = co * b - si * a;
                }
            blas_scatter(arg(c, 1), n, iarg(c, 2), x);
            blas_scatter(arg(c, 3), n, iarg(c, 4), y);
        }
        bb_host_free(x), bb_host_free(y);
    }
    done(c);
}

/* sscal(N, alpha, X, incX): alpha in f1, GPR slot 1. */
static void v_cblas_sscal(ppc_cpu *c)
{
    int32_t n = iarg(c, 0), inc = iarg(c, 3);
    float alpha = farg(c, 0);
    if (n > 0 && inc > 0) {
        float *x = blas_gather(arg(c, 2), n, inc);
        if (x) {
            for (int32_t i = 0; i < n; i++)
                x[i] *= alpha;
            blas_scatter(arg(c, 2), n, inc, x);
        }
        bb_host_free(x);
    }
    done(c);
}

/* A matrix of rows by cols in guest memory with leading dimension ld
 * (row-major: ld between rows; column-major: between columns), into a
 * dense row-major host one, and back. */
static float *mat_gather(gaddr a, int32_t rows, int32_t cols, int32_t ld, bool row_major)
{
    float *h = bb_host_malloc(((size_t)rows * (size_t)cols + 4) * sizeof *h);
    for (int32_t r = 0; h && r < rows; r++)
        for (int32_t k = 0; k < cols; k++)
            h[(size_t)r * (size_t)cols + (size_t)k] =
                rdf(a + 4 * (gaddr)(row_major ? (int64_t)r * ld + k : (int64_t)k * ld + r));
    return h;
}

static void mat_scatter(gaddr a, int32_t rows, int32_t cols, int32_t ld, bool row_major, const float *h)
{
    for (int32_t r = 0; r < rows; r++)
        for (int32_t k = 0; k < cols; k++)
            wrf(a + 4 * (gaddr)(row_major ? (int64_t)r * ld + k : (int64_t)k * ld + r),
                h[(size_t)r * (size_t)cols + (size_t)k]);
}

/* C (m by n) = alpha op(A) op(B) + beta C, everything dense row-major. */
static void gemm(bool ta, bool tb, int32_t m, int32_t n, int32_t k, float alpha, const float *a, const float *b,
                 float beta, float *cm)
{
#ifdef __APPLE__
    if (veclib_host && m > 0 && n > 0 && k > 0)
        return vh_sgemm(ta, tb, m, n, k, alpha, a, b, beta, cm);
#endif
    for (int32_t i = 0; i < m; i++)
        for (int32_t j = 0; j < n; j++) {
            double s = 0;
            for (int32_t p = 0; p < k; p++)
                s += (double)(ta ? a[(size_t)p * (size_t)m + (size_t)i] : a[(size_t)i * (size_t)k + (size_t)p]) *
                     (tb ? b[(size_t)j * (size_t)k + (size_t)p] : b[(size_t)p * (size_t)n + (size_t)j]);
            float old = cm[(size_t)i * (size_t)n + (size_t)j];
            cm[(size_t)i * (size_t)n + (size_t)j] = (float)(alpha * s + (beta ? beta * old : 0));
        }
}

static int32_t imax1(int32_t a) { return a > 1 ? a : 1; }

/* cblas_sgemv(order, trans, M, N, alpha, A, lda, X, incX, beta, Y, incY):
 * alpha f1 (slot 4), beta f2 (slot 9). */
static void v_cblas_sgemv(ppc_cpu *c)
{
    int32_t order = iarg(c, 0), trans = iarg(c, 1), m = iarg(c, 2), n = iarg(c, 3), lda = iarg(c, 6);
    int32_t incx = iarg(c, 8), incy = iarg(c, 11);
    float alpha = farg(c, 0), beta = farg(c, 1);
    const char *fn = "cblas_sgemv";
    if (order != RowMajor && order != ColMajor)
        return blas_error(c, fn, "order", 1, order), done(c);
    if (trans != NoTrans && trans != Trans && trans != ConjTrans)
        return blas_error(c, fn, "transA", 2, trans), done(c);
    if (m < 0)
        return blas_error(c, fn, "M", 3, m), done(c);
    if (n < 0)
        return blas_error(c, fn, "N", 4, n), done(c);
    if (lda < imax1(order == RowMajor ? n : m))
        return blas_error(c, fn, "lda", 7, lda), done(c);
    if (!incx)
        return blas_error(c, fn, "incX", 9, incx), done(c);
    if (!incy)
        return blas_error(c, fn, "incY", 12, incy), done(c);
    bool t = trans != NoTrans;
    int32_t lx = t ? m : n, ly = t ? n : m;
    if (ly <= 0)
        return done(c);
    float *a = mat_gather(arg(c, 5), m, n, lda, order == RowMajor), *x = blas_gather(arg(c, 7), lx, incx),
          *y = blas_gather(arg(c, 10), ly, incy);
    if (a && x && y) {
        /* y as a column: op(A) (ly by lx) times x (lx by 1) */
        gemm(t, false, ly, 1, lx, alpha, a, x, beta, y);
        blas_scatter(arg(c, 10), ly, incy, y);
    }
    bb_host_free(a), bb_host_free(x), bb_host_free(y);
    done(c);
}

/* cblas_sgemm(order, transA, transB, M, N, K, alpha, A, lda, B, ldb,
 * beta, C, ldc): alpha f1 (slot 6), beta f2 (slot 11). */
static void v_cblas_sgemm(ppc_cpu *c)
{
    int32_t order = iarg(c, 0), ta = iarg(c, 1), tb = iarg(c, 2), m = iarg(c, 3), n = iarg(c, 4), k = iarg(c, 5);
    int32_t lda = iarg(c, 8), ldb = iarg(c, 10), ldc = iarg(c, 13);
    float alpha = farg(c, 0), beta = farg(c, 1);
    const char *fn = "cblas_sgemm";
    bool rm = order == RowMajor, at = ta != NoTrans, bt = tb != NoTrans;
    if (order != RowMajor && order != ColMajor)
        return blas_error(c, fn, "order", 1, order), done(c);
    if (ta != NoTrans && ta != Trans && ta != ConjTrans)
        return blas_error(c, fn, "transA", 2, ta), done(c);
    if (tb != NoTrans && tb != Trans && tb != ConjTrans)
        return blas_error(c, fn, "transB", 3, tb), done(c);
    if (m < 0)
        return blas_error(c, fn, "M", 4, m), done(c);
    if (n < 0)
        return blas_error(c, fn, "N", 5, n), done(c);
    if (k < 0)
        return blas_error(c, fn, "K", 6, k), done(c);
    /* A is m by k (k by m transposed), B k by n (n by k), as stored */
    int32_t arows = at ? k : m, acols = at ? m : k, brows = bt ? n : k, bcols = bt ? k : n;
    if (lda < imax1(rm ? acols : arows))
        return blas_error(c, fn, "lda", 9, lda), done(c);
    if (ldb < imax1(rm ? bcols : brows))
        return blas_error(c, fn, "ldb", 11, ldb), done(c);
    if (ldc < imax1(rm ? n : m))
        return blas_error(c, fn, "ldc", 14, ldc), done(c);
    if (!m || !n)
        return done(c);
    float *a = mat_gather(arg(c, 7), arows, acols, lda, rm), *b = mat_gather(arg(c, 9), brows, bcols, ldb, rm),
          *cm = mat_gather(arg(c, 12), m, n, ldc, rm);
    if (a && b && cm) {
        gemm(at, bt, m, n, k, alpha, a, b, beta, cm);
        mat_scatter(arg(c, 12), m, n, ldc, rm, cm);
    }
    bb_host_free(a), bb_host_free(b), bb_host_free(cm);
    done(c);
}

/* vMultVecMat_NxN(X, A, Y): Y = X A (a row vector); vMultMatVec_NxN(A,
 * X, Y): Y = A X; vMultMatMat_NxN(A, B, C): C = A B; row-major. */
static void vmult(ppc_cpu *c, int32_t n, int kind)
{
    size_t nn = (size_t)n * (size_t)n;
    gaddr p0 = arg(c, 0), p1 = arg(c, 1), out = arg(c, 2);
    float *a = gather(kind == 0 ? p1 : p0, 1, (uint32_t)nn), *b = gather(kind == 0 ? p0 : p1, 1, (uint32_t)(kind == 2 ? nn : (size_t)n));
    float *r = bb_host_calloc(nn, sizeof *r);
    if (a && b && r) {
        if (kind == 0) /* X A = (A^T X^T)^T */
            gemm(true, false, n, 1, n, 1, a, b, 0, r);
        else
            gemm(false, false, n, kind == 2 ? n : 1, n, 1, a, b, 0, r);
        scatter(out, 1, (uint32_t)(kind == 2 ? nn : (size_t)n), r);
    }
    bb_host_free(a), bb_host_free(b), bb_host_free(r);
    done(c);
}

#define VMULT(n, nm)                                                                \
    static void v_vMultVecMat_##nm(ppc_cpu *c) { vmult(c, n, 0); }                  \
    static void v_vMultMatVec_##nm(ppc_cpu *c) { vmult(c, n, 1); }                  \
    static void v_vMultMatMat_##nm(ppc_cpu *c) { vmult(c, n, 2); }
VMULT(4, 4x4)
VMULT(8, 8x8)
VMULT(16, 16x16)
VMULT(32, 32x32)

/* ---- vectorOps: arrays of vector floats, n floats long ---- */

static uint32_t count(int32_t n) { return n > 0 ? (uint32_t)n : 0; }

/* vIsamax, vIsamin (by magnitude), vIsmax, vIsmin (by value): the first
 * such element's index from 0. */
static void index_of(ppc_cpu *c, bool mag, bool max)
{
    uint32_t n = count(iarg(c, 0));
    float *x = gather(arg(c, 1), 1, n);
    uint32_t best = 0;
    for (uint32_t i = 1; x && i < n; i++) {
        float a = mag ? fabsf(x[i]) : x[i], b = mag ? fabsf(x[best]) : x[best];
        if (max ? a > b : a < b)
            best = i;
    }
    bb_host_free(x);
    ret(c, best);
}

static void v_vIsamax(ppc_cpu *c) { index_of(c, true, true); }
static void v_vIsamin(ppc_cpu *c) { index_of(c, true, false); }
static void v_vIsmax(ppc_cpu *c) { index_of(c, false, true); }
static void v_vIsmin(ppc_cpu *c) { index_of(c, false, false); }

/* vSasum, vSsum, vSnrm2 (scaled), vSnorm2 (not: the same in double). */
static void reduce(ppc_cpu *c, int kind)
{
    uint32_t n = count(iarg(c, 0));
    float *x = gather(arg(c, 1), 1, n);
    double s = 0;
    for (uint32_t i = 0; x && i < n; i++)
        s += kind == 0 ? fabs((double)x[i]) : kind == 1 ? x[i] : (double)x[i] * x[i];
    bb_host_free(x);
    ret_f(c, (float)(kind >= 2 ? sqrt(s) : s));
}

static void v_vSasum(ppc_cpu *c) { reduce(c, 0); }
static void v_vSsum(ppc_cpu *c) { reduce(c, 1); }
static void v_vSnrm2(ppc_cpu *c) { reduce(c, 2); }
static void v_vSnorm2(ppc_cpu *c) { reduce(c, 3); }

/* vSaxpy(n, alpha, x, y): y += alpha x; alpha f1 (slot 1). */
static void v_vSaxpy(ppc_cpu *c)
{
    uint32_t n = count(iarg(c, 0));
    float alpha = farg(c, 0);
    float *x = gather(arg(c, 2), 1, n), *y = gather(arg(c, 3), 1, n);
    if (x && y) {
#ifdef __APPLE__
        if (veclib_host)
            vh_saxpy((int32_t)n, alpha, x, y);
        else
#endif
            for (uint32_t i = 0; i < n; i++)
                y[i] += alpha * x[i];
        scatter(arg(c, 3), 1, n, y);
    }
    bb_host_free(x), bb_host_free(y);
    done(c);
}

/* vSyax(n, alpha, x, y): y = alpha x. */
static void v_vSyax(ppc_cpu *c)
{
    uint32_t n = count(iarg(c, 0));
    float alpha = farg(c, 0);
    float *x = gather(arg(c, 2), 1, n);
    if (x) {
        for (uint32_t i = 0; i < n; i++)
            x[i] *= alpha;
        scatter(arg(c, 3), 1, n, x);
    }
    bb_host_free(x);
    done(c);
}

/* vSzaxpy(n, alpha, x, y, z): z = alpha x + y. */
static void v_vSzaxpy(ppc_cpu *c)
{
    uint32_t n = count(iarg(c, 0));
    float alpha = farg(c, 0);
    float *x = gather(arg(c, 2), 1, n), *y = gather(arg(c, 3), 1, n);
    if (x && y) {
        for (uint32_t i = 0; i < n; i++)
            y[i] += alpha * x[i];
        scatter(arg(c, 4), 1, n, y);
    }
    bb_host_free(x), bb_host_free(y);
    done(c);
}

static void v_vScopy(ppc_cpu *c)
{
    uint32_t n = count(iarg(c, 0));
    float *x = gather(arg(c, 1), 1, n);
    if (x)
        scatter(arg(c, 2), 1, n, x);
    bb_host_free(x);
    done(c);
}

static void v_vSdot(ppc_cpu *c)
{
    uint32_t n = count(iarg(c, 0));
    float *x = gather(arg(c, 1), 1, n), *y = gather(arg(c, 2), 1, n);
    double s = 0;
    for (uint32_t i = 0; x && y && i < n; i++)
        s += (double)x[i] * y[i];
    bb_host_free(x), bb_host_free(y);
    ret_f(c, (float)s);
}

/* vSnaxpy(n, m, a, x, y): y(i) += a[i] x(i), each x(i), y(i) m floats. */
static void v_vSnaxpy(ppc_cpu *c)
{
    uint32_t n = count(iarg(c, 0)), m = count(iarg(c, 1));
    size_t nm = (size_t)n * m;
    float *a = gather(arg(c, 2), 1, n), *x = gather(arg(c, 3), 1, (uint32_t)nm), *y = gather(arg(c, 4), 1, (uint32_t)nm);
    if (a && x && y) {
        for (uint32_t i = 0; i < n; i++)
            for (uint32_t j = 0; j < m; j++)
                y[(size_t)i * m + j] += a[i] * x[(size_t)i * m + j];
        scatter(arg(c, 4), 1, (uint32_t)nm, y);
    }
    bb_host_free(a), bb_host_free(x), bb_host_free(y);
    done(c);
}

/* vSndot(n, m, s, isw, x, y): s[i] = (as isw says) the dot product of
 * x(i) and y(i), each m floats: 1 it, 2 its negative, 3 s[i] plus it,
 * 4 s[i] less it. */
static void v_vSndot(ppc_cpu *c)
{
    uint32_t n = count(iarg(c, 0)), m = count(iarg(c, 1));
    int32_t isw = iarg(c, 3);
    gaddr s = arg(c, 2);
    size_t nm = (size_t)n * m;
    float *x = gather(arg(c, 4), 1, (uint32_t)nm), *y = gather(arg(c, 5), 1, (uint32_t)nm);
    for (uint32_t i = 0; x && y && i < n; i++) {
        double d = 0;
        for (uint32_t j = 0; j < m; j++)
            d += (double)x[(size_t)i * m + j] * y[(size_t)i * m + j];
        gaddr at = s + 4 * i;
        if (isw == 1)
            wrf(at, (float)d);
        else if (isw == 2)
            wrf(at, (float)-d);
        else if (isw == 3)
            wrf(at, (float)(rdf(at) + d));
        else if (isw == 4)
            wrf(at, (float)(rdf(at) - d));
    }
    bb_host_free(x), bb_host_free(y);
    done(c);
}

/* vSrot(n, x, y, c, s): c f1 (slot 3), s f2 (slot 4). */
static void v_vSrot(ppc_cpu *c)
{
    uint32_t n = count(iarg(c, 0));
    float co = farg(c, 0), si = farg(c, 1);
    float *x = gather(arg(c, 1), 1, n), *y = gather(arg(c, 2), 1, n);
    if (x && y) {
        for (uint32_t i = 0; i < n; i++) {
            float a = x[i], b = y[i];
            x[i] = co * a + si * b;
            y[i] = co * b - si * a;
        }
        scatter(arg(c, 1), 1, n, x);
        scatter(arg(c, 2), 1, n, y);
    }
    bb_host_free(x), bb_host_free(y);
    done(c);
}

/* vSscal(n, alpha, x): alpha f1 (slot 1). */
static void v_vSscal(ppc_cpu *c)
{
    uint32_t n = count(iarg(c, 0));
    float alpha = farg(c, 0);
    float *x = gather(arg(c, 2), 1, n);
    if (x) {
        for (uint32_t i = 0; i < n; i++)
            x[i] *= alpha;
        scatter(arg(c, 2), 1, n, x);
    }
    bb_host_free(x);
    done(c);
}

static void v_vSswap(ppc_cpu *c)
{
    uint32_t n = count(iarg(c, 0));
    float *x = gather(arg(c, 1), 1, n), *y = gather(arg(c, 2), 1, n);
    if (x && y) {
        scatter(arg(c, 1), 1, n, y);
        scatter(arg(c, 2), 1, n, x);
    }
    bb_host_free(x), bb_host_free(y);
    done(c);
}

static bool is_t(uint32_t form) { return (form & 0xFF) == 'T' || (form & 0xFF) == 't'; }

/* y = alpha op(A) x + beta y, A m by n; the length of x and y as op says. */
static void gemv_common(ppc_cpu *c, bool t, int32_t m, int32_t n, float alpha, gaddr ga, gaddr gx, float beta, gaddr gy)
{
    if (m <= 0 || n <= 0)
        return;
    int32_t lx = t ? m : n, ly = t ? n : m;
    float *a = gather(ga, 1, (uint32_t)m * (uint32_t)n), *x = gather(gx, 1, (uint32_t)lx),
          *y = gather(gy, 1, (uint32_t)ly);
    if (a && x && y) {
        gemm(t, false, ly, 1, lx, alpha, a, x, beta, y);
        scatter(gy, 1, (uint32_t)ly, y);
    }
    bb_host_free(a), bb_host_free(x), bb_host_free(y);
    (void)c;
}

/* vSgemv(forma, m, n, alpha, a, x, beta, y): alpha f1 (slot 3), beta f2
 * (slot 6). */
static void v_vSgemv(ppc_cpu *c)
{
    gemv_common(c, is_t(arg(c, 0)), iarg(c, 1), iarg(c, 2), farg(c, 0), arg(c, 4), arg(c, 5), farg(c, 1), arg(c, 7));
    done(c);
}

/* vSgemx(m, n, alpha, a, x, y): y += alpha A x; vSgemtx: y += alpha A^T x. */
static void v_vSgemx(ppc_cpu *c)
{
    gemv_common(c, false, iarg(c, 0), iarg(c, 1), farg(c, 0), arg(c, 3), arg(c, 4), 1, arg(c, 5));
    done(c);
}

static void v_vSgemtx(ppc_cpu *c)
{
    gemv_common(c, true, iarg(c, 0), iarg(c, 1), farg(c, 0), arg(c, 3), arg(c, 4), 1, arg(c, 5));
    done(c);
}

/* vSgeadd / vSgesub(height, width, a, forma, b, formb, c): c = op(a) +
 * or - op(b), height by width; a "T" operand is stored width by height. */
static void geaddsub(ppc_cpu *c, bool sub)
{
    int32_t h = iarg(c, 0), w = iarg(c, 1);
    if (h <= 0 || w <= 0)
        return done(c);
    bool ta = is_t(arg(c, 3)), tb = is_t(arg(c, 5));
    uint32_t nn = (uint32_t)h * (uint32_t)w;
    float *a = gather(arg(c, 2), 1, nn), *b = gather(arg(c, 4), 1, nn), *r = bb_host_malloc(nn * sizeof *r);
    if (a && b && r) {
        for (int32_t i = 0; i < h; i++)
            for (int32_t j = 0; j < w; j++) {
                float x = ta ? a[j * h + i] : a[i * w + j], y = tb ? b[j * h + i] : b[i * w + j];
                r[i * w + j] = sub ? x - y : x + y;
            }
        scatter(arg(c, 6), 1, nn, r);
    }
    bb_host_free(a), bb_host_free(b), bb_host_free(r);
    done(c);
}

static void v_vSgeadd(ppc_cpu *c) { geaddsub(c, false); }
static void v_vSgesub(ppc_cpu *c) { geaddsub(c, true); }

/* vSgemul(l, m, n, a, forma, b, formb, matrix): matrix (l by n) = op(a)
 * (l by m) op(b) (m by n). */
static void v_vSgemul(ppc_cpu *c)
{
    int32_t l = iarg(c, 0), m = iarg(c, 1), n = iarg(c, 2);
    if (l <= 0 || m <= 0 || n <= 0)
        return done(c);
    float *a = gather(arg(c, 3), 1, (uint32_t)(l * m)), *b = gather(arg(c, 5), 1, (uint32_t)(m * n));
    float *r = bb_host_calloc((size_t)l * (size_t)n, sizeof *r);
    if (a && b && r) {
        gemm(is_t(arg(c, 4)), is_t(arg(c, 6)), l, n, m, 1, a, b, 0, r);
        scatter(arg(c, 7), 1, (uint32_t)(l * n), r);
    }
    bb_host_free(a), bb_host_free(b), bb_host_free(r);
    done(c);
}

/* vSgemm(l, m, n, a, forma, b, formb, c, alpha, beta, matrix): matrix =
 * alpha op(a) op(b) + beta c; alpha f1 (slot 8), beta f2 (slot 9). */
static void v_vSgemm(ppc_cpu *c)
{
    int32_t l = iarg(c, 0), m = iarg(c, 1), n = iarg(c, 2);
    if (l <= 0 || m <= 0 || n <= 0)
        return done(c);
    float *a = gather(arg(c, 3), 1, (uint32_t)(l * m)), *b = gather(arg(c, 5), 1, (uint32_t)(m * n)),
          *r = gather(arg(c, 7), 1, (uint32_t)(l * n));
    if (a && b && r) {
        gemm(is_t(arg(c, 4)), is_t(arg(c, 6)), l, n, m, farg(c, 0), a, b, farg(c, 1), r);
        scatter(arg(c, 10), 1, (uint32_t)(l * n), r);
    }
    bb_host_free(a), bb_host_free(b), bb_host_free(r);
    done(c);
}

/* vSgetmi(size, x): transposed in place. */
static void v_vSgetmi(ppc_cpu *c)
{
    int32_t n = iarg(c, 0);
    gaddr x = arg(c, 1);
    for (int32_t i = 0; i < n; i++)
        for (int32_t j = i + 1; j < n; j++) {
            gaddr p = x + 4 * (gaddr)(i * n + j), q = x + 4 * (gaddr)(j * n + i);
            uint32_t t = rd32(p);
            wr32(p, rd32(q));
            wr32(q, t);
        }
    done(c);
}

/* vSgetmo(height, width, x, y): y (width by height) = x^T. */
static void v_vSgetmo(ppc_cpu *c)
{
    int32_t h = iarg(c, 0), w = iarg(c, 1);
    if (h <= 0 || w <= 0)
        return done(c);
    float *x = gather(arg(c, 2), 1, (uint32_t)(h * w)), *y = bb_host_malloc((size_t)h * (size_t)w * sizeof *y);
    if (x && y) {
        for (int32_t i = 0; i < h; i++)
            for (int32_t j = 0; j < w; j++)
                y[j * h + i] = x[i * w + j];
        scatter(arg(c, 3), 1, (uint32_t)(h * w), y);
    }
    bb_host_free(x), bb_host_free(y);
    done(c);
}

/* vSgevv(l, n, a, b, m): m (l by n) = a b^T, the outer product. */
static void v_vSgevv(ppc_cpu *c)
{
    int32_t l = iarg(c, 0), n = iarg(c, 1);
    if (l <= 0 || n <= 0)
        return done(c);
    float *a = gather(arg(c, 2), 1, (uint32_t)l), *b = gather(arg(c, 3), 1, (uint32_t)n),
          *m = bb_host_malloc((size_t)l * (size_t)n * sizeof *m);
    if (a && b && m) {
        for (int32_t i = 0; i < l; i++)
            for (int32_t j = 0; j < n; j++)
                m[i * n + j] = a[i] * b[j];
        scatter(arg(c, 4), 1, (uint32_t)(l * n), m);
    }
    bb_host_free(a), bb_host_free(b), bb_host_free(m);
    done(c);
}

/* ---- vfp: four lanes of a vector float ---- */

static float vlane(const ppc_cpu *c, int v, int i)
{
    const uint8_t *b = c->vr[2 + v] + 4 * i;
    uint32_t w = (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
    float f;
    memcpy(&f, &w, 4);
    return f;
}

static uint32_t vword(const ppc_cpu *c, int v, int i)
{
    const uint8_t *b = c->vr[2 + v] + 4 * i;
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

static void vret_words(ppc_cpu *c, const uint32_t w[4])
{
    for (int i = 0; i < 4; i++) {
        c->vr[2][4 * i] = (uint8_t)(w[i] >> 24);
        c->vr[2][4 * i + 1] = (uint8_t)(w[i] >> 16);
        c->vr[2][4 * i + 2] = (uint8_t)(w[i] >> 8);
        c->vr[2][4 * i + 3] = (uint8_t)w[i];
    }
    c->pc = c->lr;
}

static void vret_floats(ppc_cpu *c, const float f[4])
{
    uint32_t w[4];
    memcpy(w, f, 16);
    vret_words(c, w);
}

static float f_rsqrt(float x) { return 1 / sqrtf(x); }
static float f_fab(float x) { return fabsf(x); }
static float f_div(float a, float b) { return a / b; }
static float f_copysign(float a, float b) { return copysignf(a, b); }

static void lanes1(ppc_cpu *c, float (*f)(float))
{
    float r[4];
    for (int i = 0; i < 4; i++)
        r[i] = f(vlane(c, 0, i));
    vret_floats(c, r);
}

static void lanes2(ppc_cpu *c, float (*f)(float, float))
{
    float r[4];
    for (int i = 0; i < 4; i++)
        r[i] = f(vlane(c, 0, i), vlane(c, 1, i));
    vret_floats(c, r);
}

#define VFP1(name, fn) static void v_##name(ppc_cpu *c) { lanes1(c, fn); }
#define VFP2(name, fn) static void v_##name(ppc_cpu *c) { lanes2(c, fn); }
VFP1(vsqrtf, sqrtf)
VFP1(vrsqrtf, f_rsqrt)
VFP1(vexpf, expf)
VFP1(vexpm1f, expm1f)
VFP1(vlogf, logf)
VFP1(vlog1pf, log1pf)
VFP1(vlogbf, logbf)
VFP1(vfabf, f_fab)
VFP1(vsinf, sinf)
VFP1(vcosf, cosf)
VFP1(vtanf, tanf)
VFP1(vasinf, asinf)
VFP1(vacosf, acosf)
VFP1(vatanf, atanf)
VFP1(vsinhf, sinhf)
VFP1(vcoshf, coshf)
VFP1(vtanhf, tanhf)
VFP1(vasinhf, asinhf)
VFP1(vacoshf, acoshf)
VFP1(vatanhf, atanhf)
VFP2(vdivf, f_div)
VFP2(vcopysignf, f_copysign) /* the first's magnitude, the second's sign */
VFP2(vnextafterf, nextafterf)
VFP2(vatan2f, atan2f) /* atan2(arg1, arg2): arg1 is y */
VFP2(vfmodf, fmodf)
VFP2(vremainderf, remainderf)
VFP2(vpowf, powf)

/* vscalbf(x, n): x 2^n, n a vector of ints; vipowf(x, n): x^n. */
static void v_vscalbf(ppc_cpu *c)
{
    float r[4];
    for (int i = 0; i < 4; i++)
        r[i] = scalbnf(vlane(c, 0, i), (int32_t)vword(c, 1, i));
    vret_floats(c, r);
}

static void v_vipowf(ppc_cpu *c)
{
    float r[4];
    for (int i = 0; i < 4; i++) {
        int32_t e = (int32_t)vword(c, 1, i);
        double x = vlane(c, 0, i), p = 1;
        uint32_t k = e < 0 ? 0u - (uint32_t)e : (uint32_t)e;
        for (double b = x; k; k >>= 1, b *= b)
            if (k & 1)
                p *= b;
        r[i] = (float)(e < 0 ? 1 / p : p);
    }
    vret_floats(c, r);
}

/* vremquof(x, y, &quo): SANE's remainder, and the quotient's low 7 bits
 * with its sign in each lane of *quo. */
static void v_vremquof(ppc_cpu *c)
{
    float r[4];
    uint32_t q[4];
    for (int i = 0; i < 4; i++) {
        int quo = 0;
        r[i] = remquof(vlane(c, 0, i), vlane(c, 1, i), &quo);
        int mag = (quo < 0 ? -quo : quo) & 0x7F;
        q[i] = (uint32_t)(quo < 0 ? -mag : mag);
    }
    gaddr p = arg(c, 0);
    for (int i = 0; p && i < 4; i++)
        wr32(p + 4 * (gaddr)i, q[i]);
    vret_floats(c, r);
}

/* vclassifyf: MathLib's classes, FP_SNAN 0, FP_QNAN 1, FP_INFINITE 2,
 * FP_ZERO 3, FP_NORMAL 4, FP_SUBNORMAL 5. */
static void v_vclassifyf(ppc_cpu *c)
{
    uint32_t r[4];
    for (int i = 0; i < 4; i++) {
        uint32_t w = vword(c, 0, i), e = (w >> 23) & 0xFF, m = w & 0x7FFFFF;
        r[i] = e == 0xFF ? (m ? ((m >> 22) & 1 ? 1 : 0) : 2) : e == 0 ? (m ? 5 : 3) : 4;
    }
    vret_words(c, r);
}

static void v_vsignbitf(ppc_cpu *c)
{
    uint32_t r[4];
    for (int i = 0; i < 4; i++)
        r[i] = vword(c, 0, i) >> 31;
    vret_words(c, r);
}

/* vtablelookup(indices, table): each lane the table's word at its index. */
static void v_vtablelookup(ppc_cpu *c)
{
    uint32_t r[4];
    gaddr t = arg(c, 0);
    for (int i = 0; i < 4; i++)
        r[i] = rd32(t + 4 * vword(c, 0, i));
    vret_words(c, r);
}

/* ---- The exports ---- */

#define X(name) { #name, v_##name }
static const ppc_export veclib_exports[] = {
    X(create_fftsetup), X(destroy_fftsetup), X(ctoz), X(ztoc),
    X(fft_zip), X(fft_zipt), X(fft_zop), X(fft_zopt), X(fft_zrip), X(fft_zript), X(fft_zrop), X(fft_zropt),
    X(fft2d_zip), X(fft2d_zipt), X(fft2d_zop), X(fft2d_zopt), X(fft2d_zrip), X(fft2d_zript), X(fft2d_zrop),
    X(fft2d_zropt),
    X(conv), X(vadd), X(vsub), X(vmul), X(vsmul), X(vsq), X(vssq), X(dotpr), X(vam),
    X(zconv), X(zvadd), X(zvsub), X(zvmul), X(zdotpr), X(zidotpr), X(zrdotpr), X(zvcma), X(zrvadd), X(zrvsub),
    X(zrvmul),
    X(cblas_sdot), X(cblas_snrm2), X(cblas_sasum), X(cblas_isamax), X(cblas_sswap), X(cblas_scopy), X(cblas_saxpy),
    X(cblas_srot), X(cblas_sscal), X(cblas_sgemv), X(cblas_sgemm), X(SetBLASParamErrorProc),
    X(vMultVecMat_4x4), X(vMultMatVec_4x4), X(vMultMatMat_4x4), X(vMultVecMat_8x8), X(vMultMatVec_8x8),
    X(vMultMatMat_8x8), X(vMultVecMat_16x16), X(vMultMatVec_16x16), X(vMultMatMat_16x16), X(vMultVecMat_32x32),
    X(vMultMatVec_32x32), X(vMultMatMat_32x32),
    X(vIsamax), X(vIsamin), X(vIsmax), X(vIsmin), X(vSasum), X(vSsum), X(vSaxpy), X(vScopy), X(vSdot), X(vSnaxpy),
    X(vSndot), X(vSnrm2), X(vSnorm2), X(vSrot), X(vSscal), X(vSswap), X(vSyax), X(vSzaxpy), X(vSgemv), X(vSgemx),
    X(vSgemtx), X(vSgeadd), X(vSgesub), X(vSgemul), X(vSgemm), X(vSgetmi), X(vSgetmo), X(vSgevv),
    X(vdivf), X(vsqrtf), X(vrsqrtf), X(vexpf), X(vexpm1f), X(vlogf), X(vlog1pf), X(vlogbf), X(vscalbf), X(vfabf),
    X(vcopysignf), X(vnextafterf), X(vclassifyf), X(vsignbitf), X(vsinf), X(vcosf), X(vtanf), X(vasinf), X(vacosf),
    X(vatanf), X(vatan2f), X(vsinhf), X(vcoshf), X(vtanhf), X(vasinhf), X(vacoshf), X(vatanhf), X(vfmodf),
    X(vremainderf), X(vremquof), X(vipowf), X(vpowf), X(vtablelookup),
};
#undef X

void (*veclib_export_fn(const char *name))(ppc_cpu *)
{
    for (unsigned i = 0; i < sizeof veclib_exports / sizeof veclib_exports[0]; i++)
        if (!strcmp(veclib_exports[i].name, name))
            return veclib_exports[i].fn;
    for (unsigned i = 0; i < veclib_int_export_count; i++)
        if (!strcmp(veclib_int_exports[i].name, name))
            return veclib_int_exports[i].fn;
    return NULL;
}

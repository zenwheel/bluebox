/*
 * The two inverse transforms QDesign's decoders use, in place of
 * libavutil's tx: a radix-2 complex FFT, and the complex-to-real
 * transform made from one half its length.
 *
 * This file is part of Blue Box's FFDecoders target, which is licensed
 * under the GNU Lesser General Public License 2.1 or later (see
 * COPYING.LGPLv2.1).
 */
#include "compat.h"

struct ff_tx {
    int n;               /* complex points of the FFT */
    int real;            /* a complex-to-real transform of 2n points */
    float scale;
    AVComplexFloat *tw;  /* e^(2 pi i k / n), k < n / 2 */
    AVComplexFloat *rtw; /* e^(2 pi i k / 2n), k < n (real transforms) */
    AVComplexFloat *z;   /* the real transform's half-length input */
};

ff_tx *ff_tx_new(int order, int real, float scale)
{
    if (order < 2 || order > 16)
        return NULL;
    ff_tx *t = calloc(1, sizeof *t);
    if (!t)
        return NULL;
    t->real = real;
    t->n = real ? 1 << (order - 1) : 1 << order;
    t->scale = scale;
    t->tw = malloc(sizeof *t->tw * (size_t)(t->n / 2 + 1));
    if (real) {
        t->rtw = malloc(sizeof *t->rtw * (size_t)t->n);
        t->z = malloc(sizeof *t->z * (size_t)t->n);
    }
    if (!t->tw || (real && (!t->rtw || !t->z))) {
        ff_tx_free(&t);
        return NULL;
    }
    for (int k = 0; k <= t->n / 2; k++) {
        t->tw[k].re = (float)cos(2 * M_PI * k / t->n);
        t->tw[k].im = (float)sin(2 * M_PI * k / t->n);
    }
    for (int k = 0; real && k < t->n; k++) {
        t->rtw[k].re = (float)cos(M_PI * k / t->n);
        t->rtw[k].im = (float)sin(M_PI * k / t->n);
    }
    return t;
}

/* out[j] = sum over k of in[k] e^(2 pi i j k / n), unscaled. */
static void fft(const ff_tx *t, AVComplexFloat *out, const AVComplexFloat *in)
{
    int n = t->n, bits = av_log2((unsigned)n);
    for (int k = 0; k < n; k++) {
        unsigned r = 0;
        for (int b = 0; b < bits; b++)
            r |= ((unsigned)k >> b & 1) << (bits - 1 - b);
        out[r] = in[k];
    }
    for (int len = 2; len <= n; len <<= 1) {
        int half = len / 2, step = n / len;
        for (int s = 0; s < n; s += len)
            for (int k = 0; k < half; k++) {
                AVComplexFloat w = t->tw[k * step], *a = &out[s + k], *b = &out[s + k + half];
                float re = b->re * w.re - b->im * w.im, im = b->re * w.im + b->im * w.re;
                b->re = a->re - re;
                b->im = a->im - im;
                a->re += re;
                a->im += im;
            }
    }
}

void ff_tx_run(ff_tx *t, void *out, void *in)
{
    if (!t->real) {
        fft(t, out, in);
        return;
    }
    /* x[j] = scale * sum over k < 2n of X[k] e^(2 pi i j k / 2n), X[2n - k]
     * being X[k]'s conjugate and X[0] and X[n] real: the even points are
     * the inverse FFT of E[k] = X[k] + conj(X[n - k]), the odd ones of
     * O[k] = (X[k] - conj(X[n - k])) e^(pi i k / n); one FFT of E + iO
     * gives both, x[2j] its real parts and x[2j + 1] its imaginary. */
    AVComplexFloat *X = in;
    int n = t->n;
    X[0].im = 0;
    X[n].im = 0;
    for (int k = 0; k < n; k++) {
        AVComplexFloat a = X[k], b = { X[n - k].re, -X[n - k].im };
        AVComplexFloat e = { a.re + b.re, a.im + b.im }, d = { a.re - b.re, a.im - b.im };
        AVComplexFloat w = t->rtw[k];
        AVComplexFloat o = { d.re * w.re - d.im * w.im, d.re * w.im + d.im * w.re };
        t->z[k].re = (e.re - o.im) * t->scale;
        t->z[k].im = (e.im + o.re) * t->scale;
    }
    fft(t, out, t->z);
}

void ff_tx_free(ff_tx **t)
{
    if (!*t)
        return;
    free((*t)->tw);
    free((*t)->rtw);
    free((*t)->z);
    free(*t);
    *t = NULL;
}

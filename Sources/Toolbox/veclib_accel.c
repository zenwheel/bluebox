/*
 * vecLib's batches on the host's Accelerate (macOS): veclib.c gathers a
 * routine's operands into host floats and calls these, which are kept
 * apart from the Toolbox's headers (Accelerate brings Carbon's error
 * names with it).  Each is the vDSP or CBLAS routine Mac OS 9's grew
 * into, on dense arrays.
 */
#ifdef __APPLE__
#define ACCELERATE_NEW_LAPACK 1
#include <Accelerate/Accelerate.h>

#include "veclib_accel.h"

/* One setup, grown to the largest size asked for. */
BB_HOST static FFTSetup setup;
BB_HOST static uint32_t setup_log2n;

static FFTSetup fft_setup(uint32_t log2n)
{
    if (!setup || log2n > setup_log2n) {
        if (setup)
            vDSP_destroy_fftsetup(setup);
        setup_log2n = log2n > 10 ? log2n : 10;
        setup = vDSP_create_fftsetup(setup_log2n, kFFTRadix2);
    }
    return setup;
}

static FFTDirection direction(int32_t dir) { return dir > 0 ? kFFTDirection_Forward : kFFTDirection_Inverse; }

void vh_fft_zip(float *re, float *im, uint32_t log2n, int32_t dir)
{
    DSPSplitComplex z = { re, im };
    vDSP_fft_zip(fft_setup(log2n), &z, 1, log2n, direction(dir));
}

void vh_fft_zrip(float *re, float *im, uint32_t log2n, int32_t dir)
{
    DSPSplitComplex z = { re, im };
    vDSP_fft_zrip(fft_setup(log2n), &z, 1, log2n, direction(dir));
}

void vh_conv(const float *a, const float *f, float *r, uint32_t nr, uint32_t nf) { vDSP_conv(a, 1, f, 1, r, 1, nr, nf); }

void vh_binary(int op, const float *a, const float *b, float *r, uint32_t n)
{
    if (op == 0)
        vDSP_vadd(a, 1, b, 1, r, 1, n);
    else if (op == 1)
        vDSP_vsub(a, 1, b, 1, r, 1, n); /* b - a: vDSP's order */
    else
        vDSP_vmul(a, 1, b, 1, r, 1, n);
}

void vh_vsmul(float *a, float k, uint32_t n) { vDSP_vsmul(a, 1, &k, a, 1, n); }

void vh_squares(float *a, uint32_t n, bool sgn)
{
    if (sgn)
        vDSP_vssq(a, 1, a, 1, n);
    else
        vDSP_vsq(a, 1, a, 1, n);
}

float vh_dotpr(const float *a, const float *b, uint32_t n)
{
    float r = 0;
    vDSP_dotpr(a, 1, b, 1, &r, n);
    return r;
}

void vh_vam(float *a, const float *b, const float *m, uint32_t n) { vDSP_vam(a, 1, b, 1, m, 1, a, 1, n); }

void vh_zconv(const float *ar, const float *ai, const float *fr, const float *fi, float *rr, float *ri, uint32_t nr,
              uint32_t nf)
{
    DSPSplitComplex A = { (float *)ar, (float *)ai }, F = { (float *)fr, (float *)fi }, C = { rr, ri };
    vDSP_zconv(&A, 1, &F, 1, &C, 1, nr, nf);
}

void vh_zbinary(int op, float *ar, float *ai, const float *br, const float *bi, uint32_t n, int32_t conj)
{
    DSPSplitComplex A = { ar, ai }, B = { (float *)br, (float *)bi };
    if (op == 0)
        vDSP_zvadd(&A, 1, &B, 1, &A, 1, n);
    else if (op == 1)
        vDSP_zvsub(&A, 1, &B, 1, &A, 1, n);
    else
        vDSP_zvmul(&A, 1, &B, 1, &A, 1, n, conj < 0 ? -1 : 1);
}

void vh_zdot(bool conj, const float *ar, const float *ai, const float *br, const float *bi, uint32_t n, float *rr,
             float *ri)
{
    DSPSplitComplex A = { (float *)ar, (float *)ai }, B = { (float *)br, (float *)bi }, C = { rr, ri };
    if (conj)
        vDSP_zidotpr(&A, 1, &B, 1, &C, n);
    else
        vDSP_zdotpr(&A, 1, &B, 1, &C, n);
}

void vh_zrdotpr(const float *ar, const float *ai, const float *b, uint32_t n, float *rr, float *ri)
{
    DSPSplitComplex A = { (float *)ar, (float *)ai }, C = { rr, ri };
    vDSP_zrdotpr(&A, 1, b, 1, &C, n);
}

void vh_zvcma(const float *ar, const float *ai, const float *br, const float *bi, float *mr, float *mi, uint32_t n)
{
    DSPSplitComplex A = { (float *)ar, (float *)ai }, B = { (float *)br, (float *)bi }, C = { mr, mi };
    vDSP_zvcma(&A, 1, &B, 1, &C, 1, &C, 1, n);
}

void vh_zrbinary(int op, float *ar, float *ai, const float *b, uint32_t n)
{
    DSPSplitComplex A = { ar, ai };
    if (op == 0)
        vDSP_zrvadd(&A, 1, b, 1, &A, 1, n);
    else if (op == 1)
        vDSP_zrvsub(&A, 1, b, 1, &A, 1, n);
    else
        vDSP_zrvmul(&A, 1, b, 1, &A, 1, n);
}

float vh_sdot(int32_t n, const float *x, const float *y) { return cblas_sdot(n, x, 1, y, 1); }
float vh_snrm2(int32_t n, const float *x) { return cblas_snrm2(n, x, 1); }
float vh_sasum(int32_t n, const float *x) { return cblas_sasum(n, x, 1); }
void vh_saxpy(int32_t n, float alpha, const float *x, float *y) { cblas_saxpy(n, alpha, x, 1, y, 1); }
void vh_srot(int32_t n, float *x, float *y, float c, float s) { cblas_srot(n, x, 1, y, 1, c, s); }

void vh_sgemm(bool ta, bool tb, int32_t m, int32_t n, int32_t k, float alpha, const float *a, const float *b,
              float beta, float *c)
{
    cblas_sgemm(CblasRowMajor, ta ? CblasTrans : CblasNoTrans, tb ? CblasTrans : CblasNoTrans, m, n, k, alpha, a,
                ta ? m : k, b, tb ? k : n, beta, c, n);
}
#endif

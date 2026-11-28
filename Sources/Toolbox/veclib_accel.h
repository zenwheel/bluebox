/* vecLib's batches on Accelerate (veclib_accel.c), macOS only. */
#ifndef TOOLBOX_VECLIB_ACCEL_H
#define TOOLBOX_VECLIB_ACCEL_H

#include <stdbool.h>
#include <stdint.h>

void vh_fft_zip(float *re, float *im, uint32_t log2n, int32_t dir);
void vh_fft_zrip(float *re, float *im, uint32_t log2n, int32_t dir);
void vh_conv(const float *a, const float *f, float *r, uint32_t nr, uint32_t nf);
void vh_binary(int op, const float *a, const float *b, float *r, uint32_t n);
void vh_vsmul(float *a, float k, uint32_t n);
void vh_squares(float *a, uint32_t n, bool sgn);
float vh_dotpr(const float *a, const float *b, uint32_t n);
void vh_vam(float *a, const float *b, const float *m, uint32_t n);
void vh_zconv(const float *ar, const float *ai, const float *fr, const float *fi, float *rr, float *ri, uint32_t nr,
              uint32_t nf);
void vh_zbinary(int op, float *ar, float *ai, const float *br, const float *bi, uint32_t n, int32_t conj);
void vh_zdot(bool conj, const float *ar, const float *ai, const float *br, const float *bi, uint32_t n, float *rr,
             float *ri);
void vh_zrdotpr(const float *ar, const float *ai, const float *b, uint32_t n, float *rr, float *ri);
void vh_zvcma(const float *ar, const float *ai, const float *br, const float *bi, float *mr, float *mi, uint32_t n);
void vh_zrbinary(int op, float *ar, float *ai, const float *b, uint32_t n);
float vh_sdot(int32_t n, const float *x, const float *y);
float vh_snrm2(int32_t n, const float *x);
float vh_sasum(int32_t n, const float *x);
void vh_saxpy(int32_t n, float alpha, const float *x, float *y);
void vh_srot(int32_t n, float *x, float *y, float c, float s);
void vh_sgemm(bool ta, bool tb, int32_t m, int32_t n, int32_t k, float alpha, const float *a, const float *b,
              float beta, float *c);

#endif

/*
 * Optional GPU acceleration for the ShrinkWrap 40-bit RC4 key search.  The
 * work is branch-free and uniform (one RC4 key schedule and a few bytes of
 * known-plaintext check per key), which suits a GPU well.  macOS runs it as a
 * Metal compute kernel (diskcrypt_metal.m); Linux as a GLES compute shader
 * (diskcrypt_glcompute.c).  When no usable GPU is present the caller falls
 * back to the CPU search, so these are never required.
 */
#ifndef FORKSTORE_DISKCRYPT_GPU_H
#define FORKSTORE_DISKCRYPT_GPU_H

#include <stdbool.h>
#include <stdint.h>

/* Whether a GPU key search is available on this system right now. */
bool diskcrypt_gpu_available(void);

/* Run the master-directory-block filter over the keys [start, start+count) on
 * the GPU.  `probe` is `probe_len` bytes of ciphertext at the MDB, whose RC4
 * keystream position is `skip` (so a thread does the key schedule, skips that
 * far, decrypts the probe and checks it).  Keys that pass are written, five
 * bytes each, to `out_keys` (up to max_out); the caller confirms each with a
 * full decode.  Returns how many passed (capped at max_out), or -1 on error.
 * The GPU does only the cheap filter; the exact-key confirmation stays on the
 * CPU, as the filter is the same mdb_plausible the CPU search uses. */
int diskcrypt_gpu_search(const uint8_t *probe, uint32_t probe_len, uint32_t skip, uint64_t start, uint64_t count,
                         uint8_t *out_keys, int max_out);

/* The bytes of the MDB the filter needs (it reads up to offset 0x2C). */
#define DISKCRYPT_GPU_PROBE_LEN 0x30

#endif

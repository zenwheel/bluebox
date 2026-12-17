/*
 * Small cryptographic primitives for recovering old encrypted archives and
 * disk images: MD5 (RFC 1321) and RC4 (the RSADSI stream cipher).  These are
 * here for ShrinkWrap's "RSA Crypt" 40-bit images, not for anything that must
 * be secure; they are deliberately plain and self-contained.
 */
#ifndef FORKSTORE_DISKCRYPT_H
#define FORKSTORE_DISKCRYPT_H

#include <stddef.h>
#include <stdint.h>

/* MD5 of a message, into a 16-byte digest. */
void md5(const uint8_t *msg, size_t len, uint8_t digest[16]);

/* RC4 keyed by key[keylen], producing keystream bytes.  rc4_init sets up the
 * state; rc4_crypt XORs the keystream over data in place (so decrypt and
 * encrypt are the same call); rc4_skip discards keystream bytes (to start at
 * a position without touching the data before it). */
typedef struct {
    uint8_t s[256];
    uint8_t i, j;
} rc4_state;
void rc4_init(rc4_state *st, const uint8_t *key, size_t keylen);
void rc4_skip(rc4_state *st, size_t n);
void rc4_crypt(rc4_state *st, uint8_t *data, size_t len);

#endif

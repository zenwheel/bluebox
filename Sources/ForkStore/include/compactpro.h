/*
 * Compact Pro (.cpt) archives: reading the catalog, and verifying a
 * candidate password in process so --brute-force need not spawn a tool
 * per guess.
 *
 * Why this is here at all: no open tool opens an encrypted Compact Pro
 * archive.  The Unarchiver (XADMaster) only notes "bit 0 means
 * encryption" and skips the file; macutils' macunpack prints "password
 * protected, skipping file"; the Rust compact-pro crate returns
 * UnsupportedFeature.  So lsar can neither flag a Compact Pro member as
 * encrypted nor test a password against it, and Blue Box's old path
 * (shelling out to lsar for each candidate) could not have worked.  Blue
 * Box reads the catalog itself instead, finds the encrypted members, and
 * checks a candidate against the archive's own CRC.
 *
 * Compact Pro's cipher was never published, so Blue Box models it (see
 * compactpro.c).  Verification is gated on the member's stored CRC-32
 * over its expanded forks: a candidate is accepted only when the bytes it
 * produces check out.  A model that does not match some real archive can
 * therefore only fail to find a password, never accept a wrong one — the
 * same no-false-promise rule the StuffIt X (AES) refusal follows.
 */
#ifndef FORKSTORE_COMPACTPRO_H
#define FORKSTORE_COMPACTPRO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* CRC-32 as Compact Pro computes it (the IEEE/zlib polynomial 0xEDB88320,
 * the register preset to all ones, no final complement — "CRC-32/JAMCRC").
 * Carried on from `seed` so forks can be run one after another; start a
 * fresh sum with CPT_CRC_INIT. */
#define CPT_CRC_INIT 0xFFFFFFFFu
uint32_t cpt_crc32(uint32_t seed, const uint8_t *data, size_t len);

/* What a parse found, for the importer's decisions. */
typedef struct {
    bool is_compactpro;  /* the file is a Compact Pro archive we could read */
    int entries;         /* file members (folders not counted) */
    int encrypted;       /* members with the encryption flag set */
} cpt_info;

/* Read the archive's catalog.  False (and a zeroed cpt_info) when the
 * bytes are not a Compact Pro archive or the catalog does not parse. */
bool cpt_parse(const uint8_t *data, size_t len, cpt_info *out);

/* Whether `password` opens the archive, by the archive's own CRC:
 *   1  the password is right (an encrypted member checked out)
 *   0  the password is wrong (a member was tested and did not check out)
 *  -1  can't tell from this archive (no testable encrypted member: the
 *      only encrypted members use the LZH coding Blue Box does not model,
 *      or there are none) — the caller should stop, not keep guessing.
 * Nothing is written anywhere; the password is used and dropped. */
int cpt_verify_password(const uint8_t *data, size_t len, const char *password);

#endif

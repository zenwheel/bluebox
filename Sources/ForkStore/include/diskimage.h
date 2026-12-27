/*
 * Disk images and read-only HFS volumes (host side).
 *
 * diskimage_decode turns a disk image file into the raw bytes of its HFS
 * volume.  Supported containers: Disk Copy 4.2, and Disk Copy 5's
 * compressed ('dCmp') images; Disk Copy 6 NDIF (stored,
 * zero, KenCode, ADC and DART-coded chunks, and ShrinkWrap 3's StuffIt V2
 * and LZS221), self-mounting images (.smi) among them, whole or in
 * segments; UDIF (.dmg, whole or in segments: stored, zero,
 * ADC, zlib, bzip2, LZFSE and LZMA chunks); DART (stored, fast and best);
 * raw volumes; and Apple partition maps (CD-ROMs) and GUID partition
 * tables within any of them.
 */
#ifndef FORKSTORE_DISKIMAGE_H
#define FORKSTORE_DISKIMAGE_H

#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "forks.h"

/* What a file looks like as a disk image, judged from its forks. */
typedef enum {
    DISK_NONE = 0,
    DISK_RAW,      /* volume at offset 0 (or behind a partition map) */
    DISK_DC42,     /* DiskCopy 4.2 */
    DISK_NDIF,     /* Disk Copy 6 ('bcem' resource), and self-mounting images */
    DISK_UDIF,     /* .dmg: a 'koly' trailer */
    DISK_DART,     /* Apple's Disk Archive/Retrieval Tool */
    DISK_DC5,      /* Disk Copy 5's compressed images ('dCmp') */
} disk_kind;

/* Whether a data fork ends in a UDIF ('koly') trailer. */
bool diskimage_udif_trailer(const uint8_t *d, size_t n);

disk_kind diskimage_detect(const mac_file *f);
/* Whether a file is a Disk Copy 6 image (its chunk map, 'bcem', in its
 * resource fork): its data fork can begin like a bare volume, the first
 * chunk stored as it is, and still be compressed after. */
bool diskimage_is_ndif(const char *path);
/* A raw image's volume (bare, or the first HFS partition of a partition
 * map), found in place: its offset and length.  False if it isn't one. */
bool diskimage_locate_raw(const uint8_t *d, size_t n, size_t *off, size_t *len);
/* The same for a file mapped as it is, which only a plain volume (or a
 * partition map) can be read from in place: false for the kinds that must
 * be decoded (a .dmg, Disk Copy 4.2, DART). */
bool diskimage_plain_volume(const uint8_t *d, size_t n, size_t *off, size_t *len);
/* Whether a file's first bytes (148 or more) are a DART header whose
 * blocks add up to its length; typed: it is 'DMdf'/'DART', so its size
 * may be an unusual one and the file longer. */
bool diskimage_dart_header(const uint8_t *head, size_t headlen, uint64_t filelen, bool typed);
/* What a disk that holds no Mac volume holds instead, when it is a kind
 * that is known ("an MS-DOS (FAT) disk", "a ProDOS (Apple II) disk", ...),
 * else NULL. */
const char *diskimage_other_volume(const uint8_t *d, size_t n);

/* A Lisa volume (lisafs.c): its name, if d holds one. */
bool lisafs_volume(const uint8_t *d, size_t n, char name[33]);
/* Its folders and files, with their data (bb_malloc'd), read from the
 * blocks alone: a file whose map goes on past its leader block (more
 * than ten runs of blocks; the rest is found through the tags) comes out
 * short, partial set.  Dates are the Lisa's (seconds from 1901).  Free
 * with lisafs_free. */
typedef struct {
    char name[33];       /* the Lisa's characters (MacRoman, near enough) */
    uint16_t id, parent; /* parent: a folder's id, 0 the top */
    bool dir, partial;
    uint32_t size, created, modified;
    uint8_t *data;
} lisa_entry;
bool lisafs_list(const uint8_t *d, size_t n, lisa_entry **out, size_t *count, char *err, size_t errlen);
void lisafs_free(lisa_entry *e, size_t count);
/* A segmented image (a .dmg in parts, "Name.002.dmgpart" and on, or Disk
 * Copy 6's): its parts, found beside it by what they say of themselves.
 * Returns 0 if f (read from path) is no part of one, -1 with err naming
 * the missing parts, or 1 with paths (count of them, in order; freed with
 * diskimage_segments_free) and num, f's own place among them. */
int diskimage_segments(const char *path, const mac_file *f, char ***paths, uint32_t *num, uint32_t *count,
                       char *err, size_t errlen);
/* The same from a file's path alone, reading only what tells. */
int diskimage_segment_paths(const char *path, char ***paths, uint32_t *num, uint32_t *count, char *err,
                            size_t errlen);
void diskimage_segments_free(char **paths, uint32_t count);
/* f, the first part of a segmented image, with the other parts' data
 * joined on, as one image to decode: 1 joined, 0 not segmented, -1 failed
 * (err says why: a part missing or unreadable), 2 f is a later part (err
 * names the first, which reads it). */
int diskimage_join_segments(const char *path, mac_file *f, char *err, size_t errlen);
/* Decode to the raw HFS volume (malloc'd). */
bool diskimage_decode(const mac_file *f, uint8_t **vol, size_t *len, char *err, size_t errlen);

/* ---- ShrinkWrap "RSA Crypt" (40-bit RC4) ---- */
/* ShrinkWrap 3's images can be encrypted with a 40-bit RC4 key = the first
 * five bytes of MD5(password).  diskimage_decode refuses an encrypted image;
 * these recover one when the password is known, or by searching its 40-bit
 * key (for one's own forgotten archives).  40-bit is genuinely weak, but the
 * key space is 2^40, so a search is heavy: it is opt-in, bounded and
 * cancellable.  Never used for sound ciphers (StuffIt X's AES). */

/* Whether an NDIF image is encrypted ('bcem' marks it). */
bool diskimage_ndif_encrypted(const mac_file *f);
/* The five-byte RC4 key a password gives. */
void diskimage_ndif_key(const char *password, uint8_t key[5]);
/* Decode an image, decrypting with a five-byte key when it is encrypted
 * (key NULL, or an unencrypted image: the same as diskimage_decode).  The
 * exact keystream framing is confirmed against the volume, so a wrong key or
 * password fails rather than returning garbage. */
bool diskimage_decode_key(const mac_file *f, const uint8_t *key, uint8_t **vol, size_t *len, char *err, size_t errlen);

/* How a key search is bounded and watched. */
typedef struct {
    volatile sig_atomic_t *cancel; /* non-NULL: set to 1 to stop the search */
    unsigned long long max_keys;   /* 0: the whole 2^40 space; else a bound */
    int threads;                   /* 0: one per processor */
    void (*progress)(void *ctx, unsigned long long tried); /* called now and then, per thread */
    void *ctx;
} diskimage_brute;
/* Search an encrypted NDIF image's 40-bit key by HFS known-plaintext.  1 and
 * the key (and the decoded volume) on success, 0 if the bound was reached
 * with no match, 2 if cancelled, -1 on error (err set). */
int diskimage_bruteforce_ndif(const mac_file *f, const diskimage_brute *bp, uint8_t key[5], uint8_t **vol, size_t *len,
                              char *err, size_t errlen);

/* The decompressors (diskcodec.c): each writes at most outlen bytes and
 * returns how many, -1 for damaged data, or DISK_CODEC_UNAVAILABLE when the
 * library it needs isn't on this system. */
#define DISK_CODEC_UNAVAILABLE (-2)
/* Apple Data Compression (NDIF chunk type 0x83, UDIF's 0x80000004). */
long adc_decompress(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen);
/* KenCode (NDIF 0x80): LZ77 with Disk Copy's fixed variable-length codes. */
long kencode_decompress(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen);
/* DART's fast (RLE of 16-bit words; NDIF 0x81) and best (LZHUF; NDIF 0x82). */
long dart_rle_decompress(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen);
long dart_lzh_decompress(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen);
/* ShrinkWrap 3's, whose decompressors its images carry as 'Dcmp'
 * resources: "StuffIt V2" (NDIF 0xF0: LZ77 and Huffman codes, in blocks)
 * and "LZS221" (NDIF 0xE0: Stac's LZS). */
long sitv2_decompress(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen);
long lzs_decompress(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen);
/* Disk Copy 5's ('dCmp' files): counted runs of bytes stored and of one
 * byte repeated, alternately. */
long dc5_decompress(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen);
/* UDIF's: zlib (linked), bzip2, LZFSE and LZMA/xz (the system's). */
long zlib_decompress(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen);
long bzip2_decompress(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen);
long lzfse_decompress(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen);
long lzma_decompress(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen);

typedef struct hfs_volume hfs_volume;

typedef struct {
    uint32_t cnid;
    uint32_t parent;       /* parent directory ID (1 for the root folder itself) */
    bool is_dir;
    uint8_t name[256];     /* Pascal string, MacRoman (HFS+ names converted from Unicode) */
    uint8_t finder_info[32]; /* FInfo+FXInfo (files) or DInfo+DXInfo (folders) */
    uint32_t create_date, modify_date;
    uint32_t data_len, rsrc_len;
    uint8_t data_ext[12], rsrc_ext[12]; /* HFS: first extent records */
    uint8_t data_fork[80], rsrc_fork[80]; /* HFS+: fork data records */
} hfs_entry;

/* What a volume's master directory block (or HFS+ volume header) says of
 * it, as the File Manager's volume control block keeps it. */
typedef struct {
    uint16_t signature;     /* 'BD' HFS, 0xD2D7 MFS, 'H+' or 'HX' */
    uint16_t attributes;    /* bit 7 locked by hardware, 8 unmounted cleanly, 15 locked by software */
    uint32_t create_date, modify_date, backup_date;
    uint32_t block_size, total_blocks, free_blocks;
    uint32_t first_block;   /* allocation block 0's (HFS) or 2's (MFS) 512-byte sector */
    uint32_t clump_size, next_cnid, write_count;
    uint32_t file_count, dir_count; /* the whole volume's */
    uint16_t root_files, root_dirs;
    uint8_t finder_info[32];
} hfs_volinfo;

/* Open a volume held in memory (the buffer must outlive the volume): HFS,
 * HFS+ or HFSX, the last two bare or inside an HFS wrapper, or MFS. */
hfs_volume *hfs_open(const uint8_t *vol, size_t len, char *err, size_t errlen);
void hfs_close(hfs_volume *v);
/* Volume name as a Pascal string (MacRoman); for HFS+, after hfs_list. */
const uint8_t *hfs_volume_name(const hfs_volume *v);
const hfs_volinfo *hfs_volume_info(const hfs_volume *v);
/* Every catalog entry (files and folders), in catalog order. */
bool hfs_list(hfs_volume *v, hfs_entry **entries, size_t *count, char *err, size_t errlen);
/* Read one fork of a file. */
bool hfs_read_fork(hfs_volume *v, const hfs_entry *e, bool rsrc, uint8_t **buf, size_t *len,
                   char *err, size_t errlen);

/* Copy every file out into a host folder (made already) standing for the
 * root: folders as folders, files as AppleDouble pairs, '/' in a name as
 * ':'.  keep (if any) is asked with each file's path under root; note is
 * told of a file that could not be read, which is skipped. */
typedef bool (*hfs_keep_fn)(void *ctx, const char *relpath);
typedef void (*hfs_note_fn)(void *ctx, const char *message);
bool hfs_extract(hfs_volume *v, const char *root, hfs_keep_fn keep, hfs_note_fn note, void *ctx, char *err,
                 size_t errlen);

/* ---- Writing an HFS volume ---- */

/* One file or folder of a volume to build.  IDs are the caller's (16 and
 * up, unique); the root folder is 2 and is not listed. */
typedef struct {
    uint32_t cnid, parent;
    bool is_dir;
    uint8_t name[32];        /* Pascal, MacRoman, at most 31 */
    uint8_t finder_info[32]; /* FInfo+FXInfo or DInfo+DXInfo */
    uint32_t create_date, modify_date;
    const uint8_t *data, *rsrc;
    uint32_t data_len, rsrc_len;
} hfs_build_entry;

typedef struct {
    uint8_t name[28];        /* Pascal, at most 27 */
    uint32_t size;           /* the disk's bytes; the volume fills it */
    uint32_t block_size;     /* allocation block size, or 0 for the smallest that fits */
    uint32_t create_date, modify_date, backup_date, write_count;
    uint16_t attributes;     /* the locked bits kept; "unmounted cleanly" is set */
    uint8_t finder_info[32];
    /* Catalog order of two names (Pascal strings): HFS's, without regard
     * to case.  NULL uses hfs_name_compare (the Macintosh collating order). */
    int (*compare)(const uint8_t *a, const uint8_t *b);
} hfs_build_params;

/* An HFS volume holding the entries, as a disk of params->size bytes
 * (malloc'd).  False when they don't fit (err says so). */
bool hfs_build(const hfs_build_params *params, const hfs_build_entry *entries, size_t count, uint8_t **out,
               char *err, size_t errlen);

/* A host folder as an HFS volume image (malloc'd, freed with bb_free): files as
 * AppleDouble (or native forks) say, folders as folders; `volume` names the
 * disk.  `files` (if any) gets the entries' count.  False with err set when a
 * name is too long for HFS (31 characters) or the folder is too big (2 GB). */
bool hfs_pack_folder(const char *root, const char *volume, uint8_t **out, size_t *out_len, size_t *files,
                     char *err, size_t errlen);

#endif

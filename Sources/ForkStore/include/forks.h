/*
 * Host-side file forks: AppleDouble (the format we write), MacBinary (import
 * only), and the resource fork format itself (parsing and decompression).
 *
 * Everything here works on host memory buffers; nothing touches guest memory.
 */
#ifndef FORKS_H
#define FORKS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A file's two forks plus Finder info, held in host memory. */
typedef struct {
    uint8_t *data;
    size_t data_len;
    uint8_t *rsrc;
    size_t rsrc_len;
    uint8_t finder_info[32]; /* FInfo + FXInfo, big-endian as on disk */
    bool has_finder_info;
    char name[64];           /* Mac name (MacRoman), when known */
    uint32_t create_date, modify_date; /* Mac epoch seconds; 0 if unknown */
    uint8_t comment[200];    /* the Finder's comment (MacRoman), as the desktop database holds it */
    uint8_t comment_len;
} mac_file;

void mac_file_free(mac_file *f);

static inline uint32_t mac_file_type(const mac_file *f)
{
    const uint8_t *p = f->finder_info;
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static inline uint32_t mac_file_creator(const mac_file *f)
{
    const uint8_t *p = f->finder_info + 4;
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* ---- MacBinary (I, II, III) ---- */

/* True if buf looks like a MacBinary header. */
bool macbinary_detect(const uint8_t *buf, size_t len);
/* Parse a whole MacBinary file. Returns false with err set on failure. */
bool macbinary_parse(const uint8_t *buf, size_t len, mac_file *out, char *err, size_t errlen);
/* A classic file (its forks and Finder info) as MacBinary III, the inverse
 * of macbinary_parse; f->name is the Mac name.  bb_malloc'd, caller frees. */
uint8_t *macbinary_encode(const mac_file *f, size_t *len_out);
/* Read a classic file (data fork + "._" sidecar, or its own forks) and
 * write it whole as one MacBinary III file at out.  False (err set) if it
 * has no classic side or could not be read or written. */
bool macbinary_write(const char *src, const char *out, char *err, size_t errlen);

/* ---- AppleDouble ----
 * A file "foo" stores its data fork in "foo" and everything else (resource
 * fork, Finder info, dates) in the sidecar "._foo" next to it. */

/* Path of the sidecar for a data-fork path. Caller frees. */
char *appledouble_sidecar_path(const char *path);
/* Read both forks.  Without a sidecar, the file's own Finder info and
 * resource fork (macOS extended attributes), else an empty resource fork. */
bool appledouble_read(const char *path, mac_file *out, char *err, size_t errlen);
/* Everything but the data fork (left empty): the Finder info and the
 * resource fork, from the sidecar or the file's own. */
bool appledouble_read_meta(const char *path, mac_file *out);
/* What listing a folder of programs needs of a file, read without its
 * forks: the Finder info, the resource fork's length and the types of its
 * resources, from the map alone (rsrc_ok: the map is sound; rsrc_parse
 * also checks each resource's length, in the data).  sidecar: whether
 * "._" + name exists (a folder's listing says), else the file's own forks
 * are read.  False where appledouble_read would fail on the sidecar.  Free
 * with mac_file_summary_free. */
typedef struct {
    uint8_t finder_info[32];
    bool has_finder_info;
    size_t rsrc_len;
    bool rsrc_ok;
    uint32_t *types;
    size_t ntypes;
} mac_file_summary;
bool appledouble_read_summary(const char *path, bool sidecar, mac_file_summary *out);
void mac_file_summary_free(mac_file_summary *s);
/* The file's own Finder info (macOS), and whether it has any typed Finder
 * info or resource fork of its own. */
bool appledouble_native_finder_info(const char *path, uint8_t out[32]);
bool appledouble_has_native(const char *path);
/* Write both forks atomically (temp file + rename).  A lock kept in the
 * sidecar (below) stays. */
bool appledouble_write(const char *path, const mac_file *f, char *err, size_t errlen);

/* A file's lock (the Finder's Locked, SetFLock).  On a host with a user
 * immutable flag (macOS's uchg, which its Finder shows as Locked) it is
 * that flag on the data fork.  Elsewhere (Linux) it is kept in the
 * sidecar: the locked bit (bit 0) of AppleDouble's Macintosh File Info
 * entry (10), which writing the sidecar again keeps; a file without a
 * sidecar is given one holding that entry alone, and loses it again when
 * unlocked.  Only a file whose data fork is there is locked, never a
 * folder.  fork_set_locked: false if it could not be changed. */
bool fork_locked(const char *path);
bool fork_set_locked(const char *path, bool lock);
/* Encode/decode just the sidecar contents. */
bool appledouble_decode(const uint8_t *buf, size_t len, mac_file *out, char *err, size_t errlen);
uint8_t *appledouble_encode(const mac_file *f, size_t *len_out);

/* ---- Resource fork format ---- */

typedef struct {
    uint32_t type;
    int16_t id;
    uint8_t attrs;
    char name[256];      /* empty if unnamed (MacRoman) */
    uint32_t data_off;   /* offset of the 4-byte length + data, from data start */
    uint32_t data_len;
} rsrc_entry;

typedef struct {
    uint32_t data_start, map_start, data_len, map_len;
    uint16_t file_attrs;
    rsrc_entry *entries;
    size_t count;
} rsrc_index;

/* Parse a resource fork into a flat index. */
bool rsrc_parse(const uint8_t *fork, size_t len, rsrc_index *out, char *err, size_t errlen);
void rsrc_index_free(rsrc_index *idx);
/* Pointer to the resource's data inside the fork. */
const uint8_t *rsrc_data(const uint8_t *fork, const rsrc_index *idx, const rsrc_entry *e);

/* Build a resource fork from a list of resources (malloc'd). */
typedef struct {
    uint32_t type;
    int16_t id;
    const char *name; /* NULL or "" for none (MacRoman) */
    uint8_t attrs;
    const uint8_t *data;
    uint32_t len;
    uint8_t name_len; /* the name's length when it holds NULs (a desk accessory's "\0Name"); 0: a C string */
} rsrc_spec;
bool rsrc_build(const rsrc_spec *specs, size_t n, uint8_t **out, size_t *out_len);

/* A new fork holding only the resources of the given types (malloc'd). */
bool rsrc_filter(const uint8_t *fork, size_t len, const uint32_t *types, size_t ntypes, uint8_t **out,
                 size_t *out_len, char *err, size_t errlen);

/* Compressed resources ('dcmp' 0, 1, 2 and 3).  Returns true and a malloc'd
 * buffer if data is a compressed resource that decompressed correctly. */
bool rsrc_is_compressed(const uint8_t *data, size_t len);
uint32_t rsrc_decompressed_size(const uint8_t *data, size_t len);
bool rsrc_decompress(const uint8_t *data, size_t len, uint8_t **out, size_t *out_len,
                     char *err, size_t errlen);
/* A headerless 'dcmp' 0 or 1 stream (what the System's 'dcmp' resources are
 * given), decoded to its end code into at most cap bytes: the bytes
 * written, or -1 if it is damaged. */
long rsrc_dcmp_stream(int id, const uint8_t *src, size_t srclen, uint8_t *out, size_t cap);

/* Resource attribute bits. */
enum {
    RES_SYS_HEAP = 0x40, RES_PURGEABLE = 0x20, RES_LOCKED = 0x10,
    RES_PROTECTED = 0x08, RES_PRELOAD = 0x04, RES_CHANGED = 0x02, RES_COMPRESSED = 0x01,
};

/* MacRoman <-> UTF-8 (file names).  Return bytes written. */
size_t macroman_to_utf8(const uint8_t *in, size_t n, char *out, size_t outsize);
size_t utf8_to_macroman(const char *in, uint8_t *out, size_t outsize);
/* One MacRoman character's Unicode code point. */
uint32_t macroman_to_unicode(uint8_t c);
/* Two MacRoman Pascal strings in HFS catalog-key order (case-insensitive,
 * marks kept): negative, zero or positive, like RelString. */
int hfs_name_compare(const uint8_t *a, const uint8_t *b);

/* Whole-file helpers. */
bool read_file(const char *path, uint8_t **buf, size_t *len);

#endif

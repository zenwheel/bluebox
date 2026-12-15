/*
 * The Lisa's file system, as the Lisa Office System (and Lisa Pascal's
 * Workshop) wrote it on its floppies and hard disks: read from a volume's
 * 512-byte data blocks alone, without the 12- or 20-byte tags each block
 * had beside it (Disk Copy keeps them apart, and NDIF and most copies
 * drop them).  The layout is as Aaru's LisaFS reads it.
 *
 * The volume's descriptor (the MDDF) gives the rest, in blocks counted
 * from its own:
 *   0x00  version: 0x0E (Lisa OS 1), 0x0F (2), 0x11 (3)
 *   0x0C  the volume's name (a Pascal string of up to 32)
 *   0x6C  the MDDF's own block on the disk
 *   0x7C  bytes in a block with its tag (0x214 or 0x218), 0x7E without (512)
 *   0x94  the s-records (14 bytes a file: its leader block, its size)
 *   0x9A  their length in blocks
 *   0x114 where in a leader block its map starts (0x80)
 *   0x12E the catalog's root (version 3)
 * A file's leader block has its name, dates and a map of up to ten runs
 * of blocks (more go on in blocks the tags chain, which this can't follow:
 * such a file is cut short, and says so).  Version 3's catalog is a
 * B-tree of 2K nodes, its leaves in a list; 1 and 2's a file (number 4)
 * of 54-byte entries.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "diskimage.h"

enum {
    LISA_BLOCK = 512,
    NODE_BYTES = 2048,
    SMALLMAP_RUNS = 10,
    MAX_NODES = 4096,
};

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)(p[0] << 8 | p[1]);
}

typedef struct {
    const uint8_t *d;
    size_t blocks;
    size_t base; /* the MDDF's block: the volume's numbers count from it */
    unsigned version;
    uint16_t map_at;
    const uint8_t *srec;
    size_t nsrec;
} lisa_vol;

static const uint8_t *block(const lisa_vol *v, uint64_t page, size_t count)
{
    uint64_t b = (uint64_t)v->base + page;
    if (b >= v->blocks || count > v->blocks - b)
        return NULL;
    return v->d + b * LISA_BLOCK;
}

/* An MDDF at block b: a version known, sensible block sizes, a name. */
static bool mddf_at(const uint8_t *d, size_t blocks, size_t b)
{
    const uint8_t *m = d + b * LISA_BLOCK;
    unsigned ver = be16(m), tagged = be16(m + 0x7C);
    uint32_t size = be32(m + 0x78);
    return (ver == 0x0E || ver == 0x0F || ver == 0x11) && m[0x0C] >= 1 && m[0x0C] <= 32 &&
           (tagged == 0x214 || tagged == 0x218 || tagged == 0x200) && be16(m + 0x7E) == 0x200 && size &&
           size <= blocks + 64 && be16(m + 0x9A) && be32(m + 0x94) < blocks;
}

static bool lisa_open(const uint8_t *d, size_t n, lisa_vol *v)
{
    memset(v, 0, sizeof *v);
    size_t blocks = n / LISA_BLOCK;
    /* The MDDF follows the boot blocks: block 28 on a 400K floppy, past
     * the boot and loader on a hard disk. */
    for (size_t b = 0; b < blocks && b < 256; b++) {
        if (!mddf_at(d, blocks, b))
            continue;
        const uint8_t *m = d + b * LISA_BLOCK;
        v->d = d;
        v->blocks = blocks;
        v->base = b;
        v->version = be16(m);
        uint16_t at = be16(m + 0x114);
        v->map_at = v->version == 0x11 && at > 0 && at <= LISA_BLOCK - 8 - SMALLMAP_RUNS * 6 ? at : 0x80;
        v->srec = block(v, be32(m + 0x94), be16(m + 0x9A));
        if (v->srec)
            v->nsrec = (size_t)be16(m + 0x9A) * LISA_BLOCK / 14;
        return true;
    }
    return false;
}

bool lisafs_volume(const uint8_t *d, size_t n, char name[33])
{
    lisa_vol v;
    if (!lisa_open(d, n, &v))
        return false;
    const uint8_t *m = d + v.base * LISA_BLOCK;
    if (name) {
        memcpy(name, m + 0x0D, m[0x0C]);
        name[m[0x0C]] = 0;
    }
    return true;
}

/* A file's data from the map in its leader block.  version 1's map is a
 * whole block, the one after the leader. */
static uint8_t *file_data(const lisa_vol *v, unsigned id, uint32_t size, bool *partial)
{
    *partial = false;
    if (id >= v->nsrec || size > v->blocks * LISA_BLOCK)
        return NULL; /* no file is larger than its disk */
    const uint8_t *s = v->srec + id * 14;
    uint32_t leader = be32(s);
    if (leader == 0 || leader == 0xFFFFFFFF)
        return NULL;
    const uint8_t *map = block(v, leader, v->version == 0x0E ? 2 : 1);
    if (!map)
        return NULL;
    unsigned at = v->version == 0x0E ? LISA_BLOCK : v->map_at;
    unsigned runs = v->version == 0x0E ? 84 : SMALLMAP_RUNS;
    uint8_t *out = bb_malloc(size ? size : 1, BB_BYTES);
    if (!out)
        return NULL;
    size_t got = 0;
    for (unsigned j = 0; j < runs && got < size; j++) {
        const uint8_t *r = map + at + 8 + j * 6;
        int32_t start = (int32_t)be32(r);
        unsigned len = be16(r + 4);
        if (start <= 0)
            break; /* the map's end */
        const uint8_t *src = block(v, (uint32_t)start, len);
        if (!src)
            break;
        size_t take = (size_t)len * LISA_BLOCK;
        if (take > size - got)
            take = size - got;
        memcpy(out + got, src, take);
        got += take;
    }
    if (got < size) {
        /* The rest is in map blocks the tags chain to. */
        memset(out + got, 0, size - got);
        *partial = true;
    }
    return out;
}

void lisafs_free(lisa_entry *e, size_t count)
{
    if (!e)
        return;
    for (size_t i = 0; i < count; i++)
        bb_free(e[i].data);
    bb_host_free(e);
}

static bool add_entry(lisa_entry **list, size_t *count, size_t *cap, const lisa_entry *e)
{
    for (size_t i = 0; i < *count; i++)
        if ((*list)[i].id == e->id && (*list)[i].dir == e->dir)
            return true; /* a record seen twice (a node read again) */
    if (*count == *cap) {
        size_t ncap = *cap ? *cap * 2 : 64;
        lisa_entry *grown = bb_host_realloc(*list, ncap * sizeof *grown);
        if (!grown)
            return false;
        *list = grown;
        *cap = ncap;
    }
    (*list)[(*count)++] = *e;
    return true;
}

static void copy_name(char out[33], const uint8_t *p, size_t max)
{
    size_t n = 0;
    while (n < max && n < 32 && p[n])
        n++;
    memcpy(out, p, n);
    out[n] = 0;
}

/* Version 3: down the B-tree's left side to its first leaf, then along. */
static bool catalog_v3(const lisa_vol *v, lisa_entry **list, size_t *count, size_t *cap, char *err,
                       size_t errlen)
{
    const uint8_t *m = v->d + v->base * LISA_BLOCK;
    uint32_t page = be32(m + 0x12E);
    const uint8_t *node = NULL;
    for (int depth = 0; depth < 16; depth++) {
        node = block(v, page, NODE_BYTES / LISA_BLOCK);
        if (!node)
            break;
        if (node[0x7FE] == 0)
            break;
        unsigned off = be16(node + 0x7F2);
        if (be16(node + 0x7F4) == 0 || off + 4 > 0x7F4) {
            node = NULL;
            break;
        }
        page = be32(node + off);
        node = NULL;
    }
    if (!node || node[0x7FE] != 0) {
        snprintf(err, errlen, "its catalog can't be followed");
        return false;
    }
    for (unsigned hops = 0; node && hops < MAX_NODES; hops++) {
        unsigned nkeys = be16(node + 0x7F4);
        for (unsigned r = 0; r < nkeys && r < 0x7F2 / 2; r++) {
            unsigned off = be16(node + 0x7F2 - r * 2);
            if (off + 0x38 > 0x7F4 || node[off] != 0x24)
                continue;
            const uint8_t *rec = node + off;
            lisa_entry e;
            memset(&e, 0, sizeof e);
            e.parent = be16(rec + 1);
            copy_name(e.name, rec + 3, 32);
            e.id = be16(rec + 0x26);
            e.created = be32(rec + 0x28);
            e.modified = be32(rec + 0x2C);
            if (!e.name[0])
                continue;
            if (rec[0x24] == 1) {
                e.dir = true;
            } else if (rec[0x24] == 3) {
                int32_t len = (int32_t)be32(rec + 0x30);
                e.size = len > 0 ? (uint32_t)len : 0;
                e.data = file_data(v, e.id, e.size, &e.partial);
                if (!e.data)
                    continue;
            } else {
                continue;
            }
            if (!add_entry(list, count, cap, &e)) {
                bb_free(e.data);
                snprintf(err, errlen, "out of memory");
                return false;
            }
        }
        uint32_t next = be32(node + 0x7FA);
        node = next == 0xFFFFFFFF ? NULL : block(v, next, NODE_BYTES / LISA_BLOCK);
        if (node && node[0x7FE] != 0)
            node = NULL;
    }
    return true;
}

/* Versions 1 and 2: the catalog is file 4, read through its own map. */
static bool catalog_v2(const lisa_vol *v, lisa_entry **list, size_t *count, size_t *cap, char *err,
                       size_t errlen)
{
    if (v->nsrec <= 4) {
        snprintf(err, errlen, "its catalog can't be found");
        return false;
    }
    uint32_t size = be32(v->srec + 4 * 14 + 8);
    bool partial;
    uint8_t *cat = size ? file_data(v, 4, size, &partial) : NULL;
    if (!cat) {
        snprintf(err, errlen, "its catalog can't be read");
        return false;
    }
    bool ok = true;
    for (size_t off = 0; ok && off + 54 <= size; off += 54) {
        const uint8_t *rec = cat + off;
        unsigned nlen = rec[0], id = be16(rec + 0x24);
        if (nlen == 0 || nlen > 32 || rec[0x22] == 0 || id == 0 || id >= v->nsrec || id == 4)
            continue;
        lisa_entry e;
        memset(&e, 0, sizeof e);
        copy_name(e.name, rec + 1, nlen);
        e.id = (uint16_t)id;
        e.size = be32(v->srec + id * 14 + 8);
        e.data = file_data(v, e.id, e.size, &e.partial);
        if (!e.data)
            continue;
        const uint8_t *leader = block(v, be32(v->srec + id * 14), 1);
        if (leader) {
            e.created = be32(leader + 0x2E);
            e.modified = be32(leader + 0x36);
        }
        if (!add_entry(list, count, cap, &e)) {
            bb_free(e.data);
            snprintf(err, errlen, "out of memory");
            ok = false;
        }
    }
    bb_free(cat);
    return ok;
}

bool lisafs_list(const uint8_t *d, size_t n, lisa_entry **out, size_t *count, char *err, size_t errlen)
{
    lisa_vol v;
    *out = NULL;
    *count = 0;
    if (!lisa_open(d, n, &v)) {
        snprintf(err, errlen, "not a Lisa volume");
        return false;
    }
    if (!v.srec) {
        snprintf(err, errlen, "its file records are past its end");
        return false;
    }
    size_t cap = 0;
    bool ok = v.version == 0x11 ? catalog_v3(&v, out, count, &cap, err, errlen)
                                : catalog_v2(&v, out, count, &cap, err, errlen);
    if (!ok) {
        lisafs_free(*out, *count);
        *out = NULL;
        *count = 0;
    }
    return ok;
}

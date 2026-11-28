/*
 * A host folder as an HFS volume image: what an exported application carries
 * a classic program as (bluebox export --as-image).  Unlike a folder of
 * AppleDouble files, one file holds every fork and Finder's information, so
 * zipping, copying and unzipping the application can't separate them.
 *
 * The folder is walked as the File Manager walks one: a "._" sidecar belongs
 * to its file (alone, it is a file with only a resource fork), the import's
 * ".classic-volume" is kept (it says the folder is a disk's root), other
 * names beginning with a dot are the host's and are left out.  The image is
 * a bare HFS volume (no partition map), sized to hold the files.
 */
#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "bbmem.h"
#include "diskimage.h"
#include "forks.h"

#define UNIX_TO_MAC 2082844800u

typedef struct {
    hfs_build_entry *list;
    mac_file *files;
    size_t n, cap;
    uint32_t next_id;
    uint64_t payload;
    bool oom;
    char why[256];
} pack_ctx;

static hfs_build_entry *add_entry(pack_ctx *w)
{
    if (w->n == w->cap) {
        size_t cap = w->cap ? w->cap * 2 : 64;
        hfs_build_entry *nl = bb_realloc(w->list, cap * sizeof *nl, BB_TAG(hfs_build_entry));
        if (!nl) {
            w->oom = true;
            return NULL;
        }
        w->list = nl;
        mac_file *nf = bb_realloc(w->files, cap * sizeof *nf, BB_TAG(mac_file));
        if (!nf) {
            w->oom = true;
            return NULL;
        }
        w->files = nf;
        w->cap = cap;
    }
    memset(&w->files[w->n], 0, sizeof w->files[w->n]);
    hfs_build_entry *e = &w->list[w->n++];
    memset(e, 0, sizeof *e);
    return e;
}

/* A host name as a Pascal MacRoman name ('/' in a Mac name is ':' on the host). */
static bool mac_name(const char *host, uint8_t out[32], pack_ctx *w)
{
    uint8_t tmp[256];
    size_t n = utf8_to_macroman(host, tmp, sizeof tmp);
    if (n == 0 || n > 31) {
        snprintf(w->why, sizeof w->why, "\"%s\": a classic disk's file names are 1 to 31 characters", host);
        return false;
    }
    out[0] = (uint8_t)n;
    for (size_t i = 0; i < n; i++)
        out[1 + i] = tmp[i] == ':' ? '/' : tmp[i];
    return true;
}

static bool wanted(const char *name)
{
    if (name[0] != '.')
        return true;
    return !strcmp(name, ".classic-volume");
}

static bool walk(pack_ctx *w, const char *dir, uint32_t parent, int depth)
{
    DIR *d = opendir(dir);
    if (!d || depth > 100) {
        if (d)
            closedir(d);
        snprintf(w->why, sizeof w->why, "cannot read %s", dir);
        return false;
    }
    bool ok = true;
    struct dirent *de;
    while (ok && (de = readdir(d))) {
        const char *name = de->d_name;
        char path[PATH_MAX];
        struct stat st;
        if (name[0] == '.' && name[1] == '_' && name[2]) {
            snprintf(path, sizeof path, "%s/%s", dir, name + 2);
            if (lstat(path, &st) == 0)
                continue; /* the file's own sidecar */
        } else if (!wanted(name)) {
            continue;
        } else {
            snprintf(path, sizeof path, "%s/%s", dir, name);
        }
        const char *host = path + strlen(dir) + 1;
        bool is_dir = stat(path, &st) == 0 && S_ISDIR(st.st_mode);
        size_t at = w->n;
        hfs_build_entry *e = add_entry(w);
        if (!e) {
            snprintf(w->why, sizeof w->why, "out of memory");
            ok = false;
            break;
        }
        e->cnid = w->next_id++;
        e->parent = parent;
        e->is_dir = is_dir;
        if (!mac_name(host, e->name, w)) {
            ok = false;
            break;
        }
        e->create_date = e->modify_date = stat(path, &st) == 0 ? (uint32_t)st.st_mtime + UNIX_TO_MAC : UNIX_TO_MAC;
        if (is_dir) {
            ok = walk(w, path, e->cnid, depth + 1);
            continue;
        }
        mac_file *f = &w->files[at];
        char ferr[128];
        if (!appledouble_read(path, f, ferr, sizeof ferr) && !appledouble_read_meta(path, f)) {
            snprintf(w->why, sizeof w->why, "cannot read %s: %s", path, ferr);
            ok = false;
            break;
        }
        e = &w->list[at]; /* the list may have moved */
        memcpy(e->finder_info, f->finder_info, 32);
        if (f->create_date)
            e->create_date = f->create_date;
        if (f->modify_date)
            e->modify_date = f->modify_date;
        e->data = f->data;
        e->data_len = (uint32_t)f->data_len;
        e->rsrc = f->rsrc;
        e->rsrc_len = (uint32_t)f->rsrc_len;
        w->payload += f->data_len + f->rsrc_len;
    }
    closedir(d);
    return ok;
}

bool hfs_pack_folder(const char *root, const char *volume, uint8_t **out, size_t *out_len, size_t *files,
                     char *err, size_t errlen)
{
    pack_ctx w = { .next_id = 16 };
    bool ok = walk(&w, root, 2, 0);
    hfs_build_params p = { .create_date = UNIX_TO_MAC, .modify_date = UNIX_TO_MAC };
    uint8_t vname[32];
    if (ok && strlen(volume) && mac_name(volume, vname, &w)) {
        size_t n = vname[0] > 27 ? 27 : vname[0];
        p.name[0] = (uint8_t)n;
        memcpy(p.name + 1, vname + 1, n);
    } else if (ok) {
        memcpy(p.name, "\x07Program", 8);
    }
    if (!ok) {
        snprintf(err, errlen, "%s", w.why);
    } else {
        /* A size that holds the forks, the catalog and a block's waste for
         * each fork; larger until they fit (HFS: at most 2 GB). */
        uint64_t size = w.payload + w.payload / 8 + 512 * (64 + 8 * (uint64_t)w.n) + 65536;
        uint8_t *img = NULL;
        ok = false;
        for (int tries = 0; tries < 16; tries++) {
            size = (size + 4095) & ~(uint64_t)4095;
            if (size > 0x7FFFF000u) {
                snprintf(err, errlen, "the folder is too big for an HFS volume (2 GB)");
                break;
            }
            p.size = (uint32_t)size;
            if (hfs_build(&p, w.list, w.n, &img, err, errlen)) {
                *out = img;
                *out_len = (size_t)size;
                if (files)
                    *files = w.n;
                ok = true;
                break;
            }
            size += size / 4;
        }
    }
    for (size_t i = 0; i < w.n; i++)
        mac_file_free(&w.files[i]);
    bb_free(w.files);
    bb_free(w.list);
    return ok;
}

/*
 * AppleShare volumes, mirrored: a server's volume (over TCP or AppleTalk,
 * afp.c) appears as a volume of its own, kept in a cache folder that the
 * File Manager serves like any mounted folder.
 *
 * When the session opens, the volume's root is listed in the cache: its
 * folders made and its files put there as placeholders of the right sizes,
 * types and dates; each folder deeper is listed the first time a program
 * looks into it (so the host's Open panel, which lists the cache itself,
 * shows a folder's contents as it is opened).  A file's forks come from
 * the server the first time it is opened.  A program searching the whole
 * volume (PBCatSearch) finds its matches through the server's own
 * FPCatSearch, which brings them into the cache without listing every
 * folder (as_catsearch).  What the
 * program changes goes back to the server as it happens: a file's forks
 * and Finder information when a fork is written out or the information
 * set, new files and folders, deletions, renames and moves.
 *
 * Kept current: what others change on the server shows too.  Each object
 * the server was seen to hold is remembered by its AFP ID (a directory's
 * ID, a file's number) with its name, folder, sizes, dates and Finder
 * information.  A folder is listed again when a program enumerates it
 * (GetCatInfo by index from the first, an iterator, a catalog search),
 * looks in it for a name that isn't there, or uses an ID in it, and its
 * listing is more than a few seconds old by the machine's clock (the host's
 * with a host, the instructions' headless, so a headless run does the same
 * each time); and before the host's file panels.  The difference is merged
 * into the cache: new objects made, gone ones removed, renamed or moved
 * ones (the same ID somewhere else; one missing is looked up by its ID)
 * renamed or moved in the cache, so that they keep their directory IDs,
 * file numbers, working directories, open forks and catalog records; a
 * changed file made a placeholder again.  A folder that changed has its
 * date moved on, and the volume's, which the Finder and Standard File
 * watch.  A file the program has open is left as the program read it until
 * it is closed (as the server would have refused to delete or change it):
 * the merge comes back to it later.
 *
 * The server's notices make every listing out of date at once: AFP's
 * attentions (a server notification that a volume changed; a message,
 * shown; a shutdown, said) and the volume's modification date, looked at
 * every few seconds while a host is attached (FPGetVolParms: an unchanged
 * volume costs that one call).
 *
 * Mount specifications (machine_mount_appleshare):
 *     tcp:[user[:password]@]host[:port]/Volume
 *     atalk:[user[:password]@]Server:AFPServer[@zone]/Volume
 */
#include <errno.h>
#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "afp.h"
#include "catalog.h"
#include "forks.h"
#include "tb_internal.h"

#define MAX_SHARES 4
#define MAX_DIRS_PER_SHARE 4096
#define FRESH_NS 3000000000ull /* a folder's listing is current for three seconds */
#define POLL_NS 5000000000ull  /* with a host, the volume's date and notices every five */
#define REFRESH_ALL_MAX 512    /* folders listed again before a host panel, at most */

typedef struct {
    char path[1024]; /* host path of a mirrored folder ("" a free slot) */
    uint32_t id;     /* its AFP directory ID */
    bool filled;
    uint64_t listed_ns;  /* when it was listed, by machine_time_ns (0 never) */
    uint32_t listed_gen; /* the share's generation then */
} share_dir;

/* An object as the server was last seen to hold it. */
typedef struct {
    uint32_t id, parent; /* its AFP ID; the directory it is in */
    bool used, dir;
    char name[32]; /* MacRoman */
    uint32_t data_len, rsrc_len, create_date, modify_date;
    uint8_t finder_info[32];
} share_node;

#define MAX_PENDING 8192

typedef struct {
    bool used, atalk, failed;
    time_t failed_at;       /* the last try that failed: tried again after a while */
    char server[256], user[64], password[64];
    char volume[32];        /* MacRoman */
    char root[1024];        /* the cache folder */
    afp_session *s;
    uint16_t vol;
    share_dir *dirs;
    int ndirs;
    char **pending;         /* placeholder files whose forks are still on the server */
    int npending;
    bool busy;              /* filling: our own writes aren't changes */
    share_node *nodes;      /* by AFP ID, through node_hash */
    int nnodes;
    int32_t *node_hash;     /* a node's index + 1; 0 empty */
    uint32_t node_hash_size;
    uint32_t gen;           /* moves on with a change of the volume: every listing out of date */
    uint32_t vol_date;      /* the server's volume date when last looked at */
    bool have_vol_date;
    bool no_resolve_id;     /* the server has no FPResolveID */
    uint64_t polled_ns;     /* when the volume was last looked at */
} share;

static share shares[MAX_SHARES];

/* ---- names ---- */

/* A MacRoman name as a host file name ('/' becomes ':'). */
static void host_name(const char *mac, char *out, size_t n)
{
    macroman_to_utf8((const uint8_t *)mac, strlen(mac), out, n);
    for (char *p = out; *p; p++)
        if (*p == '/')
            *p = ':';
}

/* A host file name as a MacRoman name. */
static void mac_name(const char *host, char *out, size_t n)
{
    char tmp[256];
    snprintf(tmp, sizeof tmp, "%s", host);
    for (char *p = tmp; *p; p++)
        if (*p == ':')
            *p = '/';
    size_t k = utf8_to_macroman(tmp, (uint8_t *)out, n - 1);
    out[k] = 0;
}

static bool path_under(const char *path, const char *top)
{
    size_t n = strlen(top);
    return !strncmp(path, top, n) && (path[n] == '/' || path[n] == 0);
}

/* ---- mounting ---- */

static bool mount_share(const char *spec, bool now, char *err, size_t errlen);
static void remove_cache_folder(share *sh);
static bool connected(share *sh);

bool machine_mount_appleshare(const char *spec, char *err, size_t errlen) { return mount_share(spec, false, err, errlen); }

/* While the program runs (the Chooser's AppleShare): mounted at once, and
 * connected to see that it can be; a disk-inserted event says so. */
bool appleshare_mount_now(const char *spec, char *err, size_t errlen) { return mount_share(spec, true, err, errlen); }

static bool mount_share(const char *spec, bool now, char *err, size_t errlen)
{
    share *sh = NULL;
    for (int i = 0; i < MAX_SHARES && !sh; i++)
        if (!shares[i].used)
            sh = &shares[i];
    if (!sh) {
        snprintf(err, errlen, "too many AppleShare volumes");
        return false;
    }
    memset(sh, 0, sizeof *sh);
    const char *p;
    if (!strncmp(spec, "tcp:", 4)) {
        p = spec + 4;
    } else if (!strncmp(spec, "atalk:", 6)) {
        p = spec + 6;
        sh->atalk = true;
    } else {
        snprintf(err, errlen, "an AppleShare volume is tcp:host/Volume or atalk:Server:AFPServer@*/Volume");
        return false;
    }
    const char *slash = strrchr(p, '/'), *at = strchr(p, '@');
    /* user[:password]@ first; an NBP name has an '@zone' of its own, after
     * its type, so over AppleTalk an '@' is the credentials' only when the
     * name (with its ':type') still follows it. */
    bool creds = at && slash && at < slash;
    if (creds && sh->atalk) {
        const char *colon = strchr(at + 1, ':');
        creds = colon && colon < slash;
    }
    if (creds) {
        char cred[160];
        snprintf(cred, sizeof cred, "%.*s", (int)(at - p), p);
        char *colon = strchr(cred, ':');
        if (colon) {
            *colon = 0;
            snprintf(sh->password, sizeof sh->password, "%s", colon + 1);
        }
        snprintf(sh->user, sizeof sh->user, "%s", cred);
        p = at + 1;
    }
    if (!slash || slash < p || !slash[1]) {
        snprintf(err, errlen, "no volume name in %s", spec);
        return false;
    }
    snprintf(sh->server, sizeof sh->server, "%.*s", (int)(slash - p), p);
    if (sh->atalk && !strchr(sh->server, '@'))
        strncat(sh->server, "@*", sizeof sh->server - strlen(sh->server) - 1);
    mac_name(slash + 1, sh->volume, sizeof sh->volume);
    /* the cache folder: TMPDIR/bluebox-appleshare-PID-N/Volume */
    const char *tmp = getenv("TMPDIR");
    char base[900];
    snprintf(base, sizeof base, "%s/bluebox-appleshare-%d-%d", tmp && *tmp ? tmp : "/tmp", (int)getpid(),
             (int)(sh - shares));
    mkdir(base, 0700);
    char vh[256];
    host_name(sh->volume, vh, sizeof vh);
    snprintf(sh->root, sizeof sh->root, "%s/%s", base, vh);
    if (mkdir(sh->root, 0700) != 0 && errno != EEXIST) {
        snprintf(err, errlen, "%s: %s", sh->root, strerror(errno));
        rmdir(base);
        return false;
    }
    sh->used = true;
    BB_HOST static bool registered; /* this process's atexit */
    if (!registered) {
        atexit(machine_close_appleshares); /* the cache folders go with the run */
        registered = true;
    }
    char real[1024];
    if (realpath(sh->root, real))
        snprintf(sh->root, sizeof sh->root, "%s", real);
    if (!now) {
        machine_mount_folder(sh->root, vh);
        return true;
    }
    if (!connected(sh)) {
        snprintf(err, errlen, "the server did not answer");
        remove_cache_folder(sh);
        sh->used = false;
        return false;
    }
    int16_t drive = 0;
    if (!fm_mount_folder_now(sh->root, vh, &drive)) {
        snprintf(err, errlen, "too many volumes");
        remove_cache_folder(sh);
        sh->used = false;
        return false;
    }
    tb_PostEvent(7 /* diskEvt */, drive); /* the volume is there, no error */
    return true;
}

static share *share_of(const char *path)
{
    for (int i = 0; i < MAX_SHARES; i++) {
        size_t n = strlen(shares[i].root);
        if (shares[i].used && !strncmp(path, shares[i].root, n) && (path[n] == '/' || path[n] == 0))
            return &shares[i];
    }
    return NULL;
}

/* Is the folder on (or under the root of) a mounted AppleShare volume. */
bool as_is_share_path(const char *path) { return share_of(path) != NULL; }

static share_dir *dir_of(share *sh, const char *path)
{
    if (!path[0])
        return NULL;
    for (int i = 0; i < sh->ndirs; i++)
        if (!strcmp(sh->dirs[i].path, path))
            return &sh->dirs[i];
    return NULL;
}

static share_dir *dir_by_id(share *sh, uint32_t id)
{
    for (int i = 0; i < sh->ndirs; i++)
        if (sh->dirs[i].path[0] && sh->dirs[i].id == id)
            return &sh->dirs[i];
    return NULL;
}

static share_dir *add_dir(share *sh, const char *path, uint32_t id)
{
    share_dir *d = dir_of(sh, path);
    if (d) {
        d->id = id;
        return d;
    }
    for (int i = 0; i < sh->ndirs && !d; i++)
        if (!sh->dirs[i].path[0])
            d = &sh->dirs[i]; /* one a removed folder left */
    if (!d) {
        if (sh->ndirs == MAX_DIRS_PER_SHARE)
            return NULL;
        share_dir *grown = bb_realloc(sh->dirs, sizeof *grown * (size_t)(sh->ndirs + 1), BB_TAG(share_dir));
        if (!grown)
            return NULL;
        sh->dirs = grown;
        d = &sh->dirs[sh->ndirs++];
    }
    memset(d, 0, sizeof *d);
    snprintf(d->path, sizeof d->path, "%s", path);
    d->id = id;
    return d;
}

/* ---- what the server holds, by ID ---- */

static uint32_t id_slot(share *sh, uint32_t id) { return (id * 2654435761u) & (sh->node_hash_size - 1); }

static void node_hash_put(share *sh, int i)
{
    uint32_t h = id_slot(sh, sh->nodes[i].id);
    while (sh->node_hash[h])
        h = (h + 1) & (sh->node_hash_size - 1);
    sh->node_hash[h] = i + 1;
}

static void node_hash_rebuild(share *sh)
{
    uint32_t size = 256;
    while (size < (uint32_t)sh->nnodes * 2 + 2)
        size *= 2;
    bb_free(sh->node_hash);
    sh->node_hash = bb_calloc(size, sizeof *sh->node_hash, BB_BYTES);
    sh->node_hash_size = sh->node_hash ? size : 0;
    for (int i = 0; sh->node_hash && i < sh->nnodes; i++)
        if (sh->nodes[i].used)
            node_hash_put(sh, i);
}

static share_node *node_find(share *sh, uint32_t id)
{
    if (!sh->node_hash || !id)
        return NULL;
    for (uint32_t h = id_slot(sh, id); sh->node_hash[h]; h = (h + 1) & (sh->node_hash_size - 1)) {
        share_node *n = &sh->nodes[sh->node_hash[h] - 1];
        if (n->used && n->id == id)
            return n;
    }
    return NULL;
}

/* An object as listed in a directory, remembered (or its record brought up
 * to date).  Pointers to nodes don't outlive this. */
static share_node *node_note(share *sh, uint32_t parent, const afp_entry *e)
{
    if (!e->id)
        return NULL; /* a server giving no IDs: nothing to follow it by */
    share_node *n = node_find(sh, e->id);
    if (!n) {
        share_node *grown = bb_realloc(sh->nodes, sizeof *grown * (size_t)(sh->nnodes + 1), BB_TAG(share_node));
        if (!grown)
            return NULL;
        sh->nodes = grown;
        n = &sh->nodes[sh->nnodes++];
        memset(n, 0, sizeof *n);
        n->id = e->id;
        n->used = true;
        if (!sh->node_hash || (uint32_t)sh->nnodes * 2 > sh->node_hash_size)
            node_hash_rebuild(sh);
        else
            node_hash_put(sh, (int)(n - sh->nodes));
    }
    n->parent = parent;
    n->dir = e->dir;
    snprintf(n->name, sizeof n->name, "%s", e->name);
    n->data_len = e->data_len;
    n->rsrc_len = e->rsrc_len;
    n->create_date = e->create_date;
    n->modify_date = e->modify_date;
    memcpy(n->finder_info, e->finder_info, 32);
    return n;
}

/* The object named so in a directory, as last seen. */
static share_node *node_named(share *sh, uint32_t parent, const char *name)
{
    share_node *loose = NULL;
    for (int i = 0; i < sh->nnodes; i++) {
        share_node *n = &sh->nodes[i];
        if (!n->used || n->parent != parent)
            continue;
        if (!strcmp(n->name, name))
            return n;
        if (!loose && !strcasecmp(n->name, name))
            loose = n;
    }
    return loose;
}

/* Where an object is in the cache. */
static bool node_path(share *sh, const share_node *n, char *out, size_t size)
{
    share_dir *d = dir_by_id(sh, n->parent);
    if (!d)
        return false;
    char hn[256];
    host_name(n->name, hn, sizeof hn);
    snprintf(out, size, "%s/%s", d->path, hn);
    return true;
}

static bool merge(share *sh, int di);
static bool locate(share *sh, const char *path, uint32_t *dir, char *name, size_t n);
static void check_volume(share *sh);

/* The session, connected (and the volume opened) on first use. */
static bool connected(share *sh)
{
    if (sh->s)
        return true;
    time_t now = (time_t)(host_clock_ms() / 1000u); /* real time, as afp.c's tickles */
    if (sh->failed && now - sh->failed_at < 15 && now >= sh->failed_at)
        return false; /* (AppleTalk's link may still be coming up) */
    char err[256] = "";
    sh->s = sh->atalk ? afp_connect_atalk(sh->server, sh->user, sh->password, err, sizeof err)
                      : afp_connect_tcp(sh->server, sh->user, sh->password, err, sizeof err);
    if (sh->s && afp_open_volume(sh->s, sh->volume, &sh->vol) != 0) {
        snprintf(err, sizeof err, "no volume \"%s\" on %s", sh->volume, sh->server);
        afp_close(sh->s);
        sh->s = NULL;
    }
    if (!sh->s) {
        if (!sh->failed) {
            LOGF(LOG_UNIMPL, "AppleShare: %s (trying again every 15 seconds)\n", err);
            /* The volume would look empty: say why. */
            char vn[64], text[400];
            macroman_to_utf8((const uint8_t *)sh->volume, strlen(sh->volume), vn, sizeof vn);
            snprintf(text, sizeof text, "AppleShare volume \"%s\" isn't connected: %s. Trying again every 15 seconds.",
                     vn, err);
            notify_host((int)(sh - shares), text);
        }
        sh->failed = true;
        sh->failed_at = now;
        return false;
    }
    /* The volume's date before its tree: a change while it is listed is
     * one later. */
    uint32_t date;
    if (afp_volume_date(sh->s, sh->vol, &date) == 0) {
        sh->vol_date = date;
        sh->have_vol_date = true;
    }
    sh->polled_ns = machine_time_ns();
    share_dir *rootd = add_dir(sh, sh->root, 2);
    if (rootd)
        merge(sh, (int)(rootd - sh->dirs)); /* only the root listed; each folder deeper when looked into */
    return true;
}

/* ---- placeholders ---- */

static void add_pending(share *sh, const char *path)
{
    for (int i = 0; i < sh->npending; i++)
        if (sh->pending[i] && !strcmp(sh->pending[i], path))
            return;
    for (int i = 0; i < sh->npending; i++)
        if (!sh->pending[i]) {
            sh->pending[i] = bb_strdup(path);
            return;
        }
    if (sh->npending == MAX_PENDING)
        return;
    char **grown = bb_realloc(sh->pending, sizeof *grown * (size_t)(sh->npending + 1), BB_TAG(char *));
    if (!grown)
        return;
    sh->pending = grown;
    sh->pending[sh->npending++] = bb_strdup(path);
}

static int pending_index(share *sh, const char *path)
{
    for (int i = 0; i < sh->npending; i++)
        if (sh->pending[i] && !strcmp(sh->pending[i], path))
            return i;
    return -1;
}

static void drop_pending(share *sh, int i)
{
    bb_free(sh->pending[i]);
    sh->pending[i] = NULL;
}

/* A file as a placeholder: the data fork its length of zeros, sparse; the
 * resource fork its length; the Finder information and dates as on the
 * server.  Its forks come from the server when it is opened. */
static bool write_placeholder(share *sh, const char *path, const afp_entry *e)
{
    mac_file mf;
    memset(&mf, 0, sizeof mf);
    uint8_t *rsrc = bb_calloc(e->rsrc_len ? e->rsrc_len : 1, 1, BB_BYTES), empty = 0;
    if (!rsrc)
        return false;
    mf.data = &empty;
    mf.rsrc = rsrc;
    mf.rsrc_len = e->rsrc_len;
    memcpy(mf.finder_info, e->finder_info, 32);
    mf.has_finder_info = true;
    mf.create_date = e->create_date;
    mf.modify_date = e->modify_date;
    char err[128];
    bool ok = appledouble_write(path, &mf, err, sizeof err);
    if (ok) {
        if (e->data_len)
            truncate(path, (off_t)e->data_len);
        add_pending(sh, path);
    }
    bb_free(rsrc);
    return ok;
}

/* A folder's Finder information (its window, view, icon's place), kept in
 * the catalog as for any folder, when the server has any. */
static void folder_info(const char *path, const afp_entry *e)
{
    static const uint8_t none[32];
    if (memcmp(e->finder_info, none, 32))
        catalog_set_dirinfo(path, e->finder_info, e->finder_info + 16);
}

/* ---- merging a listing ---- */

static int remove_entry(const char *path, const struct stat *st, int flag, struct FTW *ftw)
{
    (void)st;
    (void)flag;
    (void)ftw;
    return remove(path);
}

/* Folders and placeholders at a path are at another now. */
static void paths_moved(share *sh, const char *from, const char *to)
{
    size_t n = strlen(from);
    for (int i = 0; i < sh->npending; i++)
        if (sh->pending[i] && path_under(sh->pending[i], from)) {
            char moved[1100];
            snprintf(moved, sizeof moved, "%s%s", to, sh->pending[i] + n);
            bb_free(sh->pending[i]);
            sh->pending[i] = bb_strdup(moved);
        }
    for (int i = 0; i < sh->ndirs; i++)
        if (sh->dirs[i].path[0] && path_under(sh->dirs[i].path, from)) {
            char moved[1100];
            snprintf(moved, sizeof moved, "%s%s", to, sh->dirs[i].path + n);
            snprintf(sh->dirs[i].path, sizeof sh->dirs[i].path, "%s", moved);
        }
}

/* Folders, placeholders and objects at or under a path, forgotten. */
static void forget_under(share *sh, const char *path)
{
    for (int i = 0; i < sh->npending; i++)
        if (sh->pending[i] && path_under(sh->pending[i], path))
            drop_pending(sh, i);
    for (int i = 0; i < sh->ndirs; i++) {
        share_dir *d = &sh->dirs[i];
        if (!d->path[0] || !path_under(d->path, path) || d->id == 2)
            continue;
        for (int k = 0; k < sh->nnodes; k++)
            if (sh->nodes[k].used && sh->nodes[k].parent == d->id)
                sh->nodes[k].used = false;
        memset(d, 0, sizeof *d);
    }
}

/* An object moved in the cache (with its sidecar), the File Manager's IDs,
 * open forks and catalog records following it.  False when another object
 * is where it would go. */
static bool move_cached(share *sh, const char *from, const char *to)
{
    if (!strcmp(from, to))
        return true;
    struct stat a, b;
    bool there = lstat(from, &a) == 0;
    if (lstat(to, &b) == 0 && !(there && a.st_dev == b.st_dev && a.st_ino == b.st_ino))
        return false; /* (only a change of case is the object itself) */
    if (there && rename(from, to) != 0)
        return false;
    char *s1 = appledouble_sidecar_path(from), *s2 = appledouble_sidecar_path(to);
    if (s1 && s2)
        rename(s1, s2);
    bb_free(s1);
    bb_free(s2);
    paths_moved(sh, from, to);
    fm_host_moved(from, to);
    return true;
}

/* An object gone from the server, gone from the cache, unless the program
 * has it (or something in it) open: then kept as it is until closed. */
static bool remove_cached(share *sh, const char *path, bool dir)
{
    if (fm_path_in_use(path))
        return false;
    if (dir) {
        nftw(path, remove_entry, 16, FTW_DEPTH | FTW_PHYS);
    } else {
        char *side = appledouble_sidecar_path(path);
        if (side)
            unlink(side);
        bb_free(side);
        unlink(path);
    }
    forget_under(sh, path);
    fm_host_deleted(path);
    return true;
}

/* A file changed on the server: a placeholder again, or (only its Finder
 * information or creation date changed) its information.  Not while open. */
static bool update_file(share *sh, const char *path, const share_node *old, const afp_entry *e)
{
    if (fm_path_in_use(path))
        return false;
    bool forks_same = old->data_len == e->data_len && old->rsrc_len == e->rsrc_len &&
                      old->modify_date == e->modify_date;
    if (forks_same && pending_index(sh, path) < 0) {
        mac_file mf;
        char err[128];
        if (appledouble_read(path, &mf, err, sizeof err)) {
            memcpy(mf.finder_info, e->finder_info, 32);
            mf.has_finder_info = true;
            mf.create_date = e->create_date;
            bool ok = appledouble_write(path, &mf, err, sizeof err);
            mac_file_free(&mf);
            if (ok)
                return true;
        }
    }
    return write_placeholder(sh, path, e);
}

/* A remembered object missing from its folder's listing: moved to a
 * folder the cache has (found by its ID), it is moved there; otherwise it
 * is gone.  True when the cache changed. */
static bool gone_from(share *sh, int k, bool *kept)
{
    share_node kn = sh->nodes[k];
    char from[1100];
    if (!node_path(sh, &kn, from, sizeof from)) {
        sh->nodes[k].used = false;
        return false;
    }
    afp_entry where;
    int r = -5024; /* kFPCallNotSupported */
    if (kn.dir || !sh->no_resolve_id)
        r = afp_stat_id(sh->s, sh->vol, kn.id, kn.dir, &where);
    if (r == -5024 && !kn.dir)
        sh->no_resolve_id = true; /* (not asked again) */
    if (r == 0 && where.dir == kn.dir && where.parent == kn.parent && !strcmp(where.name, kn.name))
        return false; /* there after all (changed while listed) */
    share_dir *to_dir = r == 0 && where.dir == kn.dir ? dir_by_id(sh, where.parent) : NULL;
    if (to_dir && !(kn.dir && path_under(to_dir->path, from))) {
        char hn[256], to[1100];
        host_name(where.name, hn, sizeof hn);
        snprintf(to, sizeof to, "%s/%s", to_dir->path, hn);
        if (move_cached(sh, from, to)) {
            share_node *n = &sh->nodes[k];
            n->parent = where.parent;
            snprintf(n->name, sizeof n->name, "%s", where.name);
            return true;
        }
    }
    if (remove_cached(sh, from, kn.dir)) {
        sh->nodes[k].used = false;
        return true;
    }
    *kept = true;
    return false;
}

/* The time a listing is stamped with (0 is never). */
static uint64_t listed_now(void)
{
    uint64_t t = machine_time_ns();
    return t ? t : 1;
}

/* A folder listed (again) from the server and the difference merged into
 * the cache.  True when anything changed. */
static bool merge(share *sh, int di)
{
    char dirpath[1024];
    snprintf(dirpath, sizeof dirpath, "%s", sh->dirs[di].path);
    uint32_t id = sh->dirs[di].id;
    afp_entry *e = NULL;
    int n = 0;
    bool first = !sh->dirs[di].filled;
    sh->dirs[di].filled = true;
    int r = afp_list(sh->s, sh->vol, id, &e, &n);
    sh->dirs[di].listed_ns = listed_now();
    sh->dirs[di].listed_gen = sh->gen;
    if (r != 0)
        return false; /* (a folder gone: its parent's listing says so) */
    sh->busy = true;
    bool changed = false, kept = false;
    /* Objects no longer here: moved elsewhere, or gone. */
    if (!first)
        for (int k = 0; k < sh->nnodes; k++) {
            if (!sh->nodes[k].used || sh->nodes[k].parent != id)
                continue;
            bool listed = false;
            for (int i = 0; i < n && !listed; i++)
                listed = e[i].id == sh->nodes[k].id;
            if (!listed)
                changed |= gone_from(sh, k, &kept);
        }
    /* Objects renamed here or moved here from another folder: first out of
     * each other's way, under temporary names. */
    for (int i = 0; i < n; i++) {
        share_node *kn = node_find(sh, e[i].id);
        if (!kn || (kn->parent == id && !strcmp(kn->name, e[i].name)))
            continue;
        char from[1100], tmp[1100];
        if (!node_path(sh, kn, from, sizeof from)) {
            kn->used = false; /* from a folder the cache no longer has: new here */
            continue;
        }
        snprintf(tmp, sizeof tmp, "%s/.bbas-%u", dirpath, kn->id);
        if (move_cached(sh, from, tmp)) {
            kn->parent = id;
            snprintf(kn->name, sizeof kn->name, ".bbas-%u", kn->id);
            changed = true;
        } else {
            kn->used = false;
        }
    }
    for (int i = 0; i < n; i++) {
        char hn[256], path[1100];
        host_name(e[i].name, hn, sizeof hn);
        snprintf(path, sizeof path, "%s/%s", dirpath, hn);
        share_node *kn = node_find(sh, e[i].id);
        if (kn && !strncmp(kn->name, ".bbas-", 6)) {
            char tmp[1100];
            node_path(sh, kn, tmp, sizeof tmp);
            struct stat st;
            /* where it goes, something the server no longer has there */
            if (fm_host_exists(path)) {
                bool dir = lstat(path, &st) == 0 && S_ISDIR(st.st_mode);
                if (!remove_cached(sh, path, dir))
                    kept = true;
            }
            if (!move_cached(sh, tmp, path)) {
                kept = true; /* tried again next time */
                continue;
            }
            snprintf(kn->name, sizeof kn->name, "%s", e[i].name);
        }
        if (!kn) {
            if (e[i].dir) {
                bool made = mkdir(path, 0700) == 0;
                if (made || errno == EEXIST) {
                    add_dir(sh, path, e[i].id);
                    folder_info(path, &e[i]);
                    node_note(sh, id, &e[i]);
                    changed |= made;
                }
            } else if (fm_host_exists(path)) {
                node_note(sh, id, &e[i]); /* the program's own, already there */
            } else if (write_placeholder(sh, path, &e[i])) {
                node_note(sh, id, &e[i]);
                changed = true;
            }
            continue;
        }
        /* There (as before, or now): its sizes, dates or information changed? */
        bool same = kn->data_len == e[i].data_len && kn->rsrc_len == e[i].rsrc_len &&
                    kn->create_date == e[i].create_date && kn->modify_date == e[i].modify_date &&
                    !memcmp(kn->finder_info, e[i].finder_info, 32);
        if (same)
            continue;
        if (e[i].dir) {
            folder_info(path, &e[i]);
            node_note(sh, id, &e[i]);
        } else if (update_file(sh, path, kn, &e[i])) {
            node_note(sh, id, &e[i]);
            changed = true;
        } else {
            kept = true; /* open: later */
        }
    }
    sh->busy = false;
    bb_free(e);
    if (kept)
        sh->dirs[di].listed_ns = 0; /* listed again next time, for what was left */
    if (changed && !first) {
        utimes(dirpath, NULL); /* the folder's date, which the Finder watches */
        fm_volume_touched(sh->root);
        LOGF(LOG_IDLE, "AppleShare: %s changed on the server\n", dirpath);
    }
    return changed;
}

static bool stale(share *sh, const share_dir *d)
{
    uint64_t now = machine_time_ns();
    return d->listed_gen != sh->gen || !d->listed_ns || now < d->listed_ns || now - d->listed_ns >= FRESH_NS;
}

/* ---- filling and refreshing ---- */

/* Before a file's forks are read: from the server, if they are still
 * there.  False when the file is gone from the server (the folder listed
 * again: renamed or moved, an open fork's path follows it and it is read
 * from where it went). */
bool as_ensure_file(const char *path)
{
    share *sh = share_of(path);
    if (!sh || sh->busy || !sh->s)
        return true;
    for (int tries = 0; tries < 2; tries++) {
        int i = pending_index(sh, path);
        uint32_t dir;
        char name[32];
        if (i < 0 || !locate(sh, path, &dir, name, sizeof name))
            return true;
        mac_file mf;
        char err[128];
        if (!appledouble_read(path, &mf, err, sizeof err))
            return true;
        uint8_t *data = NULL, *rsrc = NULL;
        size_t dl = 0, rl = 0;
        int r = afp_read_fork(sh->s, sh->vol, dir, name, false, &data, &dl);
        if (r == 0)
            r = afp_read_fork(sh->s, sh->vol, dir, name, true, &rsrc, &rl);
        if (r == 0) {
            drop_pending(sh, i);
            uint8_t empty = 0;
            bb_free(mf.data);
            bb_free(mf.rsrc);
            mf.data = data ? data : &empty;
            mf.data_len = dl;
            mf.rsrc = rsrc ? rsrc : &empty;
            mf.rsrc_len = rl;
            sh->busy = true;
            appledouble_write(path, &mf, err, sizeof err);
            sh->busy = false;
            if (data)
                bb_free(data);
            if (rsrc)
                bb_free(rsrc);
            mf.data = mf.rsrc = NULL;
            mac_file_free(&mf);
            return true;
        }
        bb_free(data);
        bb_free(rsrc);
        mac_file_free(&mf);
        if (r != -5018 /* kFPObjectNotFound */ || tries) {
            drop_pending(sh, i);
            LOGF(LOG_UNIMPL, "AppleShare: %s: not read from the server (%d)\n", path, r);
            return r != -5018;
        }
        /* Not where it was: its folder listed again, whatever its age. */
        char parent[1024];
        snprintf(parent, sizeof parent, "%s", path);
        char *slash = strrchr(parent, '/');
        if (slash)
            *slash = 0;
        share_dir *d = dir_of(sh, parent);
        if (!d)
            return false;
        merge(sh, (int)(d - sh->dirs));
        /* (path, an open fork's, may have followed the file) */
        if (pending_index(sh, path) < 0)
            return fm_host_exists(path);
    }
    return true;
}

void as_ensure_dir(const char *host_dir)
{
    share *sh = share_of(host_dir);
    if (!sh || sh->busy || !connected(sh))
        return;
    share_dir *d = dir_of(sh, host_dir);
    if (d && !d->filled)
        merge(sh, (int)(d - sh->dirs));
}

void as_refresh_dir(const char *host_dir)
{
    share *sh = share_of(host_dir);
    if (!sh || sh->busy || !connected(sh))
        return;
    share_dir *d = dir_of(sh, host_dir);
    if (d && (!d->filled || stale(sh, d)))
        merge(sh, (int)(d - sh->dirs));
}

void as_refresh_parent(const char *path)
{
    share *sh = share_of(path);
    if (!sh || !strcmp(path, sh->root))
        return;
    char parent[1024];
    snprintf(parent, sizeof parent, "%s", path);
    char *slash = strrchr(parent, '/');
    if (!slash)
        return;
    *slash = 0;
    as_refresh_dir(parent);
}

/* ---- the server's notices ---- */

/* Attentions, and the volume's date: either says the volume changed,
 * which makes every listing out of date and moves the volume's date on
 * (the Finder and Standard File then enumerate again what they show). */
static void check_volume(share *sh)
{
    if (!sh->s || sh->busy)
        return;
    sh->polled_ns = machine_time_ns();
    bool changed = false;
    uint16_t codes[8];
    int n = afp_attentions(sh->s, codes, 8);
    char vn[64];
    macroman_to_utf8((const uint8_t *)sh->volume, strlen(sh->volume), vn, sizeof vn);
    for (int i = 0; i < n; i++) {
        uint16_t c = codes[i];
        LOGF(LOG_IDLE, "AppleShare: %s: attention %04x\n", vn, c);
        if (c & (AFP_ATTN_SHUTDOWN | AFP_ATTN_CRASH)) {
            char msg[256] = "", text[600];
            if (c & AFP_ATTN_MESSAGE)
                afp_server_message(sh->s, msg, sizeof msg);
            char u[400] = "";
            macroman_to_utf8((const uint8_t *)msg, strlen(msg), u, sizeof u);
            if (c & AFP_ATTN_CRASH)
                snprintf(text, sizeof text, "The server of AppleShare volume \"%s\" has stopped.", vn);
            else
                snprintf(text, sizeof text, "The server of AppleShare volume \"%s\" is shutting down in %d minutes.%s%s",
                         vn, c & AFP_ATTN_MINUTES, u[0] ? " " : "", u);
            notify_host((int)(sh - shares), text);
        } else if ((c & AFP_ATTN_NOTIFY) == AFP_ATTN_NOTIFY) {
            if (c & AFP_ATTN_VOLUME_CHANGED)
                changed = true;
        } else if (c & AFP_ATTN_MESSAGE) {
            char msg[256], u[400], text[600];
            if (afp_server_message(sh->s, msg, sizeof msg) == 0 && msg[0]) {
                macroman_to_utf8((const uint8_t *)msg, strlen(msg), u, sizeof u);
                snprintf(text, sizeof text, "Message from the server of \"%s\": %s", vn, u);
                notify_host((int)(sh - shares), text);
            }
        }
    }
    uint32_t date;
    if (afp_volume_date(sh->s, sh->vol, &date) == 0) {
        if (sh->have_vol_date && date != sh->vol_date)
            changed = true;
        sh->vol_date = date;
        sh->have_vol_date = true;
    }
    if (changed) {
        sh->gen++;
        fm_volume_touched(sh->root);
        LOGF(LOG_IDLE, "AppleShare: %s changed on the server\n", vn);
    }
}

void appleshare_check_volumes(void)
{
    for (int i = 0; i < MAX_SHARES; i++)
        if (shares[i].used && shares[i].s)
            check_volume(&shares[i]);
}

/* Before a host panel shows the cache folders: the volumes looked at, and
 * every folder listed again that is out of date. */
void appleshare_refresh_all(void)
{
    for (int i = 0; i < MAX_SHARES; i++) {
        share *sh = &shares[i];
        if (!sh->used || sh->busy || !connected(sh))
            continue;
        check_volume(sh);
        int budget = REFRESH_ALL_MAX;
        for (int k = 0; k < sh->ndirs && budget > 0; k++)
            if (sh->dirs[k].path[0] && sh->dirs[k].filled && stale(sh, &sh->dirs[k])) {
                merge(sh, k);
                budget--;
            }
    }
}

/* ---- whole-volume catalog search ---- */

/* The cache path of a directory the server has by its ID, the folders
 * along the way made in the cache (empty, so each is listed when it is
 * looked into), so a match a search found in a folder not yet listed has
 * somewhere to go.  False when it cannot be resolved. */
static bool ensure_dir_path(share *sh, uint32_t id, int depth, char *out, size_t size)
{
    if (id == 2) {
        snprintf(out, size, "%s", sh->root);
        return true;
    }
    share_dir *d = dir_by_id(sh, id);
    if (d) {
        snprintf(out, size, "%s", d->path);
        return true;
    }
    if (depth > 64)
        return false; /* a parent chain longer than any real tree */
    afp_entry e;
    if (afp_stat_id(sh->s, sh->vol, id, true, &e) != 0)
        return false;
    char parent[1024];
    if (!ensure_dir_path(sh, e.parent, depth + 1, parent, sizeof parent))
        return false;
    char hn[256];
    host_name(e.name, hn, sizeof hn);
    snprintf(out, size, "%s/%s", parent, hn);
    if (mkdir(out, 0700) != 0 && errno != EEXIST)
        return false;
    add_dir(sh, out, id);
    folder_info(out, &e);
    node_note(sh, e.parent, &e);
    return true;
}

/* An object a search matched, brought into the cache where it is on the
 * server (a folder as an empty folder, a file as a placeholder), so an
 * FSSpec for it resolves and its forks come when it is opened.  Its host
 * path is put in out; false when it cannot be placed. */
static bool materialize(share *sh, const afp_entry *e, char *out, size_t size)
{
    char parent[1024], hn[256];
    if (!e->id || !ensure_dir_path(sh, e->parent, 0, parent, sizeof parent))
        return false;
    host_name(e->name, hn, sizeof hn);
    snprintf(out, size, "%s/%s", parent, hn);
    if (e->dir) {
        if (mkdir(out, 0700) != 0 && errno != EEXIST)
            return false;
        add_dir(sh, out, e->id);
        folder_info(out, e);
        node_note(sh, e->parent, e);
    } else if (fm_host_exists(out)) {
        node_note(sh, e->parent, e); /* the program's own, or already cached */
    } else if (write_placeholder(sh, out, e)) {
        node_note(sh, e->parent, e);
    } else {
        return false;
    }
    return true;
}

/* For PBCatSearch on an AppleShare volume: the objects whose name matches
 * are found by the server's own FPCatSearch (one search of the whole
 * volume, not a listing of every folder), brought into the cache and
 * their host paths returned in *paths (malloc'd, each malloc'd; the caller
 * frees them).  The File Manager applies the full search criteria to each,
 * so a looser match here is safe.  True when the search was done on the
 * server; false when it cannot be (no name, the volume busy, or the server
 * has no FPCatSearch), and the caller walks the folders as before. */
bool as_catsearch(const char *root, const uint8_t *name, int namelen, bool partial, char ***paths, int *count)
{
    *paths = NULL;
    *count = 0;
    share *sh = share_of(root);
    if (!sh || sh->busy || namelen <= 0 || namelen > 31 || !connected(sh))
        return false;
    char nm[32];
    memcpy(nm, name, (size_t)namelen);
    nm[namelen] = 0;
    afp_entry *e = NULL;
    int n = 0;
    if (afp_catsearch(sh->s, sh->vol, nm, partial, &e, &n) != 0) {
        bb_free(e);
        return false;
    }
    char **out = bb_calloc((size_t)(n ? n : 1), sizeof *out, BB_TAG(char *));
    if (!out) {
        bb_free(e);
        return false;
    }
    sh->busy = true; /* the objects made are the server's, not the program's own changes */
    int got = 0;
    char path[1100];
    for (int i = 0; i < n; i++)
        if (materialize(sh, &e[i], path, sizeof path))
            out[got++] = bb_strdup(path);
    sh->busy = false;
    bb_free(e);
    *paths = out;
    *count = got;
    LOGF(LOG_IDLE, "AppleShare: %s: searched for \"%s\", %d matches\n", sh->root, nm, got);
    return true;
}

/* ---- changes ---- */

/* The AFP directory and MacRoman name of a host path in a share. */
static bool locate(share *sh, const char *path, uint32_t *dir, char *name, size_t n)
{
    char parent[1024];
    snprintf(parent, sizeof parent, "%s", path);
    char *slash = strrchr(parent, '/');
    if (!slash)
        return false;
    *slash = 0;
    share_dir *d = dir_of(sh, parent);
    if (!d)
        return false;
    *dir = d->id;
    mac_name(slash + 1, name, n);
    return true;
}

static share *changed_share(const char *path)
{
    share *sh = share_of(path);
    return sh && !sh->busy && connected(sh) ? sh : NULL;
}

/* After the program's own change: the object as the server has it now
 * remembered, so the next listing doesn't take it for another's. */
static void note_own(share *sh, uint32_t dir, const char *name)
{
    afp_entry e;
    if (afp_stat(sh->s, sh->vol, dir, name, &e) == 0)
        node_note(sh, dir, &e);
}

void as_file_changed(const char *path)
{
    share *sh = changed_share(path);
    uint32_t dir;
    char name[32];
    if (!sh || !locate(sh, path, &dir, name, sizeof name))
        return;
    mac_file mf;
    char err[128];
    if (!appledouble_read(path, &mf, err, sizeof err))
        return;
    if (pending_index(sh, path) >= 0) { /* forks still on the server: only its information changed */
        if (mf.has_finder_info)
            afp_set_finder_info(sh->s, sh->vol, dir, name, mf.finder_info);
        mac_file_free(&mf);
        note_own(sh, dir, name);
        return;
    }
    afp_entry e;
    if (afp_stat(sh->s, sh->vol, dir, name, &e) != 0)
        afp_create_file(sh->s, sh->vol, dir, name);
    afp_write_fork(sh->s, sh->vol, dir, name, false, mf.data, mf.data_len);
    afp_write_fork(sh->s, sh->vol, dir, name, true, mf.rsrc, mf.rsrc_len);
    if (mf.has_finder_info)
        afp_set_finder_info(sh->s, sh->vol, dir, name, mf.finder_info);
    mac_file_free(&mf);
    note_own(sh, dir, name);
}

void as_dir_created(const char *path)
{
    share *sh = changed_share(path);
    uint32_t dir, id = 0;
    char name[32];
    if (!sh || !locate(sh, path, &dir, name, sizeof name))
        return;
    if (afp_create_dir(sh->s, sh->vol, dir, name, &id) == 0) {
        share_dir *d = add_dir(sh, path, id);
        if (d) {
            d->filled = true; /* new and empty */
            d->listed_ns = listed_now();
            d->listed_gen = sh->gen;
        }
        afp_entry e;
        memset(&e, 0, sizeof e);
        e.dir = true;
        e.id = id;
        e.parent = dir;
        snprintf(e.name, sizeof e.name, "%s", name);
        if (afp_stat(sh->s, sh->vol, dir, name, &e) != 0 || e.id != id)
            e.id = id;
        node_note(sh, dir, &e);
    }
}

void as_deleted(const char *path)
{
    share *sh = changed_share(path);
    uint32_t dir;
    char name[32];
    if (sh && locate(sh, path, &dir, name, sizeof name)) {
        afp_delete(sh->s, sh->vol, dir, name);
        share_node *n = node_named(sh, dir, name);
        if (n)
            n->used = false;
        forget_under(sh, path);
    }
}

void as_moved(const char *from, const char *to)
{
    share *sh = changed_share(from);
    uint32_t fdir, tdir;
    char fname[32], tname[32];
    if (!sh || share_of(to) != sh || !locate(sh, from, &fdir, fname, sizeof fname) ||
        !locate(sh, to, &tdir, tname, sizeof tname))
        return;
    if (afp_move(sh->s, sh->vol, fdir, fname, tdir, tname) != 0)
        return;
    share_node *n = node_named(sh, fdir, fname);
    if (n) {
        n->parent = tdir;
        snprintf(n->name, sizeof n->name, "%s", tname);
    }
    /* folders and placeholders under the old path are under the new one now */
    paths_moved(sh, from, to);
}

/* The bluebox-appleshare-PID-N folder above the volume's, with what is in it. */
static void remove_cache_folder(share *sh)
{
    char base[1024];
    snprintf(base, sizeof base, "%s", sh->root);
    char *slash = strrchr(base, '/');
    if (slash) {
        *slash = 0;
        nftw(base, remove_entry, 16, FTW_DEPTH | FTW_PHYS);
    }
}

/* The sessions closed, the cache folders removed and the volumes forgotten
 * (at exit, or between tests). */
void machine_close_appleshares(void)
{
    for (int i = 0; i < MAX_SHARES; i++) {
        if (shares[i].s)
            afp_close(shares[i].s);
        if (shares[i].used && shares[i].root[0])
            remove_cache_folder(&shares[i]);
        bb_free(shares[i].dirs);
        for (int k = 0; k < shares[i].npending; k++)
            bb_free(shares[i].pending[k]);
        bb_free(shares[i].pending);
        bb_free(shares[i].nodes);
        bb_free(shares[i].node_hash);
        memset(&shares[i], 0, sizeof shares[i]);
    }
}

/* At each event call: tickles keep idle sessions open; with a host, every
 * few seconds the volume's date and the server's notices.  (Headless, only
 * a program's own enumerations look at the server again, by the machine's
 * clock, so that a run does the same each time.) */
void as_idle(void)
{
    bool host = machine_wall_clock();
    uint64_t now = machine_time_ns();
    for (int i = 0; i < MAX_SHARES; i++) {
        share *sh = &shares[i];
        if (sh->used && !sh->s)
            connected(sh); /* at the first event call: the volume there before the Open panel lists it */
        if (!sh->used || !sh->s)
            continue;
        afp_idle(sh->s);
        if (host && (now < sh->polled_ns || now - sh->polled_ns >= POLL_NS))
            check_volume(sh);
    }
}

/* Resumed: each volume's session is opened again on its next use
 * (afp_after_resume); its cache folder is the host's and is still there.
 * Every listing is out of date: the server went on meanwhile. */
void appleshare_after_resume(void)
{
    for (int i = 0; i < MAX_SHARES; i++)
        if (shares[i].used && shares[i].s) {
            afp_after_resume(shares[i].s);
            shares[i].gen++;
            shares[i].polled_ns = 0;
            LOGF(LOG_IDLE, "resume: AppleShare: %s/%s is opened again on its next use\n", shares[i].server,
                 shares[i].volume);
        }
}

/* Before the machine sleeps (a hibernate snapshot): each open session
 * tells its server with AFP's sleep notice, so the server holds the
 * session for the sleep instead of timing it out; flag 1 asks for the
 * longer time-out AFP 3 allows.  Harmless if the machine goes on after
 * all: the next call wakes the session. */
void appleshare_before_hibernate(void)
{
    for (int i = 0; i < MAX_SHARES; i++)
        if (shares[i].used && shares[i].s)
            afp_sleep(shares[i].s, 1);
}

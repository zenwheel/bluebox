/*
 * CFTimeZone as CarbonLib had it, over the host's time zone database.
 *
 * A time zone is a name and the zone's data: the tzfile ("TZif") the host
 * keeps under /usr/share/zoneinfo, as CF read it there on Mac OS X (and
 * from its own copy in CarbonLib).  The offsets come from the file's
 * transitions, and after the last one from its rule (the POSIX TZ string a
 * version 2 file ends with).  A zone made from an offset alone is named
 * "GMT+0100" and the like and has no data.  The system zone is the host's
 * (/etc/localtime); the default zone is the system's until a program sets
 * one.  CFAbsoluteTime's calendar calls (carbon_cfnum.c) take their
 * offsets from here.
 */
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "carbon_cf.h"

#define ZONEINFO "/usr/share/zoneinfo"
#define UNIX_TO_CF 978307200.0 /* 1 January 2001 GMT in Unix time */

typedef struct {
    int32_t off;
    uint8_t dst;
    uint8_t abbr; /* into the abbreviations */
} tz_type;

/* A POSIX TZ rule's change: month (1-12), week (1-5, 5 the last), day of the week (0 Sunday), or a Julian day. */
typedef struct {
    char kind; /* 'M', 'J' (1-365, no 29 February), 'n' (0-365) */
    int m, w, d, day;
    int32_t at; /* seconds after local midnight */
} tz_change;

/* A zone file read (host memory, made and freed within a call: the
 * object keeps only its name and the file, in the guest's memory, so a
 * snapshot carries it). */
typedef struct {
    int64_t *times;
    uint8_t *idx;
    uint32_t ntimes;
    tz_type *types;
    uint32_t ntypes;
    char *abbrs;
    uint32_t nabbrs;
    /* the rule after the last transition */
    bool has_rule, rule_dst;
    char std_abbr[16], dst_abbr[16];
    int32_t std_off, dst_off;
    tz_change start, end;
    int32_t fixed; /* a zone of an offset alone: the offset */
} tz_rules;

typedef struct {
    cf_obj o;
    gaddr name;    /* CFString */
    gaddr data;    /* CFData: the zone file (an empty one for an offset's zone) */
    bool file;     /* data is a zone file */
    int32_t fixed; /* a zone of an offset alone: the offset */
} cf_tz;

static gaddr system_tz, default_tz, abbrev_dict;

/* ---------------------------------------------------------------------- */
/* tzfile */

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static int64_t be64(const uint8_t *p) { return (int64_t)((uint64_t)be32(p) << 32 | be32(p + 4)); }

/* "+hh[:mm[:ss]]" or "-..." or "hh": seconds, the text after it. */
static const char *posix_offset(const char *s, int32_t *out)
{
    int sign = 1;
    if (*s == '+' || *s == '-')
        sign = *s++ == '-' ? -1 : 1;
    if (*s < '0' || *s > '9')
        return NULL;
    int32_t v = 0, part = 0, k = 0;
    for (;;) {
        part = 0;
        while (*s >= '0' && *s <= '9')
            part = part * 10 + (*s++ - '0');
        v += part * (k == 0 ? 3600 : k == 1 ? 60 : 1);
        if (*s != ':' || ++k > 2)
            break;
        s++;
    }
    *out = sign * v;
    return s;
}

static const char *posix_abbr(const char *s, char out[16])
{
    size_t n = 0;
    if (*s == '<') {
        s++;
        while (*s && *s != '>')
            if (n < 15)
                out[n++] = *s++;
            else
                s++;
        if (*s == '>')
            s++;
    } else {
        while ((*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z'))
            if (n < 15)
                out[n++] = *s++;
            else
                s++;
    }
    out[n] = 0;
    return n >= 3 ? s : NULL;
}

static const char *posix_change(const char *s, tz_change *ch)
{
    ch->at = 7200;
    if (*s == 'M') {
        ch->kind = 'M';
        if (sscanf(s + 1, "%d.%d.%d", &ch->m, &ch->w, &ch->d) != 3)
            return NULL;
        s++;
        while ((*s >= '0' && *s <= '9') || *s == '.')
            s++;
    } else {
        ch->kind = *s == 'J' ? 'J' : 'n';
        if (*s == 'J')
            s++;
        ch->day = 0;
        while (*s >= '0' && *s <= '9')
            ch->day = ch->day * 10 + (*s++ - '0');
    }
    if (*s == '/') {
        int32_t t;
        if (!(s = posix_offset(s + 1, &t)))
            return NULL;
        ch->at = t;
    }
    return s;
}

/* The rule "STDoffset[DST[offset][,start[/time],end[/time]]]"; offsets west of Greenwich are positive. */
static bool parse_rule(tz_rules *z, const char *s)
{
    int32_t off;
    if (!(s = posix_abbr(s, z->std_abbr)) || !(s = posix_offset(s, &off)))
        return false;
    z->std_off = -off;
    z->rule_dst = false;
    if (*s) {
        if (!(s = posix_abbr(s, z->dst_abbr)))
            return false;
        z->dst_off = z->std_off + 3600;
        if (*s && *s != ',') {
            if (!(s = posix_offset(s, &off)))
                return false;
            z->dst_off = -off;
        }
        if (*s == ',') {
            if (!(s = posix_change(s + 1, &z->start)) || *s != ',' || !(s = posix_change(s + 1, &z->end)))
                return false;
        } else { /* the United States' rule, as POSIX says when none is given */
            z->start = (tz_change){ 'M', 3, 2, 0, 0, 7200 };
            z->end = (tz_change){ 'M', 11, 1, 0, 0, 7200 };
        }
        z->rule_dst = true;
    }
    z->has_rule = true;
    return true;
}

static void tz_clear(tz_rules *z)
{
    bb_free(z->times);
    bb_free(z->idx);
    bb_free(z->types);
    bb_free(z->abbrs);
    z->times = NULL, z->idx = NULL, z->types = NULL, z->abbrs = NULL;
    z->ntimes = z->ntypes = z->nabbrs = 0;
    z->has_rule = false;
}

/* A tzfile's contents; false if it isn't one. */
static bool parse_tzfile(tz_rules *z, const uint8_t *b, size_t n)
{
    if (n < 44 || memcmp(b, "TZif", 4))
        return false;
    int version = b[4];
    const uint8_t *h = b;
    int tsize = 4;
    for (int pass = 0; pass < 2; pass++) {
        if (n - (size_t)(h - b) < 44 || memcmp(h, "TZif", 4))
            return false;
        uint32_t isut = be32(h + 20), isstd = be32(h + 24), leap = be32(h + 28), timecnt = be32(h + 32),
                 typecnt = be32(h + 36), charcnt = be32(h + 40);
        size_t body = (size_t)timecnt * (size_t)tsize + timecnt + typecnt * 6u + charcnt +
                      (size_t)leap * (size_t)(tsize + 4) + isstd + isut;
        if (typecnt == 0 || typecnt > 256 || timecnt > 100000 || charcnt > 4096 || n - (size_t)(h - b) - 44 < body)
            return false;
        if (pass == 1 || version < '2') {
            tz_clear(z);
            const uint8_t *p = h + 44;
            z->times = bb_malloc(timecnt ? timecnt * 8u : 8, BB_BYTES);
            z->idx = bb_malloc(timecnt ? timecnt : 1, BB_BYTES);
            for (uint32_t i = 0; i < timecnt; i++, p += tsize)
                z->times[i] = tsize == 8 ? be64(p) : (int32_t)be32(p);
            for (uint32_t i = 0; i < timecnt; i++)
                z->idx[i] = *p++ < typecnt ? p[-1] : 0;
            z->ntimes = timecnt;
            z->types = bb_malloc(typecnt * sizeof *z->types, BB_BYTES);
            for (uint32_t i = 0; i < typecnt; i++, p += 6)
                z->types[i] = (tz_type){ (int32_t)be32(p), p[4], p[5] < charcnt ? p[5] : 0 };
            z->ntypes = typecnt;
            z->abbrs = bb_malloc(charcnt + 1, BB_BYTES);
            memcpy(z->abbrs, p, charcnt);
            z->abbrs[charcnt] = 0;
            z->nabbrs = charcnt;
            p += charcnt + (size_t)leap * (size_t)(tsize + 4) + isstd + isut;
            if (pass == 1 && p < b + n && *p == '\n') { /* the footer: the rule */
                const uint8_t *e = memchr(p + 1, '\n', (size_t)(b + n - p - 1));
                if (e && e - p - 1 < 128) {
                    char rule[128];
                    memcpy(rule, p + 1, (size_t)(e - p - 1));
                    rule[e - p - 1] = 0;
                    if (rule[0])
                        parse_rule(z, rule);
                }
            }
            return true;
        }
        h += 44 + body;
        tsize = 8;
    }
    return false;
}

/* ---------------------------------------------------------------------- */
/* Offsets */

static int64_t days_from_ymd(int64_t y, int m, int d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468; /* days since 1970-01-01 */
}

static bool leap_year(int64_t y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

/* A rule's change in a year: Unix seconds, local (wall) time. */
static int64_t change_local(const tz_change *ch, int64_t year)
{
    int64_t day;
    if (ch->kind == 'M') {
        static const int mdays[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
        int m = ch->m < 1 ? 1 : ch->m > 12 ? 12 : ch->m;
        int64_t first = days_from_ymd(year, m, 1);
        int wd = (int)(((first + 4) % 7 + 7) % 7); /* 1970-01-01 was a Thursday */
        int d = 1 + ((ch->d - wd) % 7 + 7) % 7 + 7 * ((ch->w < 1 ? 1 : ch->w) - 1);
        int len = mdays[m - 1] + (m == 2 && leap_year(year));
        while (d > len)
            d -= 7;
        day = days_from_ymd(year, m, d);
    } else if (ch->kind == 'J') {
        int n = ch->day < 1 ? 1 : ch->day > 365 ? 365 : ch->day;
        day = days_from_ymd(year, 1, 1) + n - 1 + (leap_year(year) && n >= 60);
    } else {
        day = days_from_ymd(year, 1, 1) + ch->day;
    }
    return day * 86400 + ch->at;
}

/* The zone's type at a Unix time: offset, daylight saving, abbreviation. */
static void rules_at(const tz_rules *z, int64_t t, int32_t *off, bool *dst, const char **abbr)
{
    *off = z->fixed, *dst = false, *abbr = NULL;
    if (!z->ntypes && !z->has_rule)
        return;
    if (z->has_rule && (!z->ntimes || t >= z->times[z->ntimes - 1])) {
        *off = z->std_off, *abbr = z->std_abbr;
        if (z->rule_dst) {
            /* the year by standard time; summer in the south spans the new year */
            int64_t days = (t + z->std_off) / 86400 - ((t + z->std_off) % 86400 < 0);
            int64_t year = 1970 + (int64_t)floor((double)days / 365.2425);
            while (days_from_ymd(year + 1, 1, 1) <= days)
                year++;
            while (days_from_ymd(year, 1, 1) > days)
                year--;
            int64_t s = change_local(&z->start, year) - z->std_off, e = change_local(&z->end, year) - z->dst_off;
            if (s < e ? t >= s && t < e : t >= s || t < e)
                *off = z->dst_off, *dst = true, *abbr = z->dst_abbr;
        }
        return;
    }
    uint32_t type = 0;
    if (z->ntimes && t >= z->times[0]) {
        uint32_t lo = 0, hi = z->ntimes;
        while (hi - lo > 1) {
            uint32_t mid = (lo + hi) / 2;
            if (z->times[mid] <= t)
                lo = mid;
            else
                hi = mid;
        }
        type = z->idx[lo];
    } else {
        /* before the first transition: the first standard time type */
        for (uint32_t i = 0; i < z->ntypes; i++)
            if (!z->types[i].dst) {
                type = i;
                break;
            }
    }
    *off = z->types[type].off;
    *dst = z->types[type].dst != 0;
    *abbr = z->abbrs + z->types[type].abbr;
}

static cf_tz *tz_of(gaddr ref) { return cf_get_type(ref, CFT_TIMEZONE); }

/* A zone's offset, daylight saving and abbreviation (abbr[16], "" for none) at a Unix time. */
static void zone_at(const cf_tz *z, int64_t t, int32_t *off, bool *dst, char abbr[16])
{
    tz_rules r = { .fixed = z->fixed };
    *off = z->fixed, *dst = false, abbr[0] = 0;
    uint32_t n = 0;
    gaddr bytes = z->file && z->data ? cfdata_bytes(z->data, &n) : 0;
    if (!bytes || !n)
        return;
    uint8_t *b = bb_malloc(n, BB_BYTES);
    gget(b, bytes, n);
    if (parse_tzfile(&r, b, n)) {
        const char *a;
        rules_at(&r, t, off, dst, &a);
        if (a)
            snprintf(abbr, 16, "%s", a);
    }
    tz_clear(&r);
    bb_free(b);
}

static int64_t unix_of(double at) { return (int64_t)floor(at + UNIX_TO_CF); }

double cftz_seconds_from_gmt(gaddr tz, double at)
{
    cf_tz *z = tz ? tz_of(tz) : NULL;
    if (!z)
        return 0; /* no zone: GMT, as CarbonLib's calendar calls took a NULL one */
    int32_t off;
    bool dst;
    char abbr[16];
    zone_at(z, unix_of(at), &off, &dst, abbr);
    return off;
}

double cftz_local_to_absolute(gaddr tz, double local)
{
    double guess = local - cftz_seconds_from_gmt(tz, local);
    return local - cftz_seconds_from_gmt(tz, guess);
}

/* ---------------------------------------------------------------------- */
/* The class */

static void tz_finalize(cf_obj *o)
{
    cf_tz *z = (cf_tz *)o;
    if (z->name)
        cf_release(z->name);
    if (z->data)
        cf_release(z->data);
    z->name = z->data = 0;
}

static bool tz_equal(cf_obj *a, cf_obj *b)
{
    cf_tz *x = (cf_tz *)a, *y = (cf_tz *)b;
    if (!cf_equal(x->name, y->name))
        return false;
    if (!x->file || !y->file)
        return !x->file && !y->file && x->fixed == y->fixed;
    return cf_equal(x->data, y->data);
}

static uint32_t tz_hash(cf_obj *o) { return cf_hash(((cf_tz *)o)->name); }

static void tz_describe(cf_obj *o, cf_text *out)
{
    char *n = cfstr_utf8(((cf_tz *)o)->name);
    text_printf(out, "%s", n ? n : "");
    bb_free(n);
}

static const cf_class tz_class = { "CFTimeZone", tz_finalize, NULL, tz_equal, tz_hash, tz_describe };

/* A zone by name and its tzfile bytes (none: an offset). */
static gaddr tz_make(gaddr alloc, const char *name, const uint8_t *data, size_t n, int32_t fixed)
{
    cf_tz *z = cf_new(CFT_TIMEZONE, sizeof *z, alloc, 0);
    if (!z)
        return 0;
    z->fixed = fixed;
    tz_rules r = { 0 };
    bool ok = !data || parse_tzfile(&r, data, n);
    tz_clear(&r);
    if (!ok) {
        cf_release(z->o.ref);
        return 0;
    }
    z->file = data != NULL;
    z->name = cfstr_from_utf8(name);
    z->data = data ? cfdata_new(alloc, data, (uint32_t)n, false) : 0;
    return z->o.ref;
}

static bool zone_name_ok(const char *name)
{
    return name[0] && name[0] != '/' && !strstr(name, "..") && strlen(name) < 200;
}

static bool read_zone(const char *name, uint8_t **b, size_t *n)
{
    if (!zone_name_ok(name))
        return false;
    char path[512];
    snprintf(path, sizeof path, ZONEINFO "/%s", name);
    if (!cf_read_host_file(path, b, n))
        return false;
    if (*n < 4 || memcmp(*b, "TZif", 4)) {
        bb_free(*b);
        return false;
    }
    return true;
}

static void gmt_name(char out[16], int32_t off)
{
    int32_t a = off < 0 ? -off : off;
    if (!off)
        snprintf(out, 16, "GMT");
    else if (a % 60)
        snprintf(out, 16, "GMT%c%02d%02d%02d", off < 0 ? '-' : '+', a / 3600, a / 60 % 60, a % 60);
    else
        snprintf(out, 16, "GMT%c%02d%02d", off < 0 ? '-' : '+', a / 3600, a / 60 % 60);
}

static gaddr tz_with_offset(gaddr alloc, int32_t off)
{
    char name[16];
    gmt_name(name, off);
    return tz_make(alloc, name, NULL, 0, off);
}

/* "GMT", "GMT+1", "GMT-0530", "GMT+05:30": the offset. */
static bool parse_gmt(const char *s, int32_t *off)
{
    if (strncmp(s, "GMT", 3) && strncmp(s, "UTC", 3))
        return false;
    s += 3;
    if (!*s) {
        *off = 0;
        return true;
    }
    if (*s != '+' && *s != '-')
        return false;
    int sign = *s++ == '-' ? -1 : 1, h = 0, m = 0, digits = 0;
    while (*s >= '0' && *s <= '9' && digits < 4)
        h = h * 10 + (*s++ - '0'), digits++;
    if (digits == 4)
        m = h % 100, h /= 100;
    else if (digits == 3)
        m = h % 100, h /= 100;
    if (*s == ':') {
        s++;
        m = 0;
        while (*s >= '0' && *s <= '9')
            m = m * 10 + (*s++ - '0');
    }
    if (*s || !digits || h > 18 || m > 59)
        return false;
    *off = sign * (h * 3600 + m * 60);
    return true;
}

static gaddr tz_by_name(gaddr alloc, const char *name)
{
    int32_t off;
    uint8_t *b;
    size_t n;
    if (read_zone(name, &b, &n)) {
        gaddr r = tz_make(alloc, name, b, n, 0);
        bb_free(b);
        return r;
    }
    if (parse_gmt(name, &off))
        return tz_with_offset(alloc, off);
    return 0;
}

/* The host's own zone: /etc/localtime's link into the zone folder, or TZ. */
static gaddr host_zone(void)
{
    char buf[512];
    const char *env = getenv("TZ");
    if (env && *env) {
        const char *e = env[0] == ':' ? env + 1 : env;
        gaddr z = tz_by_name(0, e);
        if (z)
            return z;
    }
    ssize_t k = readlink("/etc/localtime", buf, sizeof buf - 1);
    if (k > 0) {
        buf[k] = 0;
        const char *p = strstr(buf, "zoneinfo/");
        if (p) {
            gaddr z = tz_by_name(0, p + 9);
            if (z)
                return z;
        }
    }
    uint8_t *b;
    size_t n;
    if (cf_read_host_file("/etc/localtime", &b, &n)) {
        gaddr z = tz_make(0, "Local", b, n, 0);
        bb_free(b);
        if (z)
            return z;
    }
    return tz_with_offset(0, 0);
}

static gaddr the_system(void)
{
    if (!system_tz)
        system_tz = host_zone();
    return system_tz;
}

/* The abbreviations CF knew without being told, to their zones. */
static const char *const known_abbrevs[][2] = {
    { "ADT", "America/Halifax" },    { "AFT", "Asia/Kabul" },          { "AKDT", "America/Juneau" },
    { "AKST", "America/Juneau" },    { "AST", "America/Halifax" },     { "BST", "Europe/London" },
    { "CDT", "America/Chicago" },    { "CEST", "Europe/Paris" },       { "CET", "Europe/Paris" },
    { "CST", "America/Chicago" },    { "EDT", "America/New_York" },    { "EEST", "Europe/Athens" },
    { "EET", "Europe/Athens" },      { "EST", "America/New_York" },    { "GMT", "GMT" },
    { "HKT", "Asia/Hong_Kong" },     { "HST", "Pacific/Honolulu" },    { "IST", "Asia/Calcutta" },
    { "JST", "Asia/Tokyo" },         { "MDT", "America/Denver" },      { "MSD", "Europe/Moscow" },
    { "MSK", "Europe/Moscow" },      { "MST", "America/Denver" },      { "NZDT", "Pacific/Auckland" },
    { "NZST", "Pacific/Auckland" },  { "PDT", "America/Los_Angeles" }, { "PST", "America/Los_Angeles" },
    { "SGT", "Asia/Singapore" },     { "UTC", "UTC" },                 { "WEST", "Europe/Lisbon" },
    { "WET", "Europe/Lisbon" },
};

static gaddr abbreviations(void)
{
    if (!abbrev_dict) {
        abbrev_dict = cfdict_new(0, false);
        for (size_t i = 0; i < sizeof known_abbrevs / sizeof known_abbrevs[0]; i++) {
            gaddr k = cfstr_from_utf8(known_abbrevs[i][0]), v = cfstr_from_utf8(known_abbrevs[i][1]);
            cfdict_set(abbrev_dict, k, v);
            cf_release(k);
            cf_release(v);
        }
    }
    return abbrev_dict;
}

/* ---------------------------------------------------------------------- */
/* Exports */

static void tz_CFTimeZoneGetTypeID(ppc_cpu *c) { RETURN(CFT_TIMEZONE); }

static void tz_CFTimeZoneCopySystem(ppc_cpu *c) { RETURN(cf_retain(the_system())); }

static void tz_CFTimeZoneResetSystem(ppc_cpu *c)
{
    if (system_tz)
        cf_release(system_tz);
    system_tz = 0;
    RETURN_VOID();
}

static void tz_CFTimeZoneCopyDefault(ppc_cpu *c) { RETURN(cf_retain(default_tz ? default_tz : the_system())); }

static void tz_CFTimeZoneSetDefault(ppc_cpu *c)
{
    gaddr z = R(0);
    if (z && tz_of(z)) {
        cf_retain(z);
        if (default_tz)
            cf_release(default_tz);
        default_tz = z;
    }
    RETURN_VOID();
}

/* The zone folder's zones, by their names (its own folders too, not the posix/right copies). */
static void list_zones(gaddr array, const char *dir, const char *prefix, int depth)
{
    DIR *d = opendir(dir);
    if (!d)
        return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.' || !strcmp(e->d_name, "posix") || !strcmp(e->d_name, "right") ||
            !strcmp(e->d_name, "Etc") || strchr(e->d_name, '.'))
            continue;
        char path[1024], name[512];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        snprintf(name, sizeof name, "%s%s", prefix, e->d_name);
        struct stat st;
        if (stat(path, &st))
            continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth < 3) {
                char p2[512];
                snprintf(p2, sizeof p2, "%s/", name);
                list_zones(array, path, p2, depth + 1);
            }
            continue;
        }
        if (!(e->d_name[0] >= 'A' && e->d_name[0] <= 'Z'))
            continue;
        FILE *f = fopen(path, "rb");
        char magic[4] = { 0 };
        bool ok = f && fread(magic, 1, 4, f) == 4 && !memcmp(magic, "TZif", 4);
        if (f)
            fclose(f);
        if (ok && strchr(name, '/')) {
            gaddr s = cfstr_from_utf8(name);
            cfarray_append(array, s);
            cf_release(s);
        }
    }
    closedir(d);
}

static void tz_CFTimeZoneCopyKnownNames(ppc_cpu *c)
{
    gaddr a = cfarray_new(0, NULL, 0, true);
    list_zones(a, ZONEINFO, "", 0);
    RETURN(a);
}

static void tz_CFTimeZoneCopyAbbreviationDictionary(ppc_cpu *c) { RETURN(cf_retain(abbreviations())); }

static void tz_CFTimeZoneSetAbbreviationDictionary(ppc_cpu *c)
{
    gaddr d = R(0);
    if (d && cf_type_of(d) == CFT_DICTIONARY) {
        cf_retain(d);
        if (abbrev_dict)
            cf_release(abbrev_dict);
        abbrev_dict = d;
    }
    RETURN_VOID();
}

/* CFTimeZoneCreate(allocator, name, data): a zone of the tzfile given. */
static void tz_CFTimeZoneCreate(ppc_cpu *c)
{
    char *name = cfstr_utf8(R(1));
    uint32_t n = 0;
    gaddr bytes = R(2) ? cfdata_bytes(R(2), &n) : 0;
    gaddr r = 0;
    if (name && bytes && n) {
        uint8_t *b = bb_malloc(n, BB_BYTES);
        gget(b, bytes, n);
        r = tz_make(R(0), name, b, n, 0);
        bb_free(b);
    }
    bb_free(name);
    RETURN(r);
}

/* CFTimeZoneCreateWithTimeIntervalFromGMT(allocator, interval): interval in f1. */
static void tz_CFTimeZoneCreateWithTimeIntervalFromGMT(ppc_cpu *c)
{
    double ti = ppc_fpr(c, 1);
    if (!(fabs(ti) <= 18 * 3600.0))
        RETURN(0);
    RETURN(tz_with_offset(R(0), (int32_t)lround(ti)));
}

/* CFTimeZoneCreateWithName(allocator, name, tryAbbrev) */
static void tz_CFTimeZoneCreateWithName(ppc_cpu *c)
{
    char *name = cfstr_utf8(R(1));
    gaddr r = 0;
    if (name) {
        if ((R(2) & 0xFF)) {
            uint32_t v;
            if (cfdict_get(abbreviations(), R(1), &v)) {
                char *full = cfstr_utf8(v);
                if (full)
                    r = tz_by_name(R(0), full);
                bb_free(full);
            }
        }
        if (!r)
            r = tz_by_name(R(0), name);
    }
    bb_free(name);
    RETURN(r);
}

static void tz_CFTimeZoneGetName(ppc_cpu *c)
{
    cf_tz *z = tz_of(R(0));
    RETURN(z ? z->name : 0);
}

static void tz_CFTimeZoneGetData(ppc_cpu *c)
{
    cf_tz *z = tz_of(R(0));
    if (z && !z->data) /* an offset's zone: no file, empty data */
        z->data = cfdata_new(z->o.alloc, NULL, 0, false);
    RETURN(z ? z->data : 0);
}

/* CFTimeZoneGetSecondsFromGMT(tz, at): at in f1. */
static void tz_CFTimeZoneGetSecondsFromGMT(ppc_cpu *c)
{
    cf_return_double(c, tz_of(R(0)) ? cftz_seconds_from_gmt(R(0), ppc_fpr(c, 1)) : 0);
}

static void tz_CFTimeZoneCopyAbbreviation(ppc_cpu *c)
{
    cf_tz *z = tz_of(R(0));
    if (!z)
        RETURN(0);
    int32_t off;
    bool dst;
    char abbr[16];
    zone_at(z, unix_of(ppc_fpr(c, 1)), &off, &dst, abbr);
    if (!abbr[0])
        gmt_name(abbr, off);
    RETURN(cfstr_from_utf8(abbr));
}

static void tz_CFTimeZoneIsDaylightSavingTime(ppc_cpu *c)
{
    cf_tz *z = tz_of(R(0));
    if (!z)
        RETURN(0);
    int32_t off;
    bool dst;
    char abbr[16];
    zone_at(z, unix_of(ppc_fpr(c, 1)), &off, &dst, abbr);
    RETURN(dst);
}

void cftz_reset(void)
{
    /* the objects go with the guest's memory (carbon_cf.c) */
    system_tz = default_tz = abbrev_dict = 0;
    cf_register_class(CFT_TIMEZONE, &tz_class);
}

const ppc_export cftz_exports[] = {
    { "CFTimeZoneGetTypeID", tz_CFTimeZoneGetTypeID },
    { "CFTimeZoneCopySystem", tz_CFTimeZoneCopySystem },
    { "CFTimeZoneResetSystem", tz_CFTimeZoneResetSystem },
    { "CFTimeZoneCopyDefault", tz_CFTimeZoneCopyDefault },
    { "CFTimeZoneSetDefault", tz_CFTimeZoneSetDefault },
    { "CFTimeZoneCopyKnownNames", tz_CFTimeZoneCopyKnownNames },
    { "CFTimeZoneCopyAbbreviationDictionary", tz_CFTimeZoneCopyAbbreviationDictionary },
    { "CFTimeZoneSetAbbreviationDictionary", tz_CFTimeZoneSetAbbreviationDictionary },
    { "CFTimeZoneCreate", tz_CFTimeZoneCreate },
    { "CFTimeZoneCreateWithTimeIntervalFromGMT", tz_CFTimeZoneCreateWithTimeIntervalFromGMT },
    { "CFTimeZoneCreateWithName", tz_CFTimeZoneCreateWithName },
    { "CFTimeZoneGetName", tz_CFTimeZoneGetName },
    { "CFTimeZoneGetData", tz_CFTimeZoneGetData },
    { "CFTimeZoneGetSecondsFromGMT", tz_CFTimeZoneGetSecondsFromGMT },
    { "CFTimeZoneCopyAbbreviation", tz_CFTimeZoneCopyAbbreviation },
    { "CFTimeZoneIsDaylightSavingTime", tz_CFTimeZoneIsDaylightSavingTime },
};
const unsigned cftz_export_count = sizeof cftz_exports / sizeof cftz_exports[0];

/*
 * The Network Setup library (CfgOpenTpt, "Network Setup Library" in Mac
 * OS 8.5 and 9's Extensions folder): Open Transport's configuration
 * database, which the TCP/IP, AppleTalk, Modem and Remote Access control
 * panels kept their settings in and programs read and changed through the
 * OTCfg* calls (NetworkSetup.h, Universal Interfaces 3.4; Technote 1176,
 * "Network Setup").
 *
 * The database is areas (a location's set of settings: one, "Default",
 * is current), each holding entities (a class, a type and a name: the
 * TCP/IP configuration 'otnc'/'tcp4', AppleTalk's 'otnc'/'atlk', the
 * protocols' global settings 'otgl'/..., the active set 'otsc'/'otst'),
 * each a list of preferences by OSType.  A program changing it opens a
 * copy of an area (OTCfgBeginAreaModifications), changes the copy and
 * commits it, which replaces the area and calls the notifiers.
 *
 * Here the TCP/IP configuration Blue Box starts with is the host's, read
 * when asked: the address and mask of its primary interface ('iitf', DHCP
 * when the interface has a lease), the default router ('irte'), the name
 * servers ('idns'), the domain ('ihst') and search domains ('isdm'), and
 * the DHCP lease ('dclt').  Those are never written back: a program
 * setting them is told noErr and the host's network is left as it is
 * (the log says so).  Everything else (the modules to push below IP,
 * 'crpt' and 'blip', which IPNetRouter and IPNetMonitor set; AppleTalk's,
 * the modem's and Remote Access's settings; areas and entities a program
 * makes) is kept, in the System Folder's Preferences ("Blue Box Network
 * Setup"), so the next program sees it.
 *
 * Open Transport 1's own file for TCP/IP, "TCP/IP Preferences" in the
 * Preferences folder, is kept too, as Mac OS 8.5's Network Setup kept it
 * beside the database: programs written for OT 1 read it and change it
 * with the Resource Manager (IPNetMonitor looks there for its module below
 * IP before it asks Network Setup).  Each TCP/IP configuration of the
 * current area is its preferences as resources of the same types with the
 * configuration's ID (128 on), its name the name of an empty 'cnam' of
 * that ID; 'ccfg' 1 holds the active one's ID and the control panel's
 * own settings ('ulvl', 'wpos' ...) are ID 128, as Open Transport 1.1's
 * installer wrote it.  The file is written whenever the database is kept;
 * a program's change to it (other than the host's addresses) is read back
 * into the database when Open Transport next looks.
 *
 * Guessed where Apple never said: the entities' ID strings, the area's
 * name, 'iitf''s port path and module as Pascal strings, its framing
 * value, and OTCfgEncrypt's scrambling (a reversible one keyed by the
 * user name; Apple's own algorithm was never published).
 */
#include <arpa/inet.h>
#include <resolv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "bbclock.h"
#include "forks.h"
#include "machine.h"
#include "ot_internal.h"
#include "ppc_bridge.h"
#include "tb_internal.h"

#define R(n) (c->gpr[3 + (n)])
#define RETURN(v) do { c->gpr[3] = (uint32_t)(v); c->pc = c->lr; } while (0)

#define FOURCC(a, b, c4, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c4) << 8 | (uint32_t)(d))

enum {
    kCfgErrDatabaseChanged = -3290, kCfgErrAreaNotFound = -3291, kCfgErrAreaAlreadyExists = -3292,
    kCfgErrAreaNotOpen = -3293, kCfgErrConfigLocked = -3294, kCfgErrEntityNotFound = -3295,
    kCfgErrEntityAlreadyExists = -3296, kCfgErrPrefsTypeNotFound = -3297, kCfgErrDataTruncated = -3298,
    kCfgErrFileCorrupted = -3299, kPermErr = -54,
};
enum { kOTCfgDatabaseChanged = 0x10000000 };
#define ANY FOURCC('*', '*', '*', '*')

/* Classes, types and preferences */
#define C_CONN FOURCC('o', 't', 'n', 'c')
#define C_GLOBAL FOURCC('o', 't', 'g', 'l')
#define C_SETS FOURCC('o', 't', 's', 'c')
#define T_TCP FOURCC('t', 'c', 'p', '4')
#define T_ATLK FOURCC('a', 't', 'l', 'k')
#define T_MODEM FOURCC('m', 'o', 'd', 'm')
#define T_REMOTE FOURCC('a', 'r', 'a', ' ')
#define T_DNS FOURCC('d', 'n', 's', ' ')
#define T_SET FOURCC('o', 't', 's', 't')
#define P(s) FOURCC((s)[0], (s)[1], (s)[2], (s)[3])

/* Sizes of the records (mac68k alignment) */
enum {
    ENTITY_REF_SIZE = 264, ENTITY_INFO_SIZE = 336, SETS_ELEMENT_SIZE = ENTITY_REF_SIZE + ENTITY_INFO_SIZE,
    PREFS_HEADER_SIZE = 8, ATALK_GENERAL_SIZE = 274,
};

enum { MAX_AREAS = 8, MAX_ENTS = 64, MAX_PREFS = 40, MAX_DBS = 16, MAX_NOTIFIERS = 16, MAX_ACCESS = 64 };

typedef struct {
    uint32_t type, size;
    uint8_t *data; /* bb_malloc'd */
} ns_pref;

typedef struct {
    bool used;
    uint32_t area;
    uint32_t cls, type;
    uint8_t name[256]; /* Pascal strings */
    uint8_t id[256];
    bool host; /* the host's TCP/IP: its addresses come from the host when read */
    int npref;
    ns_pref pref[MAX_PREFS];
} ns_entity;

typedef struct {
    bool used;
    uint32_t id;
    uint8_t name[256];
    bool temp;        /* a copy being modified */
    uint32_t of;      /* ...of this area */
    uint32_t writing; /* the copy of this one being modified, 0 */
    int opened;       /* OTCfgOpenArea's count */
} ns_area;

typedef struct {
    bool used;
    uint32_t db;
    uint32_t cls, type;
    gaddr proc, ctx;
} ns_notifier;

typedef struct {
    bool used;
    int ent;
    bool writer;
} ns_access;

static bool loaded;
static uint32_t next_id;        /* area IDs and entity ID strings */
static uint32_t current_area;
static ns_area areas[MAX_AREAS];
static ns_entity ents[MAX_ENTS];
static bool db_open[MAX_DBS];
static ns_notifier notifiers[MAX_NOTIFIERS];
static ns_access access_ids[MAX_ACCESS];

enum { DB_MAGIC = 0x4E530000u, ACCESS_MAGIC = 0x4E410000u };

/* Each change to the entities or the current area, counted: what is worked
 * out from them at every poll of Open Transport's (below_ip) is kept until
 * the next.  Host state, as what it keeps is (made again after a restore,
 * g_restore_epoch). */
BB_HOST static unsigned db_gen;
static void db_changed(void) { db_gen++; }

/* A four-character code for the log. */
static const char *fcc(uint32_t v, char out[5])
{
    for (int i = 0; i < 4; i++) {
        char ch = (char)(v >> (24 - 8 * i));
        out[i] = ch >= 32 && ch < 127 ? ch : '?';
    }
    out[4] = 0;
    return out;
}

/* ---- Bytes ---- */

typedef struct {
    uint8_t b[8192];
    uint32_t n;
} buf_t;

static void b8(buf_t *b, uint32_t v)
{
    if (b->n < sizeof b->b)
        b->b[b->n++] = (uint8_t)v;
}
static void b16(buf_t *b, uint32_t v)
{
    b8(b, v >> 8);
    b8(b, v);
}
static void b32(buf_t *b, uint32_t v)
{
    b16(b, v >> 16);
    b16(b, v);
}
static void bzero_n(buf_t *b, uint32_t n)
{
    while (n--)
        b8(b, 0);
}
/* A Pascal string packed (its length and characters). */
static void bpstr(buf_t *b, const char *s)
{
    size_t n = strlen(s) > 255 ? 255 : strlen(s);
    b8(b, (uint32_t)n);
    for (size_t i = 0; i < n; i++)
        b8(b, (uint8_t)s[i]);
}
/* A Pascal string in a field of size bytes. */
static void bpstr_field(buf_t *b, const char *s, uint32_t size)
{
    uint32_t start = b->n;
    size_t n = strlen(s) > size - 1 ? size - 1 : strlen(s);
    b8(b, (uint32_t)n);
    for (size_t i = 0; i < n; i++)
        b8(b, (uint8_t)s[i]);
    bzero_n(b, size - (b->n - start));
}
static void bcstr_field(buf_t *b, const char *s, uint32_t size)
{
    uint32_t start = b->n;
    for (size_t i = 0; s[i] && i < size - 1; i++)
        b8(b, (uint8_t)s[i]);
    bzero_n(b, size - (b->n - start));
}

static void pstr_set(uint8_t *p, const char *s)
{
    size_t n = strlen(s) > 255 ? 255 : strlen(s);
    p[0] = (uint8_t)n;
    memcpy(p + 1, s, n);
}

static bool pstr_eq(const uint8_t *a, const uint8_t *b) { return a[0] == b[0] && !memcmp(a + 1, b + 1, a[0]); }

static void pstr_get(uint8_t *out, gaddr a)
{
    out[0] = a ? rd8(a) : 0;
    if (out[0])
        gget(out + 1, a + 1, out[0]);
}

/* ---- The host's TCP/IP, as its preferences ---- */

static void host_resolver(uint32_t *dns, int *ndns, int maxdns, char (*search)[256], int *nsearch, int maxsearch,
                          char *domain, size_t domsize)
{
    *ndns = *nsearch = 0;
    domain[0] = 0;
    struct __res_state st;
    memset(&st, 0, sizeof st);
    if (res_ninit(&st) != 0)
        return;
    for (int i = 0; i < st.nscount && *ndns < maxdns; i++)
        if (st.nsaddr_list[i].sin_family == AF_INET)
            dns[(*ndns)++] = ntohl(st.nsaddr_list[i].sin_addr.s_addr);
    for (int i = 0; i < MAXDNSRCH && st.dnsrch[i] && *nsearch < maxsearch; i++)
        snprintf(search[(*nsearch)++], 256, "%s", st.dnsrch[i]);
    snprintf(domain, domsize, "%s", st.defdname[0] ? st.defdname : (*nsearch ? search[0] : ""));
#ifdef __APPLE__
    res_ndestroy(&st); /* res_nclose leaves the state's memory allocated here */
#else
    res_nclose(&st);
#endif
}

/* Seconds since 1904, as the Mac counts them, from a host time. */
static uint32_t mac_time(time_t t) { return (uint32_t)((int64_t)t + 2082844800LL); }

/* Whether the primary interface's address came from DHCP, and its lease
 * (asked of the host at most every ten seconds: ipconfig is run for it). */
static bool host_lease(const ot_ifinfo *e, uint32_t *server, uint32_t *secs)
{
    static BB_HOST time_t when;
    static BB_HOST char ifname[16];
    static BB_HOST bool leased;
    static BB_HOST uint32_t lease_server, lease_secs;
    time_t now = time(NULL);
    if (when && now - when < 10 && !strcmp(ifname, e->name)) {
        *server = lease_server;
        *secs = lease_secs;
        return leased;
    }
    when = now;
    snprintf(ifname, sizeof ifname, "%s", e->name);
    uint8_t v[256];
    int len = 0;
    lease_server = lease_secs = 0;
    leased = ot_dhcp_option(e->name, 51, v, &len) && len == 4;
    if (leased) {
        lease_secs = (uint32_t)v[0] << 24 | (uint32_t)v[1] << 16 | (uint32_t)v[2] << 8 | v[3];
        if (ot_dhcp_option(e->name, 54, v, &len) && len == 4)
            lease_server = (uint32_t)v[0] << 24 | (uint32_t)v[1] << 16 | (uint32_t)v[2] << 8 | v[3];
    }
    *server = lease_server;
    *secs = lease_secs;
    return leased;
}

/* One of the host's TCP/IP preferences, or false for one that isn't. */
static bool host_pref(uint32_t type, buf_t *b)
{
    ot_ifinfo e;
    memset(&e, 0, sizeof e);
    ot_primary_interface(&e);
    uint32_t server, secs;
    bool dhcp = host_lease(&e, &server, &secs);
    b->n = 0;
    if (type == P("iitf")) {
        b16(b, 1);
        b8(b, dhcp ? 3 /* kOTCfgDHCPConfig */ : 0 /* kOTCfgManualConfig */);
        b32(b, e.addr);
        b32(b, e.mask);
        bpstr(b, "");                 /* the AppleTalk zone (MacIP): none */
        bpstr_field(b, "enet", 36);   /* the port */
        bpstr_field(b, "", 32);       /* a module: none */
        b32(b, 1);                    /* kOTFramingEthernet */
        return true;
    }
    if (type == P("irte")) {
        b16(b, e.gateway ? 1 : 0);
        if (e.gateway) {
            b32(b, 0);
            b32(b, e.gateway);
            b16(b, 0);
            b16(b, 0);
        }
        return true;
    }
    uint32_t dns[16];
    char search[8][256], domain[256];
    int ndns, nsearch;
    host_resolver(dns, &ndns, 16, search, &nsearch, 8, domain, sizeof domain);
    if (type == P("idns")) {
        b16(b, (uint32_t)ndns);
        for (int i = 0; i < ndns; i++)
            b32(b, dns[i]);
        return true;
    }
    if (type == P("ihst")) {
        b8(b, 1);
        b8(b, 0);
        bpstr(b, domain);
        bpstr(b, "");
        return true;
    }
    if (type == P("isdm")) {
        b16(b, (uint32_t)nsearch);
        for (int i = 0; i < nsearch; i++)
            bpstr(b, search[i]);
        if (!nsearch)
            bpstr(b, "");
        return true;
    }
    if (type == P("dclt")) {
        if (!dhcp)
            return false;
        time_t now = time(NULL);
        b32(b, e.addr);
        b32(b, server);
        b32(b, mac_time(now));
        b32(b, mac_time(now + (time_t)secs));
        return true;
    }
    return false;
}

static bool host_type(uint32_t type)
{
    return type == P("iitf") || type == P("irte") || type == P("idns") || type == P("ihst") || type == P("isdm") ||
           type == P("dclt");
}

/* ---- The defaults: what a fresh entity of a class and type holds ---- */

static void atalk_general(buf_t *b)
{
    char zone[33] = "";
    at_my_zone(zone);
    b16(b, 0);           /* fVersion */
    b16(b, 0);           /* fNumPrefs */
    b32(b, ot_default_port_ref());
    b32(b, 0);           /* fLink */
    bzero_n(b, 32);      /* fPrefs */
    /* AARP */
    b16(b, 1); b16(b, 40); b32(b, 8); b32(b, 10000); b32(b, 4); b32(b, 6); b32(b, 100); b32(b, 200); b32(b, 10);
    b32(b, 200); b32(b, 8);
    /* DDP */
    b16(b, 1); b16(b, 68); b32(b, 586); b8(b, 0xFF /* active */); b8(b, at_node()); b16(b, 0); b16(b, 3); b16(b, 200);
    b32(b, 250); b32(b, 40000); b32(b, 50000); b32(b, 4096); b8(b, 0); b8(b, 0);
    bpstr_field(b, zone, 33); b8(b, 0);
    /* NBP */
    b16(b, 1); b16(b, 18); b32(b, 584); b32(b, 800); b32(b, 3); b8(b, 0); b8(b, 0);
    /* ZIP */
    b16(b, 1); b16(b, 18); b32(b, 2000); b32(b, 2000); b16(b, 4000); b8(b, 4); b8(b, 4); b8(b, 0); b8(b, 0);
    /* ATP */
    b16(b, 1); b16(b, 18); b32(b, 578); b32(b, 2000); b32(b, 8); b8(b, 0); b8(b, 0);
    /* ADSP */
    b16(b, 1); b16(b, 42); b32(b, 16); b32(b, 572); b32(b, 572); b32(b, 3000); b32(b, 30000); b32(b, 100); b32(b, 100);
    b32(b, 27648); b8(b, 3); b8(b, 3); b8(b, 4); b8(b, 48); b8(b, 0); b8(b, 0);
    /* PAP */
    b16(b, 1); b16(b, 16); b32(b, 2000); b32(b, 15000); b8(b, 0); b8(b, 8); b8(b, 8); b8(b, 0);
    /* ASP */
    b16(b, 1); b16(b, 10); b32(b, 30000); b8(b, 8); b8(b, 8);
}

/* The default value of a preference, false if the entity has none such. */
static bool default_pref(uint32_t cls, uint32_t type, uint32_t pt, buf_t *b)
{
    b->n = 0;
    const uint32_t rv = 0x00020003; /* kOTCfgRemoteDefaultVersion */
    if (pt == P("pnam")) {
        bpstr(b, "Default");
        return true;
    }
    if (pt == P("cvrs") && cls == C_CONN) {
        b16(b, 1);
        return true;
    }
    if (cls == C_CONN && type == T_TCP) {
        if (host_type(pt))
            return host_pref(pt, b);
        if (pt == P("port")) bpstr(b, "Ethernet");
        else if (pt == P("prot")) bcstr_field(b, "tcp", 4);
        else if (pt == P("dtyp")) b16(b, 10 /* kOTEthernetDevice */);
        else if (pt == P("dcid")) bpstr(b, "");
        else if (pt == P("unld")) b16(b, 2 /* kOTCfgTCPActiveAlwaysLoaded */);
        else if (pt == P("stng")) bzero_n(b, 27);
        else if (pt == P("opts")) b32(b, 0);
        else return false;
        return true;
    }
    if (cls == C_CONN && type == T_DNS) {
        if (pt == P("idns") || pt == P("isdm") || pt == P("ihst"))
            return host_pref(pt, b);
        if (pt == P("stng")) { bzero_n(b, 27); return true; }
        return false;
    }
    if (cls == C_CONN && type == T_ATLK) {
        if (pt == P("port")) bpstr(b, "Ethernet");
        else if (pt == P("prot")) bcstr_field(b, "ddp", 4);
        else if (pt == P("atpf")) atalk_general(b);
        else if (pt == P("lcks")) b16(b, 0);
        else if (pt == P("ptfm")) b16(b, 10);
        else if (pt == P("opts")) b32(b, 0);
        else return false;
        return true;
    }
    if (cls == C_CONN && type == T_MODEM) {
        if (pt == P("ccl ")) {
            b32(b, rv); b8(b, 1); b8(b, 0); bzero_n(b, 70); b8(b, 1); b8(b, 0); b32(b, 0);
            bcstr_field(b, "Serial", 36);
        } else if (pt == P("lkmd")) {
            b32(b, 1); bzero_n(b, 16);
        } else {
            return false;
        }
        return true;
    }
    if (cls == C_CONN && type == T_REMOTE) {
        if (pt == P("conn")) {
            b32(b, rv); b32(b, 0); b32(b, 0); b32(b, 1); b32(b, 0); b32(b, 0); b32(b, 1); b32(b, 1); b32(b, 15);
            b32(b, 0); b32(b, 1); b32(b, 0); b32(b, 1 /* PPP */); bzero_n(b, 4 * 3); bzero_n(b, 4); bzero_n(b, 64);
            bzero_n(b, 4 * 7);
        } else if (pt == P("cusr")) bpstr(b, "");
        else if (pt == P("cadr")) b->n = 0;
        else if (pt == P("pass")) bzero_n(b, 256);
        else if (pt == P("cdia")) { b32(b, rv); b32(b, P("dial")); b32(b, 0); b32(b, 2); b32(b, 3); b32(b, 5000); b32(b, 0); }
        else if (pt == P("cead")) bzero_n(b, 260);
        else if (pt == P("clks")) { b32(b, rv); bzero_n(b, 64); }
        else if (pt == P("cmsc")) { b32(b, rv); b32(b, 0); }
        else if (pt == P("dass")) { b32(b, rv); b32(b, 0); bzero_n(b, 64); }
        else if (pt == P("ipcp")) {
            b32(b, rv); bzero_n(b, 8); b32(b, 10); b32(b, 10); b32(b, 10); b32(b, 10); b32(b, 10000); b32(b, 0); b32(b, 0);
            b32(b, 1); b16(b, 0); b16(b, 1); b32(b, 600000);
        } else if (pt == P("lcp ")) {
            b32(b, rv); bzero_n(b, 8); bcstr_field(b, "Script", 36); b32(b, 10); b32(b, 10); b32(b, 10); b32(b, 10);
            b32(b, 10000); b32(b, 10000); b32(b, 10000); b32(b, 5); b32(b, 3); b32(b, 1500); b32(b, 4500); b32(b, 0);
            b32(b, 0); b32(b, 0); b32(b, 0);
        } else if (pt == P("logo")) { b32(b, rv); b32(b, P("lgop")); b32(b, 0); b32(b, 0); b32(b, 1); bzero_n(b, 12); }
        else if (pt == P("arap")) { b32(b, rv); bcstr_field(b, "Script", 36); }
        else if (pt == P("term")) {
            b32(b, 1); b8(b, 0); b8(b, 0); b8(b, 0); b8(b, 1); b8(b, 0); b8(b, 0); b8(b, 0); b8(b, 0); bzero_n(b, 8);
            b8(b, 2); b8(b, 0); b8(b, 1); b8(b, 0); b16(b, 9); bpstr_field(b, "Monaco", 256);
        } else if (pt == P("x25 ")) { b32(b, rv); bzero_n(b, 596); }
        else return false;
        return true;
    }
    if (cls == C_GLOBAL) {
        if (pt == P("ulvl")) b16(b, 1 /* kOTCfgBasicUserMode */);
        else if (pt == P("wpos")) { b16(b, 60); b16(b, 60); }
        else if (pt == P("opts") && (type == T_TCP || type == T_ATLK)) b32(b, 0);
        else if (pt == P("mapt") && type == T_MODEM) { b32(b, 1); b16(b, 60); b16(b, 60); b32(b, 1); }
        else if (pt == P("capt") && type == T_REMOTE) { b32(b, 3); b16(b, 60); b16(b, 60); b32(b, 1); b32(b, 1); b32(b, 0); }
        else if (pt == P("usmd") && type == T_REMOTE) { b32(b, rv); b32(b, 1); bzero_n(b, 256); }
        else return false;
        return true;
    }
    if (cls == C_SETS && type == T_SET && pt == P("stru")) {
        b32(b, 1 /* kOTCfgSetsFlagActiveMask */);
        b32(b, 0);
        b32(b, 0);
        return true;
    }
    return false;
}

/* The preferences a fresh entity of the kind is made with. */
static const char *const tcp_prefs[] = { "pnam", "cvrs", "port", "prot", "iitf", "irte", "ihst", "idns", "isdm",
                                         "dcid", "unld", "stng", "dtyp", "opts", NULL };
static const char *const atalk_prefs[] = { "pnam", "cvrs", "port", "prot", "atpf", "lcks", "ptfm", "opts", NULL };
static const char *const modem_prefs[] = { "pnam", "cvrs", "ccl ", "lkmd", NULL };
static const char *const remote_prefs[] = { "pnam", "cvrs", "conn", "cusr", "cadr", "pass", "cdia", "cead", "clks",
                                            "cmsc", "dass", "ipcp", "lcp ", "logo", "arap", "term", "x25 ", NULL };
static const char *const dns_prefs[] = { "pnam", "idns", "isdm", "ihst", "stng", NULL };
static const char *const tcp_global[] = { "ulvl", "wpos", "opts", NULL };
static const char *const atalk_global[] = { "ulvl", "wpos", "opts", NULL };
static const char *const modem_global[] = { "mapt", NULL };
static const char *const remote_global[] = { "capt", "usmd", NULL };
static const char *const set_prefs[] = { "pnam", "stru", NULL };

static const char *const *prefs_of(uint32_t cls, uint32_t type)
{
    if (cls == C_CONN)
        return type == T_TCP ? tcp_prefs : type == T_ATLK ? atalk_prefs : type == T_MODEM ? modem_prefs
             : type == T_REMOTE ? remote_prefs : type == T_DNS ? dns_prefs : NULL;
    if (cls == C_GLOBAL)
        return type == T_TCP ? tcp_global : type == T_ATLK ? atalk_global : type == T_MODEM ? modem_global
             : type == T_REMOTE ? remote_global : NULL;
    if (cls == C_SETS && type == T_SET)
        return set_prefs;
    return NULL;
}

/* ---- Entities and their preferences ---- */

static ns_pref *pref_of(ns_entity *e, uint32_t type)
{
    for (int i = 0; i < e->npref; i++)
        if (e->pref[i].type == type)
            return &e->pref[i];
    return NULL;
}

static bool pref_set(ns_entity *e, uint32_t type, const uint8_t *data, uint32_t size)
{
    db_changed();
    ns_pref *p = pref_of(e, type);
    if (!p) {
        if (e->npref >= MAX_PREFS)
            return false;
        p = &e->pref[e->npref++];
        p->type = type;
        p->data = NULL;
        p->size = 0;
    }
    uint8_t *d = bb_malloc(size ? size : 1, BB_BYTES);
    if (!d)
        return false;
    if (size)
        memcpy(d, data, size);
    bb_free(p->data);
    p->data = d;
    p->size = size;
    return true;
}

static void pref_delete(ns_entity *e, uint32_t type)
{
    ns_pref *p = pref_of(e, type);
    if (!p)
        return;
    db_changed();
    bb_free(p->data);
    int i = (int)(p - e->pref);
    memmove(&e->pref[i], &e->pref[i + 1], (size_t)(e->npref - i - 1) * sizeof e->pref[0]);
    e->npref--;
}

/* The preference's bytes as a program reads them: the host's for the
 * host's TCP/IP configuration. */
static bool pref_read(ns_entity *e, uint32_t type, buf_t *b)
{
    if (e->host && host_type(type) && host_pref(type, b))
        return true;
    ns_pref *p = pref_of(e, type);
    if (!p)
        return false;
    b->n = p->size > sizeof b->b ? (uint32_t)sizeof b->b : p->size;
    memcpy(b->b, p->data, b->n);
    return true;
}

static void entity_clear(ns_entity *e)
{
    db_changed();
    for (int i = 0; i < e->npref; i++)
        bb_free(e->pref[i].data);
    memset(e, 0, sizeof *e);
}

static ns_entity *entity_new(void)
{
    for (int i = 0; i < MAX_ENTS; i++)
        if (!ents[i].used) {
            db_changed();
            memset(&ents[i], 0, sizeof ents[i]);
            ents[i].used = true;
            return &ents[i];
        }
    return NULL;
}

static void new_entity_id(uint8_t *id)
{
    char s[32];
    snprintf(s, sizeof s, "BlueBox%08X", (unsigned)++next_id);
    pstr_set(id, s);
}

/* A fresh entity with the defaults of its kind. */
static ns_entity *entity_make(uint32_t area, uint32_t cls, uint32_t type, const uint8_t *name)
{
    ns_entity *e = entity_new();
    if (!e)
        return NULL;
    e->area = area;
    e->cls = cls;
    e->type = type;
    memcpy(e->name, name, (size_t)name[0] + 1);
    new_entity_id(e->id);
    const char *const *list = prefs_of(cls, type);
    for (int i = 0; list && list[i]; i++) {
        buf_t b;
        uint32_t pt = P(list[i]);
        if (pt == P("pnam")) {
            b.n = 0;
            b8(&b, name[0]);
            for (int k = 0; k < name[0]; k++)
                b8(&b, name[1 + k]);
            pref_set(e, pt, b.b, b.n);
        } else if (default_pref(cls, type, pt, &b)) {
            pref_set(e, pt, b.b, b.n);
        }
    }
    return e;
}

static ns_entity *entity_copy(const ns_entity *src, uint32_t area)
{
    ns_entity *e = entity_new();
    if (!e)
        return NULL;
    e->area = area;
    e->cls = src->cls;
    e->type = src->type;
    e->host = src->host;
    memcpy(e->name, src->name, sizeof e->name);
    memcpy(e->id, src->id, sizeof e->id);
    for (int i = 0; i < src->npref; i++)
        pref_set(e, src->pref[i].type, src->pref[i].data, src->pref[i].size);
    return e;
}

static ns_area *area_of(uint32_t id)
{
    if (!id)
        return NULL;
    for (int i = 0; i < MAX_AREAS; i++)
        if (areas[i].used && areas[i].id == id)
            return &areas[i];
    return NULL;
}

static ns_area *area_new(const uint8_t *name)
{
    for (int i = 0; i < MAX_AREAS; i++)
        if (!areas[i].used) {
            memset(&areas[i], 0, sizeof areas[i]);
            areas[i].used = true;
            areas[i].id = 0x00010000u + ++next_id;
            memcpy(areas[i].name, name, (size_t)name[0] + 1);
            return &areas[i];
        }
    return NULL;
}

static void area_clear_entities(uint32_t id)
{
    for (int i = 0; i < MAX_ENTS; i++)
        if (ents[i].used && ents[i].area == id)
            entity_clear(&ents[i]);
}

static bool area_copy_entities(uint32_t from, uint32_t to)
{
    for (int i = 0; i < MAX_ENTS; i++)
        if (ents[i].used && ents[i].area == from && !entity_copy(&ents[i], to))
            return false;
    return true;
}

static ns_entity *entity_by_ref(gaddr ref)
{
    if (!ref)
        return NULL;
    uint32_t area = rd32(ref);
    uint8_t id[256];
    pstr_get(id, ref + 8);
    for (int i = 0; i < MAX_ENTS; i++)
        if (ents[i].used && ents[i].area == area && pstr_eq(ents[i].id, id))
            return &ents[i];
    return NULL;
}

static void put_ref(gaddr ref, const ns_entity *e)
{
    gmemset(ref, 0, ENTITY_REF_SIZE);
    wr32(ref, e->area);
    gput(ref + 8, e->id, (uint32_t)e->id[0] + 1);
}

static void put_info(gaddr info, const ns_entity *e)
{
    gmemset(info, 0, ENTITY_INFO_SIZE);
    wr32(info, e->cls);
    wr32(info + 4, e->type);
    gput(info + 8, e->name, (uint32_t)e->name[0] + 1);
    /* fIcon: no file; resource ID 0 */
}

static bool kind_matches(const ns_entity *e, uint32_t cls, uint32_t type)
{
    return (cls == ANY || e->cls == cls) && (type == ANY || e->type == type);
}

/* ---- The active set ---- */

/* The set's 'vect': the area's connection and global entities, each an
 * element (its reference and information). */
static void set_vector(ns_entity *set)
{
    static uint8_t v[4 + 16 * SETS_ELEMENT_SIZE];
    uint32_t n = 0;
    size_t at = 4;
    for (int i = 0; i < MAX_ENTS && n < 16; i++) {
        ns_entity *e = &ents[i];
        if (!e->used || e->area != set->area || (e->cls != C_CONN && e->cls != C_GLOBAL))
            continue;
        uint8_t *el = v + at;
        memset(el, 0, SETS_ELEMENT_SIZE);
        el[0] = (uint8_t)(e->area >> 24); el[1] = (uint8_t)(e->area >> 16);
        el[2] = (uint8_t)(e->area >> 8); el[3] = (uint8_t)e->area;
        memcpy(el + 8, e->id, (size_t)e->id[0] + 1);
        uint8_t *in = el + ENTITY_REF_SIZE;
        for (int k = 0; k < 4; k++) {
            in[k] = (uint8_t)(e->cls >> (24 - 8 * k));
            in[4 + k] = (uint8_t)(e->type >> (24 - 8 * k));
        }
        memcpy(in + 8, e->name, (size_t)e->name[0] + 1);
        at += SETS_ELEMENT_SIZE;
        n++;
    }
    v[0] = (uint8_t)(n >> 24); v[1] = (uint8_t)(n >> 16); v[2] = (uint8_t)(n >> 8); v[3] = (uint8_t)n;
    pref_set(set, P("vect"), v, (uint32_t)at);
}

/* The entity of a class and type the area's active set names (its first
 * of the kind when the set doesn't say). */
static ns_entity *active_entity(uint32_t area, uint32_t cls, uint32_t type)
{
    for (int i = 0; i < MAX_ENTS; i++) {
        ns_entity *s = &ents[i];
        if (!s->used || s->area != area || s->cls != C_SETS || s->type != T_SET)
            continue;
        ns_pref *st = pref_of(s, P("stru")), *vp = pref_of(s, P("vect"));
        if (!st || st->size < 4 || !(st->data[3] & 1) || !vp || vp->size < 4)
            continue;
        uint32_t n = (uint32_t)vp->data[0] << 24 | (uint32_t)vp->data[1] << 16 | (uint32_t)vp->data[2] << 8 | vp->data[3];
        for (uint32_t k = 0; k < n && 4 + (k + 1) * SETS_ELEMENT_SIZE <= vp->size; k++) {
            const uint8_t *el = vp->data + 4 + k * SETS_ELEMENT_SIZE, *in = el + ENTITY_REF_SIZE;
            uint32_t ec = (uint32_t)in[0] << 24 | (uint32_t)in[1] << 16 | (uint32_t)in[2] << 8 | in[3];
            uint32_t et = (uint32_t)in[4] << 24 | (uint32_t)in[5] << 16 | (uint32_t)in[6] << 8 | in[7];
            if (ec != cls || et != type)
                continue;
            for (int j = 0; j < MAX_ENTS; j++)
                if (ents[j].used && ents[j].area == area && pstr_eq(ents[j].id, el + 8))
                    return &ents[j];
        }
    }
    for (int i = 0; i < MAX_ENTS; i++)
        if (ents[i].used && ents[i].area == area && ents[i].cls == cls && ents[i].type == type)
            return &ents[i];
    return NULL;
}

/* ---- Keeping it ---- */

static void file_path(char *out, size_t size)
{
    snprintf(out, size, "%s/Preferences/Blue Box Network Setup", fm_system_folder_host());
}

static void put32(FILE *f, uint32_t v)
{
    uint8_t b[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    fwrite(b, 1, 4, f);
}

static bool get32(FILE *f, uint32_t *v)
{
    uint8_t b[4];
    if (fread(b, 1, 4, f) != 4)
        return false;
    *v = (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
    return true;
}

static void legacy_write(void);
static void notify(uint32_t area, uint32_t cls, uint32_t type);

/* Areas being modified (temporary copies) aren't kept; nor are the host's
 * preferences, read afresh. */
static void save(void)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/Preferences", fm_system_folder_host());
    mkdir(path, 0755); /* a fresh System Folder may not have it yet */
    file_path(path, sizeof path);
    FILE *f = fopen(path, "wb");
    if (!f) {
        LOGF(LOG_UNIMPL, "OT: Network Setup: can't keep the database in %s\n", path);
        return;
    }
    fwrite("BBNS", 1, 4, f);
    put32(f, 1);
    put32(f, next_id);
    put32(f, current_area);
    uint32_t na = 0;
    for (int i = 0; i < MAX_AREAS; i++)
        na += areas[i].used && !areas[i].temp;
    put32(f, na);
    for (int i = 0; i < MAX_AREAS; i++) {
        if (!areas[i].used || areas[i].temp)
            continue;
        put32(f, areas[i].id);
        fwrite(areas[i].name, 1, 256, f);
        uint32_t ne = 0;
        for (int k = 0; k < MAX_ENTS; k++)
            ne += ents[k].used && ents[k].area == areas[i].id;
        put32(f, ne);
        for (int k = 0; k < MAX_ENTS; k++) {
            ns_entity *e = &ents[k];
            if (!e->used || e->area != areas[i].id)
                continue;
            put32(f, e->cls);
            put32(f, e->type);
            fwrite(e->name, 1, 256, f);
            fwrite(e->id, 1, 256, f);
            put32(f, e->host);
            uint32_t np = 0;
            for (int p = 0; p < e->npref; p++)
                np += !(e->host && host_type(e->pref[p].type));
            put32(f, np);
            for (int p = 0; p < e->npref; p++) {
                if (e->host && host_type(e->pref[p].type))
                    continue;
                put32(f, e->pref[p].type);
                put32(f, e->pref[p].size);
                fwrite(e->pref[p].data, 1, e->pref[p].size, f);
            }
        }
    }
    fclose(f);
    legacy_write();
}

static bool load_file(void)
{
    char path[1024];
    file_path(path, sizeof path);
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    char magic[4];
    uint32_t version, na;
    bool ok = fread(magic, 1, 4, f) == 4 && !memcmp(magic, "BBNS", 4) && get32(f, &version) && version == 1 &&
              get32(f, &next_id) && get32(f, &current_area) && get32(f, &na) && na <= MAX_AREAS;
    for (uint32_t i = 0; ok && i < na; i++) {
        ns_area *a = &areas[i];
        uint32_t ne;
        a->used = true;
        ok = get32(f, &a->id) && fread(a->name, 1, 256, f) == 256 && get32(f, &ne);
        for (uint32_t k = 0; ok && k < ne; k++) {
            ns_entity *e = entity_new();
            uint32_t host, np;
            ok = e && get32(f, &e->cls) && get32(f, &e->type) && fread(e->name, 1, 256, f) == 256 &&
                 fread(e->id, 1, 256, f) == 256 && get32(f, &host) && get32(f, &np) && np <= MAX_PREFS;
            if (!ok)
                break;
            e->area = a->id;
            e->host = host != 0;
            for (uint32_t p = 0; ok && p < np; p++) {
                uint32_t type, size;
                ok = get32(f, &type) && get32(f, &size) && size <= 0x10000;
                uint8_t *d = ok ? bb_malloc(size ? size : 1, BB_BYTES) : NULL;
                ok = ok && d && fread(d, 1, size, f) == size && pref_set(e, type, d, size);
                bb_free(d);
            }
        }
    }
    fclose(f);
    if (!ok || !area_of(current_area)) {
        for (int i = 0; i < MAX_ENTS; i++)
            if (ents[i].used)
                entity_clear(&ents[i]);
        memset(areas, 0, sizeof areas);
        return false;
    }
    return true;
}

/* ---- OT 1's "TCP/IP Preferences" file ---- */

enum { LEGACY_FIRST_ID = 128, MAX_LEGACY = MAX_ENTS * MAX_PREFS + 8 };

static void legacy_path(char *out, size_t size)
{
    snprintf(out, size, "%s/Preferences/TCP:IP Preferences", fm_system_folder_host());
}

/* The file as last looked at (its sidecar's change time and size), so
 * Open Transport's polling reads it again only when something wrote it. */
BB_HOST static int64_t legacy_seen_time, legacy_seen_size;

static bool legacy_stat(int64_t *t, int64_t *size)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/Preferences/._TCP:IP Preferences", fm_system_folder_host());
    struct stat st;
    if (stat(path, &st) != 0) { /* forks kept in the file itself */
        legacy_path(path, sizeof path);
        if (stat(path, &st) != 0)
            return false;
    }
#ifdef __APPLE__
    *t = (int64_t)st.st_mtimespec.tv_sec * 1000000000 + st.st_mtimespec.tv_nsec;
#else
    *t = (int64_t)st.st_mtim.tv_sec * 1000000000 + st.st_mtim.tv_nsec;
#endif
    *size = (int64_t)st.st_size;
    return true;
}

static void legacy_note_seen(void)
{
    if (!legacy_stat(&legacy_seen_time, &legacy_seen_size))
        legacy_seen_time = legacy_seen_size = -1;
}

/* Whether the file is to be looked at again from Open Transport's polling:
 * at most every two seconds of the host's time, so that runs that poll all
 * the time don't pay for a stat each time. */
static BB_HOST bool legacy_polled;
static BB_HOST uint64_t legacy_polled_at; /* bb_clock_ns, the cheapest clock to read */

static bool legacy_poll_due(void)
{
    uint64_t now = bb_clock_ns();
    if (legacy_polled && now - legacy_polled_at < 2000000000u)
        return false;
    legacy_polled_at = now;
    return true;
}

static bool legacy_unchanged(void)
{
    int64_t t, size;
    if (!legacy_stat(&t, &size))
        t = size = -1;
    return t == legacy_seen_time && size == legacy_seen_size;
}

/* The control panel's own settings the file holds (the global 'opts'
 * isn't one: a configuration has an 'opts' of its own). */
static bool tcp_global_type(uint32_t t) { return t == P("ulvl") || t == P("wpos"); }

/* The current area's TCP/IP configurations in the order the file numbers
 * them. */
static int legacy_configs(ns_entity **out, int max)
{
    int n = 0;
    for (int i = 0; i < MAX_ENTS && n < max; i++)
        if (ents[i].used && ents[i].area == current_area && ents[i].cls == C_CONN && ents[i].type == T_TCP)
            out[n++] = &ents[i];
    return n;
}

static ns_entity *tcp_global_entity(void)
{
    for (int i = 0; i < MAX_ENTS; i++)
        if (ents[i].used && ents[i].area == current_area && ents[i].cls == C_GLOBAL && ents[i].type == T_TCP)
            return &ents[i];
    return NULL;
}

/* The file's resource fork as the database stands (malloc'd). */
static bool legacy_build(uint8_t **fork, size_t *len)
{
    static BB_HOST rsrc_spec specs[MAX_LEGACY]; /* scratch */
    static BB_HOST buf_t hb; /* a host preference, read now */
    static BB_HOST uint8_t *hostdata[MAX_ENTS * 8];
    int nspec = 0, nhost = 0;
    ns_entity *cfg[MAX_ENTS];
    int ncfg = legacy_configs(cfg, MAX_ENTS);
    ns_entity *active = active_entity(current_area, C_CONN, T_TCP);
    uint8_t ccfg[2] = { 0, LEGACY_FIRST_ID };
    static BB_HOST char names[MAX_ENTS][256];
    bool ok = true;
    for (int k = 0; k < ncfg && ok; k++) {
        int16_t id = (int16_t)(LEGACY_FIRST_ID + k);
        if (cfg[k] == active) {
            ccfg[0] = (uint8_t)((uint16_t)id >> 8);
            ccfg[1] = (uint8_t)id;
        }
        memcpy(names[k], cfg[k]->name + 1, cfg[k]->name[0]);
        names[k][cfg[k]->name[0]] = 0;
        specs[nspec++] = (rsrc_spec){ P("cnam"), id, names[k], 0, NULL, 0, 0 };
        for (int i = 0; i < cfg[k]->npref && nspec < MAX_LEGACY - 4; i++) {
            ns_pref *pr = &cfg[k]->pref[i];
            if (pr->type == P("pnam"))
                continue;
            specs[nspec++] = (rsrc_spec){ pr->type, id, NULL, 0, pr->data, pr->size, 0 };
        }
        if (cfg[k]->host) /* the host's addresses, as they are now */
            for (const char *const *t = tcp_prefs; *t && nspec < MAX_LEGACY - 4; t++) {
                uint32_t pt = P(*t);
                if (!host_type(pt) || pref_of(cfg[k], pt) || !host_pref(pt, &hb))
                    continue;
                uint8_t *d = bb_malloc(hb.n ? hb.n : 1, BB_BYTES);
                if (!d) {
                    ok = false;
                    break;
                }
                memcpy(d, hb.b, hb.n);
                hostdata[nhost++] = d;
                specs[nspec++] = (rsrc_spec){ pt, id, NULL, 0, d, hb.n, 0 };
            }
    }
    specs[nspec++] = (rsrc_spec){ P("ccfg"), 1, NULL, 0, ccfg, 2, 0 };
    ns_entity *g = tcp_global_entity();
    for (int i = 0; g && i < g->npref && nspec < MAX_LEGACY; i++) {
        ns_pref *pr = &g->pref[i];
        if (!tcp_global_type(pr->type))
            continue;
        specs[nspec++] = (rsrc_spec){ pr->type, LEGACY_FIRST_ID,
                                      pr->type == P("wpos") ? "Default window position" : NULL, 0, pr->data,
                                      pr->size, 0 };
    }
    ok = ok && rsrc_build(specs, (size_t)nspec, fork, len);
    for (int i = 0; i < nhost; i++)
        bb_free(hostdata[i]);
    /* nothing of the heap's left behind in the scratch (a snapshot's scan
     * of the host's memory would find it) */
    memset(hostdata, 0, sizeof hostdata);
    memset(specs, 0, sizeof specs);
    return ok;
}

static void legacy_write(void)
{
    char path[1024], err[256];
    uint8_t *fork;
    size_t len;
    if (!legacy_build(&fork, &len))
        return;
    snprintf(path, sizeof path, "%s/Preferences", fm_system_folder_host());
    mkdir(path, 0755); /* a fresh System Folder may not have it yet */
    legacy_path(path, sizeof path);
    mac_file old;
    if (appledouble_read(path, &old, err, sizeof err)) {
        bool same = old.rsrc_len == len && !memcmp(old.rsrc, fork, len) &&
                    !memcmp(old.finder_info, "prefztcp", 8);
        mac_file_free(&old);
        if (same) {
            bb_free(fork);
            return;
        }
    }
    mac_file mf;
    memset(&mf, 0, sizeof mf);
    mf.data = bb_malloc(1, BB_BYTES);
    mf.rsrc = fork;
    mf.rsrc_len = len;
    memcpy(mf.finder_info, "prefztcp", 8);
    mf.has_finder_info = true;
    strcpy(mf.name, "TCP/IP Preferences");
    if (!appledouble_write(path, &mf, err, sizeof err))
        LOGF(LOG_UNIMPL, "OT: Network Setup: can't write TCP/IP Preferences: %s\n", err);
    mac_file_free(&mf);
    legacy_note_seen();
}

/* A preference read from the file into an entity: true if it changed. */
static bool legacy_take(ns_entity *e, uint32_t type, const uint8_t *data, uint32_t size)
{
    ns_pref *p = pref_of(e, type);
    if (p && p->size == size && !memcmp(p->data, data, size))
        return false;
    pref_set(e, type, data, size);
    return true;
}

/* What a program changed in the file, into the database: the preferences
 * of the configurations it names (by name; a new name is a new one) other
 * than the host's addresses, those it removed, and the control panel's.
 * True if anything changed. */
static bool legacy_read(void)
{
    char path[1024], err[256];
    legacy_path(path, sizeof path);
    mac_file mf;
    if (!appledouble_read(path, &mf, err, sizeof err))
        return false;
    rsrc_index idx;
    bool changed = false;
    if (!mf.rsrc_len || !rsrc_parse(mf.rsrc, mf.rsrc_len, &idx, err, sizeof err)) {
        mac_file_free(&mf);
        return false;
    }
    for (size_t c = 0; c < idx.count; c++) {
        const rsrc_entry *cn = &idx.entries[c];
        if (cn->type != P("cnam") || !cn->name[0])
            continue;
        uint8_t name[256];
        pstr_set(name, cn->name);
        ns_entity *e = NULL;
        for (int i = 0; i < MAX_ENTS && !e; i++)
            if (ents[i].used && ents[i].area == current_area && ents[i].cls == C_CONN && ents[i].type == T_TCP &&
                pstr_eq(ents[i].name, name))
                e = &ents[i];
        if (!e) {
            e = entity_make(current_area, C_CONN, T_TCP, name);
            if (!e)
                continue;
            changed = true;
            for (int i = 0; i < MAX_ENTS; i++)
                if (ents[i].used && ents[i].area == current_area && ents[i].cls == C_SETS)
                    set_vector(&ents[i]);
        }
        bool seen[MAX_PREFS] = { false };
        for (size_t r = 0; r < idx.count; r++) {
            const rsrc_entry *re = &idx.entries[r];
            if (re->id != cn->id || re->type == P("cnam") || re->type == P("ccfg") || tcp_global_type(re->type))
                continue;
            ns_pref *p = pref_of(e, re->type);
            if (p)
                seen[p - e->pref] = true;
            if (e->host && host_type(re->type))
                continue;
            if (legacy_take(e, re->type, rsrc_data(mf.rsrc, &idx, re), re->data_len)) {
                changed = true;
                p = pref_of(e, re->type);
                if (p)
                    seen[p - e->pref] = true;
            }
        }
        for (int i = e->npref - 1; i >= 0; i--) {
            uint32_t t = e->pref[i].type;
            if (seen[i] || t == P("pnam") || (e->host && host_type(t)))
                continue;
            pref_delete(e, t);
            changed = true;
        }
    }
    ns_entity *g = tcp_global_entity();
    for (size_t r = 0; g && r < idx.count; r++) {
        const rsrc_entry *re = &idx.entries[r];
        if (re->id == LEGACY_FIRST_ID && tcp_global_type(re->type))
            changed |= legacy_take(g, re->type, rsrc_data(mf.rsrc, &idx, re), re->data_len);
    }
    rsrc_index_free(&idx);
    mac_file_free(&mf);
    return changed;
}

/* The file and the database made the same: a program's change to the
 * file taken in (and kept), then the file written if it differs.  True if
 * the database changed. */
static BB_HOST bool legacy_synced; /* in this run */

static bool legacy_sync(void)
{
    legacy_synced = true;
    bool changed = legacy_read();
    legacy_note_seen();
    if (changed) {
        LOGF(LOG_UNIMPL, "OT: Network Setup: TCP/IP Preferences changed by a program; taken in\n");
        save(); /* writes the file too */
        notify(current_area, C_CONN, T_TCP);
    } else {
        legacy_write();
    }
    return changed;
}

/* The database as a Mac with Open Transport 2 starts: one area, its
 * TCP/IP (the host's), AppleTalk, modem and Remote Access configurations,
 * their global settings, and the set making them active. */
static void seed(void)
{
    uint8_t name[256];
    pstr_set(name, "Default");
    ns_area *a = area_new(name);
    if (!a)
        return;
    current_area = a->id;
    db_changed();
    ns_entity *tcp = entity_make(a->id, C_CONN, T_TCP, name);
    if (tcp)
        tcp->host = true;
    entity_make(a->id, C_CONN, T_ATLK, name);
    entity_make(a->id, C_CONN, T_MODEM, name);
    entity_make(a->id, C_CONN, T_REMOTE, name);
    entity_make(a->id, C_GLOBAL, T_TCP, name);
    entity_make(a->id, C_GLOBAL, T_ATLK, name);
    entity_make(a->id, C_GLOBAL, T_MODEM, name);
    entity_make(a->id, C_GLOBAL, T_REMOTE, name);
    ns_entity *set = entity_make(a->id, C_SETS, T_SET, name);
    if (set)
        set_vector(set);
}

static void ensure_loaded(void)
{
    if (loaded)
        return;
    loaded = true;
    if (!load_file())
        seed();
    db_changed();
}

/* ---- Notifiers ---- */

static void notify(uint32_t area, uint32_t cls, uint32_t type)
{
    for (int i = 0; i < MAX_NOTIFIERS; i++) {
        ns_notifier *n = &notifiers[i];
        if (!n->used || !n->proc || (n->cls != ANY && n->cls != cls) || (n->type != ANY && n->type != type))
            continue;
        uint32_t args[4] = { n->ctx, kOTCfgDatabaseChanged, (uint32_t)kCfgErrDatabaseChanged, area };
        ot_callproc(n->proc, 0x00003FC0 /* pascal void (four longs) */, args, 4);
    }
}

/* ---- The calls ---- */

static bool db_ok(uint32_t db)
{
    uint32_t i = db - DB_MAGIC - 1;
    return (db & 0xFFFF0000u) == DB_MAGIC && i < MAX_DBS && db_open[i];
}

#define DB(arg)                                                                                                        \
    do {                                                                                                               \
        if (!db_ok(arg)) {                                                                                             \
            RETURN(paramErr);                                                                                          \
            return;                                                                                                    \
        }                                                                                                              \
        ensure_loaded();                                                                                               \
    } while (0)

/* OTCfgOpenDatabase(&dbRef) */
static void ns_OpenDatabase(ppc_cpu *c)
{
    ensure_loaded();
    if ((!legacy_synced || !legacy_unchanged()) && legacy_sync())
        ot_netsetup_changed();
    for (uint32_t i = 0; i < MAX_DBS; i++)
        if (!db_open[i]) {
            db_open[i] = true;
            if (R(0))
                wr32(R(0), DB_MAGIC + i + 1);
            RETURN(0);
            return;
        }
    RETURN(memFullErr);
}

/* OTCfgCloseDatabase(&dbRef): its notifiers go with it. */
static void ns_CloseDatabase(ppc_cpu *c)
{
    uint32_t db = R(0) ? rd32(R(0)) : 0;
    if (!db_ok(db)) {
        RETURN(paramErr);
        return;
    }
    db_open[db - DB_MAGIC - 1] = false;
    for (int i = 0; i < MAX_NOTIFIERS; i++)
        if (notifiers[i].db == db)
            notifiers[i].used = false;
    wr32(R(0), 0);
    RETURN(0);
}

/* OTCfgGetAreasCount(db, &count) */
static void ns_GetAreasCount(ppc_cpu *c)
{
    DB(R(0));
    uint32_t n = 0;
    for (int i = 0; i < MAX_AREAS; i++)
        n += areas[i].used && !areas[i].temp;
    if (R(1))
        wr32(R(1), n);
    RETURN(0);
}

/* OTCfgGetAreasList(db, &count, ids[], names[]) */
static void ns_GetAreasList(ppc_cpu *c)
{
    DB(R(0));
    uint32_t want = R(1) ? rd32(R(1)) : 0, n = 0;
    for (int i = 0; i < MAX_AREAS && n < want; i++) {
        if (!areas[i].used || areas[i].temp)
            continue;
        if (R(2))
            wr32(R(2) + 4 * n, areas[i].id);
        if (R(3))
            gput(R(3) + 256 * n, areas[i].name, (uint32_t)areas[i].name[0] + 1);
        n++;
    }
    if (R(1))
        wr32(R(1), n);
    RETURN(0);
}

static void ns_GetCurrentArea(ppc_cpu *c)
{
    DB(R(0));
    if (R(1))
        wr32(R(1), current_area);
    RETURN(0);
}

/* OTCfgSetCurrentArea(db, area): the location changes, and everyone hears. */
static void ns_SetCurrentArea(ppc_cpu *c)
{
    DB(R(0));
    ns_area *a = area_of(R(1));
    if (!a || a->temp) {
        RETURN(kCfgErrAreaNotFound);
        return;
    }
    current_area = a->id;
    db_changed();
    save();
    notify(a->id, ANY, ANY);
    ot_netsetup_changed();
    RETURN(0);
}

static bool area_name_taken(const uint8_t *name)
{
    for (int i = 0; i < MAX_AREAS; i++)
        if (areas[i].used && !areas[i].temp && pstr_eq(areas[i].name, name))
            return true;
    return false;
}

/* OTCfgCreateArea(db, name, &id): an empty area. */
static void ns_CreateArea(ppc_cpu *c)
{
    DB(R(0));
    uint8_t name[256];
    pstr_get(name, R(1));
    if (area_name_taken(name)) {
        RETURN(kCfgErrAreaAlreadyExists);
        return;
    }
    ns_area *a = area_new(name);
    if (!a) {
        RETURN(memFullErr);
        return;
    }
    if (R(2))
        wr32(R(2), a->id);
    save();
    RETURN(0);
}

static void ns_DeleteArea(ppc_cpu *c)
{
    DB(R(0));
    ns_area *a = area_of(R(1));
    if (!a || a->temp) {
        RETURN(kCfgErrAreaNotFound);
        return;
    }
    if (a->id == current_area || a->writing) {
        RETURN(kCfgErrConfigLocked);
        return;
    }
    area_clear_entities(a->id);
    a->used = false;
    save();
    RETURN(0);
}

/* OTCfgDuplicateArea(db, source, dest): dest's entities replaced by copies
 * of source's. */
static void ns_DuplicateArea(ppc_cpu *c)
{
    DB(R(0));
    ns_area *s = area_of(R(1)), *d = area_of(R(2));
    if (!s || !d) {
        RETURN(kCfgErrAreaNotFound);
        return;
    }
    if (s != d) {
        area_clear_entities(d->id);
        if (!area_copy_entities(s->id, d->id)) {
            RETURN(memFullErr);
            return;
        }
    }
    if (!d->temp)
        save();
    RETURN(0);
}

/* OTCfgSetAreaName(db, area, name, &newID) */
static void ns_SetAreaName(ppc_cpu *c)
{
    DB(R(0));
    ns_area *a = area_of(R(1));
    uint8_t name[256];
    pstr_get(name, R(2));
    if (!a || a->temp) {
        RETURN(kCfgErrAreaNotFound);
        return;
    }
    if (!pstr_eq(a->name, name) && area_name_taken(name)) {
        RETURN(kCfgErrAreaAlreadyExists);
        return;
    }
    memcpy(a->name, name, (size_t)name[0] + 1);
    if (R(3))
        wr32(R(3), a->id);
    save();
    RETURN(0);
}

static void ns_GetAreaName(ppc_cpu *c)
{
    DB(R(0));
    ns_area *a = area_of(R(1));
    if (!a) {
        RETURN(kCfgErrAreaNotFound);
        return;
    }
    if (R(2))
        gput(R(2), a->name, (uint32_t)a->name[0] + 1);
    RETURN(0);
}

static void ns_OpenArea(ppc_cpu *c)
{
    DB(R(0));
    ns_area *a = area_of(R(1));
    if (!a) {
        RETURN(kCfgErrAreaNotFound);
        return;
    }
    a->opened++;
    RETURN(0);
}

static void ns_CloseArea(ppc_cpu *c)
{
    DB(R(0));
    ns_area *a = area_of(R(1));
    if (!a) {
        RETURN(kCfgErrAreaNotFound);
        return;
    }
    if (a->opened > 0)
        a->opened--;
    RETURN(0);
}

/* OTCfgBeginAreaModifications(db, readArea, &writeArea): a copy to change.
 * One writer at a time (kCfgErrConfigLocked for a second). */
static void ns_BeginAreaModifications(ppc_cpu *c)
{
    DB(R(0));
    ns_area *a = area_of(R(1));
    if (!a || a->temp) {
        RETURN(kCfgErrAreaNotFound);
        return;
    }
    if (a->writing) {
        RETURN(kCfgErrConfigLocked);
        return;
    }
    ns_area *w = area_new(a->name);
    if (!w) {
        RETURN(memFullErr);
        return;
    }
    w->temp = true;
    w->of = a->id;
    if (!area_copy_entities(a->id, w->id)) {
        area_clear_entities(w->id);
        w->used = false;
        RETURN(memFullErr);
        return;
    }
    a->writing = w->id;
    if (R(2))
        wr32(R(2), w->id);
    RETURN(0);
}

/* The kinds of entity a commit changed, for the notifiers: each kind in
 * either area whose entities differ. */
static bool entity_same(const ns_entity *x, const ns_entity *y)
{
    if (!pstr_eq(x->name, y->name) || x->npref != y->npref)
        return false;
    for (int i = 0; i < x->npref; i++) {
        const ns_pref *p = pref_of((ns_entity *)y, x->pref[i].type);
        if (!p || p->size != x->pref[i].size || memcmp(p->data, x->pref[i].data, p->size))
            return false;
    }
    return true;
}

static void ns_CommitAreaModifications(ppc_cpu *c)
{
    DB(R(0));
    ns_area *a = area_of(R(1)), *w = area_of(R(2));
    if (!a || !w || !w->temp || w->of != a->id || a->writing != w->id) {
        RETURN(kCfgErrAreaNotFound);
        return;
    }
    /* what changed: entities added, removed or different */
    uint32_t changed_cls[MAX_ENTS * 2], changed_type[MAX_ENTS * 2];
    int nchanged = 0;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < MAX_ENTS; i++) {
            ns_entity *e = &ents[i];
            if (!e->used || e->area != (pass ? a->id : w->id))
                continue;
            ns_entity *o = NULL;
            for (int k = 0; k < MAX_ENTS && !o; k++)
                if (ents[k].used && ents[k].area == (pass ? w->id : a->id) && pstr_eq(ents[k].id, e->id))
                    o = &ents[k];
            if (o && (pass || entity_same(e, o)))
                continue;
            changed_cls[nchanged] = e->cls;
            changed_type[nchanged++] = e->type;
        }
    area_clear_entities(a->id);
    for (int i = 0; i < MAX_ENTS; i++)
        if (ents[i].used && ents[i].area == w->id)
            ents[i].area = a->id;
    db_changed();
    w->used = false;
    a->writing = 0;
    for (int i = 0; i < MAX_ENTS; i++) /* host values a program wrote back are the host's */
        if (ents[i].used && ents[i].area == a->id && ents[i].host)
            for (int k = ents[i].npref - 1; k >= 0; k--)
                if (host_type(ents[i].pref[k].type))
                    pref_delete(&ents[i], ents[i].pref[k].type);
    save();
    for (int i = 0; i < nchanged; i++) {
        bool dup = false;
        for (int k = 0; k < i; k++)
            dup |= changed_cls[k] == changed_cls[i] && changed_type[k] == changed_type[i];
        if (!dup)
            notify(a->id, changed_cls[i], changed_type[i]);
    }
    if (nchanged)
        ot_netsetup_changed();
    RETURN(0);
}

static void ns_AbortAreaModifications(ppc_cpu *c)
{
    DB(R(0));
    ns_area *a = area_of(R(1));
    ns_area *w = a ? area_of(a->writing) : NULL;
    if (!a || !w) {
        RETURN(kCfgErrAreaNotFound);
        return;
    }
    area_clear_entities(w->id);
    w->used = false;
    a->writing = 0;
    RETURN(0);
}

/* OTCfgGetEntitiesCount(db, area, class, type, &count) */
static void ns_GetEntitiesCount(ppc_cpu *c)
{
    DB(R(0));
    if (!area_of(R(1))) {
        RETURN(kCfgErrAreaNotFound);
        return;
    }
    uint32_t n = 0;
    for (int i = 0; i < MAX_ENTS; i++)
        n += ents[i].used && ents[i].area == R(1) && kind_matches(&ents[i], R(2), R(3));
    if (R(4))
        wr32(R(4), n);
    char a[5], b[5];
    LOGF(LOG_TRAPS, "OT: Network Setup: %u entities '%s'/'%s' in area %08X\n", n, fcc(R(2), a), fcc(R(3), b), R(1));
    RETURN(0);
}

/* OTCfgGetEntitiesList(db, area, class, type, &count, refs[], infos[]) */
static void ns_GetEntitiesList(ppc_cpu *c)
{
    DB(R(0));
    if (!area_of(R(1))) {
        RETURN(kCfgErrAreaNotFound);
        return;
    }
    uint32_t want = R(4) ? rd32(R(4)) : 0, n = 0;
    for (int i = 0; i < MAX_ENTS && n < want; i++) {
        ns_entity *e = &ents[i];
        if (!e->used || e->area != R(1) || !kind_matches(e, R(2), R(3)))
            continue;
        if (R(5))
            put_ref(R(5) + ENTITY_REF_SIZE * n, e);
        if (R(6))
            put_info(R(6) + ENTITY_INFO_SIZE * n, e);
        n++;
    }
    if (R(4))
        wr32(R(4), n);
    RETURN(0);
}

static bool entity_name_taken(uint32_t area, uint32_t cls, uint32_t type, const uint8_t *name, const ns_entity *but)
{
    for (int i = 0; i < MAX_ENTS; i++)
        if (ents[i].used && &ents[i] != but && ents[i].area == area && ents[i].cls == cls && ents[i].type == type &&
            pstr_eq(ents[i].name, name))
            return true;
    return false;
}

static void sets_refresh(uint32_t area)
{
    for (int i = 0; i < MAX_ENTS; i++)
        if (ents[i].used && ents[i].area == area && ents[i].cls == C_SETS && ents[i].type == T_SET &&
            !pref_of(&ents[i], P("vect")))
            set_vector(&ents[i]);
}

static void saved_if_kept(uint32_t area)
{
    ns_area *a = area_of(area);
    if (a && !a->temp)
        save();
}

/* OTCfgCreateEntity(db, area, &info, &ref): one of the kind with its
 * defaults (none for a kind Network Setup doesn't know). */
static void ns_CreateEntity(ppc_cpu *c)
{
    DB(R(0));
    gaddr info = R(2);
    if (!area_of(R(1)) || !info) {
        RETURN(info ? kCfgErrAreaNotFound : paramErr);
        return;
    }
    uint32_t cls = rd32(info), type = rd32(info + 4);
    uint8_t name[256];
    pstr_get(name, info + 8);
    if (entity_name_taken(R(1), cls, type, name, NULL)) {
        RETURN(kCfgErrEntityAlreadyExists);
        return;
    }
    ns_entity *e = entity_make(R(1), cls, type, name);
    if (!e) {
        RETURN(memFullErr);
        return;
    }
    if (cls == C_SETS && type == T_SET)
        set_vector(e);
    if (R(3))
        put_ref(R(3), e);
    saved_if_kept(R(1));
    RETURN(0);
}

static void ns_DeleteEntity(ppc_cpu *c)
{
    DB(R(0));
    ns_entity *e = entity_by_ref(R(1));
    if (!e) {
        RETURN(kCfgErrEntityNotFound);
        return;
    }
    uint32_t area = e->area;
    entity_clear(e);
    saved_if_kept(area);
    RETURN(0);
}

/* OTCfgDuplicateEntity(db, &from, &to): to's preferences become from's. */
static void ns_DuplicateEntity(ppc_cpu *c)
{
    DB(R(0));
    ns_entity *s = entity_by_ref(R(1)), *d = entity_by_ref(R(2));
    if (!s || !d) {
        RETURN(kCfgErrEntityNotFound);
        return;
    }
    if (s != d) {
        while (d->npref)
            pref_delete(d, d->pref[d->npref - 1].type);
        for (int i = 0; i < s->npref; i++)
            pref_set(d, s->pref[i].type, s->pref[i].data, s->pref[i].size);
        if (s->host) /* the host's values, as they are now */
            for (int i = 0; tcp_prefs[i]; i++) {
                buf_t b;
                if (host_type(P(tcp_prefs[i])) && host_pref(P(tcp_prefs[i]), &b))
                    pref_set(d, P(tcp_prefs[i]), b.b, b.n);
            }
        d->host = false;
    }
    saved_if_kept(d->area);
    RETURN(0);
}

/* OTCfgSetEntityName(db, &ref, name, &newRef) */
static void ns_SetEntityName(ppc_cpu *c)
{
    DB(R(0));
    ns_entity *e = entity_by_ref(R(1));
    uint8_t name[256];
    pstr_get(name, R(2));
    if (!e) {
        RETURN(kCfgErrEntityNotFound);
        return;
    }
    if (entity_name_taken(e->area, e->cls, e->type, name, e)) {
        RETURN(kCfgErrEntityAlreadyExists);
        return;
    }
    memcpy(e->name, name, (size_t)name[0] + 1);
    pref_set(e, P("pnam"), name, (uint32_t)name[0] + 1);
    if (R(3))
        put_ref(R(3), e);
    saved_if_kept(e->area);
    RETURN(0);
}

/* OTCfgGetEntityArea(&ref, &area): from the reference itself. */
static void ns_GetEntityArea(ppc_cpu *c)
{
    if (R(0) && R(1))
        wr32(R(1), rd32(R(0)));
    c->pc = c->lr;
}

/* OTCfgGetEntityName(&ref, name): the entity's user-visible name. */
static void ns_GetEntityName(ppc_cpu *c)
{
    ensure_loaded();
    ns_entity *e = entity_by_ref(R(0));
    if (R(1)) {
        if (e)
            gput(R(1), e->name, (uint32_t)e->name[0] + 1);
        else
            wr8(R(1), 0);
    }
    c->pc = c->lr;
}

/* OTCfgGetEntityLogicalName(db, &ref, name) */
static void ns_GetEntityLogicalName(ppc_cpu *c)
{
    DB(R(0));
    ns_entity *e = entity_by_ref(R(1));
    if (!e) {
        RETURN(kCfgErrEntityNotFound);
        return;
    }
    if (R(2))
        gput(R(2), e->name, (uint32_t)e->name[0] + 1);
    RETURN(0);
}

/* OTCfgChangeEntityArea(&ref, newArea): the reference only. */
static void ns_ChangeEntityArea(ppc_cpu *c)
{
    if (R(0))
        wr32(R(0), R(1));
    c->pc = c->lr;
}

static void ns_IsSameEntityRef(ppc_cpu *c)
{
    gaddr a = R(0), b = R(1);
    bool same = a && b;
    if (same) {
        uint8_t x[256], y[256];
        pstr_get(x, a + 8);
        pstr_get(y, b + 8);
        same = pstr_eq(x, y) && ((R(2) & 0xFF) || rd32(a) == rd32(b));
    }
    RETURN(same);
}

static void ns_IsSameAreaID(ppc_cpu *c) { RETURN(R(0) == R(1)); }

static ns_access *access_of(uint32_t id)
{
    uint32_t i = id - ACCESS_MAGIC - 1;
    if ((id & 0xFFFF0000u) != ACCESS_MAGIC || i >= MAX_ACCESS || !access_ids[i].used)
        return NULL;
    ns_access *a = &access_ids[i];
    return a->ent >= 0 && a->ent < MAX_ENTS && ents[a->ent].used ? a : NULL;
}

/* OTCfgOpenPrefs(db, &ref, writer, &accessID) */
static void ns_OpenPrefs(ppc_cpu *c)
{
    DB(R(0));
    ns_entity *e = entity_by_ref(R(1));
    if (!e) {
        RETURN(kCfgErrEntityNotFound);
        return;
    }
    for (uint32_t i = 0; i < MAX_ACCESS; i++) {
        ns_access *a = &access_ids[i];
        if (a->used && !(a->ent >= 0 && ents[a->ent].used))
            a->used = false; /* its entity went */
        if (a->used)
            continue;
        a->used = true;
        a->ent = (int)(e - ents);
        a->writer = (R(2) & 0xFF) != 0;
        char x[5], y[5];
        LOGF(LOG_TRAPS, "OT: Network Setup: prefs of '%s'/'%s' \"%.*s\" opened%s\n", fcc(e->cls, x), fcc(e->type, y),
             e->name[0], (const char *)e->name + 1, a->writer ? " to write" : "");
        if (R(3))
            wr32(R(3), ACCESS_MAGIC + i + 1);
        RETURN(0);
        return;
    }
    RETURN(memFullErr);
}

static void ns_ClosePrefs(ppc_cpu *c)
{
    uint32_t i = R(0) - ACCESS_MAGIC - 1;
    if ((R(0) & 0xFFFF0000u) != ACCESS_MAGIC || i >= MAX_ACCESS || !access_ids[i].used) {
        RETURN(paramErr);
        return;
    }
    access_ids[i].used = false;
    RETURN(0);
}

/* OTCfgSetPrefs(accessID, type, data, length) */
static void ns_SetPrefs(ppc_cpu *c)
{
    ns_access *a = access_of(R(0));
    if (!a) {
        RETURN(paramErr);
        return;
    }
    if (!a->writer) {
        RETURN(kPermErr);
        return;
    }
    ns_entity *e = &ents[a->ent];
    uint32_t type = R(1), len = R(3);
    if (len > 0x10000 || (len && !R(2))) {
        RETURN(paramErr);
        return;
    }
    if (e->host && host_type(type)) {
        buf_t b;
        uint8_t *d = bb_malloc(len ? len : 1, BB_BYTES);
        if (d)
            gget(d, R(2), len);
        bool same = d && host_pref(type, &b) && b.n == len && !memcmp(b.b, d, len);
        bb_free(d);
        if (!same)
            LOGF(LOG_UNIMPL,
                 "OT: Network Setup: the program set TCP/IP's '%c%c%c%c', the host's own setting; Blue Box doesn't "
                 "change the host's network, so it stays as the host has it\n",
                 (char)(type >> 24), (char)(type >> 16), (char)(type >> 8), (char)type);
        RETURN(0);
        return;
    }
    uint8_t *d = bb_malloc(len ? len : 1, BB_BYTES);
    if (!d) {
        RETURN(memFullErr);
        return;
    }
    gget(d, R(2), len);
    char x[5];
    LOGF(LOG_TRAPS, "OT: Network Setup: '%s' set (%u bytes)\n", fcc(type, x), len);
    bool ok = pref_set(e, type, d, len);
    bb_free(d);
    saved_if_kept(e->area);
    RETURN(ok ? 0 : memFullErr);
}

static void ns_DeletePrefs(ppc_cpu *c)
{
    ns_access *a = access_of(R(0));
    if (!a) {
        RETURN(paramErr);
        return;
    }
    if (!a->writer) {
        RETURN(kPermErr);
        return;
    }
    ns_entity *e = &ents[a->ent];
    if (!pref_of(e, R(1)) && !(e->host && host_type(R(1)))) {
        RETURN(kCfgErrPrefsTypeNotFound);
        return;
    }
    if (!(e->host && host_type(R(1))))
        pref_delete(e, R(1));
    saved_if_kept(e->area);
    RETURN(0);
}

/* OTCfgGetPrefs(accessID, type, data, length): as much as fits, and
 * kCfgErrDataTruncated if not all of it did. */
static void ns_GetPrefs(ppc_cpu *c)
{
    ns_access *a = access_of(R(0));
    if (!a) {
        RETURN(paramErr);
        return;
    }
    buf_t b;
    char x[5];
    if (!pref_read(&ents[a->ent], R(1), &b)) {
        LOGF(LOG_TRAPS, "OT: Network Setup: '%s' asked for: none\n", fcc(R(1), x));
        RETURN(kCfgErrPrefsTypeNotFound);
        return;
    }
    LOGF(LOG_TRAPS, "OT: Network Setup: '%s' read (%u bytes)\n", fcc(R(1), x), b.n);
    uint32_t n = b.n < R(3) ? b.n : R(3);
    if (n && R(2))
        gput(R(2), b.b, n);
    RETURN(n < b.n ? kCfgErrDataTruncated : 0);
}

static void ns_GetPrefsSize(ppc_cpu *c)
{
    ns_access *a = access_of(R(0));
    if (!a) {
        RETURN(paramErr);
        return;
    }
    buf_t b;
    if (!pref_read(&ents[a->ent], R(1), &b)) {
        RETURN(kCfgErrPrefsTypeNotFound);
        return;
    }
    if (R(2))
        wr32(R(2), b.n);
    RETURN(0);
}

/* The preferences an entity has, the host's included. */
static int toc(ns_entity *e, uint32_t *types, uint32_t *sizes, int max)
{
    int n = 0;
    for (int i = 0; i < e->npref && n < max; i++) {
        types[n] = e->pref[i].type;
        sizes[n++] = e->pref[i].size;
    }
    if (e->host)
        for (int i = 0; tcp_prefs[i] && n < max; i++) {
            uint32_t t = P(tcp_prefs[i]);
            buf_t b;
            bool listed = false;
            for (int k = 0; k < n; k++)
                listed |= types[k] == t;
            if (listed) {
                for (int k = 0; k < n; k++)
                    if (types[k] == t && host_type(t) && host_pref(t, &b))
                        sizes[k] = b.n;
                continue;
            }
            if (host_type(t) && host_pref(t, &b)) {
                types[n] = t;
                sizes[n++] = b.n;
            }
        }
    if (e->host) { /* a lease's 'dclt' too */
        buf_t b;
        bool listed = false;
        for (int k = 0; k < n; k++)
            listed |= types[k] == P("dclt");
        if (!listed && n < max && host_pref(P("dclt"), &b)) {
            types[n] = P("dclt");
            sizes[n++] = b.n;
        }
    }
    return n;
}

static void ns_GetPrefsTOCCount(ppc_cpu *c)
{
    ns_access *a = access_of(R(0));
    if (!a) {
        RETURN(paramErr);
        return;
    }
    uint32_t t[MAX_PREFS + 8], s[MAX_PREFS + 8];
    int n = toc(&ents[a->ent], t, s, MAX_PREFS + 8);
    if (R(1))
        wr32(R(1), (uint32_t)n);
    RETURN(0);
}

/* OTCfgGetPrefsTOC(accessID, &count, headers[]): CfgPrefsHeader is fSize
 * (UInt16), fVersion (UInt16), fType. */
static void ns_GetPrefsTOC(ppc_cpu *c)
{
    ns_access *a = access_of(R(0));
    if (!a) {
        RETURN(paramErr);
        return;
    }
    uint32_t t[MAX_PREFS + 8], s[MAX_PREFS + 8];
    int n = toc(&ents[a->ent], t, s, MAX_PREFS + 8);
    uint32_t want = R(1) ? rd32(R(1)) : (uint32_t)n;
    if (want > (uint32_t)n)
        want = (uint32_t)n;
    for (uint32_t i = 0; i < want && R(2); i++) {
        gaddr h = R(2) + PREFS_HEADER_SIZE * i;
        wr16(h, (uint16_t)(s[i] > 0xFFFF ? 0xFFFF : s[i]));
        wr16(h + 2, 0);
        wr32(h + 4, t[i]);
    }
    if (R(1))
        wr32(R(1), want);
    RETURN(0);
}

/* OTCfgGetTemplate(class, type, prefsType, data, &size) */
static void ns_GetTemplate(ppc_cpu *c)
{
    buf_t b;
    if (!default_pref(R(0), R(1), R(2), &b)) {
        RETURN(kCfgErrPrefsTypeNotFound);
        return;
    }
    uint32_t room = R(4) ? rd32(R(4)) : 0, n = b.n < room ? b.n : room;
    if (R(3) && n)
        gput(R(3), b.b, n);
    if (R(4))
        wr32(R(4), b.n);
    RETURN(n < b.n ? kCfgErrDataTruncated : 0);
}

/* OTCfgGetDefault(type, class, prefsType): a handle (the type and class
 * reversed, as published). */
static void ns_GetDefault(ppc_cpu *c)
{
    buf_t b;
    if (!default_pref(R(1), R(0), R(2), &b)) {
        RETURN(0);
        return;
    }
    gaddr h = tb_NewHandle((int32_t)b.n, false, true);
    if (h && b.n)
        gput(rd32(h), b.b, b.n);
    RETURN(h);
}

/* OTCfgInstallNotifier(db, class, type, proc, context) */
static void ns_InstallNotifier(ppc_cpu *c)
{
    DB(R(0));
    for (int i = 0; i < MAX_NOTIFIERS; i++)
        if (!notifiers[i].used) {
            notifiers[i] = (ns_notifier){ true, R(0), R(1), R(2), R(3), R(4) };
            RETURN(0);
            return;
        }
    RETURN(memFullErr);
}

static void ns_RemoveNotifier(ppc_cpu *c)
{
    DB(R(0));
    for (int i = 0; i < MAX_NOTIFIERS; i++)
        if (notifiers[i].used && notifiers[i].db == R(0) && notifiers[i].cls == R(1) && notifiers[i].type == R(2)) {
            notifiers[i].used = false;
            RETURN(0);
            return;
        }
    RETURN(paramErr);
}

/* OTCfgEncrypt(key, data, len) and OTCfgDecrypt: the password scrambled
 * with the user name (Pascal strings both), reversibly. */
static void scramble(ppc_cpu *c, bool enc)
{
    gaddr key = R(0), data = R(1);
    int32_t len = (int16_t)R(2);
    if (!data || len <= 0) {
        RETURN(0);
        return;
    }
    uint8_t k[256];
    pstr_get(k, key);
    for (int32_t i = 0; i < len; i++) {
        uint8_t kb = k[0] ? k[1 + i % k[0]] : 0x5A;
        uint8_t m = (uint8_t)(kb ^ (0xA5 + 7 * i));
        uint8_t v = rd8(data + (gaddr)i);
        wr8(data + (gaddr)i, enc ? (uint8_t)((v ^ m) + i) : (uint8_t)((uint8_t)(v - i) ^ m));
    }
    RETURN(len);
}

static void ns_Encrypt(ppc_cpu *c) { scramble(c, true); }
static void ns_Decrypt(ppc_cpu *c) { scramble(c, false); }

/* ---- What the rest of Open Transport reads ---- */

/* The modules TCP/IP's active configuration pushes below IP ('blip', a
 * 'STR#' list, else 'crpt', one name): up to max of them.  Asked at every
 * poll of Open Transport's. */
static int below_ip(char (*names)[32], int max);

/* below_ip's last answer, for the database as db_gen and g_restore_epoch
 * say it was. */
enum { BELOW_KEPT = 8 };
BB_HOST static struct {
    bool valid;
    unsigned gen, epoch;
    int max, n;
    char names[BELOW_KEPT][32];
} below_kept;

static int below_ip_kept(char (*names)[32], int max)
{
    if (max > BELOW_KEPT)
        return below_ip(names, max);
    if (!below_kept.valid || below_kept.gen != db_gen || below_kept.epoch != g_restore_epoch || below_kept.max != max) {
        below_kept.n = below_ip(below_kept.names, max);
        below_kept.valid = true, below_kept.gen = db_gen, below_kept.epoch = g_restore_epoch, below_kept.max = max;
    }
    memcpy(names, below_kept.names, (size_t)below_kept.n * sizeof names[0]);
    return below_kept.n;
}

int ot_netsetup_below_ip(char (*names)[32], int max)
{
    ensure_loaded();
    int n = below_ip_kept(names, max);
    if (!legacy_poll_due())
        return n;
    if (!legacy_polled) {
        /* the run's first look: the file is made the database's when there
         * are modules below IP (a program that looks for its own there, as
         * IPNetMonitor does, finds it); otherwise it is only noted, and
         * kept when the database is opened or kept */
        legacy_polled = true;
        if (n) {
            legacy_sync();
            n = below_ip(names, max);
        } else {
            legacy_note_seen();
        }
    } else if (!legacy_unchanged()) { /* a program wrote the file since */
        legacy_sync();
        n = below_ip(names, max);
    }
    return n;
}

/* Open Transport started by a program: OT 1's "TCP/IP Preferences" made
 * if the Preferences folder doesn't have it, as a Mac with Open Transport
 * always had it there (IPNetRouter 1.5.4 looks it up by type and creator
 * as it starts, and with no file there went on with a pointer it never
 * set). */
void ot_netsetup_started(void)
{
    int64_t t, size;
    if (legacy_stat(&t, &size))
        return;
    ensure_loaded();
    legacy_sync();
}

static int below_ip(char (*names)[32], int max)
{
    ns_entity *e = active_entity(current_area, C_CONN, T_TCP);
    if (!e)
        return 0;
    int n = 0;
    ns_pref *p = pref_of(e, P("blip"));
    if (p && p->size >= 2) {
        uint32_t count = (uint32_t)p->data[0] << 8 | p->data[1], at = 2;
        for (uint32_t i = 0; i < count && n < max && at < p->size; i++) {
            uint32_t len = p->data[at];
            if (at + 1 + len > p->size)
                break;
            if (len && len < 32) {
                memcpy(names[n], p->data + at + 1, len);
                names[n++][len] = 0;
            }
            at += 1 + len;
        }
        if (n)
            return n;
    }
    p = pref_of(e, P("crpt"));
    if (p && p->size >= 1 && p->data[0] && p->data[0] < 32 && (uint32_t)p->data[0] + 1 <= p->size && n < max) {
        memcpy(names[n], p->data + 1, p->data[0]);
        names[n++][p->data[0]] = 0;
    }
    return n;
}

void ot_netsetup_reset(void)
{
    for (int i = 0; i < MAX_ENTS; i++)
        if (ents[i].used)
            entity_clear(&ents[i]);
    memset(areas, 0, sizeof areas);
    memset(db_open, 0, sizeof db_open);
    memset(notifiers, 0, sizeof notifiers);
    memset(access_ids, 0, sizeof access_ids);
    loaded = false;
    next_id = 0;
    current_area = 0;
    db_changed();
    legacy_polled = legacy_synced = false;
}

const ppc_export otn_exports[] = {
    { "OTCfgOpenDatabase", ns_OpenDatabase },
    { "OTCfgCloseDatabase", ns_CloseDatabase },
    { "OTCfgGetAreasCount", ns_GetAreasCount },
    { "OTCfgGetAreasList", ns_GetAreasList },
    { "OTCfgGetCurrentArea", ns_GetCurrentArea },
    { "OTCfgSetCurrentArea", ns_SetCurrentArea },
    { "OTCfgCreateArea", ns_CreateArea },
    { "OTCfgDeleteArea", ns_DeleteArea },
    { "OTCfgDuplicateArea", ns_DuplicateArea },
    { "OTCfgSetAreaName", ns_SetAreaName },
    { "OTCfgGetAreaName", ns_GetAreaName },
    { "OTCfgOpenArea", ns_OpenArea },
    { "OTCfgCloseArea", ns_CloseArea },
    { "OTCfgBeginAreaModifications", ns_BeginAreaModifications },
    { "OTCfgCommitAreaModifications", ns_CommitAreaModifications },
    { "OTCfgAbortAreaModifications", ns_AbortAreaModifications },
    { "OTCfgGetEntitiesCount", ns_GetEntitiesCount },
    { "OTCfgGetEntitiesList", ns_GetEntitiesList },
    { "OTCfgCreateEntity", ns_CreateEntity },
    { "OTCfgDeleteEntity", ns_DeleteEntity },
    { "OTCfgDuplicateEntity", ns_DuplicateEntity },
    { "OTCfgSetEntityName", ns_SetEntityName },
    { "OTCfgGetEntityArea", ns_GetEntityArea },
    { "OTCfgGetEntityName", ns_GetEntityName },
    { "OTCfgGetEntityLogicalName", ns_GetEntityLogicalName },
    { "OTCfgChangeEntityArea", ns_ChangeEntityArea },
    { "OTCfgIsSameEntityRef", ns_IsSameEntityRef },
    { "OTCfgIsSameAreaID", ns_IsSameAreaID },
    { "OTCfgOpenPrefs", ns_OpenPrefs },
    { "OTCfgClosePrefs", ns_ClosePrefs },
    { "OTCfgSetPrefs", ns_SetPrefs },
    { "OTCfgDeletePrefs", ns_DeletePrefs },
    { "OTCfgGetPrefs", ns_GetPrefs },
    { "OTCfgGetPrefsSize", ns_GetPrefsSize },
    { "OTCfgGetTemplate", ns_GetTemplate },
    { "OTCfgGetDefault", ns_GetDefault },
    { "OTCfgGetPrefsTOCCount", ns_GetPrefsTOCCount },
    { "OTCfgGetPrefsTOC", ns_GetPrefsTOC },
    { "OTCfgInstallNotifier", ns_InstallNotifier },
    { "OTCfgRemoveNotifier", ns_RemoveNotifier },
    { "OTCfgEncrypt", ns_Encrypt },
    { "OTCfgDecrypt", ns_Decrypt },
};
const unsigned otn_export_count = sizeof otn_exports / sizeof otn_exports[0];

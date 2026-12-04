/*
 * Scrap Manager: the desk scrap, kept in memory as a list of
 * (type, length, data padded to even) entries described by the ScrapStuff
 * record in low memory.  The host keeps it in step with its pasteboard:
 * the whole scrap goes out after a program changes it (at its next event
 * call, so a ZeroScrap and its PutScraps go together), with its text, its
 * styled text as RTF and its picture drawn, for the host's programs; the
 * host's comes in at the next look at the scrap after it changed (a
 * resume): another run's whole scrap, or the host's styled text (RTF made
 * 'TEXT' and 'styl', rtfread.c), its text or its picture.
 * (The older text-only bridge, machine_set_clipboard_handler, is kept.)
 */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "forks.h"
#include "machine.h"
#include "tb_internal.h"

enum { noScrapErr = -100, noTypeErr = -102 };

/* Host clipboard: text arriving from the host waits here until the
 * emulator thread next touches the scrap; text the app puts goes out. */
BB_HOST static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static char *incoming;
BB_HOST static machine_clipboard_fn clipboard_fn;
BB_HOST static void *clipboard_ctx;
/* The whole scrap from the host, waiting like the text, in the host's
 * memory (its pointer is the host's: a tracked block there was left for
 * a snapshot to free under it); and the handler the scrap goes out to,
 * once changed (scrap_changed). */
BB_HOST static uint8_t *incoming_scrap;
/* RTF from the host, waiting like the text (which stands in for it), in
 * the host's memory as the scrap is. */
BB_HOST static uint8_t *incoming_rtf;
BB_HOST static size_t incoming_rtf_len;
BB_HOST static uint32_t incoming_scrap_len;
BB_HOST static machine_scrap_fn scrap_fn;
BB_HOST static void *scrap_ctx;
static bool scrap_changed;

void machine_set_scrap_handler(machine_scrap_fn fn, void *ctx)
{
    scrap_fn = fn;
    scrap_ctx = ctx;
}

/* Each from a thread of the host's: what it reads and frees of the saved
 * incoming text is held from a restore (bb_hold_begin). */
void machine_set_scrap(const uint8_t *scrap, uint32_t len)
{
    bb_hold_begin();
    pthread_mutex_lock(&lock);
    bb_host_free(incoming_scrap);
    incoming_scrap = bb_host_malloc(len ? len : 1);
    if (len)
        memcpy(incoming_scrap, scrap, len);
    incoming_scrap_len = len;
    bb_free(incoming);
    incoming = NULL;
    bb_host_free(incoming_rtf);
    incoming_rtf = NULL;
    pthread_mutex_unlock(&lock);
    bb_hold_end();
}

void machine_set_clipboard_handler(machine_clipboard_fn fn, void *ctx)
{
    clipboard_fn = fn;
    clipboard_ctx = ctx;
}

void machine_set_clipboard_text(const char *utf8)
{
    bb_hold_begin();
    pthread_mutex_lock(&lock);
    bb_free(incoming);
    incoming = bb_strdup(utf8 ? utf8 : "");
    bb_host_free(incoming_scrap);
    incoming_scrap = NULL;
    bb_host_free(incoming_rtf);
    incoming_rtf = NULL;
    pthread_mutex_unlock(&lock);
    bb_hold_end();
}

void machine_set_clipboard_rtf(const uint8_t *rtf, size_t len, const char *plain_utf8)
{
    machine_set_clipboard_text(plain_utf8);
    pthread_mutex_lock(&lock);
    incoming_rtf = bb_host_malloc(len ? len : 1);
    if (incoming_rtf && len)
        memcpy(incoming_rtf, rtf, len);
    incoming_rtf_len = incoming_rtf ? len : 0;
    pthread_mutex_unlock(&lock);
}

bool rtf_to_styled(const uint8_t *rtf, size_t len, uint8_t **text, size_t *text_len, uint8_t **styl, size_t *styl_len);

static void export_text(gaddr data, int32_t len)
{
    if (!clipboard_fn || len < 0)
        return;
    uint8_t *mac = bb_malloc((size_t)len + 1, BB_BYTES);
    gget(mac, data, (uint32_t)len);
    char *utf8 = bb_malloc((size_t)len * 3 + 1, BB_BYTES);
    size_t n = macroman_to_utf8(mac, (size_t)len, utf8, (size_t)len * 3 + 1);
    for (size_t i = 0; i < n; i++)
        if (utf8[i] == '\r')
            utf8[i] = '\n';
    clipboard_fn(utf8, clipboard_ctx);
    bb_free(utf8);
    bb_free(mac);
}

int32_t tb_ZeroScrap(void);
int32_t tb_PutScrap(int32_t len, int32_t rest, gaddr p);
static bool importing;

static gaddr scrap_handle(void);

/* A whole scrap from the host: its entries checked, then made the desk
 * scrap. */
static void import_scrap(const uint8_t *data, uint32_t len)
{
    uint32_t pos = 0;
    while (pos + 8 <= len) {
        uint32_t n = (uint32_t)data[pos + 4] << 24 | (uint32_t)data[pos + 5] << 16 | (uint32_t)data[pos + 6] << 8 |
                     data[pos + 7];
        if (n > len - pos - 8)
            return; /* not a scrap */
        pos += 8 + ((n + 1) & ~1u);
    }
    if (pos != len)
        return;
    importing = true;
    tb_ZeroScrap();
    gaddr h = scrap_handle();
    tb_SetHandleSize(h, (int32_t)len);
    if (!rd16(LM_MemErr)) {
        gput(rd32(h), data, len);
        wr32(LM_ScrapSize, len);
    }
    importing = false;
}

/* Bring in host text, if any arrived: it replaces the desk scrap. */
static void import_host(void)
{
    pthread_mutex_lock(&lock);
    char *text = incoming;
    incoming = NULL;
    uint8_t *scrap = incoming_scrap;
    uint32_t scrap_len = incoming_scrap_len;
    incoming_scrap = NULL;
    uint8_t *rtf = incoming_rtf;
    size_t rtf_len = incoming_rtf_len;
    incoming_rtf = NULL;
    pthread_mutex_unlock(&lock);
    if (scrap) {
        import_scrap(scrap, scrap_len);
        bb_host_free(scrap);
    }
    uint8_t *styled = NULL, *styl = NULL;
    size_t styled_len = 0, styl_len = 0;
    if (rtf && rtf_to_styled(rtf, rtf_len, &styled, &styled_len, &styl, &styl_len)) {
        gaddr p = tb_NewPtr((int32_t)(styled_len > styl_len ? styled_len : styl_len), false, false);
        if (p) {
            importing = true;
            tb_ZeroScrap();
            gput(p, styled, (uint32_t)styled_len);
            tb_PutScrap((int32_t)styled_len, (int32_t)fourcc("TEXT"), p);
            if (styl) {
                gput(p, styl, (uint32_t)styl_len);
                tb_PutScrap((int32_t)styl_len, (int32_t)fourcc("styl"), p);
            }
            importing = false;
            tb_DisposePtr(p);
            bb_free(text);
            text = NULL; /* the RTF's text it is */
        }
    }
    bb_free(styled);
    bb_free(styl);
    bb_host_free(rtf);
    if (!text)
        return;
    size_t n = strlen(text);
    uint8_t *mac = bb_malloc(n + 1, BB_BYTES);
    size_t m = utf8_to_macroman(text, mac, n + 1);
    for (size_t i = 0; i < m; i++)
        if (mac[i] == '\n')
            mac[i] = '\r';
    gaddr p = tb_NewPtr((int32_t)(m ? m : 1), false, false);
    gput(p, mac, (uint32_t)m);
    importing = true;
    tb_ZeroScrap();
    tb_PutScrap((int32_t)m, (int32_t)fourcc("TEXT"), p);
    importing = false;
    tb_DisposePtr(p);
    bb_free(mac);
    bb_free(text);
}

void scrap_sync(void) { import_host(); }

char *drag_text_rtf(const uint8_t *text, size_t n, const uint8_t *styl, size_t sn, size_t *len);

/* The scrap's entry of a type: its data in the copy, and its length. */
static const uint8_t *entry_of(const uint8_t *scrap, uint32_t len, uint32_t type, uint32_t *n)
{
    uint32_t pos = 0;
    while (pos + 8 <= len) {
        uint32_t t = (uint32_t)scrap[pos] << 24 | (uint32_t)scrap[pos + 1] << 16 | (uint32_t)scrap[pos + 2] << 8 |
                     scrap[pos + 3];
        uint32_t k = (uint32_t)scrap[pos + 4] << 24 | (uint32_t)scrap[pos + 5] << 16 |
                     (uint32_t)scrap[pos + 6] << 8 | scrap[pos + 7];
        if (k > len - pos - 8)
            return NULL;
        if (t == type) {
            *n = k;
            return scrap + pos + 8;
        }
        pos += 8 + ((k + 1) & ~1u);
    }
    return NULL;
}

/* At the program's event calls: a scrap it changed goes out to the host,
 * whole, with what the host's programs read made from it. */
void scrap_pump(void)
{
    if (!scrap_changed)
        return;
    scrap_changed = false;
    if (!scrap_fn)
        return;
    gaddr h = rd32(LM_ScrapHandle);
    uint32_t len = h ? (uint32_t)rd32(LM_ScrapSize) : 0;
    if (!len || !h || !rd32(h) || (int32_t)len > tb_GetHandleSize(h))
        return; /* emptied: the host's pasteboard keeps what it had */
    uint8_t *scrap = bb_malloc(len, BB_BYTES);
    gget(scrap, rd32(h), len);
    machine_scrap_export x = { .scrap = scrap, .scrap_len = len };
    uint32_t tn = 0, sn = 0, pn = 0;
    const uint8_t *text = entry_of(scrap, len, fourcc("TEXT"), &tn), *styl = entry_of(scrap, len, fourcc("styl"), &sn);
    const uint8_t *pict = entry_of(scrap, len, fourcc("PICT"), &pn);
    char *utf8 = NULL, *rtf = NULL;
    if (text) {
        utf8 = bb_malloc((size_t)tn * 3 + 1, BB_BYTES);
        size_t n = macroman_to_utf8(text, tn, utf8, (size_t)tn * 3 + 1);
        for (size_t i = 0; i < n; i++)
            if (utf8[i] == '\r')
                utf8[i] = '\n';
        x.text = utf8;
        if (styl && sn >= 2)
            x.rtf = rtf = drag_text_rtf(text, tn, styl, sn, &x.rtf_len);
    }
    uint8_t *rgba = NULL;
    if (pict && pn >= 10) {
        x.pict = pict;
        x.pict_len = pn;
        if (machine_picture_rgba(pict, pn, &rgba, &x.width, &x.height))
            x.rgba = rgba;
    }
    scrap_fn(&x, scrap_ctx);
    bb_free(rgba);
    bb_free(rtf);
    bb_free(utf8);
    bb_free(scrap);
}

static gaddr scrap_handle(void)
{
    gaddr h = rd32(LM_ScrapHandle);
    if (!h) {
        h = tb_NewHandle(0, true, false);
        wr32(LM_ScrapHandle, h);
        wr32(LM_ScrapSize, 0);
        wr16(LM_ScrapState, 1); /* in memory */
    }
    return h;
}

gaddr tb_InfoScrap(void)
{
    import_host();
    scrap_handle();
    return LM_ScrapSize;
}

int32_t tb_UnloadScrap(void) { return noErr; }
int32_t tb_LoadScrap(void) { return noErr; }

int32_t tb_ZeroScrap(void)
{
    gaddr h = scrap_handle();
    tb_SetHandleSize(h, 0);
    wr32(LM_ScrapSize, 0);
    wr16(LM_ScrapCount, (uint16_t)(rd16(LM_ScrapCount) + 1));
    if (!importing)
        scrap_changed = true;
    return noErr;
}

int32_t tb_PutScrap(int32_t len, int32_t rest, gaddr p)
{
    if (len < 0)
        return paramErr;
    gaddr h = scrap_handle();
    int32_t size = tb_GetHandleSize(h);
    int32_t padded = (len + 1) & ~1;
    tb_SetHandleSize(h, size + 8 + padded);
    if (rd16(LM_MemErr))
        return memFullErr;
    gaddr q = rd32(h) + (uint32_t)size;
    wr32(q, (uint32_t)rest);
    wr32(q + 4, (uint32_t)len);
    gmemcpy(q + 8, p, (uint32_t)len);
    if (padded != len)
        wr8(q + 8 + (uint32_t)len, 0);
    wr32(LM_ScrapSize, (uint32_t)(size + 8 + padded));
    if (rest == (int32_t)fourcc("TEXT") && !importing)
        export_text(p, len);
    if (!importing)
        scrap_changed = true;
    return noErr;
}

/* GetScrap's look at the scrap itself: the entry's length (put in h, its
 * offset in off), or noTypeErr. */
static int32_t scrap_lookup(gaddr h, int32_t rest, gaddr off)
{
    gaddr sh = scrap_handle();
    int32_t size = tb_GetHandleSize(sh);
    int32_t pos = 0;
    while (pos + 8 <= size) {
        gaddr q = rd32(sh) + (uint32_t)pos;
        uint32_t type = rd32(q);
        int32_t len = (int32_t)rd32(q + 4);
        if (type == (uint32_t)rest) {
            if (h) {
                tb_SetHandleSize(h, len);
                if (rd16(LM_MemErr))
                    return memFullErr;
                gmemcpy(rd32(h), rd32(sh) + (uint32_t)pos + 8, (uint32_t)len);
            }
            if (off)
                wr32(off, (uint32_t)(pos + 8));
            return len;
        }
        pos += 8 + ((len + 1) & ~1);
    }
    return noTypeErr;
}

/* For the Translation Manager: an entry of the scrap as it is. */
int32_t scrap_entry(uint32_t type, gaddr h) { return scrap_lookup(h, (int32_t)type, 0); }

int32_t xlat_scrap_lookup(uint32_t type, gaddr h); /* translation.c */

/* A type the scrap hasn't is what a translator makes of what it has, as
 * with Easy Open (the offset is then 0: it is in no entry). */
int32_t tb_GetScrap(gaddr h, int32_t rest, gaddr off)
{
    import_host();
    int32_t n = scrap_lookup(h, rest, off);
    if (n == noTypeErr && (n = xlat_scrap_lookup((uint32_t)rest, h)) >= 0 && off)
        wr32(off, 0);
    return n;
}

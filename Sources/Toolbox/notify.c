/*
 * Notification Manager.
 *
 * A request's parts go to the host: its message becomes a notification,
 * its mark or icon a Dock bounce and badge, its sound is played here.  The
 * response procedure runs at the next safe point after the request was
 * shown, as it did when System 7 had shown it; nmResp of -1 removes the
 * request.
 *
 * A save point put back: what the host shows of the timeline left behind
 * goes (notify_after_savepoint_restore).  Each notice the host is shown is
 * numbered, and the count is the machine's (saved), so the save point's
 * count tells which came after it: those are withdrawn, and a request the
 * save point has that was withdrawn after it is shown again.
 */
#include <pthread.h>
#include <string.h>

#include "forks.h"
#include "machine.h"
#include "tb_internal.h"
#include "trap.h"

enum { nmType = 8, qErr = -1 };

#define MAX_REQUESTS 16
#define MAX_OWN 16
static gaddr requests[MAX_REQUESTS];
static gaddr respond[MAX_REQUESTS]; /* shown, response not yet run */
static uint32_t posted;             /* the notices the host was shown */
BB_HOST static machine_notify_fn notify_fn;
BB_HOST static void *notify_ctx;
/* What the host shows now: each request's slot, and our own notices, with
 * the number each was posted as. */
BB_HOST static bool shown[MAX_REQUESTS];
BB_HOST static uint32_t shown_at[MAX_REQUESTS];
BB_HOST static struct {
    int id;
    uint32_t at;
} own[MAX_OWN];
BB_HOST static int nown;

void machine_set_notification_handler(machine_notify_fn fn, void *ctx)
{
    notify_fn = fn;
    notify_ctx = ctx;
}

/* A notice of our own (not a program's request): id above the requests'. */
void notify_host(int id, const char *text)
{
    posted++;
    int i = 0;
    while (i < nown && own[i].id != id)
        i++;
    if (i == MAX_OWN) { /* the oldest makes room */
        memmove(own, own + 1, sizeof own - sizeof own[0]);
        i = MAX_OWN - 1;
    } else if (i == nown) {
        nown++;
    }
    own[i].id = id;
    own[i].at = posted;
    if (notify_fn)
        notify_fn(1000 + id, text, 0, notify_ctx);
}

/* Request nm, in slot, to the host: its message and parts. */
static void show(int slot, gaddr nm)
{
    char text[768] = "";
    gaddr str = rd32(nm + NMRec_nmStr_off);
    if (str) {
        uint8_t s[256];
        uint32_t n = rd8(str);
        gget(s, str + 1, n);
        macroman_to_utf8(s, n, text, sizeof text);
    }
    int flags = 0;
    if (rd16(nm + NMRec_nmMark_off))
        flags |= MACHINE_NOTIFY_MARK;
    if (rd32(nm + NMRec_nmIcon_off))
        flags |= MACHINE_NOTIFY_ICON;
    shown[slot] = true;
    shown_at[slot] = posted;
    if (notify_fn)
        notify_fn((int)slot + 1, text, flags, notify_ctx);
    else if (text[0])
        LOGF(LOG_UNIMPL, "Notification: %s\n", text);
}

static void withdraw(int slot)
{
    shown[slot] = false;
    if (notify_fn)
        notify_fn(-(slot + 1), "", 0, notify_ctx);
}

void notify_after_savepoint_restore(void)
{
    for (int i = 0; i < MAX_REQUESTS; i++) {
        if (shown[i] && shown_at[i] > posted)
            withdraw(i); /* posted after the save point */
        if (requests[i] && !shown[i])
            show(i, requests[i]); /* withdrawn after it */
        else if (!requests[i] && shown[i])
            withdraw(i);
    }
    int kept = 0;
    for (int i = 0; i < nown; i++) {
        if (own[i].at > posted) {
            if (notify_fn)
                notify_fn(-(1000 + own[i].id), "", 0, notify_ctx);
        } else {
            own[kept++] = own[i];
        }
    }
    nown = kept;
}

int16_t tb_NMInstall(gaddr nm)
{
    if (!nm || (int16_t)rd16(nm + NMRec_qType_off) != nmType)
        return -299; /* nmTypErr */
    int slot = -1;
    for (int i = 0; i < MAX_REQUESTS; i++)
        if (!requests[i]) {
            slot = i;
            break;
        }
    if (slot < 0)
        return qErr;
    requests[slot] = nm;
    gaddr snd = rd32(nm + NMRec_nmSound_off);
    if (snd == 0xFFFFFFFFu)
        tb_SysBeep(1);
    else if (snd && rd32(snd))
        sound_play_through(0, snd);
    posted++;
    show(slot, nm);
    respond[slot] = nm;
    return noErr;
}

int16_t tb_NMRemove(gaddr nm)
{
    for (int i = 0; i < MAX_REQUESTS; i++)
        if (requests[i] == nm) {
            requests[i] = 0;
            respond[i] = 0;
            withdraw(i);
            return noErr;
        }
    return qErr;
}

/* Run response procedures for requests that have been shown. */
void notify_pump(void)
{
    for (int i = 0; i < MAX_REQUESTS; i++) {
        gaddr nm = respond[i];
        if (!nm)
            continue;
        respond[i] = 0;
        gaddr resp = rd32(nm + NMRec_nmResp_off);
        if (resp == 0xFFFFFFFFu) {
            tb_NMRemove(nm);
        } else if (resp) {
            gaddr sp0 = g_cpu->a[7];
            cpu_push32(g_cpu, nm);
            guest_call(resp);
            guest_result(sp0, 0);
        }
    }
}

void notify_reset(void)
{
    memset(requests, 0, sizeof requests);
    memset(respond, 0, sizeof respond);
    memset(shown, 0, sizeof shown); /* a new machine: the last one's are not this one's to take back */
    nown = 0;
}

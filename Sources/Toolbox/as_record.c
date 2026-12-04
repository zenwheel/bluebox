/*
 * Apple Event recording (M14): Script Editor's Record button.
 *
 * A recording client (Script Editor) calls OSAStartRecording; our
 * AppleScript component then listens for recorded events and turns each
 * into a statement, sent back to the client as Recorded Text events
 * ('ascr' 'recd', the text as their direct parameter) and compiled into
 * the client's script when it calls OSAStopRecording.
 *
 * Every program is its own Blue Box run (its own host process), so the
 * events a recordable program sends itself reach the recorder across
 * runs: a recorder leaves a marker in the runs' Apple Event folder
 * ("record.<pid>.<signature>"), and a run sending itself an event (one not
 * sent with kAEDontRecord) sends each recorder a copy as a Notify
 * Recording event ('core' 'recr') with the event's class and ID, its
 * parameters and the sender's name (aem.c calls as_record_sent).
 */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "as_internal.h"
#include "as_parse.h"
#include "tb_internal.h"

#define T(s) fourcc(s)

enum { kAEDontRecord = 0x1000, kAENoReply = 1 };

extern uint32_t g_app_creator;

/* ---------------------------------------------------------------------- */
/* The sending side: a copy to each recorder */

static bool recorder_marker(const char *name, int *pid, uint32_t *sig)
{
    unsigned s;
    return sscanf(name, "record.%d.%8x", pid, &s) == 2 && (*sig = s, true);
}

void as_record_sent(gaddr evt, int32_t send_mode)
{
    if (send_mode & kAEDontRecord)
        return;
    const char *dir = aem_socket_folder();
    DIR *d = dir ? opendir(dir) : NULL;
    if (!d)
        return;
    uint8_t *data = NULL;
    uint32_t len = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        int pid;
        uint32_t sig;
        if (!recorder_marker(e->d_name, &pid, &sig) || pid == getpid())
            continue;
        if (!data) {
            /* the copy: Notify Recording, the event's own class and ID as
             * parameters, and who sent it */
            gaddr copy = tb_NewPtr(AEDesc_SIZEOF, false, true), buf = tb_NewPtr(64, false, true);
            if (tb_AEDuplicateDesc(evt, copy) != noErr) {
                tb_DisposePtr(copy);
                tb_DisposePtr(buf);
                break;
            }
            uint32_t cls = 0, id = 0;
            tb_AEGetAttributePtr(evt, (int32_t)T("evcl"), (int32_t)T("type"), buf, buf + 4, 4, buf + 8);
            cls = rd32(buf + 4);
            tb_AEGetAttributePtr(evt, (int32_t)T("evid"), (int32_t)T("type"), buf, buf + 4, 4, buf + 8);
            id = rd32(buf + 4);
            wr32(buf, cls);
            tb_AEPutParamPtr(copy, (int32_t)T("RCls"), (int32_t)T("type"), buf, 4);
            wr32(buf, id);
            tb_AEPutParamPtr(copy, (int32_t)T("RID "), (int32_t)T("type"), buf, 4);
            uint8_t n = rd8(LM_CurApName) > 31 ? 31 : rd8(LM_CurApName);
            gmemcpy(buf, LM_CurApName + 1, n);
            tb_AEPutParamPtr(copy, (int32_t)T("RApp"), (int32_t)T("TEXT"), buf, n);
            wr32(buf, g_app_creator);
            tb_AEPutParamPtr(copy, (int32_t)T("RSig"), (int32_t)T("type"), buf, 4);
            wr32(buf, T("core"));
            tb_AEPutAttributePtr(copy, (int32_t)T("evcl"), (int32_t)T("type"), buf, 4);
            wr32(buf, T("recr"));
            tb_AEPutAttributePtr(copy, (int32_t)T("evid"), (int32_t)T("type"), buf, 4);
            data = aem_flatten(copy, &len);
            tb_AEDisposeDesc(copy);
            tb_DisposePtr(copy);
            tb_DisposePtr(buf);
            if (!data)
                break;
        }
        uint8_t *reply = NULL;
        uint32_t rlen = 0;
        machine_ae_send(pid, sig, data, len, kAENoReply, 0, &reply, &rlen);
        bb_host_free(reply);
    }
    closedir(d);
    bb_free(data);
}

/* ---------------------------------------------------------------------- */
/* The recording side */

/* What has been recorded (host memory: a recording doesn't outlive the run). */
BB_HOST static struct {
    bool on;
    char *text;
    size_t len, cap;
    char app[64];       /* the application the open tell block is to */
    uint32_t handler;   /* the Notify Recording handler's routine */
} rec;

static void add_text(const char *s, size_t n)
{
    if (rec.len + n + 1 > rec.cap) {
        rec.cap = (rec.len + n + 1) * 2;
        rec.text = bb_host_realloc(rec.text, rec.cap);
    }
    memcpy(rec.text + rec.len, s, n);
    rec.len += n;
    rec.text[rec.len] = 0;
}

/* The client hears of each statement as it is recorded. */
static void tell_client(const char *s, size_t n)
{
    gaddr target = tb_NewPtr(AEDesc_SIZEOF, false, true), evt = tb_NewPtr(AEDesc_SIZEOF, false, true),
          psn = tb_NewPtr(8, false, true), text = tb_NewPtr((int32_t)n + 1, false, false);
    wr32(psn, 0);
    wr32(psn + 4, 2); /* kCurrentProcess */
    gput(text, s, (uint32_t)n);
    if (tb_AECreateDesc((int32_t)T("psn "), psn, 8, target) == noErr) {
        if (tb_AECreateAppleEvent((int32_t)T("ascr"), (int32_t)T("recd"), target, -1, 0, evt) == noErr) {
            tb_AEPutParamPtr(evt, (int32_t)T("----"), (int32_t)T("TEXT"), text, (int32_t)n);
            tb_AESend(evt, 0, kAENoReply | kAEDontRecord, 0, -1, 0, 0);
            tb_AEDisposeDesc(evt);
        }
        tb_AEDisposeDesc(target);
    }
    tb_DisposePtr(target);
    tb_DisposePtr(evt);
    tb_DisposePtr(psn);
    tb_DisposePtr(text);
}

static void record_line(const char *s, size_t n)
{
    add_text(s, n);
    add_text("\r", 1);
    char *line = bb_host_malloc(n + 2);
    memcpy(line, s, n);
    line[n] = '\r';
    tell_client(line, n + 1);
    bb_host_free(line);
}

/* pascal OSErr (evt, reply, refcon): a recorded event as a statement. */
static void notify_recording(cpu68k *c, uint16_t tw)
{
    (void)tw;
    uint32_t ret = cpu_pop32(c);
    cpu_pop32(c); /* refcon */
    cpu_pop32(c); /* reply */
    gaddr evt = cpu_pop32(c);
    if (rec.on) {
        gaddr buf = tb_NewPtr(80, false, true), d = tb_NewPtr(AEDesc_SIZEOF, false, true);
        tb_AEGetParamPtr(evt, (int32_t)T("RCls"), (int32_t)T("type"), buf, buf + 4, 4, buf + 8);
        uint32_t cls = rd32(buf + 4);
        tb_AEGetParamPtr(evt, (int32_t)T("RID "), (int32_t)T("type"), buf, buf + 4, 4, buf + 8);
        uint32_t id = rd32(buf + 4);
        wr32(buf + 8, 0);
        tb_AEGetParamPtr(evt, (int32_t)T("RApp"), (int32_t)T("TEXT"), buf, buf + 16, 63, buf + 8);
        char app[64];
        uint32_t an = rd32(buf + 8) > 63 ? 63 : rd32(buf + 8);
        gget(app, buf + 16, an);
        app[an] = 0;
        /* its parameters as values, the direct one apart */
        as_obj *direct = NULL, *params = as_record();
        gaddr cnt = tb_NewPtr(8, false, true);
        tb_AECountItems(evt, cnt);
        int32_t n = (int32_t)rd32(cnt);
        for (int32_t i = 1; i <= n; i++) {
            if (tb_AEGetNthDesc(evt, i, (int32_t)T("****"), cnt + 4, d) != noErr)
                continue;
            uint32_t key = rd32(cnt + 4);
            as_obj *v = as_from_desc(d);
            tb_AEDisposeDesc(d);
            if (key == T("----"))
                direct = v;
            else if (key != T("RCls") && key != T("RID ") && key != T("RApp") && key != T("RSig"))
                as_record_set(params, as_const(key), v);
        }
        tb_DisposePtr(cnt);
        tb_DisposePtr(buf);
        tb_DisposePtr(d);
        if (strcmp(app, rec.app)) {
            char line[128];
            if (rec.app[0])
                record_line("end tell", 8);
            snprintf(rec.app, sizeof rec.app, "%s", app);
            int k = snprintf(line, sizeof line, "tell application \"%s\"", app);
            record_line(line, (size_t)k);
        }
        as_obj *appv = as_application_named(as_cstr(app));
        size_t len;
        char *s = as_source_of_command(cls, id, direct, params, as_terms_for_app(appv), &len);
        if (s) {
            char *line = bb_host_malloc(len + 2);
            line[0] = '\t';
            memcpy(line + 1, s, len);
            record_line(line, len + 1);
            bb_host_free(line);
            bb_host_free(s);
        }
    }
    wr16(c->a[7], 0);
    cpu_push32(c, ret);
}

/* Every other run hears that recording starts or stops (Notify Start and
 * Stop Recording), as the Apple Event Manager tells every process: a
 * recordable program sends itself its events from then on. */
static void notify_runs(uint32_t id)
{
    gaddr evt = tb_NewPtr(AEDesc_SIZEOF, false, true), target = tb_NewPtr(AEDesc_SIZEOF, false, true);
    gaddr psn = tb_NewPtr(8, false, true);
    wr32(psn, 0);
    wr32(psn + 4, 2);
    uint8_t *data = NULL;
    uint32_t len = 0;
    if (tb_AECreateDesc((int32_t)T("psn "), psn, 8, target) == noErr) {
        if (tb_AECreateAppleEvent((int32_t)T("core"), (int32_t)id, target, -1, 0, evt) == noErr) {
            data = aem_flatten(evt, &len);
            tb_AEDisposeDesc(evt);
        }
        tb_AEDisposeDesc(target);
    }
    tb_DisposePtr(evt);
    tb_DisposePtr(target);
    tb_DisposePtr(psn);
    if (!data)
        return;
    machine_ae_process runs[64];
    int n = machine_ae_processes(runs, 64);
    for (int i = 0; i < n; i++) {
        if (runs[i].pid == getpid())
            continue;
        uint8_t *reply = NULL;
        uint32_t rlen = 0;
        machine_ae_send(runs[i].pid, runs[i].signature, data, len, kAENoReply, 0, &reply, &rlen);
        bb_host_free(reply);
    }
    bb_free(data);
}

static void marker_path(char *out, size_t n)
{
    snprintf(out, n, "%s/record.%d.%08X", aem_socket_folder(), (int)getpid(), g_app_creator);
}

int32_t as_start_recording(void)
{
    if (!rec.handler)
        rec.handler = native_register(notify_recording, "NotifyRecording", 0);
    tb_AEInstallEventHandler((int32_t)T("core"), (int32_t)T("recr"), rec.handler, 0, false);
    machine_listen_for_apple_events();
    char path[1024];
    marker_path(path, sizeof path);
    FILE *f = fopen(path, "w");
    if (f)
        fclose(f);
    rec.on = true;
    rec.len = 0;
    rec.app[0] = 0;
    if (rec.text)
        rec.text[0] = 0;
    notify_runs(T("rec1"));
    return noErr;
}

/* Stop: what was recorded, as source (bb_host_malloc'd, NULL for nothing). */
char *as_stop_recording(size_t *len)
{
    char path[1024];
    marker_path(path, sizeof path);
    unlink(path);
    if (rec.handler)
        tb_AERemoveEventHandler((int32_t)T("core"), (int32_t)T("recr"), rec.handler, false);
    if (rec.on && rec.app[0])
        record_line("end tell", 8);
    if (rec.on)
        notify_runs(T("rec0"));
    rec.on = false;
    rec.app[0] = 0;
    *len = rec.len;
    if (!rec.len)
        return NULL;
    char *s = bb_host_malloc(rec.len + 1);
    memcpy(s, rec.text, rec.len + 1);
    rec.len = 0;
    return s;
}

bool as_recording(void) { return rec.on; }

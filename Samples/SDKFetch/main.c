/*
 * SDKFetch: a small HTTP downloader written against Blue Box's native SDK
 * (docs/SDK.md) in C, in the spirit of Fetch but for the web: a window
 * with a URL field, a Get button, a progress bar and a status line.  It
 * looks the host up and talks TCP with Open Transport, follows redirects
 * (within http), reads bodies with a Content-Length, chunked or up to the
 * connection's end, and saves what it got with Standard File and the File
 * Manager.  https is refused: there is no TLS here.
 *
 *   swift run SDKFetch --headless --file-answer /tmp/page.html \
 *       --keys "wait:2000000,cmd-g,wait:20000000" http://127.0.0.1:8000/ --quit
 *
 * Its own arguments: a URL to put in the field, and --quit to quit once
 * the download is saved (or has failed), for scripts.
 *
 * The program is written as a classic one would be: one event loop, the
 * connection made with synchronous blocking calls (Open Transport gives
 * the notifier kOTSyncIdleEvent while they wait), then read in
 * non-blocking mode a piece at a time on null events, so the window stays
 * live while the data comes in.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "BlueBoxSDK.h"

enum { mApple = 128, mFile = 129, mEdit = 130 };
enum { iAbout = 1 };
enum { iGet = 1, iSaveAs = 2, iQuit = 4 };
enum { iUndo = 1, iCut = 3, iCopy = 4, iPaste = 5, iClear = 6, iSelectAll = 8 };

/* The window's layout, in its own coordinates. */
static const Rect kFieldFrame = { 12, 50, 32, 390 }; /* top, left, bottom, right */
static const Rect kButton = { 12, 404, 32, 468 };
static const Rect kBar = { 46, 14, 58, 468 };
enum { kStatusLine = 78, kDetailLine = 96, kWindowWidth = 482, kWindowHeight = 108 };

enum { kMaxRedirects = 5, kHeadMax = 16384, kReadPiece = 16384 };

typedef enum { kIdle, kReceiving, kDone, kFailed } Phase;

/* One download.  The notifier only sets flags; the event loop does the work. */
typedef struct {
    Phase phase;
    char url[1024];
    char host[256];
    char path[1024];
    InetPort port;
    EndpointRef ep;
    int redirects;

    char head[kHeadMax]; /* the response's status line and headers, as they come */
    long head_len;
    Boolean in_body;
    int status;
    char content_type[128];
    long content_length; /* -1: not given */
    Boolean chunked;
    long chunk_left;      /* bytes left in this chunk */
    int chunk_state;      /* 0 size line, 1 data, 2 the CRLF after it, 3 trailers */
    char chunk_line[64];
    int chunk_line_len;

    Handle body; /* what has come so far: host memory, any size */
    long body_len;

    /* Set by the notifier */
    Boolean data_ready, released, disconnected;
    long idle_events;
} Fetch;

static WindowRef window;
static TEHandle field;
static ControlRef get_button;
static MenuRef file_menu;
static InetSvcRef inet_services;
static Fetch fetch;
static char status_text[256] = "Type a URL and press Get.";
static char detail_text[256] = "";
static Boolean quitting, quit_when_done;

static void pstr(Str255 out, const char *s) { CopyCStringToPascal(s, out); }

/* ---------------------------------------------------------------------- */
/* Drawing */

static void draw_text_line(const char *s, SInt16 baseline)
{
    Rect r = { (SInt16)(baseline - 12), 14, (SInt16)(baseline + 4), kWindowWidth - 12 };
    EraseRect(&r);
    MoveTo(14, baseline);
    DrawText(s, 0, (SInt16)strlen(s));
}

/* The progress bar: the part done in a dark blue, the rest white.  With
 * no length given, a bar of grey stripes that moves as data comes in. */
static void draw_progress(void)
{
    Rect r = kBar;
    FrameRect(&r);
    InsetRect(&r, 1, 1);
    RGBColor done = { 0x3333, 0x3333, 0x9999 }, black = { 0, 0, 0 };
    if (fetch.phase == kReceiving && fetch.content_length < 0 && fetch.body_len > 0) {
        EraseRect(&r);
        RGBForeColor(&done);
        SInt16 shift = (SInt16)((fetch.body_len / 4096) % 16);
        for (SInt16 x = (SInt16)(r.left - 16 + shift); x < r.right; x += 16) {
            Rect s = { r.top, x < r.left ? r.left : x, r.bottom, (SInt16)(x + 8) };
            if (s.right > r.right)
                s.right = r.right;
            if (s.right > s.left)
                PaintRect(&s);
        }
        RGBForeColor(&black);
        return;
    }
    long total = fetch.content_length > 0 ? fetch.content_length : 1;
    long have = fetch.phase == kDone ? total : fetch.content_length > 0 ? fetch.body_len : 0;
    SInt16 width = (SInt16)((long)(r.right - r.left) * (have > total ? total : have) / total);
    Rect left = r, right = r;
    left.right = (SInt16)(r.left + width);
    right.left = left.right;
    RGBForeColor(&done);
    if (width > 0)
        PaintRect(&left);
    RGBForeColor(&black);
    EraseRect(&right);
}

static void draw_status(void)
{
    SetPort(window);
    draw_text_line(status_text, kStatusLine);
    draw_text_line(detail_text, kDetailLine);
    draw_progress();
}

static void draw_window(void)
{
    SetPort(window);
    Rect r;
    GetPortBounds(window, &r);
    EraseRect(&r);
    MoveTo(14, 26);
    DrawText("URL:", 0, 4);
    Rect f = kFieldFrame;
    FrameRect(&f);
    Rect view;
    TEGetViewRect(field, &view);
    TEUpdate(&view, field);
    DrawControls(window);
    draw_status();
}

/* A Mac Roman line for the terminal: the ellipsis and curly quotes in ASCII. */
static void print_line(const char *label, const char *a, const char *b)
{
    printf("%s: ", label);
    for (int k = 0; k < 2; k++) {
        const char *s = k ? b : a;
        if (k && *s)
            printf(" / ");
        for (; *s; s++) {
            unsigned char c = (unsigned char)*s;
            if (c == 0xC9)
                fputs("...", stdout);
            else if (c == 0xD2 || c == 0xD3)
                putchar('"');
            else
                putchar(c);
        }
    }
    putchar('\n');
}

static void set_status(const char *status, const char *detail)
{
    snprintf(status_text, sizeof status_text, "%s", status);
    snprintf(detail_text, sizeof detail_text, "%s", detail ? detail : "");
    draw_status();
    print_line("status", status_text, detail_text);
}

/* 1234567 as "1,234,567". */
static void with_commas(long n, char *out, size_t size)
{
    char digits[32];
    snprintf(digits, sizeof digits, "%ld", n);
    size_t len = strlen(digits), o = 0;
    for (size_t i = 0; i < len && o + 2 < size; i++) {
        if (i && (len - i) % 3 == 0)
            out[o++] = ',';
        out[o++] = digits[i];
    }
    out[o] = 0;
}

static void show_progress(void)
{
    char have[32], total[32], line[128];
    with_commas(fetch.body_len, have, sizeof have);
    if (fetch.content_length >= 0) {
        with_commas(fetch.content_length, total, sizeof total);
        snprintf(line, sizeof line, "%s of %s bytes", have, total);
    } else {
        snprintf(line, sizeof line, "%s bytes%s", have, fetch.chunked ? " (chunked)" : "");
    }
    snprintf(detail_text, sizeof detail_text, "%s", line);
    draw_status();
}

/* ---------------------------------------------------------------------- */
/* URLs */

/* http://host[:port][/path]: false (and why) for anything else. */
static Boolean parse_url(const char *url, char *why, size_t whysize)
{
    if (!strncmp(url, "https://", 8)) {
        snprintf(why, whysize, "https needs TLS, which SDKFetch does not have: try http://");
        return false;
    }
    const char *p = url;
    if (!strncmp(p, "http://", 7))
        p += 7;
    else if (strstr(p, "://")) {
        snprintf(why, whysize, "Only http:// URLs can be fetched.");
        return false;
    }
    const char *slash = strchr(p, '/');
    size_t hostlen = slash ? (size_t)(slash - p) : strlen(p);
    if (!hostlen || hostlen >= sizeof fetch.host) {
        snprintf(why, whysize, "The URL has no host.");
        return false;
    }
    memcpy(fetch.host, p, hostlen);
    fetch.host[hostlen] = 0;
    fetch.port = 80;
    char *colon = strrchr(fetch.host, ':');
    if (colon) {
        fetch.port = (InetPort)atoi(colon + 1);
        *colon = 0;
    }
    snprintf(fetch.path, sizeof fetch.path, "%s", slash ? slash : "/");
    snprintf(fetch.url, sizeof fetch.url, "%s", url);
    return true;
}

/* The URL's last path component, for the file's default name. */
static void default_name(Str255 name)
{
    char buf[256] = "";
    const char *end = fetch.path + strcspn(fetch.path, "?#");
    const char *start = end;
    while (start > fetch.path && start[-1] != '/')
        start--;
    size_t n = (size_t)(end - start);
    if (n > 31) /* a classic file name */
        n = 31;
    memcpy(buf, start, n);
    buf[n] = 0;
    if (!buf[0])
        snprintf(buf, sizeof buf, "%.27s.html", fetch.host);
    for (char *c = buf; *c; c++)
        if (*c == ':')
            *c = '-';
    pstr(name, buf);
}

/* ---------------------------------------------------------------------- */
/* Open Transport */

/* The notifier: called on the machine's thread while the program is in a
 * call (WaitNextEvent, or a blocking call's wait).  It only takes note. */
static void notifier(void *context, OTEventCode code, OTResult result, void *cookie)
{
    Fetch *f = context;
    (void)result;
    (void)cookie;
    switch (code) {
    case T_DATA: f->data_ready = true; break;
    case T_ORDREL: f->released = true; break;
    case T_DISCONNECT: f->disconnected = true; break;
    case kOTSyncIdleEvent: f->idle_events++; break; /* a blocking call waiting */
    default: break;
    }
}

static void close_endpoint(void)
{
    if (fetch.ep) {
        OTCloseProvider(fetch.ep);
        fetch.ep = NULL;
    }
}

static void fail(const char *why, const char *detail)
{
    close_endpoint();
    fetch.phase = kFailed;
    set_status(why, detail);
    HiliteControl(get_button, 0);
    if (quit_when_done)
        quitting = true;
}

static void fail_ot(const char *what, OSStatus err)
{
    char d[96];
    snprintf(d, sizeof d, "Open Transport error %d", (int)err);
    fail(what, d);
}

/* Look the host up, connect, and send the request; the response is read
 * on null events from then on. */
static void start_request(void)
{
    char line[300];
    snprintf(line, sizeof line, "Looking up %s\xC9", fetch.host); /* … in Mac Roman */
    set_status(line, fetch.url);

    OSStatus err = noErr;
    if (!inet_services)
        inet_services = OTOpenInternetServices(kDefaultInternetServicesPath, 0, &err);
    if (!inet_services) {
        fail_ot("Open Transport's TCP/IP is not available.", err);
        return;
    }
    InetHostInfo info;
    err = OTInetStringToAddress(inet_services, fetch.host, &info);
    if (err != kOTNoError || !info.addrs[0]) {
        snprintf(line, sizeof line, "The host \xD2%s\xD3 was not found.", fetch.host);
        fail_ot(line, err);
        return;
    }
    char dotted[32];
    OTInetHostToString(info.addrs[0], dotted);
    snprintf(line, sizeof line, "Connecting to %s (%s), port %u\xC9", fetch.host, dotted, fetch.port);
    set_status(line, fetch.url);

    fetch.ep = OTOpenEndpoint(OTCreateConfiguration(kTCPName), 0, NULL, &err);
    if (!fetch.ep) {
        fail_ot("No TCP endpoint could be opened.", err);
        return;
    }
    OTInstallNotifier(fetch.ep, notifier, &fetch);
    OTSetSynchronous(fetch.ep);
    OTSetBlocking(fetch.ep);
    if ((err = OTBind(fetch.ep, NULL, NULL)) != kOTNoError) {
        fail_ot("The endpoint could not be bound.", err);
        return;
    }
    InetAddress addr;
    OTInitInetAddress(&addr, fetch.port, info.addrs[0]);
    TCall call;
    memset(&call, 0, sizeof call);
    call.addr.buf = (UInt8 *)&addr;
    call.addr.len = sizeof addr;
    if ((err = OTConnect(fetch.ep, &call, NULL)) != kOTNoError) {
        snprintf(line, sizeof line, "%s did not answer on port %u.", fetch.host, fetch.port);
        fail_ot(line, err);
        return;
    }

    char request[1536];
    char hostport[300];
    if (fetch.port == 80)
        snprintf(hostport, sizeof hostport, "%s", fetch.host);
    else
        snprintf(hostport, sizeof hostport, "%s:%u", fetch.host, fetch.port);
    int n = snprintf(request, sizeof request,
                     "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: SDKFetch/1.0 (Blue Box native SDK)\r\n"
                     "Accept: */*\r\nConnection: close\r\n\r\n",
                     fetch.path, hostport);
    OTResult sent = OTSnd(fetch.ep, request, (OTByteCount)n, 0);
    if (sent != n) {
        fail_ot("The request could not be sent.", sent < 0 ? (OSStatus)sent : kOTFlowErr);
        return;
    }
    snprintf(line, sizeof line, "Waiting for %s\xC9", fetch.host);
    set_status(line, fetch.path);
    OTSetNonBlocking(fetch.ep); /* from here on, read what there is on each null event */
    fetch.phase = kReceiving;
}

static void begin_fetch(const char *url)
{
    char why[160];
    close_endpoint();
    if (fetch.body)
        DisposeHandle(fetch.body);
    memset(&fetch, 0, sizeof fetch);
    fetch.content_length = -1;
    fetch.body = NewHandle(0);
    if (!parse_url(url, why, sizeof why)) {
        fail(why, url);
        return;
    }
    DisableItem(file_menu, iSaveAs);
    HiliteControl(get_button, 255);
    start_request();
}

/* ---------------------------------------------------------------------- */
/* HTTP */

static void append_body(const char *data, long n)
{
    if (n <= 0)
        return;
    SetHandleSize(fetch.body, fetch.body_len + n);
    if (MemError() != noErr) {
        fail("Out of memory for the download.", NULL);
        return;
    }
    memcpy(*fetch.body + fetch.body_len, data, (size_t)n);
    fetch.body_len += n;
}

/* A chunked body, a piece at a time: hex size lines, data, CRLF, and a
 * last chunk of size 0 (then trailers up to an empty line). */
static Boolean dechunk(const char *p, long n)
{
    for (long i = 0; i < n && fetch.phase == kReceiving;) {
        switch (fetch.chunk_state) {
        case 0: /* the size line */
        case 3: /* a trailer line */
            if (p[i] == '\n') {
                fetch.chunk_line[fetch.chunk_line_len] = 0;
                Boolean empty = fetch.chunk_line_len == 0;
                fetch.chunk_line_len = 0;
                if (fetch.chunk_state == 3) {
                    if (empty)
                        return true; /* the end */
                } else {
                    fetch.chunk_left = strtol(fetch.chunk_line, NULL, 16);
                    fetch.chunk_state = fetch.chunk_left > 0 ? 1 : 3;
                }
            } else if (p[i] != '\r' && fetch.chunk_line_len < (int)sizeof fetch.chunk_line - 1) {
                fetch.chunk_line[fetch.chunk_line_len++] = p[i];
            }
            i++;
            break;
        case 1: { /* data */
            long k = n - i < fetch.chunk_left ? n - i : fetch.chunk_left;
            append_body(p + i, k);
            i += k;
            fetch.chunk_left -= k;
            if (!fetch.chunk_left)
                fetch.chunk_state = 2;
            break;
        }
        case 2: /* the CRLF after the data */
            if (p[i] == '\n')
                fetch.chunk_state = 0;
            i++;
            break;
        }
    }
    return false;
}

/* A header's value (case-insensitive name), or NULL. */
static const char *header(const char *name, char *out, size_t size)
{
    size_t len = strlen(name);
    for (const char *line = strstr(fetch.head, "\r\n"); line && line[2]; line = strstr(line + 2, "\r\n")) {
        const char *h = line + 2;
        if (!strncasecmp(h, name, len) && h[len] == ':') {
            h += len + 1;
            while (*h == ' ' || *h == '\t')
                h++;
            size_t n = strcspn(h, "\r\n");
            if (n >= size)
                n = size - 1;
            memcpy(out, h, n);
            out[n] = 0;
            return out;
        }
    }
    return NULL;
}

static void save_body(Boolean ask_always);

static void finished(void)
{
    close_endpoint();
    fetch.phase = kDone;
    HiliteControl(get_button, 0);
    EnableItem(file_menu, iSaveAs);
    char n[32], line[96];
    with_commas(fetch.body_len, n, sizeof n);
    snprintf(line, sizeof line, "%s bytes, HTTP %d%s%s", n, fetch.status, fetch.content_type[0] ? ", " : "",
             fetch.content_type);
    set_status("Done.", line);
    save_body(false);
}

/* The status line and headers are in: a redirect starts again, an error
 * stops, anything else says how the body comes. */
static void headers_done(void)
{
    sscanf(fetch.head, "HTTP/%*d.%*d %d", &fetch.status);
    char value[1024];
    if (fetch.status >= 300 && fetch.status < 400 && fetch.status != 304 && header("Location", value, sizeof value)) {
        close_endpoint();
        if (++fetch.redirects > kMaxRedirects) {
            fail("Too many redirects.", value);
            return;
        }
        char next[1024];
        if (value[0] == '/')
            snprintf(next, sizeof next, "http://%s:%u%s", fetch.host, fetch.port, value);
        else
            snprintf(next, sizeof next, "%s", value);
        printf("redirect %d: %s\n", fetch.status, next);
        char why[160];
        int redirects = fetch.redirects;
        Handle body = fetch.body;
        memset(&fetch, 0, sizeof fetch);
        fetch.body = body;
        SetHandleSize(fetch.body, 0);
        fetch.redirects = redirects;
        fetch.content_length = -1;
        if (!parse_url(next, why, sizeof why)) {
            fail(why, next);
            return;
        }
        start_request();
        return;
    }
    if (fetch.status < 200 || fetch.status >= 300) {
        char line[96];
        int n = (int)strcspn(fetch.head, "\r\n");
        snprintf(line, sizeof line, "The server said %.*s", n > 80 ? 80 : n, fetch.head);
        fail(line, fetch.url);
        return;
    }
    if (header("Content-Length", value, sizeof value))
        fetch.content_length = atol(value);
    if (header("Transfer-Encoding", value, sizeof value) && strstr(value, "chunked"))
        fetch.chunked = true;
    if (header("Content-Type", value, sizeof value))
        snprintf(fetch.content_type, sizeof fetch.content_type, "%s", value);
    fetch.in_body = true;
    set_status("Receiving\xC9", fetch.url);
}

/* Bytes from the connection: the headers first, then the body. */
static void take(const char *p, long n)
{
    while (n > 0 && !fetch.in_body && fetch.phase == kReceiving) {
        if (fetch.head_len >= kHeadMax - 1) {
            fail("The response's headers are too long.", fetch.url);
            return;
        }
        fetch.head[fetch.head_len++] = *p++;
        n--;
        fetch.head[fetch.head_len] = 0;
        if (fetch.head_len >= 4 && !strcmp(fetch.head + fetch.head_len - 4, "\r\n\r\n"))
            headers_done();
    }
    if (n <= 0 || fetch.phase != kReceiving)
        return;
    if (fetch.chunked) {
        if (dechunk(p, n))
            finished();
        return;
    }
    if (fetch.content_length >= 0 && fetch.body_len + n > fetch.content_length)
        n = fetch.content_length - fetch.body_len;
    append_body(p, n);
    if (fetch.content_length >= 0 && fetch.body_len >= fetch.content_length)
        finished();
}

/* On a null event: read what has come (a few pieces at most, so the
 * window stays live), and see whether the other end is done. */
static void pump(void)
{
    static char buf[kReadPiece];
    for (int pieces = 0; pieces < 16 && fetch.phase == kReceiving; pieces++) {
        OTFlags flags = 0;
        OTResult n = OTRcv(fetch.ep, buf, sizeof buf, &flags);
        if (n > 0) {
            take(buf, n);
            continue;
        }
        if (n == kOTNoDataErr)
            break;
        if (n == kOTLookErr) {
            OTResult what = OTLook(fetch.ep);
            if (what == T_ORDREL) {
                OTRcvOrderlyDisconnect(fetch.ep);
                fetch.released = true;
            } else if (what == T_DISCONNECT) {
                OTRcvDisconnect(fetch.ep, NULL);
                fetch.disconnected = true;
            } else {
                continue;
            }
        } else {
            fail_ot("The connection failed.", (OSStatus)n);
            return;
        }
        break;
    }
    if (fetch.phase != kReceiving)
        return;
    if (fetch.released || fetch.disconnected) {
        /* The end of the connection is the end of a body with no length. */
        if (fetch.in_body && fetch.content_length < 0 && !fetch.chunked)
            finished();
        else
            fail("The connection closed early.", fetch.url);
        return;
    }
    if (fetch.in_body)
        show_progress();
}

/* ---------------------------------------------------------------------- */
/* Saving */

static void save_body(Boolean ask_always)
{
    (void)ask_always;
    if (!fetch.body || fetch.phase != kDone)
        return;
    Str255 prompt, name;
    pstr(prompt, "Save the downloaded file as:");
    default_name(name);
    StandardFileReply reply;
    memset(&reply, 0, sizeof reply);
    StandardPutFile(prompt, name, &reply);
    if (!reply.sfGood) {
        set_status("Not saved.", "Save As\xC9 in the File menu saves it.");
        if (quit_when_done)
            quitting = true;
        return;
    }
    /* Text as SimpleText's, anything else as plain binary. */
    Boolean text = !strncmp(fetch.content_type, "text/", 5);
    OSType type = text ? 'TEXT' : 'BINA', creator = text ? 'ttxt' : '\?\?\?\?'; /* (a trigraph spelt out) */
    OSErr err = FSpCreate(&reply.sfFile, creator, type, smSystemScript);
    if (err == dupFNErr) { /* replacing: the file stays, its data is rewritten */
        FInfo info;
        if (FSpGetFInfo(&reply.sfFile, &info) == noErr) {
            info.fdType = type;
            info.fdCreator = creator;
            FSpSetFInfo(&reply.sfFile, &info);
        }
        err = noErr;
    }
    SInt16 ref = 0;
    if (err == noErr)
        err = FSpOpenDF(&reply.sfFile, fsRdWrPerm, &ref);
    if (err == noErr) {
        long count = fetch.body_len;
        HLock(fetch.body);
        err = FSWrite(ref, &count, *fetch.body);
        HUnlock(fetch.body);
        if (err == noErr)
            err = SetEOF(ref, count);
        OSErr closed = FSClose(ref);
        if (err == noErr)
            err = closed;
    }
    char file[64], line[128];
    CopyPascalStringToC(reply.sfFile.name, file);
    if (err != noErr) {
        snprintf(line, sizeof line, "File Manager error %d", err);
        set_status("The file could not be saved.", line);
    } else {
        char n[32];
        with_commas(fetch.body_len, n, sizeof n);
        snprintf(line, sizeof line, "Saved \xD2%s\xD3 (%s bytes).", file, n);
        set_status(line, fetch.url);
        printf("saved: %s, %ld bytes, HTTP %d, %d redirects\n", file, fetch.body_len, fetch.status, fetch.redirects);
    }
    if (quit_when_done)
        quitting = true;
}

/* ---------------------------------------------------------------------- */
/* Menus, the About box, events */

static MenuRef add_menu(SInt16 id, const char *title, const char *items)
{
    Str255 t, i;
    pstr(t, title);
    MenuRef m = NewMenu(id, t);
    pstr(i, items);
    AppendMenu(m, i);
    InsertMenu(m, 0);
    return m;
}

/* A DITL: an OK button and a paragraph of text. */
static TBHandle about_items(const char *text)
{
    unsigned char ditl[512];
    size_t n = 0;
    ditl[n++] = 0, ditl[n++] = 1; /* two items */
    memset(ditl + n, 0, 4), n += 4;
    const SInt16 ok_r[4] = { 104, 250, 124, 320 };
    for (int i = 0; i < 4; i++)
        ditl[n++] = (unsigned char)(ok_r[i] >> 8), ditl[n++] = (unsigned char)ok_r[i];
    ditl[n++] = ctrlItem + btnCtrl;
    ditl[n++] = 2, ditl[n++] = 'O', ditl[n++] = 'K';
    memset(ditl + n, 0, 4), n += 4;
    const SInt16 tx_r[4] = { 14, 14, 96, 320 };
    for (int i = 0; i < 4; i++)
        ditl[n++] = (unsigned char)(tx_r[i] >> 8), ditl[n++] = (unsigned char)tx_r[i];
    ditl[n++] = statText + itemDisable;
    size_t len = strlen(text);
    ditl[n++] = (unsigned char)len;
    memcpy(ditl + n, text, len), n += len;
    if (n & 1)
        ditl[n++] = 0;
    return TBNewHandle(ditl, (Size)n);
}

static void about(void)
{
    Rect r;
    Str255 title;
    SetRect(&r, 140, 100, 474, 236);
    pstr(title, "");
    DialogRef d = NewDialog(NULL, &r, title, true, dBoxProc, (WindowRef)-1, false, 0,
                            about_items("SDKFetch 1.0: an HTTP downloader for the classic Toolbox, "
                                        "written in C with Blue Box's native SDK. It uses Open "
                                        "Transport for DNS and TCP, and Standard File to save."));
    SetDialogDefaultItem(d, ok);
    SInt16 item = 0;
    do
        ModalDialog(NULL, &item);
    while (item != ok && !BBQuitRequested());
    DisposeDialog(d);
}

/* The field's text, as a C string. */
static void field_text(char *out, size_t size)
{
    Size n = TBHandleCopy(TEGetText(field), out, (Size)size - 1);
    out[n] = 0;
}

static void get_clicked(void)
{
    char url[1024];
    field_text(url, sizeof url);
    if (fetch.phase == kReceiving)
        return;
    begin_fetch(url);
}

static void do_menu(SInt32 choice)
{
    SInt16 menu = HiWord(choice), item = LoWord(choice);
    switch (menu) {
    case mApple:
        if (item == iAbout)
            about();
        break;
    case mFile:
        if (item == iGet)
            get_clicked();
        else if (item == iSaveAs)
            save_body(true);
        else if (item == iQuit)
            quitting = true;
        break;
    case mEdit:
        switch (item) {
        case iCut:
            TECut(field);
            ZeroScrap();
            TEToScrap();
            break;
        case iCopy:
            TECopy(field);
            ZeroScrap();
            TEToScrap();
            break;
        case iPaste:
            TEFromScrap();
            TEPaste(field);
            break;
        case iClear: TEDelete(field); break;
        case iSelectAll: TESetSelect(0, 32767, field); break;
        }
        break;
    }
    HiliteMenu(0);
}

static void mouse_down(EventRecord *ev)
{
    WindowRef w;
    SInt16 part = FindWindow(ev->where, &w);
    switch (part) {
    case inMenuBar: do_menu(MenuSelect(ev->where)); break;
    case inDrag: {
        Rect bounds;
        GetQDGlobalsScreenBounds(&bounds);
        DragWindow(w, ev->where, &bounds);
        break;
    }
    case inGoAway:
        if (TrackGoAway(w, ev->where))
            quitting = true;
        break;
    case inContent: {
        if (w != FrontWindow()) {
            SelectWindow(w);
            break;
        }
        SetPort(w);
        Point p = ev->where;
        GlobalToLocal(&p);
        ControlRef c;
        if (FindControl(p, w, &c) && c == get_button) {
            if (TrackControl(c, p, NULL))
                get_clicked();
        } else if (PtInRect(p, &kFieldFrame)) {
            TEClick(p, (ev->modifiers & shiftKey) != 0, field);
        }
        break;
    }
    }
}

static void key_down(EventRecord *ev)
{
    char c = (char)(ev->message & charCodeMask);
    if (ev->modifiers & cmdKey) {
        if (ev->what == keyDown)
            do_menu(MenuKey(c));
        return;
    }
    if (c == '\r' || c == 3) { /* Return or Enter: Get, as the default button */
        get_clicked();
        return;
    }
    if (c == '\t')
        return;
    TEKey(c, field);
}

static int app_main(int argc, char **argv)
{
    const char *start_url = "http://";
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--quit"))
            quit_when_done = true;
        else
            start_url = argv[i];
    }

    add_menu(mApple, "\x14", "About SDKFetch\xC9");
    file_menu = add_menu(mFile, "File", "Get/G;Save As\xC9/S;-;Quit/Q");
    DisableItem(file_menu, iSaveAs);
    MenuRef edit = add_menu(mEdit, "Edit", "Undo/Z;-;Cut/X;Copy/C;Paste/V;Clear;-;Select All/A");
    DisableItem(edit, iUndo);
    DrawMenuBar();

    if (InitOpenTransport() != noErr)
        printf("Open Transport did not start\n");

    Rect wr;
    Str255 title;
    SetRect(&wr, 40, 60, 40 + kWindowWidth, 60 + kWindowHeight);
    pstr(title, "SDKFetch");
    window = NewCWindow(NULL, &wr, title, true, noGrowDocProc, (WindowRef)-1, true, 0);
    SetPort(window);
    TextFont(kFontIDGeneva);
    TextSize(10);

    Rect view = kFieldFrame;
    InsetRect(&view, 3, 3);
    view.top += 1;
    field = TENew(&view, &view);
    TESetText(start_url, (SInt32)strlen(start_url), field);
    TESetSelect(32767, 32767, field);
    TEActivate(field);

    Str255 get;
    pstr(get, "Get");
    get_button = NewControl(window, &kButton, get, true, 0, 0, 1, pushButProc, 0);

    while (!quitting && !BBQuitRequested()) {
        EventRecord ev;
        /* While data comes in, look for it again at once. */
        Boolean busy = fetch.phase == kReceiving;
        if (!WaitNextEvent(everyEvent, &ev, busy ? 0 : 20, NULL)) {
            if (busy)
                pump();
            TEIdle(field);
            continue;
        }
        switch (ev.what) {
        case mouseDown: mouse_down(&ev); break;
        case keyDown:
        case autoKey: key_down(&ev); break;
        case updateEvt: {
            WindowRef w = BBEventWindow(&ev);
            SetPort(w);
            BeginUpdate(w);
            draw_window();
            EndUpdate(w);
            break;
        }
        case activateEvt:
            if (ev.modifiers & activeFlag)
                TEActivate(field);
            else
                TEDeactivate(field);
            break;
        }
    }
    print_line("finished", status_text, detail_text);
    close_endpoint();
    if (inet_services)
        OTCloseProvider(inet_services);
    CloseOpenTransport();
    if (fetch.body)
        DisposeHandle(fetch.body);
    TEDispose(field);
    DisposeWindow(window);
    return fetch.phase == kDone ? 0 : 1;
}

int main(int argc, char **argv) { return BBRun(argc, argv, app_main); }

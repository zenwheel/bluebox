/*
 * The native SDK's tests (sdk_tests.h): native code using the SDK as a
 * program would, checking what comes back.
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "BlueBoxSDK.h"
#include "machine.h"
#include "sdk_tests.h"

static char why[512];

#define CHECK(cond)                                                                                          \
    do {                                                                                                     \
        if (!(cond)) {                                                                                       \
            snprintf(why, sizeof why, "%s:%d: %s", __FILE__, __LINE__, #cond);                               \
            BBDetachFromMachine();                                                                           \
            return why;                                                                                      \
        }                                                                                                    \
    } while (0)

static void pstr(Str255 out, const char *s) { CopyCStringToPascal(s, out); }

static WindowRef new_window(const char *title)
{
    Rect r = { 40, 30, 240, 330 };
    Str255 t;
    pstr(t, title);
    return NewWindow(NULL, &r, t, true, documentProc, (WindowRef)-1, true, 7);
}

const char *sdk_test_records(void)
{
    BBAttachToMachine();
    WindowRef w = new_window("Native");
    CHECK(w != NULL);
    CHECK((uintptr_t)w < 0x100000000ull); /* a guest address in a pointer's clothing */
    Str255 title;
    GetWTitle(w, title);
    CHECK(title[0] == 6 && !memcmp(title + 1, "Native", 6));
    Rect b;
    CHECK(GetPortBounds(w, &b) == &b);
    CHECK(b.top == 0 && b.left == 0 && b.bottom == 200 && b.right == 300);
    CHECK(FrontWindow() == w);
    CHECK(GetWindowKind(w) == 8); /* userKind */
    CHECK(IsWindowVisible(w));

    /* QuickDraw's rectangle arithmetic, through the guest and back. */
    Rect a, c, d;
    SetRect(&a, 10, 20, 110, 220); /* left, top, right, bottom */
    CHECK(a.top == 20 && a.left == 10 && a.bottom == 220 && a.right == 110);
    SetRect(&c, 60, 70, 160, 170);
    CHECK(SectRect(&a, &c, &d));
    CHECK(d.top == 70 && d.left == 60 && d.bottom == 170 && d.right == 110);
    OffsetRect(&d, 5, -5);
    CHECK(d.top == 65 && d.left == 65);
    CHECK(PtInRect((Point){ .v = 100, .h = 100 }, &a));
    CHECK(!PtInRect((Point){ .v = 10, .h = 10 }, &a));
    Point p = { .v = 0, .h = 0 };
    SetPort(w);
    LocalToGlobal(&p);
    CHECK(p.v == 40 && p.h == 30);

    /* A region's bounds, through an accessor of its record. */
    RgnHandle rgn = NewRgn();
    RectRgn(rgn, &a);
    Rect rb;
    GetRegionBounds(rgn, &rb);
    CHECK(rb.top == 20 && rb.right == 110);
    DisposeRgn(rgn);

    /* FindWindow's window comes back through a reference out-parameter. */
    WindowRef found = NULL;
    CHECK(FindWindow((Point){ .v = 140, .h = 180 }, &found) == inContent);
    CHECK(found == w);

    /* A pointer-wide refCon: the record keeps the low half. */
    SRefCon big = (SRefCon)(uintptr_t)0x7654321012345678ull;
    SetWRefCon(w, big);
    CHECK(GetWRefCon(w) == big);

    /* Drawing lands on the screen. */
    RGBColor red = { 0xFFFF, 0, 0 };
    RGBForeColor(&red);
    Rect box = { 10, 10, 30, 30 };
    PaintRect(&box);
    uint8_t px[4];
    machine_screen_rgba(30 + 20, 40 + 20, 1, 1, px);
    CHECK(px[0] > 200 && px[1] < 60 && px[2] < 60);
    RGBColor back; /* an old-style port's: the nearest of its eight colours */
    GetForeColor(&back);
    CHECK(back.red > 0xC000 && back.green < 0x4000 && back.blue < 0x4000);
    DisposeWindow(w);
    BBDetachFromMachine();
    return NULL;
}

const char *sdk_test_textedit(void)
{
    BBAttachToMachine();
    WindowRef w = new_window("");
    SetPort(w);
    Rect view = { 4, 4, 196, 296 };
    TEHandle te = TENew(&view, &view);
    const char *text = "Hello, native world";
    TESetText(text, (SInt32)strlen(text), te);
    CHECK(TEGetLength(te) == (SInt16)strlen(text));
    TESetSelect(7, 13, te);
    CHECK(TEGetSelStart(te) == 7 && TEGetSelEnd(te) == 13);
    TEDelete(te);
    TEInsert("SDK", 3, te);
    TEKey('!', te);
    char buf[64];
    Size n = TBHandleCopy(TEGetText(te), buf, sizeof buf - 1);
    buf[n] = 0;
    CHECK(!strcmp(buf, "Hello, SDK! world"));
    Handle copy = TBHandleToHandle(TEGetText(te));
    CHECK(copy && GetHandleSize(copy) == n && !memcmp(*copy, buf, (size_t)n));
    DisposeHandle(copy);
    Rect vr;
    TEGetViewRect(te, &vr);
    CHECK(vr.bottom == 196);
    TEDispose(te);
    DisposeWindow(w);
    BBDetachFromMachine();
    return NULL;
}

static int filter_calls;
static DialogRef filter_dialog;
static int filter_key;

static Boolean test_filter(DialogRef d, EventRecord *ev, SInt16 *item)
{
    filter_calls++;
    filter_dialog = d;
    if (ev && item && ev->what == keyDown) {
        filter_key = (int)(ev->message & charCodeMask);
        *item = 42;
        return true;
    }
    return false;
}

static Boolean never(DialogRef d, EventRecord *ev, SInt16 *item) { return false; }

const char *sdk_test_modal_filter(void)
{
    BBAttachToMachine();
    /* A DITL: one button. */
    static const unsigned char ditl[] = { 0, 0, 0, 0, 0, 0, 0, 60, 0, 150, 0, 80, 0, 220, 4, 2, 'O', 'K' };
    Rect r = { 80, 80, 180, 320 };
    Str255 none;
    pstr(none, "");
    DialogRef d = NewDialog(NULL, &r, none, true, dBoxProc, (WindowRef)-1, false, 0, TBNewHandle(ditl, sizeof ditl));
    CHECK(d != NULL);
    filter_calls = 0, filter_key = 0, filter_dialog = NULL;
    machine_post_key('q', 12, 0, 1, 0);
    ModalFilterUPP filter = NewModalFilterUPP(test_filter);
    CHECK(filter != NULL);
    CHECK((uintptr_t)filter < 0x100000000ull); /* a 68k stub's address */
    SInt16 item = 0;
    ModalDialog(filter, &item);
    CHECK(item == 42);
    CHECK(filter_calls >= 1);
    CHECK(filter_dialog == d);
    CHECK(filter_key == 'q');
    DisposeModalFilterUPP(filter);
    /* A slot given back is taken again by the next of its kind. */
    ModalFilterUPP again = NewModalFilterUPP(never);
    CHECK(again == filter);
    DisposeModalFilterUPP(again);
    DisposeDialog(d);
    BBDetachFromMachine();
    return NULL;
}

static int actions, bad_actions;
static ControlRef action_bar;

static void test_action(ControlRef c, SInt16 part)
{
    actions++;
    if (c != action_bar || part != inDownButton)
        bad_actions++;
    SetControlValue(c, (SInt16)(GetControlValue(c) + 1));
}

const char *sdk_test_control_action(void)
{
    BBAttachToMachine();
    WindowRef w = new_window("");
    SetPort(w);
    Rect sr = { -1, 285, 201, 301 };
    Str255 none;
    pstr(none, "");
    action_bar = NewControl(w, &sr, none, true, 0, 0, 50, scrollBarProc, 0);
    CHECK(action_bar != NULL);
    actions = bad_actions = 0;
    ControlActionUPP action = NewControlActionUPP(test_action);
    /* The down arrow (local 293/195), held, let go a little later. */
    int gx = 30 + 293, gy = 40 + 195;
    machine_post_mouse(gx, gy, 1);
    machine_script_add(machine_instruction_count() + 200000, 1, gx, gy, 0);
    SInt16 part = TrackControl(action_bar, (Point){ .v = 195, .h = 293 }, action);
    CHECK(part == inDownButton);
    CHECK(actions > 0);
    CHECK(bad_actions == 0);
    CHECK(GetControlValue(action_bar) == (actions < 50 ? actions : 50));
    DisposeControlActionUPP(action);
    DisposeWindow(w);
    BBDetachFromMachine();
    return NULL;
}

const char *sdk_test_resources(void)
{
    BBAttachToMachine();
    Handle h = GetResource('DATA', 128);
    CHECK(h != NULL);
    CHECK(GetHandleSize(h) == 5 && (*h)[4] == 5);
    ReleaseResource(h);
    CHECK(GetResource('DATA', 999) == NULL);
    CHECK(ResError() == noErr); /* as System 7.1 left it for a missing resource */
    WindowRef w = GetNewWindow(128, NULL, (WindowRef)-1);
    CHECK(w != NULL);
    Str255 title;
    GetWTitle(w, title);
    CHECK(title[0] == 5 && !memcmp(title + 1, "Hello", 5));
    DisposeWindow(w);
    BBDetachFromMachine();
    return NULL;
}

const char *sdk_test_speech(const char *log)
{
    BBAttachToMachine();
    Str255 s;
    pstr(s, "Spoken natively");
    CHECK(SpeakString(s) == noErr);
    for (int i = 0; i < 1000 && SpeechBusy(); i++)
        SystemTask();
    FILE *f = fopen(log, "r");
    CHECK(f != NULL);
    char buf[1024];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    CHECK(strstr(buf, "Spoken natively") != NULL);
    BBDetachFromMachine();
    return NULL;
}

#undef CHECK
#define CHECK(cond)                                                                                          \
    do {                                                                                                     \
        if (!(cond)) {                                                                                       \
            snprintf(why, sizeof why, "%s:%d: %s", __FILE__, __LINE__, #cond);                               \
            return why;                                                                                      \
        }                                                                                                    \
    } while (0)

const char *sdk_test_memory(void)
{
    /* More than 4 GB in one block, written at both ends. */
    const Size size = (Size)5 << 30;
    Ptr p = NewPtr(size);
    if (!p) {
        snprintf(why, sizeof why, "NewPtr(5 GB) failed (%d): the host could not reserve it", MemError());
        return why;
    }
    CHECK(MemError() == noErr);
    CHECK(GetPtrSize(p) == size);
    p[0] = 1;
    p[size - 1] = 2;
    CHECK(p[0] == 1 && p[size - 1] == 2);
    DisposePtr(p);

    Handle h = NewHandleClear(16);
    CHECK(h && GetHandleSize(h) == 16 && (*h)[3] == 0);
    (*h)[3] = 9;
    HLock(h);
    CHECK(HGetState(h) & 0x80);
    SetHandleSize(h, 1 << 20);
    CHECK(MemError() == memLockedErr); /* a locked block does not move */
    CHECK(GetHandleSize(h) == 16);
    SetHandleSize(h, 8); /* shrinking leaves it where it is */
    CHECK(MemError() == noErr && GetHandleSize(h) == 8);
    HUnlock(h);
    SetHandleSize(h, (Size)1 << 20);
    CHECK(MemError() == noErr && GetHandleSize(h) == 1 << 20 && (*h)[3] == 9);
    Handle copy = h;
    CHECK(HandToHand(&copy) == noErr);
    CHECK(copy != h && GetHandleSize(copy) == 1 << 20 && (*copy)[3] == 9);
    CHECK(PtrAndHand("abc", copy, 3) == noErr);
    CHECK(GetHandleSize(copy) == (1 << 20) + 3 && (*copy)[1 << 20] == 'a');
    DisposeHandle(copy);
    DisposeHandle(h);
    CHECK(MemError() == noErr);
    Handle e = NewEmptyHandle();
    CHECK(e && *e == NULL && GetHandleSize(e) == 0);
    ReallocateHandle(e, 10);
    CHECK(*e != NULL && GetHandleSize(e) == 10);
    DisposeHandle(e);
    return NULL;
}

static char typed[64];
static int extra_seen;

static int run_main(int argc, char **argv)
{
    extra_seen = argc == 2 && !strcmp(argv[1], "extra");
    Rect r = { 40, 10, 300, 500 };
    Str255 t;
    pstr(t, "Test");
    WindowRef w = NewWindow(NULL, &r, t, true, documentProc, (WindowRef)-1, false, 0);
    SetPort(w);
    Rect view = { 4, 4, 250, 480 };
    TEHandle te = TENew(&view, &view);
    EventRecord ev;
    while (!BBQuitRequested())
        if (WaitNextEvent(everyEvent, &ev, 10, NULL) && ev.what == keyDown)
            TEKey((SInt16)(ev.message & charCodeMask), te);
    Size n = TBHandleCopy(TEGetText(te), typed, sizeof typed - 1);
    typed[n] = 0;
    return 7;
}

const char *sdk_test_bbrun(const char *png)
{
    char keys[1200];
    snprintf(keys, sizeof keys, "wait:500000,text:Hi there,wait:200000,snap:%s", png);
    char *argv[] = { "NativeTest", "--headless", "--instructions", "8000000", "--keys", keys, "extra", NULL };
    typed[0] = 0;
    extra_seen = 0;
    int result = BBRun(7, argv, run_main);
    CHECK(result == 7);
    CHECK(extra_seen); /* the runtime's options are its own, the rest the program's */
    CHECK(!strcmp(typed, "Hi there"));
    CHECK(BBQuitRequested());
    return NULL;
}

/* BBRun without --headless, on a windowed host of the test's own in place
 * of the shell's: it is handed the stub application and the run's options
 * as `bluebox run` takes them, boots the machine and launches the stub as
 * the shell does, attaches itself as a host and calls the body on a thread
 * of its own (the emulator thread); main runs on a thread of the SDK's,
 * reads the keys the host posts in the host's waits, and ends the run. */
static char host_opts[512], host_app[1200];
static bool host_app_there, host_launched;
static pthread_t body_thread, main_thread;
static char win_typed[16];
static int win_extra;

static int windowed_main(int argc, char **argv)
{
    main_thread = pthread_self();
    win_extra = argc == 2 && !strcmp(argv[1], "extra");
    Rect r = { 40, 10, 200, 300 };
    Str255 t;
    pstr(t, "Windowed");
    WindowRef w = NewWindow(NULL, &r, t, true, documentProc, (WindowRef)-1, false, 0);
    SetPort(w);
    EventRecord ev;
    size_t n = 0;
    while (!BBQuitRequested()) {
        if (!WaitNextEvent(everyEvent, &ev, 30, NULL) || ev.what != keyDown)
            continue;
        char ch = (char)(ev.message & charCodeMask);
        if (ch == 'q')
            break;
        if (n < sizeof win_typed - 1)
            win_typed[n++] = ch;
    }
    win_typed[n] = 0;
    DisposeWindow(w);
    return 9;
}

static void *host_body(void *body)
{
    body_thread = pthread_self();
    ((void (*)(void))body)();
    return NULL;
}

static void test_host(const char *app, int noptions, const char *const *options, void (*body)(void))
{
    snprintf(host_app, sizeof host_app, "%s", app);
    host_app_there = access(app, F_OK) == 0;
    host_opts[0] = 0;
    for (int i = 0; i < noptions; i++) {
        strncat(host_opts, options[i], sizeof host_opts - strlen(host_opts) - 2);
        strcat(host_opts, i + 1 < noptions ? " " : "");
    }
    char err[256];
    host_launched = machine_boot(false) && machine_launch(app, err, sizeof err);
    if (!host_launched)
        return;
    machine_attach_host(true);
    pthread_t t;
    pthread_create(&t, NULL, host_body, (void *)body);
    /* Input as a host sends it, while the program waits for it. */
    static const struct { int ch, code; } keys[] = { { 'h', 4 }, { 'i', 34 }, { 'q', 12 } };
    for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++) {
        usleep(50000);
        machine_post_key(keys[i].ch, keys[i].code, 0, 1, 0);
        machine_post_key(keys[i].ch, keys[i].code, 0, 0, 0);
    }
    pthread_join(t, NULL);
    machine_attach_host(false);
}

const char *sdk_test_bbrun_windowed(void)
{
    char *argv[] = { "NativeWindowed", "--keys", "wait:1", "--screen", "512x384", "--speech-record", "/dev/null",
                     "--file-answer", "/tmp/answer", "extra", NULL };
    win_typed[0] = 0;
    win_extra = 0;
    BBSetWindowedHost(test_host);
    int result = BBRun(10, argv, windowed_main);
    BBSetWindowedHost(NULL);
    CHECK(host_launched);
    CHECK(host_app_there); /* the stub, written for the host to launch */
    CHECK(strstr(host_app, "/NativeWindowed") != NULL);
    CHECK(access(host_app, F_OK) != 0); /* and gone once the run is over */
    CHECK(!strcmp(host_opts, "--keys wait:1 --screen 512x384 --speech record:/dev/null --file-answer /tmp/answer"));
    CHECK(result == 9);
    CHECK(win_extra);
    CHECK(!strcmp(win_typed, "hi"));
    /* main on a thread of its own, not the host's emulator thread nor this one */
    CHECK(!pthread_equal(main_thread, body_thread) && !pthread_equal(main_thread, pthread_self()));
    CHECK(machine_halted() && !strcmp(machine_halt_reason(), "ExitToShell (main returned)"));
    CHECK(BBQuitRequested());
    return NULL;
}

/*
 * SDKTextEdit: a small text editor written against Blue Box's native SDK
 * (docs/SDK.md) in C, as a classic Toolbox program would be: a menu bar,
 * a document window with TextEdit and a scroll bar, Cut, Copy and Paste,
 * Speak Selection, and an About box with a filter procedure.
 *
 *   swift run SDKTextEdit --headless --keys "text:Hello,cmd-a,snap:/tmp/t.png"
 */
#include <stdio.h>
#include <string.h>

#include "BlueBoxSDK.h"

enum { mApple = 128, mFile = 129, mEdit = 130, mSpeech = 131 };
enum { iAbout = 1 };
enum { iQuit = 1 };
enum { iUndo = 1, iCut = 3, iCopy = 4, iPaste = 5, iClear = 6, iSelectAll = 8 };
enum { iSpeak = 1 };

static WindowRef window;
static TEHandle te;
static ControlRef vbar;
static Boolean quitting;
static int about_filter_calls;

static const char welcome[] =
    "This window is a native program's: its code is arm64 or x86_64, "
    "not 68k or PowerPC, and it calls the classic Toolbox through "
    "Blue Box's native SDK.\r\r"
    "Type, select with the mouse, cut, copy and paste, and choose "
    "Speak Selection from the Speech menu.";

static void pstr(Str255 out, const char *s) { CopyCStringToPascal(s, out); }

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

/* The text's rectangles: the window less the scroll bar. */
static void text_rects(Rect *view, Rect *dest)
{
    Rect r;
    GetPortBounds(window, &r);
    SetRect(view, r.left + 4, r.top + 4, r.right - 16 - 4, r.bottom - 4);
    *dest = *view;
}

/* The scroll bar's range follows the text's height. */
static void adjust_scroll(void)
{
    Rect view;
    TEGetViewRect(te, &view);
    SInt16 lines = TEGetLineCount(te), line = TEGetLineHeight(te);
    SInt16 visible = line > 0 ? (SInt16)((view.bottom - view.top) / line) : 1;
    SInt16 max = lines > visible ? (SInt16)(lines - visible) : 0;
    SetControlMaximum(vbar, max);
    Rect dest;
    TEGetDestRect(te, &dest);
    SetControlValue(vbar, line > 0 ? (SInt16)((view.top - dest.top) / line) : 0);
}

static void scroll_to(SInt16 value)
{
    Rect view, dest;
    TEGetViewRect(te, &view);
    TEGetDestRect(te, &dest);
    SInt16 line = TEGetLineHeight(te);
    SInt16 now = line > 0 ? (SInt16)((view.top - dest.top) / line) : 0;
    TEScroll(0, (SInt16)((now - value) * line), te);
}

/* The scroll bar's action procedure: called while an arrow or the page
 * area is held down (TrackControl). */
static void scroll_action(ControlRef c, SInt16 part)
{
    SInt16 v = GetControlValue(c), page = 10;
    switch (part) {
    case inUpButton: v -= 1; break;
    case inDownButton: v += 1; break;
    case inPageUp: v -= page; break;
    case inPageDown: v += page; break;
    default: return;
    }
    SetControlValue(c, v); /* pinned to the range by the Control Manager */
    scroll_to(GetControlValue(c));
}

/* The About box's filter: Return and Enter press OK, and it counts its calls. */
static Boolean about_filter(DialogRef d, EventRecord *ev, SInt16 *item)
{
    about_filter_calls++;
    if (ev->what == keyDown) {
        char c = (char)(ev->message & charCodeMask);
        if (c == '\r' || c == 3) {
            *item = ok;
            return true;
        }
    }
    return false;
}

/* A DITL: an OK button and a line of text. */
static TBHandle about_items(const char *text)
{
    unsigned char ditl[512];
    size_t n = 0;
    ditl[n++] = 0, ditl[n++] = 1; /* two items */
    /* OK */
    memset(ditl + n, 0, 4), n += 4;
    const SInt16 ok_r[4] = { 90, 230, 110, 300 };
    for (int i = 0; i < 4; i++)
        ditl[n++] = (unsigned char)(ok_r[i] >> 8), ditl[n++] = (unsigned char)ok_r[i];
    ditl[n++] = ctrlItem + btnCtrl;
    ditl[n++] = 2, ditl[n++] = 'O', ditl[n++] = 'K';
    /* the text */
    memset(ditl + n, 0, 4), n += 4;
    const SInt16 tx_r[4] = { 14, 14, 80, 300 };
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
    SetRect(&r, 120, 100, 434, 220);
    pstr(title, "");
    DialogRef d = NewDialog(NULL, &r, title, true, dBoxProc, (WindowRef)-1, false, 0,
                            about_items("SDKTextEdit: a native program on the classic Toolbox, "
                                        "built with Blue Box's native SDK."));
    ModalFilterUPP filter = NewModalFilterUPP(about_filter);
    SInt16 item = 0;
    do
        ModalDialog(filter, &item);
    while (item != ok && !BBQuitRequested());
    DisposeModalFilterUPP(filter);
    DisposeDialog(d);
    printf("about box: closed with item %d after %d filter calls\n", item, about_filter_calls);
}

static void speak_selection(void)
{
    SInt32 start = TEGetSelStart(te), end = TEGetSelEnd(te);
    char text[2048];
    Size n = TBHandleCopy(TEGetText(te), text, sizeof text);
    if (end > n)
        end = (SInt32)n;
    if (start >= end) /* nothing selected: all of it */
        start = 0, end = (SInt32)n;
    Str255 s;
    size_t len = (size_t)(end - start) > 255 ? 255 : (size_t)(end - start);
    memcpy(s + 1, text + start, len);
    s[0] = (unsigned char)len;
    printf("speaking: %.*s\n", (int)len, text + start);
    SpeakString(s);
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
        if (item == iQuit)
            quitting = true;
        break;
    case mEdit:
        switch (item) {
        case iCut:
            TECut(te);
            ZeroScrap();
            TEToScrap();
            break;
        case iCopy:
            TECopy(te);
            ZeroScrap();
            TEToScrap();
            break;
        case iPaste:
            TEFromScrap();
            TEPaste(te);
            break;
        case iClear: TEDelete(te); break;
        case iSelectAll: TESetSelect(0, 32767, te); break;
        }
        adjust_scroll();
        break;
    case mSpeech:
        if (item == iSpeak)
            speak_selection();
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
    case inContent:
        if (w != FrontWindow()) {
            SelectWindow(w);
            break;
        }
        SetPort(w);
        Point p = ev->where;
        GlobalToLocal(&p);
        ControlRef c;
        SInt16 cpart = FindControl(p, w, &c);
        if (cpart && c == vbar) {
            if (cpart == inThumb) {
                TrackControl(c, p, NULL);
                scroll_to(GetControlValue(c));
            } else {
                ControlActionUPP action = NewControlActionUPP(scroll_action);
                TrackControl(c, p, action);
                DisposeControlActionUPP(action);
            }
        } else {
            TEClick(p, (ev->modifiers & shiftKey) != 0, te);
        }
        break;
    }
}

static void update(WindowRef w)
{
    SetPort(w);
    BeginUpdate(w);
    Rect r;
    GetPortBounds(w, &r);
    EraseRect(&r);
    Rect view;
    TEGetViewRect(te, &view);
    TEUpdate(&view, te);
    DrawControls(w);
    EndUpdate(w);
}

static int app_main(int argc, char **argv)
{
    add_menu(mApple, "\x14", "About SDKTextEdit\xC9");
    add_menu(mFile, "File", "Quit/Q");
    MenuRef edit = add_menu(mEdit, "Edit", "Undo/Z;-;Cut/X;Copy/C;Paste/V;Clear;-;Select All/A");
    DisableItem(edit, iUndo);
    add_menu(mSpeech, "Speech", "Speak Selection/J");
    DrawMenuBar();

    Rect wr, sr;
    Str255 title;
    SetRect(&wr, 30, 50, 610, 450);
    pstr(title, "Untitled (native)");
    window = NewCWindow(NULL, &wr, title, true, documentProc, (WindowRef)-1, true, 0);
    SetPort(window);
    TextFont(kFontIDGeneva);
    TextSize(12);
    Rect view, dest;
    text_rects(&view, &dest);
    te = TENew(&dest, &view);
    TESetText(welcome, (SInt32)strlen(welcome), te);
    GetPortBounds(window, &sr);
    SetRect(&sr, sr.right - 15, sr.top - 1, sr.right + 1, sr.bottom + 1);
    Str255 none;
    pstr(none, "");
    vbar = NewControl(window, &sr, none, true, 0, 0, 0, scrollBarProc, 0);
    SetWRefCon(window, (SRefCon)te); /* a pointer-wide refCon */
    adjust_scroll();
    TEActivate(te);

    while (!quitting && !BBQuitRequested()) {
        EventRecord ev;
        if (!WaitNextEvent(everyEvent, &ev, 10, NULL)) {
            TEIdle(te);
            continue;
        }
        switch (ev.what) {
        case mouseDown: mouse_down(&ev); break;
        case keyDown:
        case autoKey: {
            char c = (char)(ev.message & charCodeMask);
            if (ev.modifiers & cmdKey) {
                if (ev.what == keyDown)
                    do_menu(MenuKey(c));
            } else {
                TEKey(c, te);
                adjust_scroll();
            }
            break;
        }
        case updateEvt: update(BBEventWindow(&ev)); break;
        case activateEvt:
            if (ev.modifiers & activeFlag)
                TEActivate(te);
            else
                TEDeactivate(te);
            break;
        }
    }
    if (GetWRefCon(window) != (SRefCon)te)
        printf("the window's refCon was not kept\n");
    char text[4096];
    Size n = TBHandleCopy(TEGetText(te), text, sizeof text - 1);
    text[n] = 0;
    for (Size i = 0; i < n; i++)
        if (text[i] == '\r')
            text[i] = '\n';
    printf("text (%ld bytes):\n%s\n", (long)n, text);
    TEDispose(te);
    DisposeWindow(window);
    return 0;
}

int main(int argc, char **argv) { return BBRun(argc, argv, app_main); }

/*
 * SDKTextEdit: a small text editor written against Blue Box's native SDK
 * (docs/SDK.md) in C, as a classic Toolbox program would be: a menu bar,
 * a document window with TextEdit and a scroll bar, Cut, Copy and Paste,
 * Speak Selection, and an About box with a filter procedure.  It opens
 * text files (Navigation Services, with an event procedure and an object
 * filter), prints with the Printing Manager (Page Setup and Print), and
 * takes the required Apple events: Open Documents (a file dropped on it,
 * --open FILE), Print Documents (--print FILE: printed, then it quits, as
 * when the Finder prints), Open Application and Quit.
 *
 *   swift run SDKTextEdit --headless --keys "text:Hello,cmd-a,snap:/tmp/t.png"
 *   swift run SDKTextEdit --headless --print notes.txt --print-to notes.pdf
 */
#include <stdio.h>
#include <string.h>

#include "BlueBoxSDK.h"

enum { mApple = 128, mFile = 129, mEdit = 130, mSpeech = 131 };
enum { iAbout = 1 };
enum { iOpen = 1, iPageSetup = 3, iPrint = 4, iQuit = 6 };
enum { iUndo = 1, iCut = 3, iCopy = 4, iPaste = 5, iClear = 6, iSelectAll = 8 };
enum { iSpeak = 1 };

static WindowRef window;
static TEHandle te;
static ControlRef vbar;
static Boolean quitting;
static int about_filter_calls;
static THPrint print_record; /* the program's own handle, kept for Page Setup's choices */
static int printing_only;     /* Print Documents before anything else: quit once printed */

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

/* ---- Files ---- */

static void set_title(ConstStr255Param name)
{
    Str255 t;
    memcpy(t, name, (size_t)name[0] + 1);
    SetWTitle(window, t);
}

/* A text file's contents into the window (line ends as the Mac's). */
static OSErr open_file(const FSSpec *spec)
{
    SInt16 ref;
    OSErr e = FSpOpenDF(spec, fsRdPerm, &ref);
    if (e)
        return e;
    static char text[32000];
    long n = sizeof text;
    e = FSRead(ref, &n, text);
    FSClose(ref);
    if (e && e != eofErr)
        return e;
    for (long i = 0; i < n; i++)
        if (text[i] == '\n')
            text[i] = '\r';
    TESetText(text, (SInt32)n, te);
    TESetSelect(0, 0, te);
    set_title(spec->name);
    Rect r;
    GetPortBounds(window, &r);
    InvalRect(&r);
    adjust_scroll();
    printf("opened %.*s (%ld bytes)\n", spec->name[0], (const char *)spec->name + 1, n);
    return noErr;
}

/* Navigation's event procedure: what the panel did, for the log. */
static void nav_event(UInt32 message, NavCBRec *parms, SRefCon ud)
{
    (void)ud;
    if (message == kNavCBAccept || message == kNavCBCancel)
        printf("open panel: %s\n", parms->userAction == kNavUserActionCancel ? "cancelled" : "accepted");
}

/* The object filter: text files and folders. */
static Boolean nav_filter(AEDesc *item, const NavFileOrFolderInfo *info, SRefCon ud, SInt16 mode)
{
    (void)item, (void)ud, (void)mode;
    return info->isFolder || info->fileAndFolder.fileInfo.finderInfo.fdType == 'TEXT' ||
           info->fileAndFolder.fileInfo.finderInfo.fdType == 0; /* a host file with no type */
}

static void open_dialog(void)
{
    NavReplyRecord reply;
    memset(&reply, 0, sizeof reply);
    NavEventUPP ev = NewNavEventUPP(nav_event);
    NavObjectFilterUPP filter = NewNavObjectFilterUPP(nav_filter);
    if (NavGetFile(NULL, &reply, NULL, ev, NULL, filter, NULL, NULL) == noErr && reply.validRecord) {
        FSSpec spec;
        AEKeyword key;
        DescType type;
        Size size;
        if (AEGetNthPtr(&reply.selection, 1, typeFSS, &key, &type, &spec, sizeof spec, &size) == noErr)
            open_file(&spec);
        NavDisposeReply(&reply);
    }
    DisposeNavEventUPP(ev);
    DisposeNavObjectFilterUPP(filter);
}

/* ---- Printing ---- */

static void page_setup(void)
{
    PrOpen();
    PrValidate(print_record);
    PrStlDialog(print_record);
    PrClose();
}

/* The text, a page at a time: a TextEdit record of its own in the printing
 * port, its destination moved up a page's worth of whole lines each time. */
static void print_text(void)
{
    PrOpen();
    PrValidate(print_record);
    if (!PrJobDialog(print_record)) {
        PrClose();
        return;
    }
    TPPrPort port = PrOpenDoc(print_record, NULL, NULL);
    if (PrError() == noErr) {
        GrafPtr saved;
        GetPort(&saved);
        SetPort((GrafPtr)port);
        TextFont(kFontIDGeneva);
        TextSize(12);
        Rect page = (**print_record).prInfo.rPage;
        InsetRect(&page, 36, 36);
        TEHandle pte = TENew(&page, &page);
        char text[32000];
        Size n = TBHandleCopy(TEGetText(te), text, sizeof text);
        TESetText(text, (SInt32)n, pte);
        SInt16 lines = TEGetLineCount(pte), line = TEGetLineHeight(pte);
        SInt16 per = line > 0 ? (SInt16)((page.bottom - page.top) / line) : 1;
        if (per < 1)
            per = 1;
        int pages = 0;
        for (SInt16 first = 0; first < lines || first == 0; first = (SInt16)(first + per)) {
            PrOpenPage(port, NULL);
            if (PrError() == noErr) {
                SetPort((GrafPtr)port);
                Rect dest = page;
                OffsetRect(&dest, 0, (SInt16)(-first * line));
                dest.bottom = (SInt16)(dest.top + 32000);
                TESetDestRect(pte, &dest);
                TECalText(pte);
                Rect clip = page;
                clip.bottom = (SInt16)(page.top + per * line);
                ClipRect(&clip);
                TEUpdate(&clip, pte);
                pages++;
            }
            PrClosePage(port);
            if (lines == 0)
                break;
        }
        TEDispose(pte);
        PrCloseDoc(port);
        SetPort(saved);
        printf("printed %d page(s)\n", pages);
    }
    PrClose();
}

/* ---- Apple events ---- */

/* The files of an event's direct object, each given to f. */
static OSErr each_file(const AppleEvent *evt, OSErr (*f)(const FSSpec *))
{
    AEDescList list;
    OSErr e = AEGetParamDesc(evt, keyDirectObject, typeAEList, &list);
    if (e)
        return e;
    SInt32 n = 0;
    AECountItems(&list, &n);
    for (SInt32 i = 1; i <= n && !e; i++) {
        FSSpec spec;
        AEKeyword key;
        DescType type;
        Size size;
        e = AEGetNthPtr(&list, i, typeFSS, &key, &type, &spec, sizeof spec, &size);
        if (!e)
            e = f(&spec);
    }
    AEDisposeDesc(&list);
    return e;
}

static int events_seen;

static OSErr on_open_application(const AppleEvent *evt, AppleEvent *reply, SRefCon refcon)
{
    (void)evt, (void)reply, (void)refcon;
    events_seen++;
    printf("Apple event: Open Application\n");
    return noErr;
}

static OSErr on_open_documents(const AppleEvent *evt, AppleEvent *reply, SRefCon refcon)
{
    (void)reply, (void)refcon;
    events_seen++;
    printf("Apple event: Open Documents\n");
    return each_file(evt, open_file);
}

static OSErr print_file(const FSSpec *spec)
{
    OSErr e = open_file(spec);
    if (!e)
        print_text();
    return e;
}

static OSErr on_print_documents(const AppleEvent *evt, AppleEvent *reply, SRefCon refcon)
{
    (void)reply, (void)refcon;
    printf("Apple event: Print Documents\n");
    OSErr e = each_file(evt, print_file);
    if (!events_seen++)
        printing_only = 1; /* launched to print: done once it has */
    return e;
}

static OSErr on_quit(const AppleEvent *evt, AppleEvent *reply, SRefCon refcon)
{
    (void)evt, (void)reply, (void)refcon;
    printf("Apple event: Quit Application\n");
    quitting = true;
    return noErr;
}

static void install_handlers(void)
{
    AEInstallEventHandler(kCoreEventClass, kAEOpenApplication, NewAEEventHandlerUPP(on_open_application), NULL, false);
    AEInstallEventHandler(kCoreEventClass, kAEOpenDocuments, NewAEEventHandlerUPP(on_open_documents), NULL, false);
    AEInstallEventHandler(kCoreEventClass, kAEPrintDocuments, NewAEEventHandlerUPP(on_print_documents), NULL, false);
    AEInstallEventHandler(kCoreEventClass, kAEQuitApplication, NewAEEventHandlerUPP(on_quit), NULL, false);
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
        switch (item) {
        case iOpen: open_dialog(); break;
        case iPageSetup: page_setup(); break;
        case iPrint: print_text(); break;
        case iQuit: quitting = true; break;
        }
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
    add_menu(mFile, "File", "Open\xC9/O;-;Page Setup\xC9;Print\xC9/P;-;Quit/Q");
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
    print_record = (THPrint)NewHandleClear(sizeof(TPrint));
    install_handlers();

    while (!quitting && !BBQuitRequested()) {
        EventRecord ev;
        if (printing_only) {
            quitting = true; /* as the Finder's Quit after printing */
            break;
        }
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
        case kHighLevelEvent: AEProcessAppleEvent(&ev); break;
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
    DisposeHandle((Handle)print_record);
    return 0;
}

int main(int argc, char **argv) { return BBRun(argc, argv, app_main); }

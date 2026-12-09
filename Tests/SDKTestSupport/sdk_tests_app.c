/*
 * The native SDK's tests of a whole application's calls (sdk_tests.h):
 * printing (the classic Printing Manager on a native THPrint, PrGeneral,
 * the Carbon session calls), Navigation Services' event procedure and
 * object filter, Apple event handlers with the required events and
 * AESend to itself, LaunchApplication's command, and MacsBug's break at a
 * native program's call.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "BlueBoxSDK.h"
#include "machine.h"
#include "sdk_tests.h"

static char why[512];
static bool attached;

#define CHECK(cond)                                                                                          \
    do {                                                                                                     \
        if (!(cond)) {                                                                                       \
            snprintf(why, sizeof why, "%s:%d: %s", __FILE__, __LINE__, #cond);                               \
            if (attached)                                                                                    \
                BBDetachFromMachine();                                                                       \
            return why;                                                                                      \
        }                                                                                                    \
    } while (0)

static void pstr(Str255 out, const char *s) { CopyCStringToPascal(s, out); }

/* ---- Printing ---- */

static int pages_printed, jobs_printed;
static int first_page_ops;

static bool count_pages(const machine_print_job *job, void *ctx)
{
    (void)ctx;
    jobs_printed++;
    pages_printed += job->npages;
    if (job->npages > 0)
        first_page_ops = job->pages[0].nops;
    return true;
}

static void draw_page(GrafPtr port, const char *text)
{
    SetPort(port);
    Rect r = { 20, 20, 120, 220 };
    FrameRect(&r);
    MoveTo(30, 60);
    Str255 s;
    pstr(s, text);
    DrawString(s);
}

const char *sdk_test_printing(void)
{
    BBAttachToMachine();
    attached = true;
    pages_printed = jobs_printed = 0;
    machine_set_print_handlers(count_pages, NULL, NULL);

    /* A record the program made, the classic size or larger. */
    THPrint h = (THPrint)NewHandleClear(sizeof(TPrint));
    PrOpen();
    CHECK(PrError() == noErr);
    CHECK(PrValidate(h)); /* empty: made valid, and says it changed */
    CHECK((**h).iPrVersion == 3 && (**h).prInfo.iVRes == 72 && (**h).prInfo.iHRes == 72);
    CHECK((**h).prInfo.rPage.right > 400 && (**h).prInfo.rPage.bottom > 600);
    CHECK((**h).rPaper.right - (**h).rPaper.left > (**h).prInfo.rPage.right);
    CHECK(!PrValidate(h));
    (**h).prJob.pIdleProc = (void *)&draw_page; /* the program's own, kept */
    CHECK(PrStlDialog(h) && PrJobDialog(h));
    CHECK((**h).prJob.iCopies == 1 && (**h).prJob.iFstPage == 1);
    CHECK((**h).prJob.pIdleProc == (void *)&draw_page);

    /* PrGeneral: resolutions offered, one chosen, the orientation. */
    TGetRslBlk rsl;
    memset(&rsl, 0, sizeof rsl);
    rsl.iOpCode = getRslDataOp;
    PrGeneral((Ptr)&rsl);
    CHECK(rsl.iError == noErr && rsl.iRslRecCnt >= 2 && rsl.rgRslRec[0].iXRsl == 72);
    TSetRslBlk set = { setRslOp, 0, 0, h, 144, 144 };
    PrGeneral((Ptr)&set);
    CHECK(set.iError == noErr && (**h).prInfo.iVRes == 144 && (**h).prInfo.iHRes == 144);
    TSetRslBlk back = { setRslOp, 0, 0, h, 72, 72 };
    PrGeneral((Ptr)&back);
    TGetRotnBlk rotn = { getRotnOp, 0, 0, h, true, 0 };
    PrGeneral((Ptr)&rotn);
    CHECK(rotn.iError == noErr && !rotn.fLandscape);
    TGnlData bad = { 99, 0, 0 };
    PrGeneral((Ptr)&bad);
    CHECK(bad.iError == opNotImpl);

    /* PrJobMerge: another record takes the job's answers. */
    THPrint other = (THPrint)NewHandleClear(sizeof(TPrint));
    PrintDefault(other);
    (**h).prJob.iCopies = 3;
    PrJobMerge(h, other);
    CHECK((**other).prJob.iCopies == 3);
    (**h).prJob.iCopies = 1;
    DisposeHandle((Handle)other);

    /* A document of two pages. */
    TPPrPort port = PrOpenDoc(h, NULL, NULL);
    CHECK(port && PrError() == noErr);
    Rect pr;
    GetPortBounds((GrafPtr)port, &pr);
    CHECK(pr.right == (**h).prInfo.rPage.right && pr.bottom == (**h).prInfo.rPage.bottom);
    PrOpenPage(port, NULL);
    draw_page((GrafPtr)port, "Page one");
    PrClosePage(port);
    CHECK(PrValidate(h) == false); /* the open document's record, in step */
    PrOpenPage(port, NULL);
    draw_page((GrafPtr)port, "Page two");
    PrClosePage(port);
    PrCloseDoc(port);
    CHECK(PrError() == noErr);
    CHECK(jobs_printed == 1 && pages_printed == 2 && first_page_ops >= 2);
    PrClose();

    /* The Carbon session calls. */
    PMPrintSession session = NULL;
    PMPageFormat format = NULL;
    PMPrintSettings settings = NULL;
    CHECK(PMCreateSession(&session) == noErr && session);
    CHECK(PMCreatePageFormat(&format) == noErr && format);
    CHECK(PMCreatePrintSettings(&settings) == noErr && settings);
    CHECK(PMSessionDefaultPageFormat(session, format) == noErr);
    CHECK(PMSessionDefaultPrintSettings(session, settings) == noErr);
    Boolean changed = true, accepted = false;
    CHECK(PMSessionValidatePageFormat(session, format, &changed) == noErr);
    PMRect page, paper;
    CHECK(PMGetAdjustedPageRect(format, &page) == noErr && page.right - page.left > 400);
    CHECK(PMGetAdjustedPaperRect(format, &paper) == noErr && paper.right - paper.left > page.right - page.left);
    PMResolution res;
    CHECK(PMGetResolution(format, &res) == noErr && res.hRes == 72 && res.vRes == 72);
    double scale = 0;
    CHECK(PMSetScale(format, 50) == noErr && PMGetScale(format, &scale) == noErr && scale == 50);
    CHECK(PMSetScale(format, 100) == noErr);
    PMOrientation o = 0;
    CHECK(PMGetOrientation(format, &o) == noErr && o == kPMPortrait);
    CHECK(PMSetCopies(settings, 2, false) == noErr);
    UInt32 copies = 0, lo = 0, hi = 0;
    CHECK(PMGetCopies(settings, &copies) == noErr && copies == 2);
    CHECK(PMSetPageRange(settings, 1, 5) == noErr && PMGetPageRange(settings, &lo, &hi) == noErr && lo == 1 && hi == 5);
    CHECK(PMSetCopies(settings, 1, false) == noErr);
    CHECK(PMSessionPageSetupDialog(session, format, &accepted) == noErr && accepted);
    accepted = false;
    CHECK(PMSessionPrintDialog(session, settings, format, &accepted) == noErr && accepted);
    THPrint old = NULL;
    CHECK(PMSessionMakeOldPrintRecord(session, settings, format, &old) == noErr && old && (**old).iPrVersion == 3);
    DisposeHandle((Handle)old);
    CHECK(PMSessionBeginDocument(session, settings, format) == noErr);
    CHECK(PMSessionBeginPage(session, format, NULL) == noErr);
    void *ctx = NULL;
    CHECK(PMSessionGetGraphicsContext(session, NULL, &ctx) == noErr && ctx);
    draw_page((GrafPtr)ctx, "Carbon");
    CHECK(PMSessionEndPage(session) == noErr);
    CHECK(PMSessionEndDocument(session) == noErr && PMSessionError(session) == noErr);
    CHECK(jobs_printed == 2 && pages_printed == 3);
    CHECK(PMRelease(settings) == noErr && PMRelease(format) == noErr && PMRelease(session) == noErr);

    machine_set_print_handlers(NULL, NULL, NULL);
    DisposeHandle((Handle)h);
    BBDetachFromMachine();
    attached = false;
    return NULL;
}

/* ---- Navigation Services' procedures ---- */

static char nav_answer[1024], nav_other[1024];
static bool nav_cancel;
static int filtered_hidden, filtered_shown;

static bool answer_with_filter(const machine_file_request *rq, char *path, size_t pathsize, void *ctx)
{
    (void)rq;
    (void)ctx;
    /* as the host's panel asks, for each file it would show */
    filtered_hidden = machine_file_filtered(nav_other);
    filtered_shown = !machine_file_filtered(nav_answer);
    if (nav_cancel)
        return false;
    snprintf(path, pathsize, "%s", nav_answer);
    return true;
}

static UInt32 heard[8];
static UInt32 heard_action[8];
static int nheard;
static void *heard_ud;
static int filter_calls;
static bool filter_saw_info;

static void nav_event(UInt32 selector, NavCBRec *parms, SRefCon ud)
{
    heard_ud = ud;
    if (nheard < 8) {
        heard_action[nheard] = parms ? parms->userAction : 99;
        heard[nheard++] = selector;
    }
}

static Boolean nav_filter(AEDesc *item, const NavFileOrFolderInfo *info, SRefCon ud, SInt16 mode)
{
    filter_calls++;
    if (ud != (void *)&filter_calls || mode != kNavFilteringBrowserList || !item || !info)
        return false;
    FSSpec spec;
    memset(&spec, 0, sizeof spec);
    if (item->descriptorType != typeFSS || AEGetDescData(item, &spec, sizeof spec))
        return false;
    filter_saw_info = !info->isFolder && info->visible && info->fileAndFolder.fileInfo.dataSize == 4;
    /* shown: the file named "show.txt" (an FSSpec's name) */
    return spec.name[0] == 8 && !memcmp(spec.name + 1, "show.txt", 8);
}

static Boolean nav_preview(NavCBRec *parms, SRefCon ud)
{
    (void)parms;
    (void)ud;
    return false;
}

static OSErr write_text(const char *dir, const char *name)
{
    char path[1100];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "w");
    if (!f)
        return ioErr;
    fputs("text", f);
    fclose(f);
    return noErr;
}

const char *sdk_test_navigation_procs(const char *dir)
{
    BBAttachToMachine();
    attached = true;
    CHECK(write_text(dir, "show.txt") == noErr && write_text(dir, "hide.txt") == noErr);
    snprintf(nav_answer, sizeof nav_answer, "%s/show.txt", dir);
    snprintf(nav_other, sizeof nav_other, "%s/hide.txt", dir);

    NavEventUPP ev = NewNavEventUPP(nav_event);
    NavObjectFilterUPP filter = NewNavObjectFilterUPP(nav_filter);
    NavPreviewUPP preview = NewNavPreviewUPP(nav_preview);
    CHECK(ev && filter && preview);
    NavReplyRecord reply;
    memset(&reply, 0, sizeof reply);
    nheard = 0;
    filter_calls = 0;
    nav_cancel = false;
    machine_set_file_handler(answer_with_filter, NULL);
    OSErr e = NavGetFile(NULL, &reply, NULL, ev, preview, filter, NULL, &filter_calls);
    machine_set_file_handler(NULL, NULL);
    CHECK(e == noErr && reply.validRecord);
    CHECK(filter_calls == 2 && filtered_hidden && filtered_shown);
    CHECK(nheard == 3 && heard[0] == kNavCBStart && heard[1] == kNavCBAccept && heard[2] == kNavCBTerminate);
    CHECK(heard_action[1] == kNavUserActionOpen && heard_ud == (void *)&filter_calls);
    CHECK(filter_saw_info);
    NavDisposeReply(&reply);

    /* Cancelled: the procedure hears so. */
    nheard = 0;
    nav_cancel = true;
    machine_set_file_handler(answer_with_filter, NULL);
    e = NavPutFile(NULL, &reply, NULL, ev, 'TEXT', 'ttxt', (void *)&nheard);
    machine_set_file_handler(NULL, NULL);
    CHECK(e == userCanceledErr && !reply.validRecord);
    CHECK(nheard == 3 && heard[1] == kNavCBCancel && heard_action[1] == kNavUserActionCancel);
    CHECK(heard_ud == (void *)&nheard);

    /* Asked to save changes (headless: Save). */
    nheard = 0;
    NavAskSaveChangesResult answer = 0;
    CHECK(NavAskSaveChanges(NULL, kNavSaveChangesQuittingApplication, &answer, ev, NULL) == noErr);
    CHECK(answer == kNavAskSaveChangesSave && nheard == 3 && heard_action[1] == kNavUserActionSaveChanges);

    DisposeNavEventUPP(ev);
    DisposeNavObjectFilterUPP(filter);
    DisposeNavPreviewUPP(preview);
    BBDetachFromMachine();
    attached = false;
    return NULL;
}

/* ---- A whole application: required events, AESend, printing ---- */

static struct {
    int oapp, odoc, pdoc, quit, echo;
    char opened[64];
    bool refcon_ok;
    bool launch_ok;
    OSErr remote_err;
} app;
static char app_launched[1024];

static bool record_launch(const char *path, const char *const *docs, int ndocs, void *ctx)
{
    (void)docs;
    (void)ndocs;
    (void)ctx;
    snprintf(app_launched, sizeof app_launched, "%s", path);
    return true;
}

/* The first FSSpec of an event's direct object. */
static bool first_file(const AppleEvent *evt, FSSpec *spec)
{
    AEDescList list;
    if (AEGetParamDesc(evt, keyDirectObject, typeAEList, &list))
        return false;
    SInt32 n = 0;
    AEKeyword key;
    DescType type;
    Size size;
    bool ok = AECountItems(&list, &n) == noErr && n >= 1 &&
              AEGetNthPtr(&list, 1, typeFSS, &key, &type, spec, sizeof *spec, &size) == noErr;
    AEDisposeDesc(&list);
    return ok;
}

static OSErr on_oapp(const AppleEvent *evt, AppleEvent *reply, SRefCon refcon)
{
    (void)evt, (void)reply, (void)refcon;
    app.oapp++;
    return noErr;
}

static OSErr on_odoc(const AppleEvent *evt, AppleEvent *reply, SRefCon refcon)
{
    (void)reply;
    app.refcon_ok = refcon == (void *)&app;
    FSSpec spec;
    if (!first_file(evt, &spec))
        return errAEEventNotHandled;
    memcpy(app.opened, spec.name + 1, spec.name[0]);
    app.opened[spec.name[0]] = 0;
    app.odoc++;
    /* LaunchApplication with the document: its host path to the launcher */
    LaunchParamBlockRec lp;
    memset(&lp, 0, sizeof lp);
    lp.launchBlockID = extendedBlock;
    lp.launchEPBLength = extendedBlockLen;
    lp.launchControlFlags = launchContinue | launchNoFileFlags;
    lp.launchAppSpec = &spec;
    machine_set_launch_handler(record_launch, NULL);
    app.launch_ok = LaunchApplication(&lp) == noErr && strstr(app_launched, app.opened) != NULL;
    return noErr;
}

/* Print Documents: a page for each, through the Printing Manager. */
static OSErr on_pdoc(const AppleEvent *evt, AppleEvent *reply, SRefCon refcon)
{
    (void)reply, (void)refcon;
    FSSpec spec;
    if (!first_file(evt, &spec))
        return errAEEventNotHandled;
    THPrint h = (THPrint)NewHandleClear(sizeof(TPrint));
    PrOpen();
    PrintDefault(h);
    TPPrPort port = PrOpenDoc(h, NULL, NULL);
    PrOpenPage(port, NULL);
    SetPort((GrafPtr)port);
    MoveTo(72, 72);
    DrawString(spec.name);
    PrClosePage(port);
    PrCloseDoc(port);
    PrClose();
    DisposeHandle((Handle)h);
    app.pdoc++;
    return noErr;
}

static OSErr on_quit(const AppleEvent *evt, AppleEvent *reply, SRefCon refcon)
{
    (void)evt, (void)reply, (void)refcon;
    app.quit++;
    return noErr;
}

static OSErr on_echo(const AppleEvent *evt, AppleEvent *reply, SRefCon refcon)
{
    (void)refcon;
    char text[16] = { 0 };
    DescType type;
    Size size = 0;
    if (AEGetParamPtr(evt, keyDirectObject, typeChar, &type, text, sizeof text - 1, &size))
        return errAEEventNotHandled;
    app.echo++;
    return AEPutParamPtr(reply, keyDirectObject, typeChar, "pong", 4);
}

static int app_main(int argc, char **argv)
{
    (void)argc, (void)argv;
    AEEventHandlerUPP oapp = NewAEEventHandlerUPP(on_oapp), odoc = NewAEEventHandlerUPP(on_odoc),
                      pdoc = NewAEEventHandlerUPP(on_pdoc), quit = NewAEEventHandlerUPP(on_quit),
                      echo = NewAEEventHandlerUPP(on_echo);
    AEInstallEventHandler(kCoreEventClass, kAEOpenApplication, oapp, NULL, false);
    AEInstallEventHandler(kCoreEventClass, kAEOpenDocuments, odoc, &app, false);
    AEInstallEventHandler(kCoreEventClass, kAEPrintDocuments, pdoc, NULL, false);
    AEInstallEventHandler(kCoreEventClass, kAEQuitApplication, quit, NULL, false);
    AEInstallEventHandler('BBts', 'echo', echo, NULL, false);
    AEEventHandlerUPP got = NULL;
    SRefCon rc = NULL;
    if (AEGetEventHandler(kCoreEventClass, kAEOpenDocuments, &got, &rc, false) || got != odoc || rc != &app)
        return 1;
    bool sent = false;
    EventRecord ev;
    while (!app.quit && !BBQuitRequested()) {
        if (WaitNextEvent(everyEvent, &ev, 1, NULL) && ev.what == kHighLevelEvent)
            AEProcessAppleEvent(&ev);
        if (app.odoc && app.pdoc && !sent) {
            sent = true;
            ProcessSerialNumber me = { 0, kCurrentProcess };
            AEAddressDesc target;
            AppleEvent e, reply;
            AECreateDesc(typeProcessSerialNumber, &me, sizeof me, &target);
            AECreateAppleEvent('BBts', 'echo', &target, kAutoGenerateReturnID, kAnyTransactionID, &e);
            AEPutParamPtr(&e, keyDirectObject, typeChar, "ping", 4);
            OSErr err = AESend(&e, &reply, kAEWaitReply, kAENormalPriority, kAEDefaultTimeout, NULL, NULL);
            char text[8] = { 0 };
            DescType type;
            Size size = 0;
            if (err || AEGetParamPtr(&reply, keyDirectObject, typeChar, &type, text, 4, &size) || strcmp(text, "pong"))
                return 2;
            AEDisposeDesc(&reply);
            AEDisposeDesc(&e);
            /* To another run by its signature, through the runs' transport:
             * none is running with this one. */
            OSType none = 'zQzQ';
            AEAddressDesc other;
            AECreateDesc(typeApplSignature, &none, sizeof none, &other);
            AECreateAppleEvent(kCoreEventClass, kAEOpenApplication, &other, kAutoGenerateReturnID,
                               kAnyTransactionID, &e);
            app.remote_err = AESend(&e, &reply, kAEWaitReply, kAENormalPriority, 60, NULL, NULL);
            AEDisposeDesc(&e);
            AEDisposeDesc(&other);
            /* and Quit to itself, queued */
            AECreateAppleEvent(kCoreEventClass, kAEQuitApplication, &target, kAutoGenerateReturnID, kAnyTransactionID,
                               &e);
            AESend(&e, NULL, kAENoReply, kAENormalPriority, kAEDefaultTimeout, NULL, NULL);
            AEDisposeDesc(&e);
            AEDisposeDesc(&target);
        }
    }
    AERemoveEventHandler('BBts', 'echo', echo, false);
    if (AEGetEventHandler('BBts', 'echo', &got, &rc, false) == noErr)
        return 4;
    return app.quit ? 3 : 5;
}


/* The test's renderer, called as the SDK's (whose Boolean is bool off
 * Darwin). */
static unsigned char (*test_pdf)(const void *job, const char *path);
static Boolean pdf_host(const void *job, const char *path) { return test_pdf(job, path) != 0; }

const char *sdk_test_application(const char *dir, unsigned char (*pdf)(const void *job, const char *path))
{
    memset(&app, 0, sizeof app);
    app_launched[0] = 0;
    char doc[1100], printed[1100], out[1100];
    snprintf(doc, sizeof doc, "%s/Letter.txt", dir);
    snprintf(printed, sizeof printed, "%s/Report.txt", dir);
    snprintf(out, sizeof out, "%s/printed.pdf", dir);
    FILE *f = fopen(doc, "w");
    CHECK(f);
    fputs("Dear", f);
    fclose(f);
    f = fopen(printed, "w");
    CHECK(f);
    fputs("Figures", f);
    fclose(f);
    test_pdf = pdf;
    BBSetPrintToFileHost(pdf_host);
    char *argv[] = { "NativeApp", "--headless", "--instructions", "200000000", "--open", doc, "--print", printed,
                     "--print-to", out, NULL };
    int result = BBRun(10, argv, app_main);
    BBSetPrintToFileHost(NULL);
    machine_set_launch_handler(NULL, NULL);
    CHECK(result == 3);
    CHECK(app.odoc == 1 && !strcmp(app.opened, "Letter.txt") && app.refcon_ok);
    CHECK(app.pdoc == 1 && app.echo == 1 && app.quit == 1 && app.oapp == 0);
    CHECK(app.launch_ok);
    CHECK(app.remote_err == procNotFound);
    struct stat st;
    CHECK(stat(out, &st) == 0 && st.st_size > 100);
    f = fopen(out, "rb");
    char head[5] = { 0 };
    CHECK(f && fread(head, 1, 4, f) == 4);
    fclose(f);
    CHECK(!strcmp(head, "%PDF"));

    /* Without documents: Open Application; PostScript needs no renderer. */
    memset(&app, 0, sizeof app);
    snprintf(out, sizeof out, "%s/printed.ps", dir);
    char *argv2[] = { "NativeApp", "--headless", "--instructions", "30000000", NULL };
    BBRun(4, argv2, app_main);
    CHECK(app.oapp == 1 && app.odoc == 0);

    /* LaunchApplication's command: a native program as itself, a classic
     * one with Blue Box. */
    char *args[16], exe[1024];
    const char *docs[] = { doc };
    int n = BBLaunchCommand("/bin/ls", docs, 1, true, args, 16, exe, sizeof exe);
    CHECK(n == 5 && !strcmp(args[0], "/bin/ls") && !strcmp(args[1], "--open") && !strcmp(args[2], doc) &&
          !strcmp(args[3], "--headless") && !strcmp(args[4], "--realtime") && !args[5]);
    CHECK(BBIsNativeProgram("/bin/ls") && !BBIsNativeProgram(doc));
    setenv("BLUEBOX", "/opt/bb/bluebox", 1);
    n = BBLaunchCommand(doc, NULL, 0, false, args, 16, exe, sizeof exe);
    unsetenv("BLUEBOX");
    CHECK(n == 3 && !strcmp(args[0], "/opt/bb/bluebox") && !strcmp(args[1], "run") && !strcmp(args[2], doc));
    return NULL;
}

/* ---- MacsBug's break ---- */

const char *sdk_test_debugger_break(void)
{
    BBAttachToMachine();
    attached = true;
    free(machine_debug_take_output());
    machine_debug_script("g");
    machine_debug_break();
    (void)TickCount(); /* the safe point: stops here, the script goes on */
    char *out = machine_debug_take_output();
    CHECK(out && strstr(out, "User break in native code, at TickCount"));
    free(out);
    /* No break asked: no stop. */
    (void)TickCount();
    out = machine_debug_take_output();
    CHECK(!out || !strstr(out, "User break"));
    free(out);
    machine_debug_reset();
    BBDetachFromMachine();
    attached = false;
    return NULL;
}

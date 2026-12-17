/*
 * SFHooks: Standard File's dialogs with the program reaching into them.
 * The same source builds for 68k and PowerPC (PPCSFHooks).
 *
 * It makes a folder "Docs" beside itself (alpha, beta, gamma and "skip
 * me" as TEXT, "picture" as PICT), then asks, in turn:
 *   1. CustomGetFile with its own dialog (DLOG 400: the standard items and
 *      a "Show all" checkbox, item 10), a file filter hiding "skip..."
 *      unless the box is checked, a dialog hook that starts the dialog in
 *      Docs with beta selected (sfHookChangeSelection) and rebuilds the
 *      list when the box is clicked, and a filter counting keys and clicks;
 *   2. CustomPutFile with the standard dialog, a hook and a filter;
 *   3. SFPGetFile and 4. SFPPutFile, the original forms, with hooks.
 * What each gave back is written to "SF Results" beside it, a line each:
 * the reply, the items the hook saw (null events counted apart), and the
 * keys and clicks the filter saw.  The test types and clicks.
 */
#include <Quickdraw.h>
#include <Fonts.h>
#include <Windows.h>
#include <Menus.h>
#include <TextEdit.h>
#include <Dialogs.h>
#include <Files.h>
#include <Events.h>
#include <StandardFile.h>
#include <string.h>

static char out[4096];
static int len;

static void put(const char *s)
{
    while (*s && len < (int)sizeof out - 1)
        out[len++] = *s++;
}

static void putn(long v)
{
    char b[16];
    int i = 15;
    int neg = v < 0;
    unsigned long u = neg ? -v : v;
    b[i] = 0;
    do {
        b[--i] = (char)('0' + u % 10);
        u /= 10;
    } while (u && i > 1);
    if (neg)
        b[--i] = '-';
    put(b + i);
}

static void putp(const unsigned char *p)
{
    int i;
    for (i = 1; i <= p[0]; i++) {
        char c[2];
        c[0] = (char)p[i];
        c[1] = 0;
        put(c);
    }
}

typedef struct {
    short items[96];
    short nitems;
    short nulls, keys, clicks;
    short showAll;
    short vref;
    long docs;
    StandardFileReply *reply;
} State;

static State st;

static void note(short item)
{
    if (item == sfHookNullEvent)
        st.nulls++;
    else if (st.nitems < 96)
        st.items[st.nitems++] = item;
}

static void putItems(void)
{
    int i;
    put(" items");
    for (i = 0; i < st.nitems; i++) {
        put(i ? "," : " ");
        if (st.items[i] >= sfHookCharOffset && st.items[i] < sfHookCharOffset + 256) {
            char c[3];
            c[0] = '\'';
            c[1] = (char)(st.items[i] - sfHookCharOffset);
            c[2] = 0;
            put(c);
        } else {
            putn(st.items[i]);
        }
    }
    put(" nulls");
    put(st.nulls ? ">0" : "=0");
    put(" keys ");
    putn(st.keys);
    put(" clicks ");
    putn(st.clicks);
}

static void reset(void)
{
    memset(st.items, 0, sizeof st.items);
    st.nitems = st.nulls = st.keys = st.clicks = 0;
}

/* System 7's forms */

static pascal Boolean fileFilter(CInfoPBPtr pb, void *data)
{
    State *s = (State *)data;
    unsigned char *n = pb->hFileInfo.ioNamePtr;
    if (pb->hFileInfo.ioFlAttrib & ioDirMask)
        return false;
    return !s->showAll && n && n[0] >= 4 && n[1] == 's' && n[2] == 'k' && n[3] == 'i' && n[4] == 'p';
}

static pascal Boolean modalFilter(DialogPtr d, EventRecord *e, short *item, void *data)
{
    State *s = (State *)data;
    if (GetWRefCon(d) != sfMainDialogRefCon)
        return false;
    if (e->what == keyDown || e->what == autoKey)
        s->keys++;
    else if (e->what == mouseDown)
        s->clicks++;
    return false;
}

static pascal short getHook(short item, DialogPtr d, void *data)
{
    State *s = (State *)data;
    short type;
    Handle h;
    Rect r;
    if (GetWRefCon(d) != sfMainDialogRefCon)
        return item;
    note(item);
    switch (item) {
    case sfHookFirstCall:
        /* Start in Docs with beta chosen. */
        s->reply->sfFile.vRefNum = s->vref;
        s->reply->sfFile.parID = s->docs;
        memcpy(s->reply->sfFile.name, "\pbeta", 5);
        return sfHookChangeSelection;
    case 10: /* Show all */
        GetDialogItem(d, 10, &type, &h, &r);
        s->showAll = !s->showAll;
        SetControlValue((ControlHandle)h, s->showAll);
        return sfHookRebuildList;
    }
    return item;
}

static pascal short putHook(short item, DialogPtr d, void *data)
{
    if (GetWRefCon(d) != sfMainDialogRefCon)
        return item;
    note(item);
    return item;
}

/* The original forms */

static pascal short oldHook(short item, DialogPtr d)
{
    note(item);
    return item;
}

static pascal Boolean oldFilter(DialogPtr d, EventRecord *e, short *item)
{
    if (e->what == keyDown || e->what == autoKey)
        st.keys++;
    else if (e->what == mouseDown)
        st.clicks++;
    return false;
}

static void makeFile(const unsigned char *name, OSType type)
{
    FSSpec spec;
    FSMakeFSSpec(st.vref, st.docs, name, &spec);
    FSpCreate(&spec, 'ttxt', type, 0);
}

int main(void)
{
    StandardFileReply reply;
    SFReply old;
    SFTypeList types;
    FSSpec spec;
    short ref;
    long n, dir;
    Point where;

    InitGraf(&qd.thePort);
    InitFonts();
    InitWindows();
    InitMenus();
    TEInit();
    InitDialogs(NULL);
    InitCursor();

    /* The Docs folder beside the program. */
    HGetVol(NULL, &st.vref, &dir);
    {
        WDPBRec wd;
        memset(&wd, 0, sizeof wd);
        PBHGetVolSync(&wd);
        st.vref = wd.ioWDVRefNum;
        dir = wd.ioWDDirID;
    }
    FSMakeFSSpec(st.vref, dir, "\pDocs", &spec);
    if (FSpDirCreate(&spec, 0, &st.docs) != noErr) {
        CInfoPBRec pb;
        memset(&pb, 0, sizeof pb);
        pb.dirInfo.ioNamePtr = spec.name;
        pb.dirInfo.ioVRefNum = st.vref;
        pb.dirInfo.ioDrDirID = dir;
        PBGetCatInfoSync(&pb);
        st.docs = pb.dirInfo.ioDrDirID;
    }
    makeFile("\palpha", 'TEXT');
    makeFile("\pbeta", 'TEXT');
    makeFile("\pgamma", 'TEXT');
    makeFile("\pskip me", 'TEXT');
    makeFile("\ppicture", 'PICT');
    st.reply = &reply;

    /* 1. CustomGetFile, its own dialog, at (60, 40). */
    types[0] = 'TEXT';
    where.v = 60;
    where.h = 40;
    reset();
    memset(&reply, 0, sizeof reply);
    CustomGetFile(NewFileFilterYDUPP(fileFilter), 1, types, &reply, 400, where, NewDlgHookYDUPP(getHook),
                  NewModalFilterYDUPP(modalFilter), NULL, NULL, &st);
    put("get good ");
    putn(reply.sfGood);
    put(" name ");
    putp(reply.sfFile.name);
    put(" indocs ");
    putn(reply.sfFile.parID == st.docs);
    put(" type ");
    put(reply.sfType == 'TEXT' ? "TEXT" : "?");
    putItems();
    put("\r");

    /* 2. CustomPutFile, the standard dialog, centred. */
    where.v = where.h = -1;
    reset();
    memset(&reply, 0, sizeof reply);
    CustomPutFile("\pSave as:", "\pUntitled", &reply, 0, where, NewDlgHookYDUPP(putHook),
                  NewModalFilterYDUPP(modalFilter), NULL, NULL, &st);
    put("put good ");
    putn(reply.sfGood);
    put(" name ");
    putp(reply.sfFile.name);
    put(" replacing ");
    putn(reply.sfReplacing);
    putItems();
    put("\r");

    /* 3. SFPGetFile and 4. SFPPutFile. */
    where.v = 60;
    where.h = 40;
    reset();
    memset(&old, 0, sizeof old);
    SFPGetFile(where, "\p", NULL, 1, types, NewDlgHookUPP(oldHook), &old, getDlgID, NewModalFilterUPP(oldFilter));
    put("oldget good ");
    putn(old.good);
    put(" name ");
    putp(old.fName);
    putItems();
    put("\r");
    reset();
    memset(&old, 0, sizeof old);
    SFPPutFile(where, "\pSave it as:", "\pOld Save", NewDlgHookUPP(oldHook), &old, putDlgID,
               NewModalFilterUPP(oldFilter));
    put("oldput good ");
    putn(old.good);
    put(" name ");
    putp(old.fName);
    putItems();
    put("\r");

    FSMakeFSSpec(st.vref, dir, "\pSF Results", &spec);
    FSpDelete(&spec);
    FSpCreate(&spec, 'ttxt', 'TEXT', 0);
    if (FSpOpenDF(&spec, fsRdWrPerm, &ref) == noErr) {
        n = len;
        FSWrite(ref, &n, out);
        FSClose(ref);
    }
    return 0;
}

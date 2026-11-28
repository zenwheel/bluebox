/*
 * Navigation Services' callback records (docs/SDK.md), whose host structs
 * are BlueBoxSDK.h's: a NavCBRec (its event a pointer to an EventRecord,
 * given to the procedure as a host copy) and a NavFileOrFolderInfo (a
 * union of a file's and a folder's).  The layouts are the definitions'
 * (sdk_layouts_gen.h).
 */
#include <string.h>

#include "sdk_internal.h"
#include "sdk_layouts_gen.h"

static void rect_get(gaddr g, Rect *r)
{
    r->top = (short)rd16(g), r->left = (short)rd16(g + 2), r->bottom = (short)rd16(g + 4), r->right = (short)rd16(g + 6);
}

static void rect_put(gaddr g, const Rect *r)
{
    wr16(g, (uint16_t)r->top), wr16(g + 2, (uint16_t)r->left), wr16(g + 4, (uint16_t)r->bottom);
    wr16(g + 6, (uint16_t)r->right);
}

/* The events the procedures are shown, one for each callback in progress
 * (they nest only as deep as dialogs do). */
enum { EVENTS = 8 };
static EventRecord events[EVENTS];
static int next_event;

void get_NavCBRec(gaddr g, NavCBRec *n)
{
    memset(n, 0, sizeof *n);
    n->version = rd16(g + NavCBRec_g_version);
    n->context = (NavContext)SDK_N(rd32(g + NavCBRec_g_context));
    n->window = (WindowRef)SDK_N(rd32(g + NavCBRec_g_window));
    rect_get(g + NavCBRec_g_customRect, &n->customRect);
    rect_get(g + NavCBRec_g_previewRect, &n->previewRect);
    gaddr ev = rd32(g + NavCBRec_g_eventData);
    if (ev) {
        EventRecord *e = &events[next_event++ % EVENTS];
        sdk_get_EventRecord(ev, e);
        n->eventData.eventDataParms.event = e;
    }
    n->eventData.itemHit = (SInt16)rd16(g + NavCBRec_g_eventData + 4);
    n->userAction = rd32(g + NavCBRec_g_userAction);
}

/* What a procedure may change: the custom area it asks for (kNavCBCustomize)
 * and the item. */
void put_NavCBRec(gaddr g, const NavCBRec *n)
{
    rect_put(g + NavCBRec_g_customRect, &n->customRect);
    rect_put(g + NavCBRec_g_previewRect, &n->previewRect);
    wr16(g + NavCBRec_g_eventData + 4, (uint16_t)n->eventData.itemHit);
}

#define F(name) NavFileOrFolderInfo_g_fileAndFolder_fileInfo_##name
#define D(name) NavFileOrFolderInfo_g_fileAndFolder_folderInfo_##name

void get_NavFileOrFolderInfo(gaddr g, NavFileOrFolderInfo *n)
{
    memset(n, 0, sizeof *n);
    n->version = rd16(g + NavFileOrFolderInfo_g_version);
    n->isFolder = rd8(g + NavFileOrFolderInfo_g_isFolder) ? true : false;
    n->visible = rd8(g + NavFileOrFolderInfo_g_visible) ? true : false;
    n->creationDate = rd32(g + NavFileOrFolderInfo_g_creationDate);
    n->modificationDate = rd32(g + NavFileOrFolderInfo_g_modificationDate);
    if (n->isFolder) {
        n->fileAndFolder.folderInfo.shareable = rd8(g + D(shareable));
        n->fileAndFolder.folderInfo.sharePoint = rd8(g + D(sharePoint));
        n->fileAndFolder.folderInfo.mounted = rd8(g + D(mounted));
        n->fileAndFolder.folderInfo.readable = rd8(g + D(readable));
        n->fileAndFolder.folderInfo.writeable = rd8(g + D(writeable));
        n->fileAndFolder.folderInfo.numberOfFiles = rd32(g + D(numberOfFiles));
        sdk_get_DInfo(g + D(finderDInfo), &n->fileAndFolder.folderInfo.finderDInfo);
        sdk_get_DXInfo(g + D(finderDXInfo), &n->fileAndFolder.folderInfo.finderDXInfo);
        n->fileAndFolder.folderInfo.folderType = rd32(g + D(folderType));
        n->fileAndFolder.folderInfo.folderCreator = rd32(g + D(folderCreator));
    } else {
        n->fileAndFolder.fileInfo.locked = rd8(g + F(locked));
        n->fileAndFolder.fileInfo.resourceOpen = rd8(g + F(resourceOpen));
        n->fileAndFolder.fileInfo.dataOpen = rd8(g + F(dataOpen));
        n->fileAndFolder.fileInfo.dataSize = rd32(g + F(dataSize));
        n->fileAndFolder.fileInfo.resourceSize = rd32(g + F(resourceSize));
        sdk_get_FInfo(g + F(finderInfo), &n->fileAndFolder.fileInfo.finderInfo);
        sdk_get_FXInfo(g + F(finderXInfo), &n->fileAndFolder.fileInfo.finderXInfo);
    }
}

/* (an object filter's information is only read) */
void put_NavFileOrFolderInfo(gaddr g, const NavFileOrFolderInfo *n)
{
    (void)g;
    (void)n;
}

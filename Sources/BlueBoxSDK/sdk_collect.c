/*
 * The Collection Manager for native programs (docs/SDK.md): a collection is
 * the Toolbox's (gx.c), behind a reference; an item's data are bytes the
 * program gives and gets, copied.  Hand-written, as the calls pass sizes
 * both ways.  CreateCustomControl's initData is one of these.
 */
#include "sdk_internal.h"

Collection NewCollection(void)
{
    sdk_frame f;
    sdk_enter(&f, "NewCollection");
    gaddr c = tb_NewCollection();
    sdk_leave(&f);
    return (Collection)SDK_N(c);
}

void DisposeCollection(Collection c)
{
    if (!c)
        return;
    sdk_frame f;
    sdk_enter(&f, "DisposeCollection");
    tb_DisposeCollection(SDK_G(c));
    sdk_leave(&f);
}

Collection CloneCollection(Collection c)
{
    sdk_frame f;
    sdk_enter(&f, "CloneCollection");
    gaddr n = tb_CloneCollection(SDK_G(c));
    sdk_leave(&f);
    return (Collection)SDK_N(n);
}

SInt32 CountCollectionItems(Collection c)
{
    sdk_frame f;
    sdk_enter(&f, "CountCollectionItems");
    SInt32 n = tb_CountCollectionItems(SDK_G(c));
    sdk_leave(&f);
    return n;
}

OSErr AddCollectionItem(Collection c, OSType tag, SInt32 id, SInt32 itemSize, const void *itemData)
{
    sdk_frame f;
    sdk_enter(&f, "AddCollectionItem");
    gaddr d = itemData && itemSize > 0 ? sdk_buf_in(&f, itemData, (size_t)itemSize) : 0;
    OSErr err = (OSErr)tb_AddCollectionItem(SDK_G(c), (int32_t)tag, id, itemSize, d);
    sdk_leave(&f);
    return err;
}

/* The item's data into the program's buffer (up to *itemSize bytes when
 * there is one), its size back. */
static void item_out(sdk_frame *f, SInt32 *itemSize, void *itemData, gaddr gs, gaddr gd)
{
    (void)f;
    SInt32 size = (SInt32)rd32(gs);
    SInt32 room = itemSize ? *itemSize : 0;
    if (itemData && gd && room > 0)
        gget(itemData, gd, (uint32_t)(size < room ? size : room));
    if (itemSize)
        *itemSize = size;
}

OSErr GetCollectionItem(Collection c, OSType tag, SInt32 id, SInt32 *itemSize, void *itemData)
{
    sdk_frame f;
    sdk_enter(&f, "GetCollectionItem");
    SInt32 room = itemData && itemSize && *itemSize > 0 ? *itemSize : 0;
    gaddr gs = sdk_alloc(&f, 4), gd = room ? sdk_alloc(&f, (size_t)room) : 0;
    wr32(gs, (uint32_t)room);
    OSErr err = (OSErr)tb_GetCollectionItem(SDK_G(c), (int32_t)tag, id, itemSize || itemData ? gs : 0, gd);
    if (!err)
        item_out(&f, itemSize, itemData, gs, gd);
    sdk_leave(&f);
    return err;
}

OSErr RemoveCollectionItem(Collection c, OSType tag, SInt32 id)
{
    sdk_frame f;
    sdk_enter(&f, "RemoveCollectionItem");
    OSErr err = (OSErr)tb_RemoveCollectionItem(SDK_G(c), (int32_t)tag, id);
    sdk_leave(&f);
    return err;
}

OSErr GetCollectionItemInfo(Collection c, OSType tag, SInt32 id, SInt32 *index, SInt32 *itemSize, SInt32 *attributes)
{
    sdk_frame f;
    sdk_enter(&f, "GetCollectionItemInfo");
    gaddr g = sdk_alloc(&f, 12);
    OSErr err = (OSErr)tb_GetCollectionItemInfo(SDK_G(c), (int32_t)tag, id, g, g + 4, g + 8);
    if (!err) {
        if (index)
            *index = (SInt32)rd32(g);
        if (itemSize)
            *itemSize = (SInt32)rd32(g + 4);
        if (attributes)
            *attributes = (SInt32)rd32(g + 8);
    }
    sdk_leave(&f);
    return err;
}

OSErr GetIndexedCollectionItem(Collection c, SInt32 index, SInt32 *itemSize, void *itemData)
{
    sdk_frame f;
    sdk_enter(&f, "GetIndexedCollectionItem");
    SInt32 room = itemData && itemSize && *itemSize > 0 ? *itemSize : 0;
    gaddr gs = sdk_alloc(&f, 4), gd = room ? sdk_alloc(&f, (size_t)room) : 0;
    wr32(gs, (uint32_t)room);
    OSErr err = (OSErr)tb_GetIndexedCollectionItem(SDK_G(c), index, itemSize || itemData ? gs : 0, gd);
    if (!err)
        item_out(&f, itemSize, itemData, gs, gd);
    sdk_leave(&f);
    return err;
}

OSErr GetIndexedCollectionItemInfo(Collection c, SInt32 index, OSType *tag, SInt32 *id, SInt32 *itemSize,
                                   SInt32 *attributes)
{
    sdk_frame f;
    sdk_enter(&f, "GetIndexedCollectionItemInfo");
    gaddr g = sdk_alloc(&f, 16);
    OSErr err = (OSErr)tb_GetIndexedCollectionItemInfo(SDK_G(c), index, g, g + 4, g + 8, g + 12);
    if (!err) {
        if (tag)
            *tag = rd32(g);
        if (id)
            *id = (SInt32)rd32(g + 4);
        if (itemSize)
            *itemSize = (SInt32)rd32(g + 8);
        if (attributes)
            *attributes = (SInt32)rd32(g + 12);
    }
    sdk_leave(&f);
    return err;
}

OSErr ReplaceIndexedCollectionItem(Collection c, SInt32 index, SInt32 itemSize, const void *itemData)
{
    sdk_frame f;
    sdk_enter(&f, "ReplaceIndexedCollectionItem");
    gaddr d = itemData && itemSize > 0 ? sdk_buf_in(&f, itemData, (size_t)itemSize) : 0;
    OSErr err = (OSErr)tb_ReplaceIndexedCollectionItem(SDK_G(c), index, itemSize, d);
    sdk_leave(&f);
    return err;
}

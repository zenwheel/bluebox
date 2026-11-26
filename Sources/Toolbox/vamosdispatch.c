/*
 * OSDispatch selectors the archive walk found programs calling that no
 * header names (Generators/defs/vamosdispatch.yaml).  Blue Box does not
 * know what the Process Manager did for them; $13, $17, $2B and $5A are worked out
 * from their callers ($64 is FindWindow), the others answer as a call with nothing to do: no
 * error, nil, false.
 */
#include "tb_internal.h"

enum { procNotFound = -600 };

/* $13: the current process's number, which PowerStation takes for the
 * ioWDProcID of its own working directories. */
int16_t tb_OSDispatch13(void) { return (int16_t)process_our_psn(); }

/* $17: a task's information by its number in GetActiveTaskInfo's list,
 * which lists this program alone as task 1.  Of the 80 bytes, what is
 * known is what PowerStation's Show Memory Usage reads (and divides by,
 * so the task must be found): $1E the partition's free bytes, the stack's
 * space counted in, $2A the partition's size and $2E the name. */
int32_t tb_OSDispatch17(int16_t task, gaddr info)
{
    if (task != 1 || !info)
        return procNotFound;
    gmemset(info, 0, 80);
    uint32_t zone = rd32(LM_ApplZone), top = rd32(LM_BufPtr);
    uint32_t stack = rd32(LM_CurStackBase) - rd32(LM_ApplLimit);
    wr32(info + 0x1E, (uint32_t)tb_FreeMem(false) + stack);
    wr32(info + 0x2A, top > zone ? top - zone : 0);
    gmemcpy(info + 0x2E, LM_CurApName, (uint32_t)(rd8(LM_CurApName) & 31) + 1);
    wr8(info + 0x2E, rd8(LM_CurApName) & 31);
    return noErr;
}

void tb_OSDispatch28(int32_t a, int32_t b, int16_t c)
{
    (void)a;
    (void)b;
    (void)c;
}

/* Virtual walks its windows with it: starting from nil it gets each
 * window in turn (it reads each one's refCon as its own record, so the
 * program's own windows), nil at the end. */
int32_t tb_OSDispatch2B(int32_t a, int8_t b)
{
    (void)b;
    return a ? (int32_t)rd32((gaddr)a + WindowRecord_nextWindow_off) : (int32_t)rd32(LM_WindowList);
}

int8_t tb_OSDispatch55(int32_t a)
{
    (void)a;
    return 0;
}

/* $5A makes a window.  NotePad Deluxe, which has no other way to make
 * its windows, stops with "the memory is out" (-108) when it answers nil,
 * and MACAST and MacAMP use it the same way.  What they push is NewWindow's
 * arguments without the storage (the bounds, an empty title, visible,
 * procID, behind -1, goAway, refCon), then a routine descriptor and a long
 * of 0.  The descriptor is left unused: the window has its procID's
 * definition. */
gaddr tb_OSDispatch5A(gaddr bounds, gaddr title, int8_t visible, int16_t procID, gaddr behind, int8_t goAway,
                      int32_t refCon, gaddr proc, int32_t flags)
{
    (void)proc;
    (void)flags;
    return tb_NewWindow(0, bounds, title, visible, procID, behind, goAway, refCon);
}

/* $64 takes FindWindow's arguments and gives its result: MACAST and MacAMP
 * pass the point and the place for the window, and take a part code. */
int16_t tb_OSDispatch64(uint32_t thePoint, gaddr theWindow)
{
    return tb_FindWindow(thePoint, theWindow);
}

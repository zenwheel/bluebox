/*
 * The native SDK's Memory Manager (docs/SDK.md): the program's pointers and
 * handles are host memory, with 64-bit sizes.  A Handle points at the
 * first field of a master pointer record of its own, which never moves;
 * its data is malloc'd and moves when it grows, unless the handle is
 * locked.  Purgeable handles are never purged.
 */
#include <stdlib.h>
#include <string.h>

#include "sdk_internal.h"

static OSErr mem_err;

OSErr MemError(void) { return mem_err; }

/* A pointer's size is kept in a header before it. */
typedef struct {
    Size size;
    uint64_t magic;
} ptr_head;
enum { PTR_MAGIC = 0x4242505452ull };

static Ptr new_ptr(Size n, bool clear)
{
    if (n < 0) {
        mem_err = memFullErr;
        return NULL;
    }
    ptr_head *h = clear ? calloc(1, sizeof *h + (size_t)n) : malloc(sizeof *h + (size_t)n);
    if (!h) {
        mem_err = memFullErr;
        return NULL;
    }
    h->size = n;
    h->magic = PTR_MAGIC;
    mem_err = noErr;
    return (Ptr)(h + 1);
}

static ptr_head *ptr_of(Ptr p)
{
    if (!p)
        return NULL;
    ptr_head *h = (ptr_head *)p - 1;
    return h->magic == PTR_MAGIC ? h : NULL;
}

Ptr NewPtr(Size n) { return new_ptr(n, false); }
Ptr NewPtrClear(Size n) { return new_ptr(n, true); }

void DisposePtr(Ptr p)
{
    ptr_head *h = ptr_of(p);
    mem_err = p && !h ? paramErr : noErr;
    if (h) {
        h->magic = 0;
        free(h);
    }
}

Size GetPtrSize(Ptr p)
{
    ptr_head *h = ptr_of(p);
    mem_err = h ? noErr : nilHandleErr;
    return h ? h->size : 0;
}

/* A pointer never moves: it can shrink, and grow only where realloc
 * leaves it. */
void SetPtrSize(Ptr p, Size n)
{
    ptr_head *h = ptr_of(p);
    if (!h || n < 0) {
        mem_err = h ? memFullErr : nilHandleErr;
        return;
    }
    if (n <= h->size) {
        h->size = n;
        mem_err = noErr;
        return;
    }
    mem_err = memFullErr;
}

/* ---- Handles ---- */

typedef struct master {
    Ptr data;  /* the master pointer: a Handle points here */
    Size size, cap;
    uint64_t magic;
    SInt8 state; /* HGetState's bits: 0x80 locked, 0x40 purgeable, 0x20 resource */
    struct master *prev, *next; /* every handle, for sdk_handle_holding */
} master;
static master *masters;

static void link_master(master *m)
{
    m->next = masters;
    if (masters)
        masters->prev = m;
    masters = m;
}

static void unlink_master(master *m)
{
    if (m->prev)
        m->prev->next = m->next;
    else
        masters = m->next;
    if (m->next)
        m->next->prev = m->prev;
}

/* The handle whose data holds p (a pointer the program made into a
 * handle's data: a sound header in a 'snd '), or NULL. */
Handle sdk_handle_holding(const void *p)
{
    for (master *m = masters; m; m = m->next)
        if (m->data && (const char *)p >= m->data && (const char *)p < m->data + m->size)
            return &m->data;
    return NULL;
}
enum { HANDLE_MAGIC = 0x424248444cull, LOCKED = 0x80, PURGEABLE = 0x40 };

static master *master_of(Handle h)
{
    if (!h)
        return NULL;
    master *m = (master *)h;
    return m->magic == HANDLE_MAGIC ? m : NULL;
}

static Handle new_handle(Size n, bool clear)
{
    if (n < 0) {
        mem_err = memFullErr;
        return NULL;
    }
    master *m = calloc(1, sizeof *m);
    if (!m) {
        mem_err = memFullErr;
        return NULL;
    }
    m->magic = HANDLE_MAGIC;
    m->size = m->cap = n;
    m->data = clear ? calloc(1, n ? (size_t)n : 1) : malloc(n ? (size_t)n : 1);
    if (!m->data) {
        free(m);
        mem_err = memFullErr;
        return NULL;
    }
    link_master(m);
    mem_err = noErr;
    return &m->data;
}

Handle NewHandle(Size n) { return new_handle(n, false); }
Handle NewHandleClear(Size n) { return new_handle(n, true); }

Handle NewEmptyHandle(void)
{
    master *m = calloc(1, sizeof *m);
    if (!m) {
        mem_err = memFullErr;
        return NULL;
    }
    m->magic = HANDLE_MAGIC;
    link_master(m);
    mem_err = noErr;
    return &m->data;
}

void DisposeHandle(Handle h)
{
    master *m = master_of(h);
    mem_err = h && !m ? nilHandleErr : noErr;
    if (!m)
        return;
    free(m->data);
    m->magic = 0;
    unlink_master(m);
    free(m);
}

Size GetHandleSize(Handle h)
{
    master *m = master_of(h);
    mem_err = m ? noErr : nilHandleErr;
    return m && m->data ? m->size : 0;
}

void SetHandleSize(Handle h, Size n)
{
    master *m = master_of(h);
    if (!m || n < 0) {
        mem_err = m ? memFullErr : nilHandleErr;
        return;
    }
    if (n <= m->cap && m->data) {
        m->size = n;
        mem_err = noErr;
        return;
    }
    /* Growing may move the data: not while it is locked. */
    if (m->state & LOCKED) {
        mem_err = memLockedErr;
        return;
    }
    Ptr d = realloc(m->data, n ? (size_t)n : 1);
    if (!d) {
        mem_err = memFullErr;
        return;
    }
    m->data = d;
    m->size = m->cap = n;
    mem_err = noErr;
}

void EmptyHandle(Handle h)
{
    master *m = master_of(h);
    if (!m) {
        mem_err = nilHandleErr;
        return;
    }
    if (m->state & LOCKED) {
        mem_err = memLockedErr;
        return;
    }
    free(m->data);
    m->data = NULL;
    m->size = m->cap = 0;
    mem_err = noErr;
}

void ReallocateHandle(Handle h, Size n)
{
    master *m = master_of(h);
    if (!m || n < 0) {
        mem_err = m ? memFullErr : nilHandleErr;
        return;
    }
    if (m->state & LOCKED) {
        mem_err = memLockedErr;
        return;
    }
    Ptr d = malloc(n ? (size_t)n : 1);
    if (!d) {
        mem_err = memFullErr;
        return;
    }
    free(m->data);
    m->data = d;
    m->size = m->cap = n;
    mem_err = noErr;
}

static void set_bits(Handle h, SInt8 set, SInt8 clear)
{
    master *m = master_of(h);
    mem_err = m ? noErr : nilHandleErr;
    if (m)
        m->state = (SInt8)((m->state | set) & ~clear);
}

void HLock(Handle h) { set_bits(h, (SInt8)LOCKED, 0); }
void HUnlock(Handle h) { set_bits(h, 0, (SInt8)LOCKED); }
void HPurge(Handle h) { set_bits(h, PURGEABLE, 0); }
void HNoPurge(Handle h) { set_bits(h, 0, PURGEABLE); }
void HLockHi(Handle h) { HLock(h); }
void MoveHHi(Handle h) { set_bits(h, 0, 0); }

SInt8 HGetState(Handle h)
{
    master *m = master_of(h);
    mem_err = m ? noErr : nilHandleErr;
    return m ? m->state : 0;
}

void HSetState(Handle h, SInt8 flags)
{
    master *m = master_of(h);
    mem_err = m ? noErr : nilHandleErr;
    if (m)
        m->state = flags;
}

OSErr HandToHand(Handle *hp)
{
    Size n = hp ? GetHandleSize(*hp) : 0;
    if (!hp || mem_err)
        return mem_err = nilHandleErr;
    Handle c = NewHandle(n);
    if (!c)
        return mem_err;
    memcpy(*c, **hp, (size_t)n);
    *hp = c;
    return mem_err = noErr;
}

OSErr PtrToHand(const void *src, Handle *dst, long n)
{
    *dst = NewHandle(n);
    if (!*dst)
        return mem_err;
    memcpy(**dst, src, (size_t)n);
    return noErr;
}

OSErr PtrToXHand(const void *src, Handle dst, long n)
{
    SetHandleSize(dst, n);
    if (mem_err)
        return mem_err;
    memcpy(*dst, src, (size_t)n);
    return noErr;
}

OSErr HandAndHand(Handle a, Handle b)
{
    Size na = GetHandleSize(a);
    if (mem_err)
        return mem_err;
    Size nb = GetHandleSize(b);
    if (mem_err)
        return mem_err;
    SetHandleSize(b, nb + na);
    if (mem_err)
        return mem_err;
    memcpy(*b + nb, *a, (size_t)na);
    return noErr;
}

OSErr PtrAndHand(const void *p, Handle h, long n)
{
    Size nh = GetHandleSize(h);
    if (mem_err)
        return mem_err;
    SetHandleSize(h, nh + n);
    if (mem_err)
        return mem_err;
    memcpy(*h + nh, p, (size_t)n);
    return noErr;
}

void BlockMove(const void *src, void *dst, Size n)
{
    if (n > 0)
        memmove(dst, src, (size_t)n);
}

void BlockMoveData(const void *src, void *dst, Size n) { BlockMove(src, dst, n); }

/* What a program sizing a cache by these sees: plenty, and no more than
 * a long holds where long is 32 bits. */
long FreeMem(void) { return 0x40000000L; }

long MaxMem(Size *grow)
{
    if (grow)
        *grow = 0;
    return 0x40000000L;
}

void MaxApplZone(void) {}
void MoreMasters(void) {}

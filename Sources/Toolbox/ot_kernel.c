/*
 * Open Transport's STREAMS kernel (OTKernelLib, OTKernelUtilLib): message
 * blocks and queues in the guest's memory, the STREAMS utilities modules
 * call (allocb ... qreply, flow control, service procedures, bufcall and
 * timeout), Mentat's helpers (mi_open_comm, the mi_timer calls, mi_mpprintf,
 * the TPI message builders), and third-party STREAMS modules and drivers:
 * a library "OTModl$<name>" (in the Extensions folder, or beside the
 * program as its installer left it) loaded when a stream first uses the
 * module, its GetOT<name>InstallInfo (or GetOTInstallInfo) asked for the
 * streamtab, Init<name>StreamModule (or InitStreamModule) called first and
 * Terminate... when its last stream closes.
 *
 * The layouts are Open Transport's (OpenTptModule.h), checked against the
 * modules in the archive (OTModl$Proxy, the OTSessionWatcher and
 * StreamWatcher modules): msgb 28 bytes (b_datap at 20, b_band at 24),
 * datab 28 (db_ref at 12, db_type at 13), queue_t 64 (q_ptr at 20, q_flag
 * a short at 48, QREADR 1), queues in pairs, read queue first, so that the
 * RD, WR and OTHERQ macros work.  iocblk, copyreq and copyresp are System V
 * Release 4's.  Guessed where the modules didn't show it: the q_flag bits
 * other than QREADR, dev_t's minor number (the low 18 bits), where mi_timer
 * delivers an expired timer (the queue's put routine), the Mentat TPI
 * builders' argument order, and mi_open_comm's per-stream header.
 *
 * A raw stream (ot_streams.c) gets a kernel chain when a module of the
 * program's is pushed on it, or when it is opened on such a driver: a
 * queue pair for the stream head, the modules' pairs, and a pair for the
 * driver, whose routines are ours (native transition vectors) when the
 * driver is one of Open Transport's.  Messages then go through the
 * modules' put routines as in Open Transport; a stream without one keeps
 * the head's own path.  Service routines, bufcalls, timeouts and
 * mi_timers run when the call that queued them is done (deferred task
 * time) and when Open Transport polls.
 *
 * The state here is guest memory and plain numbers (the queue pairs' and
 * messages' guest addresses), so a hibernated program's streams resume.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aslm.h"
#include "machine.h"
#include "ot_internal.h"
#include "ppc_bridge.h"
#include "tb_internal.h"

void machine_pass_tick(void); /* trap.c */

#define R(n) (c->gpr[3 + (n)])
#define RETURN(v) do { c->gpr[3] = (uint32_t)(v); c->pc = c->lr; } while (0)

/* ---- Layouts ---- */

enum { /* msgb */
    B_NEXT = 0, B_PREV = 4, B_CONT = 8, B_RPTR = 12, B_WPTR = 16, B_DATAP = 20, B_BAND = 24, B_FLAG = 26,
    MSGB_SIZE = 28,
};
enum { /* datab */
    DB_FRTNP = 0, DB_BASE = 4, DB_LIM = 8, DB_REF = 12, DB_TYPE = 13, DB_SIZE = 16, DATAB_SIZE = 28,
};
enum { /* queue_t */
    Q_QINFO = 0, Q_FIRST = 4, Q_LAST = 8, Q_NEXT = 12, Q_LINK = 16, Q_PTR = 20, Q_COUNT = 24, Q_MINPSZ = 28,
    Q_MAXPSZ = 32, Q_HIWAT = 36, Q_LOWAT = 40, Q_BANDP = 44, Q_FLAG = 48, Q_NBAND = 50, QUEUE_SIZE = 64,
};
enum { /* q_flag */
    QREADR = 0x0001, QENAB = 0x0002, QWANTR = 0x0004, QWANTW = 0x0008, QFULL = 0x0010, QNOENB = 0x0020,
    QUSE = 0x0040,
};
enum { QI_PUTP = 0, QI_SRVP = 4, QI_QOPEN = 8, QI_QCLOSE = 12, QI_QADMIN = 16, QI_MINFO = 20, QINIT_SIZE = 28 };
enum { MI_IDNUM = 0, MI_IDNAME = 4, MI_MINPSZ = 8, MI_MAXPSZ = 12, MI_HIWAT = 16, MI_LOWAT = 20, MINFO_SIZE = 24 };
enum { ST_RDINIT = 0, ST_WRINIT = 4, ST_MUXRINIT = 8, ST_MUXWINIT = 12 };
enum { II_STR = 0, II_FLAGS = 4, II_SQLVL = 8, II_BUDDY = 12, II_REF_LOAD = 16, II_REF_COUNT = 20 };
enum { kOTModIsDriver = 0x1, kOTModIsModule = 0x2 };
enum { /* iocblk, copyreq, copyresp */
    IOC_CMD = 0, IOC_CR = 4, IOC_ID = 8, IOC_COUNT = 12, IOC_ERROR = 16, IOC_RVAL = 20, IOCBLK_SIZE = 40,
    CQ_ADDR = 12, CQ_SIZE = 16, CQ_FLAG = 20, CQ_PRIVATE = 24, COPYREQ_SIZE = 44,
    CP_RVAL = 12, CP_PRIVATE = 24, COPYRESP_SIZE = 44,
};
enum { TRANSPARENT = 0xFFFFFFFFu };
enum {
    M_DATA = 0x00, M_PROTO = 0x01, M_BREAK = 0x08, M_PASSFP = 0x09, M_SIG = 0x0B, M_DELAY = 0x0C, M_CTL = 0x0D,
    M_IOCTL = 0x0E, M_SETOPTS = 0x10, M_RSE = 0x11, QPCTL = 0x80, M_IOCACK = 0x81, M_IOCNAK = 0x82,
    M_PCPROTO = 0x83, M_PCSIG = 0x84, M_READ = 0x85, M_FLUSH = 0x86, M_STOP = 0x87, M_START = 0x88,
    M_HANGUP = 0x89, M_ERROR = 0x8A, M_COPYIN = 0x8B, M_COPYOUT = 0x8C, M_IOCDATA = 0x8D, M_PCRSE = 0x8E,
    M_STOPI = 0x8F, M_STARTI = 0x90,
};
enum { FLUSHR = 1, FLUSHW = 2, FLUSHRW = 3, FLUSHBAND = 4, FLUSHDATA = 0, FLUSHALL = 1 };
enum { MODOPEN = 1, CLONEOPEN = 2 };
enum { I_LINK = 0x410C, I_UNLINK = 0x410D, I_PLINK = 0x411D, I_PUNLINK = 0x411E };
enum { QHIWAT = 0, QLOWAT, QMAXPSZ, QMINPSZ, QCOUNT, QFIRST, QLAST, QFLAG, QBAD };

/* Unix errors as Open Transport reports them: -3199 - errno. */
#define OT_ERRNO(e) (-3199 - (int32_t)(e))
enum { K_ENXIO = 6, K_EAGAIN = 11, K_ENOMEM = 12, K_EBUSY = 16, K_EINVAL = 22, K_ETIME = 71, K_ENOSR = 72 };

static uint32_t gb(gaddr q) { return rd16(q + Q_FLAG); }
static void setf(gaddr q, uint32_t f) { wr16(q + Q_FLAG, (uint16_t)(gb(q) | f)); }
static void clrf(gaddr q, uint32_t f) { wr16(q + Q_FLAG, (uint16_t)(gb(q) & ~f)); }
static gaddr OTHERQ(gaddr q) { return (gb(q) & QREADR) ? q + QUEUE_SIZE : q - QUEUE_SIZE; }
static gaddr RD(gaddr q) { return (gb(q) & QREADR) ? q : q - QUEUE_SIZE; }
static gaddr WR(gaddr q) { return (gb(q) & QREADR) ? q + QUEUE_SIZE : q; }
static uint8_t mtype(gaddr mp) { return rd8(rd32(mp + B_DATAP) + DB_TYPE); }
static void set_mtype(gaddr mp, uint8_t t) { wr8(rd32(mp + B_DATAP) + DB_TYPE, t); }
static uint32_t blen(gaddr mp) { return rd32(mp + B_WPTR) - rd32(mp + B_RPTR); }
static gaddr kalloc(uint32_t n) { return tb_NewPtr((int32_t)n, true, true); }

/* ---- Messages ---- */

static gaddr k_allocb(uint32_t size)
{
    if (size > 0x100000)
        return 0;
    gaddr mp = kalloc(MSGB_SIZE);
    gaddr db = mp ? kalloc(DATAB_SIZE + (size ? size : 4)) : 0;
    if (!db) {
        if (mp)
            tb_DisposePtr(mp);
        return 0;
    }
    gaddr base = db + DATAB_SIZE;
    wr32(db + DB_BASE, base);
    wr32(db + DB_LIM, base + size);
    wr8(db + DB_REF, 1);
    wr8(db + DB_TYPE, M_DATA);
    wr32(db + DB_SIZE, size);
    wr32(mp + B_DATAP, db);
    wr32(mp + B_RPTR, base);
    wr32(mp + B_WPTR, base);
    return mp;
}

/* esballoc(base, size, pri, frtn): a message over the caller's buffer, its
 * free routine (free_rtn: free_func, free_arg) called when the last
 * reference goes. */
static gaddr k_esballoc(gaddr base, uint32_t size, gaddr frtn)
{
    gaddr mp = kalloc(MSGB_SIZE);
    gaddr db = mp ? kalloc(DATAB_SIZE) : 0;
    if (!db) {
        if (mp)
            tb_DisposePtr(mp);
        return 0;
    }
    wr32(db + DB_FRTNP, frtn);
    wr32(db + DB_BASE, base);
    wr32(db + DB_LIM, base + size);
    wr8(db + DB_REF, 1);
    wr8(db + DB_TYPE, M_DATA);
    wr32(db + DB_SIZE, size);
    wr32(mp + B_DATAP, db);
    wr32(mp + B_RPTR, base);
    wr32(mp + B_WPTR, base);
    return mp;
}

/* A routine of a module's: a PowerPC one's transition vector, or 68k code
 * (a 68k Mac's module, loaded by the Shared Library Manager), called as
 * C. */
static uint32_t kcall(gaddr proc, const uint32_t *args, int n)
{
    if (aslm_is_code68(proc))
        return aslm_call68(proc, n, args);
    return ppc_call(proc, args, n);
}

static void k_freeb(gaddr mp)
{
    if (!mp)
        return;
    gaddr db = rd32(mp + B_DATAP);
    if (db) {
        uint8_t ref = rd8(db + DB_REF);
        if (ref > 1) {
            wr8(db + DB_REF, (uint8_t)(ref - 1));
        } else {
            gaddr frtn = rd32(db + DB_FRTNP);
            if (frtn && rd32(frtn)) {
                uint32_t arg = rd32(frtn + 4);
                kcall(rd32(frtn), &arg, 1);
            }
            tb_DisposePtr(db);
        }
    }
    tb_DisposePtr(mp);
}

static void k_freemsg(gaddr mp)
{
    for (int guard = 0; mp && guard < 100000; guard++) {
        gaddr next = rd32(mp + B_CONT);
        k_freeb(mp);
        mp = next;
    }
}

static gaddr k_dupb(gaddr bp)
{
    gaddr db = rd32(bp + B_DATAP);
    if (rd8(db + DB_REF) == 255)
        return 0;
    gaddr mp = kalloc(MSGB_SIZE);
    if (!mp)
        return 0;
    wr8(db + DB_REF, (uint8_t)(rd8(db + DB_REF) + 1));
    wr32(mp + B_DATAP, db);
    wr32(mp + B_RPTR, rd32(bp + B_RPTR));
    wr32(mp + B_WPTR, rd32(bp + B_WPTR));
    wr8(mp + B_BAND, rd8(bp + B_BAND));
    wr16(mp + B_FLAG, rd16(bp + B_FLAG));
    return mp;
}

static gaddr k_dupmsg(gaddr bp)
{
    gaddr head = 0, last = 0;
    for (; bp; bp = rd32(bp + B_CONT)) {
        gaddr n = k_dupb(bp);
        if (!n) {
            k_freemsg(head);
            return 0;
        }
        if (last)
            wr32(last + B_CONT, n);
        else
            head = n;
        last = n;
    }
    return head;
}

static gaddr k_copyb(gaddr bp)
{
    gaddr db = rd32(bp + B_DATAP);
    gaddr base = rd32(db + DB_BASE);
    uint32_t size = rd32(db + DB_LIM) - base;
    gaddr mp = k_allocb(size);
    if (!mp)
        return 0;
    gaddr nb = rd32(rd32(mp + B_DATAP) + DB_BASE);
    uint32_t r = rd32(bp + B_RPTR) - base, w = rd32(bp + B_WPTR) - base;
    if (w > r)
        gmemcpy(nb + r, base + r, w - r);
    wr32(mp + B_RPTR, nb + r);
    wr32(mp + B_WPTR, nb + w);
    set_mtype(mp, rd8(db + DB_TYPE));
    wr8(mp + B_BAND, rd8(bp + B_BAND));
    wr16(mp + B_FLAG, rd16(bp + B_FLAG));
    return mp;
}

static gaddr k_copymsg(gaddr bp)
{
    gaddr head = 0, last = 0;
    for (; bp; bp = rd32(bp + B_CONT)) {
        gaddr n = k_copyb(bp);
        if (!n) {
            k_freemsg(head);
            return 0;
        }
        if (last)
            wr32(last + B_CONT, n);
        else
            head = n;
        last = n;
    }
    return head;
}

static uint32_t k_msgdsize(gaddr mp)
{
    uint32_t n = 0;
    for (; mp; mp = rd32(mp + B_CONT))
        if (mtype(mp) == M_DATA)
            n += blen(mp);
    return n;
}

/* The bytes of every block in a message (q_count's measure). */
static uint32_t msgsize(gaddr mp)
{
    uint32_t n = 0;
    for (; mp; mp = rd32(mp + B_CONT))
        n += blen(mp);
    return n;
}

static void k_linkb(gaddr mp, gaddr bp)
{
    while (rd32(mp + B_CONT))
        mp = rd32(mp + B_CONT);
    wr32(mp + B_CONT, bp);
}

static gaddr k_unlinkb(gaddr mp)
{
    gaddr b = rd32(mp + B_CONT);
    wr32(mp + B_CONT, 0);
    return b;
}

/* rmvb(mp, bp): the message without bp (bp's own b_cont cleared); -1 if bp
 * isn't in it, 0 if it was all there was. */
static gaddr k_rmvb(gaddr mp, gaddr bp)
{
    gaddr prev = 0;
    for (gaddr x = mp; x; prev = x, x = rd32(x + B_CONT))
        if (x == bp) {
            gaddr next = rd32(x + B_CONT);
            wr32(x + B_CONT, 0);
            if (prev) {
                wr32(prev + B_CONT, next);
                return mp;
            }
            return next;
        }
    return 0xFFFFFFFFu;
}

/* pullupmsg(mp, len): the first len bytes (all, for -1) of the blocks of
 * mp's type made one block, in mp itself; 1, or 0 if there aren't that
 * many. */
static int32_t k_pullupmsg(gaddr mp, int32_t len)
{
    uint8_t type = mtype(mp);
    uint32_t avail = 0;
    for (gaddr x = mp; x && mtype(x) == type; x = rd32(x + B_CONT))
        avail += blen(x);
    if (len == -1)
        len = (int32_t)avail;
    if (len < 0 || (uint32_t)len > avail)
        return 0;
    if (blen(mp) >= (uint32_t)len && !(rd32(mp + B_RPTR) & 3))
        return 1;
    gaddr db = kalloc(DATAB_SIZE + (len ? (uint32_t)len : 4));
    if (!db)
        return 0;
    gaddr base = db + DATAB_SIZE;
    uint32_t at = 0;
    gaddr x = mp;
    gaddr old_db = rd32(mp + B_DATAP);
    /* the bytes, taken from mp and the blocks after it */
    while (at < (uint32_t)len && x) {
        uint32_t n = blen(x), take = n < (uint32_t)len - at ? n : (uint32_t)len - at;
        gmemcpy(base + at, rd32(x + B_RPTR), take);
        at += take;
        wr32(x + B_RPTR, rd32(x + B_RPTR) + take);
        x = rd32(x + B_CONT);
    }
    /* mp keeps what was left of its own block after them, as a new block */
    gaddr rest = 0;
    if (blen(mp)) {
        rest = kalloc(MSGB_SIZE);
        if (rest) {
            wr32(rest + B_DATAP, old_db);
            wr32(rest + B_RPTR, rd32(mp + B_RPTR));
            wr32(rest + B_WPTR, rd32(mp + B_WPTR));
            wr8(rd32(rest + B_DATAP) + DB_REF, (uint8_t)(rd8(old_db + DB_REF) + 1));
        }
    }
    /* blocks emptied after mp go */
    gaddr next = rd32(mp + B_CONT);
    while (next && next != x && !blen(next)) {
        gaddr n2 = rd32(next + B_CONT);
        k_freeb(next);
        next = n2;
    }
    if (next && next != x && blen(next) == 0)
        next = x;
    wr32(db + DB_BASE, base);
    wr32(db + DB_LIM, base + (uint32_t)len);
    wr8(db + DB_REF, 1);
    wr8(db + DB_TYPE, type);
    wr32(db + DB_SIZE, (uint32_t)len);
    /* mp's old data block loses mp's reference */
    uint8_t ref = rd8(old_db + DB_REF);
    if (ref > 1)
        wr8(old_db + DB_REF, (uint8_t)(ref - 1));
    else {
        gaddr frtn = rd32(old_db + DB_FRTNP);
        if (frtn && rd32(frtn)) {
            uint32_t arg = rd32(frtn + 4);
            kcall(rd32(frtn), &arg, 1);
        }
        tb_DisposePtr(old_db);
    }
    wr32(mp + B_DATAP, db);
    wr32(mp + B_RPTR, base);
    wr32(mp + B_WPTR, base + (uint32_t)len);
    if (rest) {
        wr32(rest + B_CONT, next);
        wr32(mp + B_CONT, rest);
    } else {
        wr32(mp + B_CONT, next);
    }
    return 1;
}

/* adjmsg(mp, len): len bytes trimmed from the front (from the back when
 * negative) of the blocks of mp's type; 1, or 0 if there aren't that many. */
static int32_t k_adjmsg(gaddr mp, int32_t len)
{
    uint8_t type = mtype(mp);
    uint32_t avail = 0;
    for (gaddr x = mp; x && mtype(x) == type; x = rd32(x + B_CONT))
        avail += blen(x);
    uint32_t n = len < 0 ? (uint32_t)-len : (uint32_t)len;
    if (n > avail)
        return 0;
    if (len >= 0) {
        for (gaddr x = mp; x && n; x = rd32(x + B_CONT)) {
            uint32_t t = blen(x) < n ? blen(x) : n;
            wr32(x + B_RPTR, rd32(x + B_RPTR) + t);
            n -= t;
        }
        return 1;
    }
    while (n) { /* from the last block of the type back */
        gaddr last = 0;
        for (gaddr x = mp; x && mtype(x) == type; x = rd32(x + B_CONT))
            if (blen(x))
                last = x;
        if (!last)
            break;
        uint32_t t = blen(last) < n ? blen(last) : n;
        wr32(last + B_WPTR, rd32(last + B_WPTR) - t);
        n -= t;
    }
    return 1;
}

/* A message from bytes: a control block (M_PROTO, M_PCPROTO, or type) if
 * clen >= 0, then a data block if dlen >= 0. */
static gaddr msg_from(uint8_t ctype, const uint8_t *ctl, int32_t clen, const uint8_t *data, int32_t dlen, uint8_t band)
{
    gaddr head = 0, d = 0;
    if (clen >= 0) {
        head = k_allocb((uint32_t)clen);
        if (!head)
            return 0;
        set_mtype(head, ctype);
        if (clen)
            gput(rd32(head + B_RPTR), ctl, (uint32_t)clen);
        wr32(head + B_WPTR, rd32(head + B_RPTR) + (uint32_t)clen);
        wr8(head + B_BAND, band);
    }
    if (dlen >= 0) {
        d = k_allocb((uint32_t)dlen);
        if (!d) {
            k_freemsg(head);
            return 0;
        }
        if (dlen)
            gput(rd32(d + B_RPTR), data, (uint32_t)dlen);
        wr32(d + B_WPTR, rd32(d + B_RPTR) + (uint32_t)dlen);
        wr8(d + B_BAND, band);
        if (head)
            wr32(head + B_CONT, d);
        else
            head = d;
    }
    return head;
}

/* A message's control part (its leading non-data blocks) and data part as
 * bytes (bb_malloc'd; -1 for a part that isn't there). */
static void msg_bytes(gaddr mp, uint8_t **ctl, int32_t *clen, uint8_t **data, int32_t *dlen)
{
    *ctl = *data = NULL;
    *clen = *dlen = -1;
    uint32_t cn = 0, dn = 0;
    bool have_c = false, have_d = false;
    for (gaddr x = mp; x; x = rd32(x + B_CONT)) {
        if (mtype(x) == M_DATA) {
            have_d = true;
            dn += blen(x);
        } else if (!have_d) {
            have_c = true;
            cn += blen(x);
        } else {
            dn += blen(x);
        }
    }
    if (have_c) {
        *ctl = bb_malloc(cn ? cn : 1, BB_BYTES);
        *clen = (int32_t)cn;
    }
    if (have_d) {
        *data = bb_malloc(dn ? dn : 1, BB_BYTES);
        *dlen = (int32_t)dn;
    }
    uint32_t ca = 0, da = 0;
    bool in_data = false;
    for (gaddr x = mp; x; x = rd32(x + B_CONT)) {
        uint32_t n = blen(x);
        if (mtype(x) == M_DATA)
            in_data = true;
        if (!in_data && *ctl) {
            gget(*ctl + ca, rd32(x + B_RPTR), n);
            ca += n;
        } else if (in_data && *data) {
            gget(*data + da, rd32(x + B_RPTR), n);
            da += n;
        }
    }
}

/* ---- Queues ---- */

static gaddr qinfo_proc(gaddr q, uint32_t which)
{
    gaddr qi = rd32(q + Q_QINFO);
    return qi ? rd32(qi + which) : 0;
}

/* Our own routines' transition vectors (the stream head's and Open
 * Transport's drivers'), made when first needed. */
static gaddr tv_head_rput, tv_head_wput, tv_drv_wput, tv_drv_rput;
static gaddr qinit_head_r, qinit_head_w, qinit_drv_r, qinit_drv_w;
static gaddr head_minfo;

static int kdepth;     /* nesting of the kernel's work */
static bool running;   /* the service routines running */

/* The queues whose service routines are to run, in order. */
enum { MAX_RUNQ = 256 };
static gaddr runq[MAX_RUNQ];
static int nrunq;

static void k_qenable(gaddr q)
{
    if (!q || !qinfo_proc(q, QI_SRVP) || (gb(q) & QENAB))
        return;
    if (nrunq >= MAX_RUNQ)
        return;
    setf(q, QENAB);
    runq[nrunq++] = q;
}

static void native_put(gaddr q, gaddr mp);

/* put(q, mp): q's put routine. */
static void k_put(gaddr q, gaddr mp)
{
    if (!q || !mp)
        return;
    gaddr put = qinfo_proc(q, QI_PUTP);
    if (!put) {
        k_freemsg(mp);
        return;
    }
    if (put == tv_head_rput || put == tv_head_wput || put == tv_drv_wput || put == tv_drv_rput) {
        native_put(q, mp);
        return;
    }
    uint32_t args[2] = { q, mp };
    kdepth++;
    kcall(put, args, 2);
    kdepth--;
}

static void k_putnext(gaddr q, gaddr mp)
{
    gaddr next = q ? rd32(q + Q_NEXT) : 0;
    if (!next) {
        k_freemsg(mp);
        return;
    }
    k_put(next, mp);
}

static void k_qreply(gaddr q, gaddr mp) { k_putnext(OTHERQ(q), mp); }

/* The queue flow control looks at for q: q itself or the next one on with
 * a service routine (where messages wait). */
static gaddr flow_queue(gaddr q)
{
    for (int guard = 0; q && guard < 64; guard++) {
        if (qinfo_proc(q, QI_SRVP) || !rd32(q + Q_NEXT))
            return q;
        q = rd32(q + Q_NEXT);
    }
    return q;
}

static int32_t k_canput(gaddr q)
{
    q = flow_queue(q);
    if (!q)
        return 1;
    if (gb(q) & QFULL) {
        setf(q, QWANTW);
        return 0;
    }
    return 1;
}

static bool high_pri(gaddr mp) { return mtype(mp) >= QPCTL; }

/* The queue before q in its stream (the one whose q_next is q), from the
 * stream it belongs to. */
static gaddr k_backq(gaddr q);

/* A queue below its low water mark again: the one waiting to put into it
 * is enabled (back-enabling). */
static void back_enable(gaddr q)
{
    if (!(gb(q) & QWANTW))
        return;
    clrf(q, QWANTW);
    for (gaddr b = k_backq(q); b; b = k_backq(b))
        if (qinfo_proc(b, QI_SRVP)) {
            k_qenable(b);
            return;
        }
}

static void count_add(gaddr q, gaddr mp, int sign)
{
    uint32_t n = msgsize(mp);
    uint32_t cnt = rd32(q + Q_COUNT);
    cnt = sign > 0 ? cnt + n : (cnt > n ? cnt - n : 0);
    wr32(q + Q_COUNT, cnt);
    if (cnt >= rd32(q + Q_HIWAT) && rd32(q + Q_HIWAT))
        setf(q, QFULL);
    else if (cnt < rd32(q + Q_LOWAT) || !cnt) {
        if (gb(q) & QFULL) {
            clrf(q, QFULL);
            back_enable(q);
        } else if (gb(q) & QWANTW) {
            back_enable(q);
        }
    }
}

/* Insert mp before emp (at the end for 0), linking b_next and b_prev. */
static void q_insert(gaddr q, gaddr emp, gaddr mp)
{
    gaddr prev = emp ? rd32(emp + B_PREV) : rd32(q + Q_LAST);
    wr32(mp + B_NEXT, emp);
    wr32(mp + B_PREV, prev);
    if (prev)
        wr32(prev + B_NEXT, mp);
    else
        wr32(q + Q_FIRST, mp);
    if (emp)
        wr32(emp + B_PREV, mp);
    else
        wr32(q + Q_LAST, mp);
    count_add(q, mp, 1);
}

static void q_remove(gaddr q, gaddr mp)
{
    gaddr prev = rd32(mp + B_PREV), next = rd32(mp + B_NEXT);
    if (prev)
        wr32(prev + B_NEXT, next);
    else
        wr32(q + Q_FIRST, next);
    if (next)
        wr32(next + B_PREV, prev);
    else
        wr32(q + Q_LAST, prev);
    wr32(mp + B_NEXT, 0);
    wr32(mp + B_PREV, 0);
    count_add(q, mp, -1);
}

/* Where a message goes in a queue: after the high-priority ones (and,
 * for a banded one, after those of its band and higher). */
static gaddr place_for(gaddr q, gaddr mp, bool back)
{
    bool hi = high_pri(mp);
    uint8_t band = rd8(mp + B_BAND);
    for (gaddr x = rd32(q + Q_FIRST); x; x = rd32(x + B_NEXT)) {
        if (hi) {
            if (!high_pri(x) || back)
                return x;
            continue;
        }
        if (high_pri(x))
            continue;
        if (back ? rd8(x + B_BAND) <= band : rd8(x + B_BAND) < band)
            return x;
    }
    return 0;
}

static int32_t k_putq(gaddr q, gaddr mp)
{
    if (!q || !mp)
        return 0;
    bool was_empty = !rd32(q + Q_FIRST);
    q_insert(q, place_for(q, mp, false), mp);
    if (high_pri(mp) || (!(gb(q) & QNOENB) && (was_empty || (gb(q) & QWANTR)))) {
        clrf(q, QWANTR);
        k_qenable(q);
    }
    return 1;
}

static int32_t k_putbq(gaddr q, gaddr mp)
{
    if (!q || !mp)
        return 0;
    q_insert(q, place_for(q, mp, true), mp);
    if (high_pri(mp))
        k_qenable(q);
    return 1;
}

static gaddr k_getq(gaddr q)
{
    gaddr mp = rd32(q + Q_FIRST);
    if (!mp) {
        setf(q, QWANTR);
        return 0;
    }
    q_remove(q, mp);
    clrf(q, QWANTR);
    return mp;
}

/* flushband(q, pri, flag) and flushq(q, flag): FLUSHALL every message,
 * FLUSHDATA the data and protocol ones. */
static void flush_queue(gaddr q, int32_t flag, int band, bool by_band)
{
    gaddr mp = rd32(q + Q_FIRST);
    while (mp) {
        gaddr next = rd32(mp + B_NEXT);
        uint8_t t = mtype(mp);
        bool data = t == M_DATA || t == M_PROTO || t == M_PCPROTO || t == M_DELAY;
        bool in_band = !by_band || (!high_pri(mp) && rd8(mp + B_BAND) == band);
        if (in_band && (flag == FLUSHALL || data)) {
            q_remove(q, mp);
            k_freemsg(mp);
        }
        mp = next;
    }
    if (!rd32(q + Q_FIRST)) {
        wr32(q + Q_COUNT, 0);
        clrf(q, QFULL);
        back_enable(q);
    }
}

static int32_t k_qsize(gaddr q)
{
    int32_t n = 0;
    for (gaddr x = rd32(q + Q_FIRST); x && n < 100000; x = rd32(x + B_NEXT))
        n++;
    return n;
}

/* ---- bufcall, timeout and the mi_timers ---- */

enum { MAX_CALLS = 64 };
static struct {
    uint32_t id;
    gaddr func, arg;
    uint32_t due;     /* Ticks; 0 for a bufcall (at once) */
} calls[MAX_CALLS];
static uint32_t next_call_id;
/* The slots that may hold a call or a timer (tb_internal.h): polled at
 * every SystemTask, with none in a program that never opens a stream. */
BB_HOST static scan_top calls_top, timers_top;
static int calls_in_use(void) { return scan_top_of(&calls_top, MAX_CALLS); }

static uint32_t add_call(gaddr func, gaddr arg, uint32_t due)
{
    for (int i = 0; i < MAX_CALLS; i++)
        if (!calls[i].id) {
            if (!++next_call_id)
                next_call_id = 1;
            scan_top_use(&calls_top, i, MAX_CALLS);
            calls[i].id = next_call_id;
            calls[i].func = func;
            calls[i].arg = arg;
            calls[i].due = due;
            return calls[i].id;
        }
    return 0;
}

static void cancel_call(uint32_t id)
{
    for (int i = 0; i < MAX_CALLS; i++)
        if (calls[i].id == id && id)
            calls[i].id = 0;
}

/* mi_timer's header, before the caller's part of the message: the queue,
 * when it is due, its state. */
enum { MTB_Q = 0, MTB_DUE = 4, MTB_STATE = 8, MTB_SIZE = 16 };
enum { TB_IDLE = 0, TB_RUNNING = 1, TB_FIRED = 2, TB_TO_BE_FREED = 3, TB_RESCHEDULED = 4 };
enum { MAX_TIMERS = 64 };
static gaddr timers[MAX_TIMERS]; /* the messages of the timers running */
static int timers_in_use(void) { return scan_top_of(&timers_top, MAX_TIMERS); }

static gaddr mtb_of(gaddr mp) { return rd32(rd32(mp + B_DATAP) + DB_BASE); }

static void timer_list(gaddr mp, bool on)
{
    int free_at = -1;
    for (int i = 0; i < MAX_TIMERS; i++) {
        if (timers[i] == mp) {
            if (!on)
                timers[i] = 0;
            return;
        }
        if (!timers[i] && free_at < 0)
            free_at = i;
    }
    if (on && free_at >= 0) {
        scan_top_use(&timers_top, free_at, MAX_TIMERS);
        timers[free_at] = mp;
    }
}

static uint32_t ticks_now(void) { return rd32(LM_Ticks); }
static uint32_t ms_to_ticks(uint32_t ms) { return ms ? (ms * 60 + 999) / 1000 : 0; }

static void run_service(void);

/* The calls and timers that are due. */
static void run_due(void)
{
    if (!calls_in_use() && !timers_in_use())
        return;
    uint32_t now = ticks_now();
    /* (A call may add another: the bound is read again each time.) */
    for (int i = 0; i < calls_in_use(); i++) {
        if (!calls[i].id || (calls[i].due && (int32_t)(now - calls[i].due) < 0))
            continue;
        gaddr func = calls[i].func;
        uint32_t arg = calls[i].arg;
        calls[i].id = 0;
        kdepth++;
        kcall(func, &arg, 1);
        kdepth--;
    }
    for (int i = 0; i < timers_in_use(); i++) {
        gaddr mp = timers[i];
        if (!mp)
            continue;
        gaddr mtb = mtb_of(mp);
        if (rd32(mtb + MTB_STATE) != TB_RUNNING || (int32_t)(now - rd32(mtb + MTB_DUE)) < 0)
            continue;
        timers[i] = 0;
        wr32(mtb + MTB_STATE, TB_FIRED);
        k_put(rd32(mtb + MTB_Q), mp);
    }
    int top = calls_in_use();
    while (top > 0 && !calls[top - 1].id)
        top--;
    scan_top_trim(&calls_top, top);
    top = timers_in_use();
    while (top > 0 && !timers[top - 1])
        top--;
    scan_top_trim(&timers_top, top);
}

/* The service routines enabled, until none is (deferred task time). */
static void run_service(void)
{
    if (running || kdepth)
        return;
    running = true;
    for (int guard = 0; guard < 100000; guard++) {
        if (!nrunq) {
            bool any = false;
            for (int i = 0; i < calls_in_use() && !any; i++)
                any = calls[i].id && !calls[i].due;
            if (!any)
                break;
            run_due();
            continue;
        }
        gaddr q = runq[0];
        memmove(&runq[0], &runq[1], sizeof runq[0] * (size_t)--nrunq);
        clrf(q, QENAB);
        gaddr srv = qinfo_proc(q, QI_SRVP);
        if (srv) {
            uint32_t arg = q;
            kdepth++;
            kcall(srv, &arg, 1);
            kdepth--;
        }
    }
    running = false;
}

/* Kernel work started from the stream head or a poll: when it is done the
 * service routines run. */
static void kernel_done(void)
{
    if (!kdepth)
        run_service();
}

void ot_kernel_poll(void)
{
    if (kdepth || running)
        return;
    run_due();
    run_service();
}

/* ---- Streams: the stream head's and drivers' queue pairs ---- */

enum { ROLE_HEAD = 1, ROLE_MODULE, ROLE_DRIVER };
enum { MAX_QPAIRS = 128 };
static struct {
    gaddr q;    /* the read queue of the pair */
    int16_t stream; /* its stream's provider index */
    int8_t role;
    int8_t mod; /* its module (kmods), -1 */
} qpairs[MAX_QPAIRS];

/* The stream chains: each stream's head pair, its driver's pair, and
 * whether its driver is a program's (a guest driver: the queue pair's
 * routines are its). */
static struct {
    gaddr head, drv;
    int8_t drv_mod;   /* the guest driver's module, -1 for ours */
    int8_t linked_to; /* linked below this stream (I_LINK), -1 */
    int16_t muxid;
    bool persistent;
} chains[MAX_PROVIDERS];

static int pair_index(gaddr q)
{
    gaddr r = RD(q);
    for (int i = 0; i < MAX_QPAIRS; i++)
        if (qpairs[i].q == r)
            return i;
    return -1;
}

static gaddr k_backq(gaddr q)
{
    int i = pair_index(q);
    if (i < 0)
        return 0;
    int s = qpairs[i].stream;
    /* walk from the top of this queue's direction */
    gaddr start;
    if (gb(q) & QREADR) {
        gaddr d = chains[s].drv;
        start = d ? RD(d) : 0;
    } else {
        start = chains[s].head ? WR(chains[s].head) : 0;
    }
    for (gaddr x = start; x; x = rd32(x + Q_NEXT))
        if (rd32(x + Q_NEXT) == q)
            return x;
    return 0;
}

/* A queue pair, its read queue's address. */
static gaddr new_pair(int stream, int role, int mod, gaddr rinit, gaddr winit)
{
    int i = 0;
    while (i < MAX_QPAIRS && qpairs[i].q)
        i++;
    if (i == MAX_QPAIRS)
        return 0;
    gaddr q = kalloc(2 * QUEUE_SIZE);
    if (!q)
        return 0;
    gaddr w = q + QUEUE_SIZE;
    wr32(q + Q_QINFO, rinit);
    wr32(w + Q_QINFO, winit);
    for (int k = 0; k < 2; k++) {
        gaddr x = k ? w : q;
        gaddr qi = k ? winit : rinit;
        gaddr mi = qi ? rd32(qi + QI_MINFO) : 0;
        if (mi) {
            wr32(x + Q_MINPSZ, rd32(mi + MI_MINPSZ));
            wr32(x + Q_MAXPSZ, rd32(mi + MI_MAXPSZ));
            wr32(x + Q_HIWAT, rd32(mi + MI_HIWAT));
            wr32(x + Q_LOWAT, rd32(mi + MI_LOWAT));
        } else {
            wr32(x + Q_MAXPSZ, 0xFFFFFFFFu); /* INFPSZ */
            wr32(x + Q_HIWAT, 0x10000);
            wr32(x + Q_LOWAT, 0x400);
        }
        wr16(x + Q_FLAG, (uint16_t)((k ? 0 : QREADR) | QWANTR | QUSE));
    }
    qpairs[i].q = q;
    qpairs[i].stream = (int16_t)stream;
    qpairs[i].role = (int8_t)role;
    qpairs[i].mod = (int8_t)mod;
    return q;
}

static void free_pair(gaddr q)
{
    int i = pair_index(q);
    if (i >= 0)
        qpairs[i].q = 0;
    for (int k = 0; k < 2; k++) {
        gaddr x = q + (uint32_t)k * QUEUE_SIZE;
        for (int r = 0; r < nrunq;)
            if (runq[r] == x)
                memmove(&runq[r], &runq[r + 1], sizeof runq[0] * (size_t)(--nrunq - r));
            else
                r++;
        gaddr mp = rd32(x + Q_FIRST);
        while (mp) {
            gaddr next = rd32(mp + B_NEXT);
            k_freemsg(mp);
            mp = next;
        }
    }
    for (int t = 0; t < MAX_TIMERS; t++)
        if (timers[t] && (RD(rd32(mtb_of(timers[t]) + MTB_Q)) == q)) {
            wr32(mtb_of(timers[t]) + MTB_Q, 0);
            timers[t] = 0;
        }
    tb_DisposePtr(q);
}

static gaddr minfo_for(const char *name)
{
    gaddr mi = kalloc(MINFO_SIZE + 32);
    if (!mi)
        return 0;
    gput(mi + MINFO_SIZE, name, (uint32_t)strlen(name));
    wr32(mi + MI_IDNAME, mi + MINFO_SIZE);
    wr32(mi + MI_MAXPSZ, 0xFFFFFFFFu);
    wr32(mi + MI_HIWAT, 0x10000);
    wr32(mi + MI_LOWAT, 0x400);
    return mi;
}

static void native_rput_head(ppc_cpu *c);
static void native_wput_drv(ppc_cpu *c);
static void native_pass(ppc_cpu *c);

static gaddr make_qinit(gaddr put)
{
    gaddr qi = kalloc(QINIT_SIZE);
    if (qi) {
        wr32(qi + QI_PUTP, put);
        wr32(qi + QI_MINFO, head_minfo);
    }
    return qi;
}

static bool natives_ready(void)
{
    if (qinit_drv_w)
        return true;
    head_minfo = minfo_for("strhead");
    tv_head_rput = cfm_native_tvector(native_rput_head, "STREAMS head put");
    tv_head_wput = cfm_native_tvector(native_pass, "STREAMS head write put");
    tv_drv_wput = cfm_native_tvector(native_wput_drv, "STREAMS driver put");
    tv_drv_rput = cfm_native_tvector(native_pass, "STREAMS driver read put");
    if (!head_minfo || !tv_head_rput || !tv_head_wput || !tv_drv_wput || !tv_drv_rput)
        return false;
    qinit_head_r = make_qinit(tv_head_rput);
    qinit_head_w = make_qinit(tv_head_wput);
    qinit_drv_r = make_qinit(tv_drv_rput);
    qinit_drv_w = make_qinit(tv_drv_wput);
    return qinit_head_r && qinit_head_w && qinit_drv_r && qinit_drv_w;
}

/* ---- Modules and drivers of the program's ---- */

enum { MAX_KMODS = 24, NAMESZ = 32 };
static struct {
    char name[NAMESZ];
    int conn;          /* the library (cfm), -1 for one registered directly */
    gaddr info, stab;
    uint32_t flags;
    int users;         /* queue pairs open */
    bool inited, failed;
    bool m68k;         /* a 68k Mac's module: an ASLM library's function set OTModl$<name> */
} kmods[MAX_KMODS];
static int nkmods;

/* A module registered from outside a library (the tests' module). */
int ot_kernel_register(const char *name, gaddr install_info)
{
    if (nkmods >= MAX_KMODS || !install_info)
        return -1;
    int i = nkmods++;
    memset(&kmods[i], 0, sizeof kmods[i]);
    snprintf(kmods[i].name, NAMESZ, "%s", name);
    kmods[i].conn = -1;
    kmods[i].info = install_info;
    kmods[i].stab = rd32(install_info + II_STR);
    kmods[i].flags = rd32(install_info + II_FLAGS);
    kmods[i].inited = true;
    return i;
}

static gaddr lib_symbol(int conn, const char *fmt, const char *name)
{
    char sym[96];
    snprintf(sym, sizeof sym, fmt, name);
    return cfm_library_symbol(conn, sym);
}

/* The module or driver named, its library loaded if need be; -1 if there
 * is none. */
static int kmod_find(const char *name)
{
    if (!name[0] || strlen(name) >= NAMESZ)
        return -1;
    for (int i = 0; i < nkmods; i++)
        if (!strcmp(kmods[i].name, name))
            return kmods[i].failed ? -1 : i;
    if (nkmods >= MAX_KMODS)
        return -1;
    int i = nkmods++;
    memset(&kmods[i], 0, sizeof kmods[i]);
    snprintf(kmods[i].name, NAMESZ, "%s", name);
    kmods[i].conn = -1;
    char lib[64], err[256] = "";
    snprintf(lib, sizeof lib, "OTModl$%s", name);
    int conn = cfm_library_load(lib, err, sizeof err);
    gaddr get = conn >= 0 ? lib_symbol(conn, "GetOT%sInstallInfo", name) : 0;
    if (conn >= 0 && !get)
        get = lib_symbol(conn, "%s", "GetOTInstallInfo");
    if (conn < 0 && aslm_has_set68(lib)) {
        /* A 68k Mac's module: a function set of an ASLM library (its
         * 'libr' in the Extensions folder or beside the program). */
        char fn[96];
        snprintf(fn, sizeof fn, "GetOT%sInstallInfo", name);
        get = aslm_function68(lib, fn);
        if (!get)
            get = aslm_function68(lib, "GetOTInstallInfo");
        kmods[i].m68k = get != 0;
        if (!get)
            snprintf(err, sizeof err, "its ASLM library has no GetOTInstallInfo");
    }
    gaddr info = get ? kcall(get, NULL, 0) : 0;
    if (!info || !rd32(info + II_STR)) {
        LOGF(LOG_UNIMPL, "OT: no STREAMS module \"%s\" (%s%s)\n", name,
             conn < 0 && !get ? err : get ? "no install_info" : "no GetOTInstallInfo",
             conn >= 0 || get ? "" : "; its installer puts it in the Extensions folder");
        kmods[i].failed = true;
        return -1;
    }
    kmods[i].conn = conn;
    kmods[i].info = info;
    kmods[i].stab = rd32(info + II_STR);
    kmods[i].flags = rd32(info + II_FLAGS);
    LOGF(LOG_TRAPS, "OT: STREAMS %s \"%s\" from %s%s (flags %08X)\n",
         (kmods[i].flags & kOTModIsDriver) ? "driver" : "module", name, lib, kmods[i].m68k ? " (68k, ASLM)" : "",
         kmods[i].flags);
    return i;
}

/* Init...StreamModule before the first stream; false if it refused. */
/* A 68k module's routine by name (its function set's). */
static gaddr kmod_routine68(int m, const char *fmt)
{
    char set[64], fn[96];
    snprintf(set, sizeof set, "OTModl$%s", kmods[m].name);
    snprintf(fn, sizeof fn, fmt, kmods[m].name);
    return aslm_function68(set, fn);
}

static bool kmod_start(int m)
{
    if (kmods[m].inited)
        return true;
    if (kmods[m].conn >= 0 || kmods[m].m68k) {
        gaddr init = kmods[m].m68k ? kmod_routine68(m, "Init%sStreamModule")
                                   : lib_symbol(kmods[m].conn, "Init%sStreamModule", kmods[m].name);
        if (!init)
            init = kmods[m].m68k ? kmod_routine68(m, "InitStreamModule")
                                 : lib_symbol(kmods[m].conn, "%s", "InitStreamModule");
        if (init) {
            uint32_t port = 0; /* no port: a module, not a port's driver */
            if (!(kcall(init, &port, 1) & 0xFF)) {
                LOGF(LOG_UNIMPL, "OT: STREAMS module \"%s\" refused to start\n", kmods[m].name);
                return false;
            }
        }
    }
    kmods[m].inited = true;
    return true;
}

/* The install_info's ref_count: Open Transport counts the module's open
 * instances there, and a module may read it (IPNetMonitor's Proxy driver
 * tells whether its Proxym is below IP by it) or hold a reference of its
 * own. */
static void kmod_count(int m, int delta)
{
    gaddr info = kmods[m].info;
    if (!info)
        return;
    uint32_t n = rd32(info + II_REF_COUNT);
    wr32(info + II_REF_COUNT, delta < 0 && n == 0 ? 0 : n + (uint32_t)delta);
}

static void kmod_release(int m)
{
    if (m < 0 || m >= nkmods)
        return;
    kmod_count(m, -1);
    if (--kmods[m].users > 0)
        return;
    kmods[m].users = 0;
    if ((kmods[m].conn < 0 && !kmods[m].m68k) || !kmods[m].inited)
        return;
    gaddr term = kmods[m].m68k ? kmod_routine68(m, "Terminate%sStreamModule")
                               : lib_symbol(kmods[m].conn, "Terminate%sStreamModule", kmods[m].name);
    if (!term)
        term = kmods[m].m68k ? kmod_routine68(m, "TerminateStreamModule")
                             : lib_symbol(kmods[m].conn, "%s", "TerminateStreamModule");
    if (term)
        kcall(term, NULL, 0);
    kmods[m].inited = false;
}

bool ot_kernel_module(const char *name, bool *driver)
{
    int m = kmod_find(name);
    if (m < 0)
        return false;
    if (driver)
        *driver = (kmods[m].flags & kOTModIsDriver) || (!(kmods[m].flags & kOTModIsModule) &&
                                                         rd32(kmods[m].stab + ST_MUXRINIT));
    return true;
}

/* ---- A stream's chain ---- */

bool ot_kernel_has_chain(int s) { return s >= 0 && s < MAX_PROVIDERS && chains[s].head; }

static bool ensure_chain(int s)
{
    if (chains[s].head)
        return true;
    if (!natives_ready())
        return false;
    gaddr h = new_pair(s, ROLE_HEAD, -1, qinit_head_r, qinit_head_w);
    gaddr d = h ? new_pair(s, ROLE_DRIVER, -1, qinit_drv_r, qinit_drv_w) : 0;
    if (!d) {
        if (h)
            free_pair(h);
        return false;
    }
    wr32(h + Q_PTR, (uint32_t)s + 1);
    wr32(WR(h) + Q_PTR, (uint32_t)s + 1);
    wr32(d + Q_PTR, (uint32_t)s + 1);
    wr32(WR(d) + Q_PTR, (uint32_t)s + 1);
    wr32(WR(h) + Q_NEXT, WR(d));
    wr32(d + Q_NEXT, h);
    chains[s].head = h;
    chains[s].drv = d;
    chains[s].drv_mod = -1;
    chains[s].linked_to = -1;
    return true;
}

/* A dev_t: the major number above the 18 bits of the minor. */
static gaddr scratch_dev(uint32_t dev)
{
    gaddr p = kalloc(8);
    if (p)
        wr32(p, dev);
    return p;
}

static int32_t call_open(gaddr rq, int sflag, uint32_t *dev)
{
    gaddr open = qinfo_proc(rq, QI_QOPEN);
    if (!open)
        return 0;
    gaddr devp = scratch_dev(*dev);
    uint32_t args[5] = { rq, devp, 3 /* FREAD|FWRITE */, (uint32_t)sflag, 0 };
    kdepth++;
    int32_t r = (int32_t)kcall(open, args, 5);
    kdepth--;
    if (devp) {
        *dev = rd32(devp);
        tb_DisposePtr(devp);
    }
    return r;
}

static void call_close(gaddr rq)
{
    gaddr close = qinfo_proc(rq, QI_QCLOSE);
    if (!close)
        return;
    uint32_t args[3] = { rq, 3, 0 };
    kdepth++;
    kcall(close, args, 3);
    kdepth--;
}

/* I_PUSH of a module of the program's: opened under the head. */
int32_t ot_kernel_push(int s, const char *name)
{
    int m = kmod_find(name);
    if (m < 0)
        return OT_ERRNO(K_EINVAL);
    if (!ensure_chain(s))
        return OT_ERRNO(K_ENOSR);
    if (!kmod_start(m))
        return OT_ERRNO(K_ENXIO);
    gaddr stab = kmods[m].stab;
    gaddr q = new_pair(s, ROLE_MODULE, m, rd32(stab + ST_RDINIT), rd32(stab + ST_WRINIT));
    if (!q)
        return OT_ERRNO(K_ENOSR);
    gaddr h = chains[s].head;
    gaddr below_w = rd32(WR(h) + Q_NEXT);
    gaddr below_r = k_backq(h); /* the read queue whose q_next is the head's */
    wr32(WR(q) + Q_NEXT, below_w);
    wr32(q + Q_NEXT, h);
    wr32(WR(h) + Q_NEXT, WR(q));
    if (below_r)
        wr32(below_r + Q_NEXT, q);
    kmods[m].users++;
    kmod_count(m, 1);
    uint32_t dev = (uint32_t)s;
    int32_t r = call_open(q, MODOPEN, &dev);
    if (r) {
        /* unlinked again */
        wr32(WR(h) + Q_NEXT, below_w);
        if (below_r)
            wr32(below_r + Q_NEXT, h);
        free_pair(q);
        kmod_release(m);
        LOGF(LOG_TRAPS, "OT: STREAMS module \"%s\" open refused (%d)\n", name, r);
        return r > 0 && r < 200 ? OT_ERRNO(r) : OT_ERRNO(K_ENXIO);
    }
    kernel_done();
    return 0;
}

/* I_POP of the topmost module of the program's. */
void ot_kernel_pop(int s)
{
    if (!ot_kernel_has_chain(s))
        return;
    gaddr h = chains[s].head;
    gaddr top_w = rd32(WR(h) + Q_NEXT);
    int i = pair_index(top_w);
    if (i < 0 || qpairs[i].role != ROLE_MODULE)
        return;
    gaddr q = RD(top_w);
    int m = qpairs[i].mod;
    call_close(q);
    gaddr below_w = rd32(top_w + Q_NEXT);
    gaddr below_r = k_backq(q);
    wr32(WR(h) + Q_NEXT, below_w);
    if (below_r)
        wr32(below_r + Q_NEXT, h);
    free_pair(q);
    kmod_release(m);
    kernel_done();
}

/* A stream opened on a driver of the program's. */
int32_t ot_kernel_open_driver(int s, const char *name)
{
    int m = kmod_find(name);
    if (m < 0)
        return OT_ERRNO(K_ENXIO);
    if (!ensure_chain(s))
        return OT_ERRNO(K_ENOSR);
    if (!kmod_start(m))
        return OT_ERRNO(K_ENXIO);
    gaddr stab = kmods[m].stab;
    gaddr d = chains[s].drv;
    wr32(d + Q_QINFO, rd32(stab + ST_RDINIT));
    wr32(WR(d) + Q_QINFO, rd32(stab + ST_WRINIT));
    wr32(d + Q_PTR, 0);
    wr32(WR(d) + Q_PTR, 0);
    for (int k = 0; k < 2; k++) {
        gaddr x = k ? WR(d) : d;
        gaddr mi = qinfo_proc(x, QI_MINFO);
        if (mi) {
            wr32(x + Q_HIWAT, rd32(mi + MI_HIWAT));
            wr32(x + Q_LOWAT, rd32(mi + MI_LOWAT));
            wr32(x + Q_MINPSZ, rd32(mi + MI_MINPSZ));
            wr32(x + Q_MAXPSZ, rd32(mi + MI_MAXPSZ));
        }
    }
    int pi = pair_index(d);
    qpairs[pi].mod = (int8_t)m;
    chains[s].drv_mod = (int8_t)m;
    kmods[m].users++;
    kmod_count(m, 1);
    uint32_t dev = 0;
    int32_t r = call_open(d, CLONEOPEN, &dev);
    if (r) {
        LOGF(LOG_TRAPS, "OT: STREAMS driver \"%s\" open refused (%d)\n", name, r);
        return r > 0 && r < 200 ? OT_ERRNO(r) : OT_ERRNO(K_ENXIO);
    }
    kernel_done();
    return 0;
}

/* The stream closing: its modules popped, its driver closed, the pairs
 * freed.  With guest = false (the machine going), nothing of the program's
 * runs and its memory isn't touched: the chain is forgotten. */
void ot_kernel_close(int s, bool guest)
{
    if (!ot_kernel_has_chain(s))
        return;
    if (!guest) {
        for (int i = 0; i < MAX_QPAIRS; i++)
            if (qpairs[i].q && qpairs[i].stream == s)
                qpairs[i].q = 0;
        memset(&chains[s], 0, sizeof chains[s]);
        return;
    }
    /* streams linked under this one are unlinked first */
    ot_kernel_unlink(s, -1, false);
    ot_kernel_unlink(s, -1, true);
    gaddr h = chains[s].head;
    for (int guard = 0; guard < 32; guard++) {
        gaddr top_w = rd32(WR(h) + Q_NEXT);
        int i = pair_index(top_w);
        if (i < 0 || qpairs[i].role != ROLE_MODULE)
            break;
        ot_kernel_pop(s);
    }
    gaddr d = chains[s].drv;
    if (chains[s].drv_mod >= 0) {
        call_close(d);
        kmod_release(chains[s].drv_mod);
    }
    /* a stream linked under another: its queues are the multiplexor's
     * until unlinked; closing it unlinks it */
    if (chains[s].linked_to >= 0)
        ot_kernel_unlink(chains[s].linked_to, chains[s].muxid, chains[s].persistent);
    free_pair(d);
    free_pair(h);
    memset(&chains[s], 0, sizeof chains[s]);
    kernel_done();
}

/* ---- The stream head's side ---- */

/* What the head is waiting for: an ioctl's acknowledgement. */
typedef struct {
    bool waiting, done;
    int stream;
    uint32_t id;
    int32_t result;    /* rval, or an error */
    gaddr user;        /* I_STR's buffer (ic_dp) */
    int32_t user_len;  /* its room */
    int32_t got_len;   /* what came back */
    bool transparent;
    gaddr arg;         /* a transparent ioctl's argument */
} ioc_wait;
static ioc_wait ioc;
static uint32_t next_ioc_id;

static int stream_of_queue(gaddr q)
{
    uint32_t v = rd32(q + Q_PTR);
    return v >= 1 && v <= MAX_PROVIDERS ? (int)v - 1 : -1;
}

static void head_ioctl_reply(int s, gaddr mp, uint8_t type)
{
    gaddr ib = rd32(mp + B_RPTR);
    if (!ioc.waiting || ioc.stream != s || rd32(ib + IOC_ID) != ioc.id) {
        k_freemsg(mp);
        return;
    }
    if (type == M_IOCACK) {
        ioc.result = (int32_t)rd32(ib + IOC_RVAL);
        if (rd32(ib + IOC_ERROR))
            ioc.result = OT_ERRNO(rd32(ib + IOC_ERROR));
        uint32_t count = rd32(ib + IOC_COUNT);
        if (!ioc.transparent && ioc.user && count != TRANSPARENT) {
            uint32_t at = 0;
            for (gaddr x = rd32(mp + B_CONT); x && at < count && at < (uint32_t)ioc.user_len; x = rd32(x + B_CONT)) {
                uint32_t n = blen(x);
                if (n > count - at)
                    n = count - at;
                if (n > (uint32_t)ioc.user_len - at)
                    n = (uint32_t)ioc.user_len - at;
                gmemcpy(ioc.user + at, rd32(x + B_RPTR), n);
                at += n;
            }
            ioc.got_len = (int32_t)at;
        }
    } else {
        uint32_t e = rd32(ib + IOC_ERROR);
        ioc.result = OT_ERRNO(e ? e : K_EINVAL);
    }
    ioc.done = true;
    k_freemsg(mp);
}

/* M_COPYIN and M_COPYOUT of a transparent ioctl: the head copies from or
 * to the program's memory and answers with M_IOCDATA. */
static void head_copy(int s, gaddr q, gaddr mp, uint8_t type)
{
    gaddr cq = rd32(mp + B_RPTR);
    if (!ioc.waiting || ioc.stream != s || rd32(cq + IOC_ID) != ioc.id) {
        k_freemsg(mp);
        return;
    }
    gaddr addr = rd32(cq + CQ_ADDR);
    uint32_t size = rd32(cq + CQ_SIZE);
    gaddr priv = rd32(cq + CQ_PRIVATE);
    gaddr data = rd32(mp + B_CONT);
    wr32(mp + B_CONT, 0);
    uint32_t rval = 0;
    if (type == M_COPYIN) {
        k_freemsg(data);
        data = k_allocb(size);
        if (data && size) {
            gmemcpy(rd32(data + B_RPTR), addr, size);
            wr32(data + B_WPTR, rd32(data + B_RPTR) + size);
        }
        if (!data)
            rval = 1;
    } else {
        uint32_t at = 0;
        for (gaddr x = data; x && at < size; x = rd32(x + B_CONT)) {
            uint32_t n = blen(x) < size - at ? blen(x) : size - at;
            gmemcpy(addr + at, rd32(x + B_RPTR), n);
            at += n;
        }
        k_freemsg(data);
        data = 0;
    }
    /* copyresp over the copyreq: cp_rval 0 for success */
    set_mtype(mp, M_IOCDATA);
    wr32(cq + CP_RVAL, rval);
    wr32(cq + CP_PRIVATE, priv);
    wr32(mp + B_WPTR, cq + COPYRESP_SIZE);
    wr32(mp + B_CONT, data);
    k_putnext(WR(q), mp);
}

/* Messages arriving at the stream head. */
static void head_take(gaddr q, gaddr mp)
{
    int s = stream_of_queue(q);
    if (s < 0 || !ot_providers[s].used) {
        k_freemsg(mp);
        return;
    }
    uint8_t type = mtype(mp);
    switch (type) {
    case M_DATA:
    case M_PROTO:
    case M_PCPROTO: {
        uint8_t *ctl, *data;
        int32_t clen, dlen;
        msg_bytes(mp, &ctl, &clen, &data, &dlen);
        ots_deliver(s, ctl, clen, data, dlen, rd8(mp + B_BAND), type == M_PCPROTO);
        bb_free(ctl);
        bb_free(data);
        k_freemsg(mp);
        break;
    }
    case M_IOCACK:
    case M_IOCNAK: head_ioctl_reply(s, mp, type); break;
    case M_COPYIN:
    case M_COPYOUT: head_copy(s, q, mp, type); break;
    case M_FLUSH: {
        uint8_t how = blen(mp) ? rd8(rd32(mp + B_RPTR)) : 0;
        if (how & FLUSHR)
            ots_head_flush(s, FLUSHR, (how & FLUSHBAND) && blen(mp) > 1 ? rd8(rd32(mp + B_RPTR) + 1) : -1);
        if (how & FLUSHW) {
            wr8(rd32(mp + B_RPTR), (uint8_t)(how & ~FLUSHR));
            k_putnext(WR(q), mp);
        } else {
            k_freemsg(mp);
        }
        break;
    }
    case M_HANGUP: ots_head_event(s, 1, 0); k_freemsg(mp); break;
    case M_ERROR:
        ots_head_event(s, 2, blen(mp) ? rd8(rd32(mp + B_RPTR)) : 0);
        k_freemsg(mp);
        break;
    case M_SIG:
    case M_PCSIG: ots_head_event(s, 3, blen(mp) ? rd8(rd32(mp + B_RPTR)) : 0); k_freemsg(mp); break;
    case M_SETOPTS: {
        /* stroptions: so_flags, so_readopt (short at 4) ... */
        gaddr so = rd32(mp + B_RPTR);
        if (blen(mp) >= 6 && (rd32(so) & 0x0001 /* SO_READOPT */))
            ots_head_event(s, 4, rd16(so + 4));
        k_freemsg(mp);
        break;
    }
    default: k_freemsg(mp); break;
    }
}

/* The driver's write side: a message from above, for Open Transport's
 * driver under this stream (ot_streams.c). */
static void driver_take(gaddr q, gaddr mp)
{
    int s = stream_of_queue(q);
    if (s < 0 || !ot_providers[s].used) {
        k_freemsg(mp);
        return;
    }
    uint8_t type = mtype(mp);
    gaddr rq = RD(q);
    switch (type) {
    case M_DATA:
    case M_PROTO:
    case M_PCPROTO: {
        uint8_t *ctl, *data;
        int32_t clen, dlen;
        msg_bytes(mp, &ctl, &clen, &data, &dlen);
        uint8_t band = rd8(mp + B_BAND);
        k_freemsg(mp);
        ots_driver_take(s, ctl, clen, data, dlen, band, type == M_PCPROTO);
        bb_free(ctl);
        bb_free(data);
        break;
    }
    case M_IOCTL: {
        gaddr ib = rd32(mp + B_RPTR);
        uint32_t cmd = rd32(ib + IOC_CMD), count = rd32(ib + IOC_COUNT);
        gaddr dp = rd32(mp + B_CONT);
        int32_t outlen = -1, r;
        if (count == TRANSPARENT) {
            /* ours read the program's memory directly */
            gaddr arg = dp && blen(dp) >= 4 ? rd32(rd32(dp + B_RPTR)) : 0;
            r = ots_driver_ioctl(s, cmd, arg, -1, &outlen);
            wr32(ib + IOC_COUNT, 0);
        } else {
            if (dp && rd32(dp + B_CONT))
                k_pullupmsg(dp, -1);
            gaddr buf = dp ? rd32(dp + B_RPTR) : 0;
            int32_t cap = dp ? (int32_t)(rd32(rd32(dp + B_DATAP) + DB_LIM) - buf) : 0;
            /* the room the caller gave (ic_len), as far as the block holds it */
            int32_t room = (int32_t)count < cap ? (int32_t)count : cap;
            outlen = (int32_t)count;
            r = ots_driver_ioctl(s, cmd, buf, room, &outlen);
            if (dp && outlen >= 0 && outlen <= room)
                wr32(dp + B_WPTR, buf + (uint32_t)outlen);
            wr32(ib + IOC_COUNT, outlen >= 0 ? (uint32_t)outlen : 0);
        }
        if (r < 0 && r >= -3299) {
            set_mtype(mp, M_IOCNAK);
            wr32(ib + IOC_ERROR, (uint32_t)(-3199 - r));
        } else {
            set_mtype(mp, M_IOCACK);
            wr32(ib + IOC_ERROR, 0);
            wr32(ib + IOC_RVAL, (uint32_t)r);
        }
        k_putnext(rq, mp);
        break;
    }
    case M_FLUSH: {
        uint8_t how = blen(mp) ? rd8(rd32(mp + B_RPTR)) : 0;
        if (how & FLUSHW)
            flush_queue(q, FLUSHDATA, 0, false);
        if (how & FLUSHR) {
            flush_queue(rq, FLUSHDATA, 0, false);
            wr8(rd32(mp + B_RPTR), (uint8_t)(how & ~FLUSHW));
            k_putnext(rq, mp);
        } else {
            k_freemsg(mp);
        }
        break;
    }
    default: k_freemsg(mp); break;
    }
}

static void native_put(gaddr q, gaddr mp)
{
    gaddr put = qinfo_proc(q, QI_PUTP);
    if (put == tv_head_rput)
        head_take(q, mp);
    else if (put == tv_drv_wput)
        driver_take(q, mp);
    else
        k_putnext(q, mp); /* the head's write side, the driver's read side: on */
}

static void native_rput_head(ppc_cpu *c)
{
    head_take(R(0), R(1));
    RETURN(0);
}

static void native_wput_drv(ppc_cpu *c)
{
    driver_take(R(0), R(1));
    RETURN(0);
}

static void native_pass(ppc_cpu *c)
{
    k_putnext(R(0), R(1));
    RETURN(0);
}

/* ---- What ot_streams.c sends through a chain ---- */

/* A message from the head down. */
int32_t ot_kernel_send(int s, const uint8_t *ctl, int32_t clen, const uint8_t *data, int32_t dlen, uint8_t band,
                       bool hipri)
{
    if (!ot_kernel_has_chain(s))
        return OT_ERRNO(K_EINVAL);
    gaddr mp = msg_from(hipri ? M_PCPROTO : M_PROTO, ctl, clen, data, dlen, band);
    if (!mp)
        return OT_ERRNO(K_ENOSR);
    k_putnext(WR(chains[s].head), mp);
    kernel_done();
    return 0;
}

/* A message from Open Transport's driver up. */
void ot_kernel_up(int s, const uint8_t *ctl, int32_t clen, const uint8_t *data, int32_t dlen, uint8_t band,
                  bool hipri)
{
    if (!ot_kernel_has_chain(s))
        return;
    gaddr mp = msg_from(hipri ? M_PCPROTO : M_PROTO, ctl, clen, data, dlen, band);
    if (!mp)
        return;
    k_putnext(chains[s].drv, mp);
    kernel_done();
}

/* Whether the head can send down without blocking (I_CANPUT, POLLOUT). */
bool ot_kernel_canput(int s, int band)
{
    if (!ot_kernel_has_chain(s))
        return true;
    gaddr w = rd32(WR(chains[s].head) + Q_NEXT);
    (void)band;
    return k_canput(w) != 0;
}

/* I_FLUSH: M_FLUSH sent down; the driver turns its read part back up. */
void ot_kernel_flush(int s, int how, int band)
{
    if (!ot_kernel_has_chain(s))
        return;
    gaddr mp = k_allocb(2);
    if (!mp)
        return;
    set_mtype(mp, M_FLUSH);
    gaddr p = rd32(mp + B_RPTR);
    wr8(p, (uint8_t)(how | (band >= 0 ? FLUSHBAND : 0)));
    wr8(p + 1, (uint8_t)(band >= 0 ? band : 0));
    wr32(mp + B_WPTR, p + 2);
    if (how & FLUSHW)
        flush_queue(WR(chains[s].head), FLUSHDATA, 0, false);
    k_putnext(WR(chains[s].head), mp);
    kernel_done();
}

static int32_t wait_ioctl(int32_t timeout_s)
{
    uint32_t start = ticks_now();
    uint32_t limit = timeout_s < 0 ? 0xFFFFFFFFu : (uint32_t)(timeout_s ? timeout_s : 15) * 60;
    while (!ioc.done && !g_cpu->halted) {
        if (limit != 0xFFFFFFFFu && ticks_now() - start >= limit)
            break;
        if (drain_give_up())
            break;
        machine_pass_tick();
        opentransport_poll();
        ot_kernel_poll();
    }
    return ioc.done ? ioc.result : OT_ERRNO(K_ETIME);
}

/* I_STR down the chain (strioctl: ic_cmd, ic_timout, ic_len, ic_dp):
 * M_IOCTL with a copy of the data, the answer copied back and ic_len set. */
int32_t ot_kernel_strioctl(int s, gaddr strio)
{
    if (!ot_kernel_has_chain(s) || ioc.waiting)
        return OT_ERRNO(ioc.waiting ? K_EBUSY : K_EINVAL);
    uint32_t cmd = rd32(strio);
    int32_t timeout = (int32_t)rd32(strio + 4);
    int32_t len = (int32_t)rd32(strio + 8);
    gaddr dp = rd32(strio + 12);
    if (len < 0 || len > 0x40000)
        return OT_ERRNO(K_EINVAL);
    gaddr mp = k_allocb(IOCBLK_SIZE);
    /* the data block has room for the answer: at least what the caller
     * gave (Open Transport's stream head used a buffer of that size) */
    uint32_t room = (uint32_t)len < 1024 ? 1024 : (uint32_t)len;
    gaddr d = mp ? k_allocb(room) : 0;
    if (!d) {
        k_freemsg(mp);
        return OT_ERRNO(K_ENOSR);
    }
    if (len && dp)
        gmemcpy(rd32(d + B_RPTR), dp, (uint32_t)len);
    wr32(d + B_WPTR, rd32(d + B_RPTR) + (uint32_t)len);
    set_mtype(mp, M_IOCTL);
    gaddr ib = rd32(mp + B_RPTR);
    if (!++next_ioc_id)
        next_ioc_id = 1;
    wr32(ib + IOC_CMD, cmd);
    wr32(ib + IOC_ID, next_ioc_id);
    wr32(ib + IOC_COUNT, (uint32_t)len);
    wr32(mp + B_WPTR, ib + IOCBLK_SIZE);
    wr32(mp + B_CONT, d);
    ioc = (ioc_wait){ true, false, s, next_ioc_id, 0, dp, len, 0, false, 0 };
    k_putnext(WR(chains[s].head), mp);
    kernel_done();
    int32_t r = wait_ioctl(timeout);
    if (ioc.done && r >= 0) /* what came back (left as it was on an error) */
        wr32(strio + 8, (uint32_t)ioc.got_len);
    ioc.waiting = false;
    return r;
}

/* An ioctl the head doesn't know (OTIoctl(strm, cmd, arg)): a transparent
 * M_IOCTL whose data is the argument. */
int32_t ot_kernel_ioctl(int s, uint32_t cmd, gaddr arg)
{
    if (!ot_kernel_has_chain(s) || ioc.waiting)
        return OT_ERRNO(ioc.waiting ? K_EBUSY : K_EINVAL);
    gaddr mp = k_allocb(IOCBLK_SIZE);
    gaddr d = mp ? k_allocb(4) : 0;
    if (!d) {
        k_freemsg(mp);
        return OT_ERRNO(K_ENOSR);
    }
    wr32(rd32(d + B_RPTR), arg);
    wr32(d + B_WPTR, rd32(d + B_RPTR) + 4);
    set_mtype(mp, M_IOCTL);
    gaddr ib = rd32(mp + B_RPTR);
    if (!++next_ioc_id)
        next_ioc_id = 1;
    wr32(ib + IOC_CMD, cmd);
    wr32(ib + IOC_ID, next_ioc_id);
    wr32(ib + IOC_COUNT, TRANSPARENT);
    wr32(mp + B_WPTR, ib + IOCBLK_SIZE);
    wr32(mp + B_CONT, d);
    ioc = (ioc_wait){ true, false, s, next_ioc_id, 0, 0, 0, 0, true, arg };
    k_putnext(WR(chains[s].head), mp);
    kernel_done();
    int32_t r = wait_ioctl(15);
    ioc.waiting = false;
    return r;
}

/* ---- Multiplexing: I_LINK, I_PLINK, I_UNLINK, I_PUNLINK ---- */

enum { LB_QTOP = 0, LB_QBOT = 4, LB_INDEX = 8, LINKBLK_SIZE = 12 };
static int16_t next_muxid;

/* The lower stream (provider index lower) linked under s.  A driver of the
 * program's is told with M_IOCTL I_LINK and a linkblk, the lower stream's
 * head queues then running its lower qinit; Open Transport's drivers keep
 * the lower stream as it is.  The multiplexor ID, or an error. */
int32_t ot_kernel_link(int s, int lower, bool persistent)
{
    if (lower < 0 || lower == s || !ot_providers[lower].used)
        return OT_ERRNO(K_EINVAL);
    if (!ensure_chain(lower) || !ensure_chain(s))
        return OT_ERRNO(K_ENOSR);
    if (chains[lower].linked_to >= 0)
        return OT_ERRNO(K_EINVAL);
    if (++next_muxid <= 0)
        next_muxid = 1;
    int16_t id = next_muxid;
    int m = chains[s].drv_mod;
    if (m >= 0) {
        gaddr stab = kmods[m].stab;
        gaddr lh = chains[lower].head;
        gaddr mr = rd32(stab + ST_MUXRINIT), mw = rd32(stab + ST_MUXWINIT);
        if (!mr || !mw)
            return OT_ERRNO(K_EINVAL); /* not a multiplexor */
        gaddr mp = k_allocb(IOCBLK_SIZE);
        gaddr d = mp ? k_allocb(LINKBLK_SIZE) : 0;
        if (!d) {
            k_freemsg(mp);
            return OT_ERRNO(K_ENOSR);
        }
        wr32(lh + Q_QINFO, mr);
        wr32(WR(lh) + Q_QINFO, mw);
        wr32(lh + Q_PTR, 0);
        wr32(WR(lh) + Q_PTR, 0);
        gaddr lb = rd32(d + B_RPTR);
        wr32(lb + LB_QTOP, WR(chains[s].drv));
        wr32(lb + LB_QBOT, WR(lh));
        wr32(lb + LB_INDEX, (uint32_t)id);
        wr32(d + B_WPTR, lb + LINKBLK_SIZE);
        set_mtype(mp, M_IOCTL);
        gaddr ib = rd32(mp + B_RPTR);
        if (!++next_ioc_id)
            next_ioc_id = 1;
        wr32(ib + IOC_CMD, persistent ? I_PLINK : I_LINK);
        wr32(ib + IOC_ID, next_ioc_id);
        wr32(ib + IOC_COUNT, LINKBLK_SIZE);
        wr32(mp + B_WPTR, ib + IOCBLK_SIZE);
        wr32(mp + B_CONT, d);
        ioc = (ioc_wait){ true, false, s, next_ioc_id, 0, 0, 0, 0, false, 0 };
        k_putnext(WR(chains[s].head), mp);
        kernel_done();
        int32_t r = wait_ioctl(15);
        ioc.waiting = false;
        if (r < 0) {
            wr32(lh + Q_QINFO, qinit_head_r);
            wr32(WR(lh) + Q_QINFO, qinit_head_w);
            wr32(lh + Q_PTR, (uint32_t)lower + 1);
            wr32(WR(lh) + Q_PTR, (uint32_t)lower + 1);
            return r;
        }
    }
    chains[lower].linked_to = (int8_t)s;
    chains[lower].muxid = id;
    chains[lower].persistent = persistent;
    return id;
}

/* Unlink muxid (-1, MUXID_ALL: every one) from under s. */
int32_t ot_kernel_unlink(int s, int32_t muxid, bool persistent)
{
    int n = 0;
    for (int l = 0; l < MAX_PROVIDERS; l++) {
        if (!chains[l].head || chains[l].linked_to != s || chains[l].persistent != persistent)
            continue;
        if (muxid != -1 && chains[l].muxid != muxid)
            continue;
        int m = chains[s].drv_mod;
        gaddr lh = chains[l].head;
        if (m >= 0 && ot_kernel_has_chain(s)) {
            gaddr mp = k_allocb(IOCBLK_SIZE);
            gaddr d = mp ? k_allocb(LINKBLK_SIZE) : 0;
            if (d) {
                gaddr lb = rd32(d + B_RPTR);
                wr32(lb + LB_QTOP, WR(chains[s].drv));
                wr32(lb + LB_QBOT, WR(lh));
                wr32(lb + LB_INDEX, (uint32_t)chains[l].muxid);
                wr32(d + B_WPTR, lb + LINKBLK_SIZE);
                set_mtype(mp, M_IOCTL);
                gaddr ib = rd32(mp + B_RPTR);
                if (!++next_ioc_id)
                    next_ioc_id = 1;
                wr32(ib + IOC_CMD, persistent ? I_PUNLINK : I_UNLINK);
                wr32(ib + IOC_ID, next_ioc_id);
                wr32(ib + IOC_COUNT, LINKBLK_SIZE);
                wr32(mp + B_WPTR, ib + IOCBLK_SIZE);
                wr32(mp + B_CONT, d);
                ioc = (ioc_wait){ true, false, s, next_ioc_id, 0, 0, 0, 0, false, 0 };
                k_putnext(WR(chains[s].head), mp);
                kernel_done();
                wait_ioctl(15);
                ioc.waiting = false;
            } else {
                k_freemsg(mp);
            }
            wr32(lh + Q_QINFO, qinit_head_r);
            wr32(WR(lh) + Q_QINFO, qinit_head_w);
            wr32(lh + Q_PTR, (uint32_t)l + 1);
            wr32(WR(lh) + Q_PTR, (uint32_t)l + 1);
        }
        chains[l].linked_to = -1;
        chains[l].muxid = 0;
        n++;
    }
    return n || muxid == -1 ? 0 : OT_ERRNO(K_EINVAL);
}

/* Whether the stream is linked under another (the program can't use it). */
bool ot_kernel_is_linked(int s) { return ot_kernel_has_chain(s) && chains[s].linked_to >= 0; }

/* ---- Mentat's helpers ---- */

/* mi_open_comm's per-stream data: a header (the next and previous data,
 * the device) before the caller's part, the list's head the first data. */
enum { MIO_NEXT = 0, MIO_PREV = 4, MIO_DEV = 8, MIO_SIZE = 16 };

static gaddr mi_link(gaddr headp, uint32_t size, uint32_t dev)
{
    gaddr o = kalloc(MIO_SIZE + size);
    if (!o)
        return 0;
    gaddr ptr = o + MIO_SIZE;
    gaddr first = rd32(headp);
    wr32(o + MIO_NEXT, first);
    wr32(o + MIO_PREV, 0);
    wr32(o + MIO_DEV, dev);
    if (first)
        wr32(first - MIO_SIZE + MIO_PREV, ptr);
    wr32(headp, ptr);
    return ptr;
}

static void mi_unlink(gaddr headp, gaddr ptr)
{
    if (!ptr)
        return;
    gaddr o = ptr - MIO_SIZE;
    gaddr next = rd32(o + MIO_NEXT), prev = rd32(o + MIO_PREV);
    if (prev)
        wr32(prev - MIO_SIZE + MIO_NEXT, next);
    else if (headp && rd32(headp) == ptr)
        wr32(headp, next);
    if (next)
        wr32(next - MIO_SIZE + MIO_PREV, prev);
    tb_DisposePtr(o);
}

/* mi_open_comm(&head, size, q, devp, flag, sflag, credp): the stream's data
 * made and linked into the list; a clone open given the first free minor
 * number. */
static void k_mi_open_comm(ppc_cpu *c)
{
    gaddr headp = R(0), q = R(2), devp = R(3);
    uint32_t size = R(1), sflag = R(5);
    if (!headp || !q) {
        RETURN(K_EINVAL);
        return;
    }
    if (rd32(q + Q_PTR)) { /* a reopen */
        RETURN(0);
        return;
    }
    uint32_t dev = devp ? rd32(devp) : 0;
    if (sflag == CLONEOPEN) {
        uint32_t minor = 1;
        for (bool used = true; used && minor < 0x3FFFF;) {
            used = false;
            for (gaddr p = rd32(headp); p; p = rd32(p - MIO_SIZE + MIO_NEXT))
                if ((rd32(p - MIO_SIZE + MIO_DEV) & 0x3FFFF) == minor) {
                    used = true;
                    minor++;
                    break;
                }
        }
        dev = (dev & ~0x3FFFFu) | minor;
        if (devp)
            wr32(devp, dev);
    }
    gaddr ptr = mi_link(headp, size, dev);
    if (!ptr) {
        RETURN(K_ENOMEM);
        return;
    }
    wr32(RD(q) + Q_PTR, ptr);
    wr32(WR(q) + Q_PTR, ptr);
    RETURN(0);
}

/* mi_close_comm(&head, q) */
static void k_mi_close_comm(ppc_cpu *c)
{
    gaddr headp = R(0), q = R(1);
    gaddr ptr = q ? rd32(RD(q) + Q_PTR) : 0;
    mi_unlink(headp, ptr);
    if (q) {
        wr32(RD(q) + Q_PTR, 0);
        wr32(WR(q) + Q_PTR, 0);
    }
    RETURN(0);
}

/* mi_open_detached(&head, size, devp), mi_detach(q, ptr),
 * mi_close_detached(&head, ptr): data that outlives its stream. */
static void k_mi_open_detached(ppc_cpu *c)
{
    uint32_t dev = R(2) ? rd32(R(2)) : 0;
    RETURN(R(0) ? mi_link(R(0), R(1), dev) : 0);
}

static void k_mi_detach(ppc_cpu *c)
{
    gaddr q = R(0);
    if (q) {
        wr32(RD(q) + Q_PTR, 0);
        wr32(WR(q) + Q_PTR, 0);
    }
    RETURN(0);
}

static void k_mi_close_detached(ppc_cpu *c)
{
    mi_unlink(R(0), R(1));
    c->pc = c->lr;
}

static void k_mi_next_ptr(ppc_cpu *c) { RETURN(R(0) ? rd32(R(0) - MIO_SIZE + MIO_NEXT) : 0); }
static void k_mi_prev_ptr(ppc_cpu *c) { RETURN(R(0) ? rd32(R(0) - MIO_SIZE + MIO_PREV) : 0); }

/* mi_timer_alloc(q, size): an M_PCSIG message with room for size bytes
 * of the caller's after the timer's header, for q.  (Open Transport's
 * Mentat took the queue here and mi_timer(mp, msec) without it, as
 * IPNetMonitor's Proxy calls them; Solaris's later Mentat moved it.) */
static void k_mi_timer_alloc(ppc_cpu *c)
{
    gaddr q = R(0);
    uint32_t size = R(1);
    gaddr mp = size < 0x10000 ? k_allocb(MTB_SIZE + size) : 0;
    if (mp) {
        set_mtype(mp, M_PCSIG);
        gaddr base = rd32(mp + B_RPTR);
        wr32(base + MTB_Q, q);
        wr32(base + MTB_DUE, 0);
        wr32(base + MTB_STATE, TB_IDLE);
        wr32(mp + B_RPTR, base + MTB_SIZE);
        wr32(mp + B_WPTR, base + MTB_SIZE + size);
    }
    RETURN(mp);
}

/* mi_timer(mp, msec): mp put to its queue when msec have passed; -1 stops
 * it. */
static void timer_set(ppc_cpu *c, gaddr q, gaddr mp, int32_t ms);
static void k_mi_timer(ppc_cpu *c) { timer_set(c, 0, R(0), (int32_t)R(1)); }

static void timer_set(ppc_cpu *c, gaddr q, gaddr mp, int32_t ms)
{
    if (!mp) {
        c->pc = c->lr;
        return;
    }
    gaddr mtb = mtb_of(mp);
    uint32_t st = rd32(mtb + MTB_STATE);
    if (ms == -1) { /* stopped: whether it was running (mi_timer_cancel's answer) */
        if (st == TB_RUNNING) {
            timer_list(mp, false);
            wr32(mtb + MTB_STATE, TB_IDLE);
        } else if (st == TB_FIRED) {
            wr32(mtb + MTB_STATE, TB_RESCHEDULED); /* in a queue: dropped when it comes */
        }
        RETURN(st == TB_RUNNING);
        return;
    }
    if (q)
        wr32(mtb + MTB_Q, q);
    wr32(mtb + MTB_DUE, ticks_now() + ms_to_ticks((uint32_t)ms));
    if (st == TB_FIRED || st == TB_RESCHEDULED) {
        /* the old expiry still on its way: it is dropped, and the timer
         * set again once mi_timer_valid sees it */
        wr32(mtb + MTB_STATE, TB_RESCHEDULED);
        timer_list(mp, true);
        c->pc = c->lr;
        return;
    }
    wr32(mtb + MTB_STATE, TB_RUNNING);
    timer_list(mp, true);
    c->pc = c->lr;
}

/* mi_timer_valid(mp): whether an expired timer that arrived is to be acted
 * on (true), or was stopped, set again or freed meanwhile (false). */
static void k_mi_timer_valid(ppc_cpu *c)
{
    gaddr mp = R(0);
    gaddr mtb = mtb_of(mp);
    uint32_t st = rd32(mtb + MTB_STATE);
    if (st == TB_FIRED) {
        wr32(mtb + MTB_STATE, TB_IDLE);
        RETURN(1);
        return;
    }
    if (st == TB_TO_BE_FREED) {
        k_freemsg(mp);
    } else if (st == TB_RESCHEDULED) {
        bool listed = false;
        for (int i = 0; i < MAX_TIMERS; i++)
            listed |= timers[i] == mp;
        wr32(mtb + MTB_STATE, listed ? TB_RUNNING : TB_IDLE);
    }
    RETURN(0);
}

/* mi_timer_free(mp): freed now, or when an expiry on its way arrives. */
static void k_mi_timer_free(ppc_cpu *c)
{
    gaddr mp = R(0);
    if (!mp) {
        c->pc = c->lr;
        return;
    }
    gaddr mtb = mtb_of(mp);
    uint32_t st = rd32(mtb + MTB_STATE);
    timer_list(mp, false);
    if (st == TB_FIRED || st == TB_RESCHEDULED)
        wr32(mtb + MTB_STATE, TB_TO_BE_FREED);
    else
        k_freemsg(mp);
    c->pc = c->lr;
}

static void k_mi_timer_stop(ppc_cpu *c) { timer_set(c, 0, R(0), -1); }

/* mi_timer_move(q, mp): the timer's expiry goes to q instead. */
static void k_mi_timer_move(ppc_cpu *c)
{
    if (R(1))
        wr32(mtb_of(R(1)) + MTB_Q, R(0));
    c->pc = c->lr;
}

/* mi_timer_q_switch(mp, q, new_mp): the timer's expiry goes to q; the
 * timer, which stays mp here (new_mp is the caller's to free). */
static void k_mi_timer_q_switch(ppc_cpu *c)
{
    if (R(0))
        wr32(mtb_of(R(0)) + MTB_Q, R(1));
    RETURN(R(0));
}

/* mi_mpprintf(mp, fmt, ...): a line appended to the message as Mentat's
 * named-dispatch reports are made: text and its NUL, in new blocks as the
 * message fills. */
static void mp_append(gaddr mp, const char *s, size_t n)
{
    if (!mp)
        return;
    gaddr last = mp;
    while (rd32(last + B_CONT))
        last = rd32(last + B_CONT);
    size_t at = 0;
    while (at < n) {
        gaddr lim = rd32(rd32(last + B_DATAP) + DB_LIM);
        uint32_t room = lim - rd32(last + B_WPTR);
        if (!room) {
            gaddr nb = k_allocb(n - at > 1024 ? (uint32_t)(n - at) : 1024);
            if (!nb)
                return;
            wr32(last + B_CONT, nb);
            last = nb;
            continue;
        }
        uint32_t take = (uint32_t)(n - at) < room ? (uint32_t)(n - at) : room;
        gput(rd32(last + B_WPTR), s + at, take);
        wr32(last + B_WPTR, rd32(last + B_WPTR) + take);
        at += take;
    }
}

static void k_mi_mpprintf(ppc_cpu *c)
{
    size_t n;
    char *s = stdclib_format(c, R(1), 2, 0, &n);
    if (s) {
        mp_append(R(0), s, n + 1);
        bb_free(s);
    }
    RETURN(n);
}

/* mi_mpprintf_nr: the same with no NUL (more of the line follows). */
static void k_mi_mpprintf_nr(ppc_cpu *c)
{
    size_t n;
    char *s = stdclib_format(c, R(1), 2, 0, &n);
    if (s) {
        mp_append(R(0), s, n);
        bb_free(s);
    }
    RETURN(n);
}

static void k_mi_sprintf(ppc_cpu *c)
{
    size_t n;
    char *s = stdclib_format(c, R(1), 2, 0, &n);
    if (s && R(0))
        gput(R(0), s, (uint32_t)n + 1);
    bb_free(s);
    RETURN(n);
}

static void k_mi_strlen(ppc_cpu *c)
{
    uint32_t n = 0;
    while (R(0) && rd8(R(0) + n))
        n++;
    RETURN(n);
}

static void k_mi_strcmp(ppc_cpu *c)
{
    gaddr a = R(0), b = R(1);
    int32_t r = 0;
    for (uint32_t i = 0;; i++) {
        uint8_t x = rd8(a + i), y = rd8(b + i);
        if (x != y) {
            r = x < y ? -1 : 1;
            break;
        }
        if (!x)
            break;
    }
    RETURN(r);
}

/* mi_strtol(str, &end, base) */
static void k_mi_strtol(ppc_cpu *c)
{
    char buf[64];
    uint32_t i = 0;
    for (; i < sizeof buf - 1 && rd8(R(0) + i); i++)
        buf[i] = (char)rd8(R(0) + i);
    buf[i] = 0;
    char *end;
    long v = strtol(buf, &end, (int)R(2));
    if (R(1))
        wr32(R(1), R(0) + (uint32_t)(end - buf));
    RETURN((int32_t)v);
}

/* mi_offset_param(mp, offset, len): the address of len bytes at offset in
 * the first block, 0 if they aren't all there. */
static void k_mi_offset_param(ppc_cpu *c)
{
    gaddr mp = R(0);
    uint32_t off = R(1), len = R(2);
    if (!mp || !len || off > blen(mp) || len > blen(mp) - off) {
        RETURN(0);
        return;
    }
    RETURN(rd32(mp + B_RPTR) + off);
}

/* mi_offset_paramc(mp, offset, len): the same in any block of the message,
 * the offset counted from the first. */
static void k_mi_offset_paramc(ppc_cpu *c)
{
    uint32_t off = R(1), len = R(2);
    for (gaddr mp = R(0); mp && len; mp = rd32(mp + B_CONT)) {
        if (off < blen(mp)) {
            RETURN(len <= blen(mp) - off ? rd32(mp + B_RPTR) + off : 0);
            return;
        }
        off -= blen(mp);
    }
    RETURN(0);
}

/* mi_reallocb(mp, size): mp if its block holds size bytes, else a new
 * block of that size with mp's bytes and type (mp freed); 0 if none. */
static gaddr reallocb(gaddr mp, uint32_t size)
{
    if (!mp)
        return k_allocb(size);
    gaddr db = rd32(mp + B_DATAP);
    if (rd8(db + DB_REF) == 1 && rd32(db + DB_LIM) - rd32(db + DB_BASE) >= size) {
        uint32_t n = blen(mp);
        if (rd32(db + DB_LIM) - rd32(mp + B_RPTR) < size) {
            gmemcpy(rd32(db + DB_BASE), rd32(mp + B_RPTR), n);
            wr32(mp + B_RPTR, rd32(db + DB_BASE));
            wr32(mp + B_WPTR, rd32(db + DB_BASE) + n);
        }
        return mp;
    }
    gaddr nb = k_allocb(size);
    if (!nb)
        return 0;
    uint32_t n = blen(mp) < size ? blen(mp) : size;
    gmemcpy(rd32(nb + B_RPTR), rd32(mp + B_RPTR), n);
    wr32(nb + B_WPTR, rd32(nb + B_RPTR) + n);
    set_mtype(nb, mtype(mp));
    wr8(nb + B_BAND, rd8(mp + B_BAND));
    wr32(nb + B_CONT, rd32(mp + B_CONT));
    wr32(mp + B_CONT, 0);
    k_freeb(mp);
    return nb;
}

static void k_mi_reallocb(ppc_cpu *c) { RETURN(reallocb(R(0), R(1))); }

/* mi_reuse_proto(mp, size, keep_on_error): mp made a size-byte block to
 * answer in (its rest freed), or a new one; 0 if none could be had. */
static gaddr reuse_proto(gaddr mp, uint32_t size, bool keep)
{
    gaddr nb = mp;
    if (mp) {
        k_freemsg(k_unlinkb(mp));
        nb = reallocb(mp, size);
    } else {
        nb = k_allocb(size);
    }
    if (!nb) {
        if (mp && !keep)
            k_freemsg(mp);
        return 0;
    }
    wr32(nb + B_WPTR, rd32(nb + B_RPTR) + size);
    return nb;
}

static void k_mi_reuse_proto(ppc_cpu *c) { RETURN(reuse_proto(R(0), R(1), (R(2) & 0xFF) != 0)); }

/* mi_alloc(size, pri), mi_zalloc(size), mi_free(ptr): kernel memory. */
static void k_mi_alloc(ppc_cpu *c) { RETURN(tb_NewPtr((int32_t)R(0), true, false)); }
static void k_mi_zalloc(ppc_cpu *c) { RETURN(kalloc(R(0))); }
static void k_mi_free(ppc_cpu *c)
{
    if (R(0))
        tb_DisposePtr(R(0));
    c->pc = c->lr;
}

/* mi_bufcall(q, size, pri): q enabled when memory is to be had (now). */
static void k_mi_bufcall(ppc_cpu *c)
{
    k_qenable(R(0));
    c->pc = c->lr;
}

/* mi_set_sth_hiwat/lowat/maxblk/wroff(q, size): M_SETOPTS up. */
static void set_sth(ppc_cpu *c, uint32_t flag, uint32_t off)
{
    gaddr mp = k_allocb(36);
    if (!mp) {
        RETURN(0);
        return;
    }
    set_mtype(mp, M_SETOPTS);
    gaddr so = rd32(mp + B_RPTR);
    gmemset(so, 0, 36);
    wr32(so, flag);
    if (off == 6)
        wr16(so + 6, (uint16_t)R(1));
    else
        wr32(so + off, R(1));
    wr32(mp + B_WPTR, so + 36);
    k_putnext(RD(R(0)), mp);
    RETURN(1);
}
/* stroptions: so_flags, so_readopt (short), so_wroff (short), so_minpsz,
 * so_maxpsz, so_hiwat, so_lowat, so_band; SO_WROFF 0x2, SO_MAXPSZ 0x8,
 * SO_HIWAT 0x10, SO_LOWAT 0x20. */
static void k_mi_set_sth_hiwat(ppc_cpu *c) { set_sth(c, 0x10, 20); }
static void k_mi_set_sth_lowat(ppc_cpu *c) { set_sth(c, 0x20, 24); }
static void k_mi_set_sth_maxblk(ppc_cpu *c) { set_sth(c, 0x08, 16); }
static void k_mi_set_sth_wroff(ppc_cpu *c) { set_sth(c, 0x02, 6); }

/* mi_copy_done(q, mp, err): the ioctl answered: M_IOCACK, or M_IOCNAK
 * with err. */
static void k_mi_copy_done(ppc_cpu *c)
{
    gaddr q = R(0), mp = R(1);
    uint32_t err = R(2);
    if (!mp) {
        c->pc = c->lr;
        return;
    }
    gaddr ib = rd32(mp + B_RPTR);
    k_freemsg(k_unlinkb(mp));
    set_mtype(mp, err ? M_IOCNAK : M_IOCACK);
    wr32(ib + IOC_ERROR, err);
    wr32(ib + IOC_COUNT, 0);
    wr32(mp + B_WPTR, ib + IOCBLK_SIZE);
    k_qreply(q, mp);
    c->pc = c->lr;
}

/* Mentat's transparent-ioctl state rides in the copyreq's private field:
 * a block holding the user address of the argument and the step reached. */
enum { MI_COPY_IN = 1, MI_COPY_OUT = 2 };
static gaddr copy_state_block(gaddr mp)
{
    gaddr ib = rd32(mp + B_RPTR);
    if (mtype(mp) == M_IOCTL) {
        /* the transparent argument, from the ioctl's data */
        gaddr dp = rd32(mp + B_CONT);
        gaddr st = k_allocb(16);
        if (!st)
            return 0;
        gaddr p = rd32(st + B_RPTR);
        wr32(p, dp && blen(dp) >= 4 ? rd32(rd32(dp + B_RPTR)) : 0); /* user address */
        wr32(p + 4, 0); /* copy-ins done */
        wr32(p + 8, 0); /* copy-outs done */
        wr32(st + B_WPTR, p + 16);
        k_freemsg(k_unlinkb(mp));
        (void)ib;
        return st;
    }
    return rd32(ib + CQ_PRIVATE);
}

/* mi_copyin(q, mp, uaddr, len): M_COPYIN of len bytes from uaddr (or the
 * ioctl's argument's address, uaddr 0). */
static void k_mi_copyin(ppc_cpu *c)
{
    gaddr q = R(0), mp = R(1), uaddr = R(2);
    uint32_t len = R(3);
    gaddr st = copy_state_block(mp);
    if (!st) {
        c->gpr[4] = mp;
        c->gpr[5] = K_ENOMEM;
        k_mi_copy_done(c);
        return;
    }
    gaddr sp = rd32(st + B_RPTR);
    k_freemsg(k_unlinkb(mp));
    gaddr cq = rd32(mp + B_RPTR);
    if (rd32(rd32(mp + B_DATAP) + DB_LIM) - cq < COPYREQ_SIZE) {
        gaddr nb = reallocb(mp, COPYREQ_SIZE);
        if (!nb) {
            k_freemsg(st);
            c->pc = c->lr;
            return;
        }
        mp = nb;
        cq = rd32(mp + B_RPTR);
    }
    wr32(cq + CQ_ADDR, uaddr ? uaddr : rd32(sp));
    wr32(cq + CQ_SIZE, len);
    wr32(cq + CQ_FLAG, 0);
    wr32(cq + CQ_PRIVATE, st);
    wr32(sp + 4, rd32(sp + 4) + 1);
    wr32(mp + B_WPTR, cq + COPYREQ_SIZE);
    set_mtype(mp, M_COPYIN);
    k_qreply(q, mp);
    c->pc = c->lr;
}

/* mi_copyout_alloc(q, mp, uaddr, len): a block to fill for copying out to
 * uaddr (or the argument's address), kept with the ioctl until mi_copyout. */
static void k_mi_copyout_alloc(ppc_cpu *c)
{
    gaddr mp = R(1), uaddr = R(2);
    uint32_t len = R(3);
    gaddr st = copy_state_block(mp);
    if (!st) {
        RETURN(0);
        return;
    }
    gaddr sp = rd32(st + B_RPTR);
    gaddr ib = rd32(mp + B_RPTR);
    /* the state stays with the message: through the private field, which
     * mi_copyout reads */
    if (rd32(rd32(mp + B_DATAP) + DB_LIM) - ib < COPYREQ_SIZE) {
        RETURN(0);
        return;
    }
    wr32(ib + CQ_PRIVATE, st);
    gaddr d = k_allocb(len + 8);
    if (!d) {
        RETURN(0);
        return;
    }
    /* each block to copy out carries its address in front of the data */
    gaddr base = rd32(d + B_RPTR);
    wr32(base, uaddr ? uaddr : rd32(sp));
    wr32(base + 4, len);
    wr32(d + B_RPTR, base + 8);
    wr32(d + B_WPTR, base + 8);
    k_linkb(mp, d);
    RETURN(d);
}

/* mi_copyout(q, mp): the next block from mi_copyout_alloc copied out by an
 * M_COPYOUT; with none left, the ioctl is done. */
static void k_mi_copyout(ppc_cpu *c)
{
    gaddr q = R(0), mp = R(1);
    gaddr d = rd32(mp + B_CONT);
    if (!d) {
        c->gpr[5] = 0;
        k_mi_copy_done(c);
        return;
    }
    gaddr ib = rd32(mp + B_RPTR);
    gaddr st = rd32(ib + CQ_PRIVATE);
    k_unlinkb(mp);
    wr32(mp + B_CONT, rd32(d + B_CONT));
    wr32(d + B_CONT, 0);
    gaddr base = rd32(rd32(d + B_DATAP) + DB_BASE);
    gaddr cq = ib;
    wr32(cq + CQ_ADDR, rd32(base));
    wr32(cq + CQ_SIZE, blen(d));
    wr32(cq + CQ_FLAG, 0);
    wr32(cq + CQ_PRIVATE, st);
    if (st)
        wr32(rd32(st + B_RPTR) + 8, rd32(rd32(st + B_RPTR) + 8) + 1);
    /* the rest waits behind the data being sent */
    gaddr rest = rd32(mp + B_CONT);
    wr32(mp + B_CONT, d);
    if (rest)
        wr32(d + B_CONT, rest);
    wr32(mp + B_WPTR, cq + COPYREQ_SIZE);
    set_mtype(mp, M_COPYOUT);
    k_qreply(q, mp);
    c->pc = c->lr;
}

/* mi_copy_state(q, mp, &data): for an M_IOCDATA, the step it answers
 * (MI_COPY_CASE: direction and count, ((dir) << 8 | count)), -1 if the
 * copy failed (the ioctl then answered); *data the bytes copied in. */
static void k_mi_copy_state(ppc_cpu *c)
{
    gaddr mp = R(1), datap = R(2);
    gaddr cp = rd32(mp + B_RPTR);
    gaddr st = rd32(cp + CP_PRIVATE);
    if (rd32(cp + CP_RVAL)) {
        k_freemsg(st);
        c->gpr[5] = K_EAGAIN;
        k_mi_copy_done(c);
        c->gpr[3] = 0xFFFFFFFFu;
        return;
    }
    uint32_t ins = st ? rd32(rd32(st + B_RPTR) + 4) : 0, outs = st ? rd32(rd32(st + B_RPTR) + 8) : 0;
    if (datap)
        wr32(datap, rd32(mp + B_CONT));
    wr32(cp + CQ_PRIVATE, st);
    RETURN(outs ? (MI_COPY_OUT << 8 | outs) : (MI_COPY_IN << 8 | ins));
}

/* mi_copy_set_rval(mp, rval) */
static void k_mi_copy_set_rval(ppc_cpu *c)
{
    if (R(0))
        wr32(rd32(R(0) + B_RPTR) + IOC_RVAL, R(1));
    c->pc = c->lr;
}

/* ---- Mentat's TPI message builders ---- */

static gaddr tpi_alloc(gaddr reuse, uint32_t size, uint32_t prim, uint8_t type)
{
    gaddr mp = reuse ? reuse_proto(reuse, size, false) : k_allocb(size);
    if (!mp)
        return 0;
    gmemset(rd32(mp + B_RPTR), 0, size);
    wr32(rd32(mp + B_RPTR), prim);
    wr32(mp + B_WPTR, rd32(mp + B_RPTR) + size);
    set_mtype(mp, type);
    return mp;
}

/* A primitive with up to two (length, offset) parts after its fixed words. */
static gaddr tpi_build(gaddr trailer, uint32_t prim, uint32_t fixed, gaddr a, uint32_t alen, gaddr b, uint32_t blen_,
                       uint32_t at_a, uint32_t at_b, uint8_t type)
{
    uint32_t size = fixed + alen + blen_;
    gaddr mp = tpi_alloc(0, size, prim, type);
    if (!mp)
        return 0;
    gaddr p = rd32(mp + B_RPTR);
    if (at_a) {
        wr32(p + at_a, alen);
        wr32(p + at_a + 4, alen ? fixed : 0);
        if (alen && a)
            gmemcpy(p + fixed, a, alen);
    }
    if (at_b) {
        wr32(p + at_b, blen_);
        wr32(p + at_b + 4, blen_ ? fixed + alen : 0);
        if (blen_ && b)
            gmemcpy(p + fixed + alen, b, blen_);
    }
    if (trailer)
        wr32(mp + B_CONT, trailer);
    return mp;
}

enum {
    T_BIND_REQ = 101, T_CONN_REQ, T_CONN_RES, T_DATA_REQ, T_DISCON_REQ, T_EXDATA_REQ, T_INFO_REQ, T_OPTMGMT_REQ,
    T_ORDREL_REQ, T_UNBIND_REQ, T_UNITDATA_REQ, T_ADDR_REQ,
    T_BIND_ACK = 122, T_CONN_CON, T_CONN_IND, T_DATA_IND, T_DISCON_IND, T_ERROR_ACK, T_EXDATA_IND, T_INFO_ACK,
    T_OK_ACK, T_OPTMGMT_ACK, T_ORDREL_IND, T_UNITDATA_IND, T_UDERROR_IND,
};

/* mi_tpi_ack_alloc(mp, size, type) */
static void k_mi_tpi_ack_alloc(ppc_cpu *c) { RETURN(tpi_alloc(R(0), R(1), R(2), M_PCPROTO)); }
/* mi_tpi_err_ack_alloc(mp, tlierr, unixerr): T_ERROR_ACK for mp's primitive */
static void k_mi_tpi_err_ack_alloc(ppc_cpu *c)
{
    gaddr mp = R(0);
    uint32_t prim = mp && blen(mp) >= 4 ? rd32(rd32(mp + B_RPTR)) : 0;
    gaddr a = tpi_alloc(mp, 16, T_ERROR_ACK, M_PCPROTO);
    if (a) {
        gaddr p = rd32(a + B_RPTR);
        wr32(p + 4, prim);
        wr32(p + 8, R(1));
        wr32(p + 12, R(2));
    }
    RETURN(a);
}
/* mi_tpi_ok_ack_alloc(mp): T_OK_ACK for mp's primitive */
static void k_mi_tpi_ok_ack_alloc(ppc_cpu *c)
{
    gaddr mp = R(0);
    uint32_t prim = mp && blen(mp) >= 4 ? rd32(rd32(mp + B_RPTR)) : 0;
    gaddr a = tpi_alloc(mp, 8, T_OK_ACK, M_PCPROTO);
    if (a)
        wr32(rd32(a + B_RPTR) + 4, prim);
    RETURN(a);
}
/* mi_tpi_conn_con(trailer, src, srclen, opt, optlen) */
static void k_mi_tpi_conn_con(ppc_cpu *c)
{
    RETURN(tpi_build(R(0), T_CONN_CON, 20, R(1), R(2), R(3), R(4), 4, 12, M_PROTO));
}
/* mi_tpi_conn_ind(trailer, src, srclen, opt, optlen, seqnum) */
static void k_mi_tpi_conn_ind(ppc_cpu *c)
{
    gaddr mp = tpi_build(R(0), T_CONN_IND, 24, R(1), R(2), R(3), R(4), 4, 12, M_PROTO);
    if (mp)
        wr32(rd32(mp + B_RPTR) + 20, R(5));
    RETURN(mp);
}
/* mi_tpi_conn_req(trailer, dst, dstlen, opt, optlen) */
static void k_mi_tpi_conn_req(ppc_cpu *c)
{
    RETURN(tpi_build(R(0), T_CONN_REQ, 20, R(1), R(2), R(3), R(4), 4, 12, M_PROTO));
}
/* mi_tpi_data_ind/req, mi_tpi_exdata_ind/req(trailer, flags, type) */
static void data_prim(ppc_cpu *c, uint32_t prim)
{
    gaddr mp = tpi_alloc(0, 8, prim, M_PROTO);
    if (mp) {
        wr32(rd32(mp + B_RPTR) + 4, R(1)); /* MORE_flag */
        wr32(mp + B_CONT, R(0));
    }
    RETURN(mp);
}
static void k_mi_tpi_data_ind(ppc_cpu *c) { data_prim(c, T_DATA_IND); }
static void k_mi_tpi_data_req(ppc_cpu *c) { data_prim(c, T_DATA_REQ); }
static void k_mi_tpi_exdata_ind(ppc_cpu *c) { data_prim(c, T_EXDATA_IND); }
static void k_mi_tpi_exdata_req(ppc_cpu *c) { data_prim(c, T_EXDATA_REQ); }
/* mi_tpi_discon_ind(trailer, reason, seqnum) */
static void k_mi_tpi_discon_ind(ppc_cpu *c)
{
    gaddr mp = tpi_alloc(0, 12, T_DISCON_IND, M_PROTO);
    if (mp) {
        wr32(rd32(mp + B_RPTR) + 4, R(1));
        wr32(rd32(mp + B_RPTR) + 8, R(2));
        wr32(mp + B_CONT, R(0));
    }
    RETURN(mp);
}
/* mi_tpi_discon_req(trailer, seqnum) */
static void k_mi_tpi_discon_req(ppc_cpu *c)
{
    gaddr mp = tpi_alloc(0, 8, T_DISCON_REQ, M_PROTO);
    if (mp) {
        wr32(rd32(mp + B_RPTR) + 4, R(1));
        wr32(mp + B_CONT, R(0));
    }
    RETURN(mp);
}
static void k_mi_tpi_info_req(ppc_cpu *c) { RETURN(tpi_alloc(0, 4, T_INFO_REQ, M_PCPROTO)); }
static void k_mi_tpi_ordrel_ind(ppc_cpu *c) { RETURN(tpi_alloc(0, 4, T_ORDREL_IND, M_PROTO)); }
static void k_mi_tpi_ordrel_req(ppc_cpu *c) { RETURN(tpi_alloc(0, 4, T_ORDREL_REQ, M_PROTO)); }
/* mi_tpi_uderror_ind(dst, dstlen, opt, optlen, error) */
static void k_mi_tpi_uderror_ind(ppc_cpu *c)
{
    gaddr mp = tpi_build(0, T_UDERROR_IND, 24, R(0), R(1), R(2), R(3), 4, 12, M_PROTO);
    if (mp)
        wr32(rd32(mp + B_RPTR) + 20, R(4));
    RETURN(mp);
}
/* mi_tpi_unitdata_ind/req(trailer, addr, addrlen, opt, optlen) */
static void k_mi_tpi_unitdata_ind(ppc_cpu *c)
{
    RETURN(tpi_build(R(0), T_UNITDATA_IND, 20, R(1), R(2), R(3), R(4), 4, 12, M_PROTO));
}
static void k_mi_tpi_unitdata_req(ppc_cpu *c)
{
    RETURN(tpi_build(R(0), T_UNITDATA_REQ, 20, R(1), R(2), R(3), R(4), 4, 12, M_PROTO));
}

/* ---- The STREAMS utilities as PowerPC calls ---- */

static void k_allocb_(ppc_cpu *c) { RETURN(k_allocb(R(0))); }
static void k_esballoc_(ppc_cpu *c) { RETURN(k_esballoc(R(0), R(1), R(3))); }
/* allocbi(size, pri, freeFunc, arg, base): an esballoc whose free routine
 * is given directly (Open Transport's). */
static void k_allocbi(ppc_cpu *c)
{
    if (!R(4)) {
        RETURN(k_allocb(R(0)));
        return;
    }
    gaddr frtn = kalloc(8);
    if (!frtn) {
        RETURN(0);
        return;
    }
    wr32(frtn, R(2));
    wr32(frtn + 4, R(3));
    RETURN(k_esballoc(R(4), R(0), frtn));
}
static void k_freeb_(ppc_cpu *c) { k_freeb(R(0)); RETURN(0); }
static void k_freemsg_(ppc_cpu *c) { k_freemsg(R(0)); RETURN(0); }
static void k_dupb_(ppc_cpu *c) { RETURN(R(0) ? k_dupb(R(0)) : 0); }
static void k_dupmsg_(ppc_cpu *c) { RETURN(R(0) ? k_dupmsg(R(0)) : 0); }
static void k_copyb_(ppc_cpu *c) { RETURN(R(0) ? k_copyb(R(0)) : 0); }
static void k_copymsg_(ppc_cpu *c) { RETURN(R(0) ? k_copymsg(R(0)) : 0); }
static void k_msgdsize_(ppc_cpu *c) { RETURN(k_msgdsize(R(0))); }
static void k_pullupmsg_(ppc_cpu *c) { RETURN(R(0) ? k_pullupmsg(R(0), (int32_t)R(1)) : 0); }
static void k_adjmsg_(ppc_cpu *c) { RETURN(R(0) ? k_adjmsg(R(0), (int32_t)R(1)) : 0); }
static void k_linkb_(ppc_cpu *c)
{
    if (R(0))
        k_linkb(R(0), R(1));
    RETURN(0);
}
static void k_unlinkb_(ppc_cpu *c) { RETURN(R(0) ? k_unlinkb(R(0)) : 0); }
static void k_rmvb_(ppc_cpu *c) { RETURN(R(0) ? k_rmvb(R(0), R(1)) : 0xFFFFFFFFu); }
static void k_testb(ppc_cpu *c) { RETURN(R(0) <= 0x100000); }
static void k_bufcall(ppc_cpu *c) { RETURN(add_call(R(2), R(3), 0)); }
static void k_esbbcall(ppc_cpu *c) { RETURN(add_call(R(1), R(2), 0)); }
static void k_unbufcall(ppc_cpu *c) { cancel_call(R(0)); RETURN(0); }
/* timeout(func, arg, ticks): func(arg) after that many ticks */
static void k_timeout(ppc_cpu *c)
{
    uint32_t t = R(2) ? R(2) : 1;
    RETURN(add_call(R(0), R(1), ticks_now() + t));
}
static void k_untimeout(ppc_cpu *c) { cancel_call(R(0)); RETURN(0); }
static void k_put_(ppc_cpu *c) { k_put(R(0), R(1)); kernel_done(); RETURN(0); }
static void k_putnext_(ppc_cpu *c) { k_putnext(R(0), R(1)); kernel_done(); RETURN(0); }
static void k_qreply_(ppc_cpu *c) { if (R(0)) k_qreply(R(0), R(1)); kernel_done(); RETURN(0); }
static void k_putq_(ppc_cpu *c) { RETURN(k_putq(R(0), R(1))); }
static void k_putbq_(ppc_cpu *c) { RETURN(k_putbq(R(0), R(1))); }
static void k_getq_(ppc_cpu *c) { RETURN(R(0) ? k_getq(R(0)) : 0); }
static void k_insq(ppc_cpu *c)
{
    gaddr q = R(0), emp = R(1), mp = R(2);
    if (!q || !mp) {
        RETURN(0);
        return;
    }
    q_insert(q, emp, mp);
    if (high_pri(mp))
        k_qenable(q);
    RETURN(1);
}
static void k_rmvq(ppc_cpu *c)
{
    if (R(0) && R(1))
        q_remove(R(0), R(1));
    RETURN(0);
}
static void k_flushq(ppc_cpu *c)
{
    if (R(0))
        flush_queue(R(0), (int32_t)R(1), 0, false);
    RETURN(0);
}
static void k_flushband(ppc_cpu *c)
{
    if (R(0)) {
        if (R(1) & 0xFF)
            flush_queue(R(0), (int32_t)R(2), (uint8_t)R(1), true);
        else
            flush_queue(R(0), (int32_t)R(2), 0, true);
    }
    RETURN(0);
}
static void k_canput_(ppc_cpu *c) { RETURN(k_canput(R(0))); }
static void k_bcanput(ppc_cpu *c) { RETURN(k_canput(R(0))); }
static void k_canputnext(ppc_cpu *c) { RETURN(R(0) ? k_canput(rd32(R(0) + Q_NEXT)) : 1); }
static void k_bcanputnext(ppc_cpu *c) { RETURN(R(0) ? k_canput(rd32(R(0) + Q_NEXT)) : 1); }
static void k_qenable_(ppc_cpu *c) { k_qenable(R(0)); RETURN(0); }
static void k_noenable(ppc_cpu *c) { if (R(0)) setf(R(0), QNOENB); RETURN(0); }
static void k_enableok(ppc_cpu *c) { if (R(0)) clrf(R(0), QNOENB); RETURN(0); }
static void k_qsize_(ppc_cpu *c) { RETURN(R(0) ? k_qsize(R(0)) : 0); }
static void k_backq_(ppc_cpu *c) { RETURN(R(0) ? k_backq(R(0)) : 0); }
static void k_OTHERQ(ppc_cpu *c) { RETURN(R(0) ? OTHERQ(R(0)) : 0); }
static void k_RD(ppc_cpu *c) { RETURN(R(0) ? RD(R(0)) : 0); }
static void k_WR(ppc_cpu *c) { RETURN(R(0) ? WR(R(0)) : 0); }
static void k_qprocs(ppc_cpu *c) { RETURN(0); }

/* putctl(q, type), putctl1(q, type, param), putnextctl..: a control
 * message of no data (or one byte) put; 0 for a data type. */
static int32_t put_ctl(gaddr q, uint32_t type, int param, bool next)
{
    uint8_t t = (uint8_t)type;
    if (!q || t == M_DATA || t == M_PROTO || t == M_PCPROTO || t == M_DELAY)
        return 0;
    gaddr mp = k_allocb(param >= 0 ? 1 : 0);
    if (!mp)
        return 0;
    set_mtype(mp, t);
    if (param >= 0) {
        wr8(rd32(mp + B_RPTR), (uint8_t)param);
        wr32(mp + B_WPTR, rd32(mp + B_RPTR) + 1);
    }
    if (next)
        k_putnext(q, mp);
    else
        k_put(q, mp);
    kernel_done();
    return 1;
}
static void k_putctl(ppc_cpu *c) { RETURN(put_ctl(R(0), R(1), -1, false)); }
static void k_putctl1(ppc_cpu *c) { RETURN(put_ctl(R(0), R(1), (uint8_t)R(2), false)); }
static void k_putnextctl(ppc_cpu *c) { RETURN(put_ctl(R(0), R(1), -1, true)); }
static void k_putnextctl1(ppc_cpu *c) { RETURN(put_ctl(R(0), R(1), (uint8_t)R(2), true)); }

/* strqget(q, what, band, &val) and strqset(q, what, band, val) */
static void k_strqget(ppc_cpu *c)
{
    gaddr q = R(0);
    uint32_t v;
    switch (R(1)) {
    case QHIWAT: v = rd32(q + Q_HIWAT); break;
    case QLOWAT: v = rd32(q + Q_LOWAT); break;
    case QMAXPSZ: v = rd32(q + Q_MAXPSZ); break;
    case QMINPSZ: v = rd32(q + Q_MINPSZ); break;
    case QCOUNT: v = rd32(q + Q_COUNT); break;
    case QFIRST: v = rd32(q + Q_FIRST); break;
    case QLAST: v = rd32(q + Q_LAST); break;
    case QFLAG: v = gb(q); break;
    default: RETURN(K_EINVAL); return;
    }
    if (R(3))
        wr32(R(3), v);
    RETURN(0);
}
static void k_strqset(ppc_cpu *c)
{
    gaddr q = R(0);
    switch (R(1)) {
    case QHIWAT: wr32(q + Q_HIWAT, R(3)); break;
    case QLOWAT: wr32(q + Q_LOWAT, R(3)); break;
    case QMAXPSZ: wr32(q + Q_MAXPSZ, R(3)); break;
    case QMINPSZ: wr32(q + Q_MINPSZ, R(3)); break;
    default: RETURN(K_EINVAL); return;
    }
    RETURN(0);
}

/* OTFindPortByDev(dev): the kernel's record (TPortRecord) of the port of
 * the link stream a module was opened on (a module below IP asks which
 * port it is on). */
static void k_OTFindPortByDev(ppc_cpu *c) { RETURN(ot_link_port_by_dev(R(0))); }

/* OTDebugStr(str), OTDebugBreak(str): the module's message to the log. */
static void k_debugstr(ppc_cpu *c)
{
    char s[256];
    uint32_t i = 0;
    for (; R(0) && i < sizeof s - 1 && rd8(R(0) + i); i++)
        s[i] = (char)rd8(R(0) + i);
    s[i] = 0;
    LOGF(LOG_UNIMPL, "OT: module says \"%s\"\n", s);
    c->pc = c->lr;
}

const ppc_export otk_exports[] = {
    { "allocb", k_allocb_ }, { "allocbi", k_allocbi }, { "esballoc", k_esballoc_ }, { "freeb", k_freeb_ },
    { "freemsg", k_freemsg_ }, { "dupb", k_dupb_ }, { "dupmsg", k_dupmsg_ }, { "copyb", k_copyb_ },
    { "copymsg", k_copymsg_ }, { "msgdsize", k_msgdsize_ }, { "pullupmsg", k_pullupmsg_ }, { "adjmsg", k_adjmsg_ },
    { "linkb", k_linkb_ }, { "unlinkb", k_unlinkb_ }, { "rmvb", k_rmvb_ }, { "testb", k_testb },
    { "bufcall", k_bufcall }, { "esbbcall", k_esbbcall }, { "unbufcall", k_unbufcall }, { "timeout", k_timeout },
    { "untimeout", k_untimeout }, { "put", k_put_ }, { "putnext", k_putnext_ }, { "qreply", k_qreply_ },
    { "putq", k_putq_ }, { "putbq", k_putbq_ }, { "getq", k_getq_ }, { "insq", k_insq }, { "rmvq", k_rmvq },
    { "flushq", k_flushq }, { "flushband", k_flushband }, { "canput", k_canput_ }, { "bcanput", k_bcanput },
    { "canputnext", k_canputnext }, { "bcanputnext", k_bcanputnext }, { "qenable", k_qenable_ },
    { "noenable", k_noenable }, { "enableok", k_enableok }, { "qsize", k_qsize_ }, { "backq", k_backq_ },
    { "OTHERQ", k_OTHERQ }, { "RD", k_RD }, { "WR", k_WR }, { "qprocson", k_qprocs }, { "qprocsoff", k_qprocs },
    { "putctl", k_putctl }, { "putctl1", k_putctl1 }, { "putnextctl", k_putnextctl },
    { "putnextctl1", k_putnextctl1 }, { "strqget", k_strqget }, { "strqset", k_strqset },
    { "mi_open_comm", k_mi_open_comm }, { "mi_close_comm", k_mi_close_comm },
    { "mi_open_detached", k_mi_open_detached }, { "mi_detach", k_mi_detach },
    { "mi_close_detached", k_mi_close_detached }, { "mi_next_ptr", k_mi_next_ptr }, { "mi_prev_ptr", k_mi_prev_ptr },
    { "mi_timer_alloc", k_mi_timer_alloc }, { "mi_timer", k_mi_timer }, { "mi_timer_valid", k_mi_timer_valid },
    { "mi_timer_free", k_mi_timer_free }, { "mi_timer_stop", k_mi_timer_stop }, { "mi_timer_cancel", k_mi_timer_stop },
    { "mi_timer_move", k_mi_timer_move }, { "mi_timer_q_switch", k_mi_timer_q_switch },
    { "mi_mpprintf", k_mi_mpprintf }, { "mi_mpprintf_nr", k_mi_mpprintf_nr }, { "mi_sprintf", k_mi_sprintf },
    { "mi_strlen", k_mi_strlen }, { "mi_strcmp", k_mi_strcmp }, { "mi_strtol", k_mi_strtol },
    { "mi_offset_param", k_mi_offset_param }, { "mi_offset_paramc", k_mi_offset_paramc },
    { "mi_reallocb", k_mi_reallocb }, { "mi_reuse_proto", k_mi_reuse_proto }, { "mi_alloc", k_mi_alloc },
    { "mi_zalloc", k_mi_zalloc }, { "mi_free", k_mi_free }, { "mi_bufcall", k_mi_bufcall },
    { "mi_set_sth_hiwat", k_mi_set_sth_hiwat }, { "mi_set_sth_lowat", k_mi_set_sth_lowat },
    { "mi_set_sth_maxblk", k_mi_set_sth_maxblk }, { "mi_set_sth_wroff", k_mi_set_sth_wroff },
    { "mi_copy_done", k_mi_copy_done }, { "mi_copyin", k_mi_copyin }, { "mi_copyout", k_mi_copyout },
    { "mi_copyout_alloc", k_mi_copyout_alloc }, { "mi_copy_state", k_mi_copy_state },
    { "mi_copy_set_rval", k_mi_copy_set_rval },
    { "mi_tpi_ack_alloc", k_mi_tpi_ack_alloc }, { "mi_tpi_err_ack_alloc", k_mi_tpi_err_ack_alloc },
    { "mi_tpi_ok_ack_alloc", k_mi_tpi_ok_ack_alloc }, { "mi_tpi_conn_con", k_mi_tpi_conn_con },
    { "mi_tpi_conn_ind", k_mi_tpi_conn_ind }, { "mi_tpi_conn_req", k_mi_tpi_conn_req },
    { "mi_tpi_data_ind", k_mi_tpi_data_ind }, { "mi_tpi_data_req", k_mi_tpi_data_req },
    { "mi_tpi_exdata_ind", k_mi_tpi_exdata_ind }, { "mi_tpi_exdata_req", k_mi_tpi_exdata_req },
    { "mi_tpi_discon_ind", k_mi_tpi_discon_ind }, { "mi_tpi_discon_req", k_mi_tpi_discon_req },
    { "mi_tpi_info_req", k_mi_tpi_info_req }, { "mi_tpi_ordrel_ind", k_mi_tpi_ordrel_ind },
    { "mi_tpi_ordrel_req", k_mi_tpi_ordrel_req }, { "mi_tpi_uderror_ind", k_mi_tpi_uderror_ind },
    { "mi_tpi_unitdata_ind", k_mi_tpi_unitdata_ind }, { "mi_tpi_unitdata_req", k_mi_tpi_unitdata_req },
    { "OTFindPortByDev", k_OTFindPortByDev }, { "OTDebugStr", k_debugstr }, { "OTDebugBreak", k_debugstr },
};
const unsigned otk_export_count = sizeof otk_exports / sizeof otk_exports[0];

void ot_kernel_reset(void)
{
    memset(qpairs, 0, sizeof qpairs);
    memset(chains, 0, sizeof chains);
    memset(kmods, 0, sizeof kmods);
    nkmods = 0;
    memset(calls, 0, sizeof calls);
    memset(timers, 0, sizeof timers);
    memset(&ioc, 0, sizeof ioc);
    nrunq = 0;
    kdepth = 0;
    running = false;
    tv_head_rput = tv_head_wput = tv_drv_wput = tv_drv_rput = 0;
    qinit_head_r = qinit_head_w = qinit_drv_r = qinit_drv_w = 0;
    head_minfo = 0;
}

/* The program's modules on a stream, the topmost first (I_LOOK, I_FIND
 * and I_LIST on an endpoint). */
int ot_kernel_names(int s, char (*names)[32], int max)
{
    if (!ot_kernel_has_chain(s))
        return 0;
    int n = 0;
    for (gaddr w = rd32(WR(chains[s].head) + Q_NEXT); w && n < max; w = rd32(w + Q_NEXT)) {
        int i = pair_index(w);
        if (i < 0 || qpairs[i].role != ROLE_MODULE)
            break;
        snprintf(names[n++], 32, "%s", kmods[qpairs[i].mod].name);
    }
    return n;
}

/* An endpoint's stream given a chain, for the modules on it: messages the
 * endpoint's calls make pass through them and end at its head and driver,
 * which are Open Transport's (the endpoint itself works on the host's
 * socket). */
bool ot_kernel_chain(int s) { return ensure_chain(s); }

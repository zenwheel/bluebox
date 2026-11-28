/*
 * The Shared Library Manager for PowerPC code (ASLM 2.0).
 *
 * The PowerPC glue (LibraryManagerPPC.o) finds the manager with
 * GetSharedLibrary("SLMGlobal") and FindSymbol "__gSLMGlobal": a
 * variable holding the global.  Its fields are the 68k global's (aslm.c),
 * the routines PowerPC ones: the root TLibraryManager's vtable holds
 * pointers to transition vectors, and the dispatchers at $78-$88 are
 * pointers to transition vectors.  A stub record is the 68k one (the
 * bound routine a transition vector); a stub comes to the dispatcher with
 * r12 at its record, r11 the caller's TLibraryManager and its arguments
 * in r3-r10 and in the caller's parameter area (where the stub stored
 * them, r1+$18 on), the return address in LR: the dispatcher binds the
 * record and goes on to the routine as if called.
 *
 * The root TLibraryManager's PowerPC vtable (slots as offsets):
 *
 *   $70  InitLibraryManager by a client that has one: one more use
 *   $74  InitLibraryManager(&gLibraryManager, frame, poolSize, zone,
 *        memType, nonApp): OSErr
 *   $78  CleanupLibraryManager(&gLibraryManager, nonApp): whether the
 *        manager may go
 *
 * Libraries of PowerPC code ('Libr' resources) hold a fragment in their
 * code resource (the 'Libr''s ID, else 0); its main symbol is the
 * library's entry, called as a 68k library's is.
 */
#include <stdio.h>
#include <string.h>

#include "aslm.h"
#include "forks.h"
#include "ppc_bridge.h"
#include "tb_internal.h"

/* TLibraryManager's vtable, and the library side's (what a library's
 * record holds at $14), as for 68k code (aslm.c). */
static gaddr gppc, varppc, rootppc, vtppc, libsideppc, vtlibppc;
static gaddr disp_tv[ASLM_KINDS];
static gaddr vt_tv[2 * ASLM_VT_SLOTS];
static gaddr missing_tv;

#define RET(v) do { c->gpr[3] = (uint32_t)(v); c->pc = c->lr; } while (0)

static void prepare(void);
static bool start_ppc(int li, gaddr main_tv);

gaddr aslm_ppc_global(void)
{
    prepare();
    return gppc;
}

gaddr aslm_ppc_global_var(void)
{
    prepare();
    return varppc;
}

static gaddr new_manager_ppc(void)
{
    gaddr lm = tb_NewPtr(ASLM_MGR_SIZE, true, true);
    if (lm) {
        wr32(lm, vtppc);
        wr32(lm + ASLM_MGR_USERS, 1);
    }
    return lm;
}

static void vt_ppc(ppc_cpu *c)
{
    int n = -1;
    if (c->gpr[2] < 2 * ASLM_VT_SLOTS)
        n = (int)c->gpr[2];
    for (int i = 0; n < 0 && i < 2 * ASLM_VT_SLOTS; i++)
        if (vt_tv[i] && vt_tv[i] == c->gpr[12])
            n = i;
    bool library = n >= ASLM_VT_SLOTS;
    int slot = n < 0 ? -1 : (n % ASLM_VT_SLOTS) * 4;
    gaddr self = c->gpr[3];
    if (library) {
        switch (slot) {
        case 0x28: /* NewExportList(count), as a library's entry 3 calls it */
            RET(aslm_new_export_list(c->gpr[4]));
            return;
        case 0x2C: /* AddExport(list, initProc, idRecord): the list */
            aslm_add_export(c->gpr[5], c->gpr[6]);
            RET(c->gpr[4]);
            return;
        case 0x30: /* SetClassExports(cookie, vtable, table, parent's ID record, size, flags) */
            aslm_set_class_exports(c->gpr[4], c->gpr[5], c->gpr[6], c->gpr[7], (int32_t)c->gpr[8], c->gpr[9]);
            RET(0);
            return;
        case 0x34: /* SetExportTable(cookie, table, x) */
            aslm_set_exports(c->gpr[4], c->gpr[5]);
            RET(0);
            return;
        case 0x3C: /* a class's record (idRecord, load): a parent's, its vtable at +0 */
            RET(aslm_class_record(c->gpr[4], c->gpr[5] != 0, true));
            return;
        default:
            LOGF(LOG_UNIMPL, "aslm: a library's call +$%02X(%08X, %08X, %08X, %08X) not supported (PowerPC, from %08X)\n",
                 slot, self, c->gpr[4], c->gpr[5], c->gpr[6], c->lr);
            RET(0);
            return;
        }
    }
    switch (slot) {
    case 0x70:
        if (self && self != rootppc)
            wr32(self + ASLM_MGR_USERS, rd32(self + ASLM_MGR_USERS) + 1);
        RET(0);
        return;
    case 0x74: {
        gaddr var = c->gpr[4];
        gaddr lm = new_manager_ppc();
        if (!lm) {
            RET((int32_t)ASLM_ERR_NO_MEMORY);
            return;
        }
        if (var)
            wr32(var, lm);
        aslm_clients++;
        aslm_set_current_client(lm);
        LOGF(LOG_TRAPS, "aslm: InitLibraryManager (PowerPC) -> %08X\n", lm);
        RET(0);
        return;
    }
    case 0x78: {
        gaddr var = c->gpr[4];
        gaddr lm = var ? rd32(var) : 0;
        if (lm && lm != rootppc) {
            uint32_t users = rd32(lm + ASLM_MGR_USERS);
            if (users > 1) {
                wr32(lm + ASLM_MGR_USERS, users - 1);
                RET(0);
                return;
            }
            if (aslm_current_client() == lm)
                aslm_set_current_client(0);
            aslm_client_gone(lm);
            tb_DisposePtr(lm);
            if (aslm_clients > 0)
                aslm_clients--;
        }
        if (var)
            wr32(var, 0);
        RET(0);
        return;
    }
    default: {
        uint32_t a[6], r = 0;
        for (int i = 0; i < 6; i++)
            a[i] = c->gpr[3 + i];
        if (slot >= 0 && aslm_client_method(slot, a, true, &r)) { /* by class ID (aslm_class.c) */
            RET(r);
            return;
        }
        LOGF(LOG_UNIMPL, "aslm: TLibraryManager +$%02X(%08X, %08X, %08X, %08X) not supported (PowerPC, from %08X)\n",
             slot, self, c->gpr[4], c->gpr[5], c->gpr[6], c->lr);
        RET(0);
        return;
    }
    }
}

static void missing_ppc(ppc_cpu *c) { RET((int32_t)ASLM_ERR_NOT_FOUND); }

/* r12 the stub's record, r11 the caller's TLibraryManager; kind the
 * dispatcher's (ASLM_K_*: $78 destructors ... $88 functions, $84 other
 * methods). */
static void dispatch_ppc(ppc_cpu *c, int kind)
{
    gaddr rec = c->gpr[12], idrec = rd32(rec + 4);
    int index = rd16(rec + 12);
    if (kind == ASLM_K_VIRTUAL && (index & 0x8000)) { /* a second parent's method: not kept apart */
        LOGF(LOG_UNIMPL, "aslm: a stub for a method of a class's parent #%d (multiple inheritance) taken as the class's "
                         "(PowerPC)\n", (int16_t)rd16(rec + 14));
        index &= 0x7FFF;
    }
    char id[ASLM_ID_LEN];
    aslm_cstr(idrec + ASLM_IDREC_ID, id, sizeof id);
    int si = -1;
    gaddr tv = aslm_resolve_ppc(id, rd16(idrec + ASLM_IDREC_VERSION), kind, index, &si);
    /* The arguments as the caller passed them (the stub used r9-r11). */
    for (int i = 0; i < 8; i++)
        c->gpr[3 + i] = rd32(c->gpr[1] + 0x18 + 4 * (uint32_t)i);
    if (!tv) {
        LOGF(LOG_UNIMPL, "aslm: %s #%d not there (PowerPC, from %08X)\n", id, index, c->lr);
        tv = missing_tv;
    } else {
        LOGF(LOG_TRAPS, "aslm: %s #%d -> %08X (PowerPC)\n", id, index, tv);
        wr32(rec, tv);
        aslm_note_bound(rec, si, c->gpr[11]); /* r11 the caller's TLibraryManager */
        if (kind == ASLM_K_DTOR || kind == ASLM_K_CTOR) {
            gaddr k = aslm_class_counter(si);
            if (k) {
                if (!rd32(idrec))
                    wr32(idrec, k);
                if (kind == ASLM_K_CTOR)
                    wr32(k + 8, rd32(k + 8) + 1);
                else if (rd32(k + 8))
                    wr32(k + 8, rd32(k + 8) - 1);
            }
        }
    }
    c->gpr[12] = tv;
    c->gpr[2] = rd32(tv + 4);
    c->pc = rd32(tv);
}

/* The four dispatchers differ only in what they count: one native each,
 * so the call says which. */
static void dispatch_dtor(ppc_cpu *c) { dispatch_ppc(c, 0); }
static void dispatch_ctor(ppc_cpu *c) { dispatch_ppc(c, 1); }
static void dispatch_method(ppc_cpu *c) { dispatch_ppc(c, 2); }
static void dispatch_function(ppc_cpu *c) { dispatch_ppc(c, 3); }
static void dispatch_nonvirtual(ppc_cpu *c) { dispatch_ppc(c, 4); }

static void prepare(void)
{
    if (gppc)
        return;
    gppc = tb_NewPtr(ASLM_GLOBAL_SIZE, true, true);
    varppc = tb_NewPtr(4, true, true);
    vtppc = tb_NewPtr(4 * ASLM_VT_SLOTS, true, true);
    if (!gppc || !varppc || !vtppc)
        return;
    vtlibppc = tb_NewPtr(4 * ASLM_VT_SLOTS, true, true);
    libsideppc = tb_NewPtr(16, true, true);
    if (!vtlibppc || !libsideppc)
        return;
    wr32(libsideppc, vtlibppc);
    gaddr one = cfm_native_tvector(vt_ppc, "TLibraryManager (PowerPC)");
    for (int i = 0; i < 2 * ASLM_VT_SLOTS && one; i++) {
        /* each slot its own vector: the TOC word its number (the library
         * side's after the manager's) */
        vt_tv[i] = tb_NewPtr(8, true, true);
        if (!vt_tv[i])
            break;
        wr32(vt_tv[i], rd32(one));
        wr32(vt_tv[i] + 4, (uint32_t)i);
        if (i < ASLM_VT_SLOTS)
            wr32(vtppc + 4 * (uint32_t)i, vt_tv[i]);
        else
            wr32(vtlibppc + 4 * (uint32_t)(i - ASLM_VT_SLOTS), vt_tv[i]);
    }
    rootppc = new_manager_ppc();
    static void (*const fns[ASLM_KINDS])(ppc_cpu *) = { dispatch_dtor, dispatch_ctor, dispatch_method, dispatch_function,
                                                        dispatch_nonvirtual };
    static const char *const names[ASLM_KINDS] = { "ASLM destructor dispatch", "ASLM constructor dispatch",
                                                   "ASLM method dispatch", "ASLM function dispatch",
                                                   "ASLM non-virtual method dispatch" };
    for (int k = 0; k < ASLM_KINDS; k++) {
        disp_tv[k] = cfm_native_tvector(fns[k], names[k]);
        wr32(gppc + aslm_dispatch_at[k], disp_tv[k]);
    }
    missing_tv = cfm_native_tvector(missing_ppc, "ASLM missing routine");
    wr32(gppc + ASLM_G_ROOT, rootppc);
    aslm_prepare68();
    wr32(gppc + ASLM_G_LOADER, rd32(aslm_global68() + ASLM_G_LOADER));
    wr32(varppc, gppc);
}

gaddr aslm_resolve_ppc(const char *id, uint16_t version, int kind, int index, int *set_out)
{
    (void)version;
    gaddr t = aslm_root_export(id, kind, index, true);
    if (t)
        return t;
    aslm_scan();
    for (int i = 0; i < aslm_nsets; i++)
        if (aslm_sets[i].ppc && !strcmp(aslm_sets[i].id, id)) {
            if (set_out)
                *set_out = i;
            if (aslm_sets[i].flags & ASLM_FUNCTION_SET)
                return aslm_set_routine(i, index);
            return aslm_class_routine(i, kind, index);
        }
    return 0;
}

/* A PowerPC library: its fragment (the code resource, ID 0) prepared as
 * a memory fragment, its main symbol the entry, called as a 68k
 * library's is (selector 0, then 1 with its record, then 3 for its
 * exports; its manager's slots are $28, $2C, $30 and $34 where a 68k
 * library's are $4C-$58). */
bool aslm_load_lib_ppc(int li)
{
    aslm_lib *L = &aslm_libs[li];
    if (L->loaded)
        return true;
    if (L->failed)
        return false;
    if (L->world && L->entry) /* unloaded: its fragment stayed prepared */
        return start_ppc(li, L->entry);
    L->failed = true;
    mac_file mf;
    char err[256];
    if (!appledouble_read(L->path, &mf, err, sizeof err)) {
        LOGF(LOG_UNIMPL, "aslm: %s: %s\n", L->id, err);
        return false;
    }
    rsrc_index idx;
    gaddr code = 0;
    if (mf.rsrc && rsrc_parse(mf.rsrc, mf.rsrc_len, &idx, err, sizeof err)) {
        /* the code resource of the 'Libr''s ID (Apple's support libraries'
         * cod2 2), or 0 (Open Transport's) */
        for (size_t pass = 0; pass < 2 && !code; pass++)
        for (size_t i = 0; i < idx.count && !code; i++)
            if (idx.entries[i].type == L->code_type && idx.entries[i].id == (pass ? 0 : L->rid)) {
                uint32_t len = idx.entries[i].data_len;
                code = tb_NewPtr((int32_t)len, true, false);
                if (code)
                    gput(code, rsrc_data(mf.rsrc, &idx, &idx.entries[i]), len);
            }
        rsrc_index_free(&idx);
    }
    mac_file_free(&mf);
    gaddr main_tv = code ? cfm_prepare_container(code) : 0;
    if (!main_tv) {
        LOGF(LOG_UNIMPL, "aslm: %s: its fragment could not be prepared\n", L->id);
        if (code)
            tb_DisposePtr(code);
        return false;
    }
    L->world = code;
    L->entry = main_tv;
    return start_ppc(li, main_tv);
}

/* The library's main called for its globals, its record and its exports. */
static bool start_ppc(int li, gaddr main_tv)
{
    aslm_lib *L = &aslm_libs[li];
    prepare();
    if (!L->record)
        L->record = tb_NewPtr(ASLM_LIBREC_SIZE, true, true);
    if (L->record)
        wr32(L->record + ASLM_LIBREC_MGR, libsideppc);
    L->loaded = true;
    L->failed = false;
    LOGF(LOG_SEG, "aslm: %s loaded (PowerPC), main %08X\n", L->id, main_tv);
    uint32_t a[3] = { 0, 0, 0 };
    ppc_call(main_tv, a, 3);
    a[0] = 1, a[1] = L->record;
    ppc_call(main_tv, a, 3);
    int was = aslm_loading;
    aslm_loading = li;
    a[0] = 3, a[1] = 0;
    L->exports = ppc_call(main_tv, a, 3);
    aslm_loading = was;
    return true;
}

void aslm_ppc_reset(void)
{
    gppc = varppc = rootppc = vtppc = libsideppc = vtlibppc = missing_tv = 0;
    memset(disp_tv, 0, sizeof disp_tv);
    memset(vt_tv, 0, sizeof vt_tv);
}

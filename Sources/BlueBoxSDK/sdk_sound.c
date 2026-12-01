/*
 * The Sound Manager for native programs (BlueBoxSDK_Sound.h, docs/SDK.md):
 * sound.c's channels, with the program's commands, sound headers, double
 * buffers and callbacks converted between its host records and the
 * guest's.
 *
 * What a queued command points at must last until the command has run:
 * a sound header the program gave (its samples copied into a guest block
 * with it) is followed in the queue by a callBackCmd of ours, which frees
 * the block when it comes; the channel's callBack is always a stub of
 * ours for that, calling the program's procedure for its own callBackCmds.
 * A soundCmd's header is kept with the channel (later notes play it) until
 * the channel goes.
 */
#include <stdlib.h>
#include <string.h>

#include "sdk_internal.h"

/* The guest's records (two-byte alignment, as on a Mac). */
enum { CHAN_callBack = 8, CHAN_userInfo = 12 };
enum { CMD_SIZE = 8 };
enum { SH_samplePtr = 0, SH_length = 4, SH_sampleRate = 8, SH_loopStart = 12, SH_loopEnd = 16, SH_encode = 20,
       SH_baseFrequency = 21, SH_sampleArea = 22 };
enum { EH_numFrames = 22, EH_AIFFSampleRate = 26, EH_markerChunk = 36, EH_instrumentChunks = 40, EH_AESRecording = 44,
       EH_sampleSize = 48, EH_futureUse1 = 50, EH_sampleArea = 64 };
enum { CH_format = 40, CH_futureUse2 = 44, CH_stateVars = 48, CH_leftOverSamples = 52, CH_compressionID = 56,
       CH_packetSize = 58, CH_snthID = 60, CH_sampleSize = 62 };
enum { DBH_numChannels = 0, DBH_sampleSize = 2, DBH_compressionID = 4, DBH_packetSize = 6, DBH_sampleRate = 8,
       DBH_bufferPtr = 12, DBH_doubleBack = 20, DBH_SIZE = 24 };
enum { DB_numFrames = 0, DB_flags = 4, DB_userInfo = 8, DB_soundData = 16 };

/* Our own callBackCmd: param1 this, param2 a block's tag. */
enum { OUR_CALLBACK = 0x5344 /* 'SD' */ };
#define BLOCK_TAG 0x5B000000u

enum { MAX_CHANNELS = 32, MAX_BLOCKS = 256, MAX_KEPT = 16 };
typedef struct {
    bool used;
    gaddr chan;
    SndCallBackUPP proc;      /* the program's callBack, or NULL */
    gaddr our_callback;       /* the stub the channel's callBack is */
    void *user_info;
    struct {
        gaddr g;
        bool handle;
    } kept[MAX_KEPT];         /* soundCmd's headers, SndPlay's handles */
    int nkept;
    /* SndPlayDoubleBuffer's: the program's records and the guest's */
    SndDoubleBufferHeader *db;
    gaddr db_header;
    gaddr db_guest[2];
    uint32_t db_cap[2];       /* bytes of sound data each guest buffer holds */
} sdk_channel;
static sdk_channel channels[MAX_CHANNELS];

/* Blocks a queued command uses: freed when our callBackCmd after it comes. */
static struct {
    gaddr chan;
    gaddr g;
    bool handle;
} blocks[MAX_BLOCKS];

static int kind_callback = -1, kind_doubleback = -1, kind_fileplay = -1, kind_modifier = -1;

/* The program's view of each modifier stub of a channel: a host record the
 * native modifier keeps its userInfo and counters in, made when the stub
 * first calls it (its initCmd) and dropped with the channel. */
enum { MAX_STUBS = 64, STUB_nextStub = 0, STUB_code = 4 };
static struct {
    gaddr chan;
    gaddr stub;
    ModifierStub *host;
} stubs[MAX_STUBS];

static sdk_channel *chan_of(gaddr g)
{
    for (int i = 0; i < MAX_CHANNELS; i++)
        if (channels[i].used && channels[i].chan == g)
            return &channels[i];
    return NULL;
}

static void free_block(int i)
{
    if (!blocks[i].g)
        return;
    if (blocks[i].handle)
        tb_DisposeHandle(blocks[i].g);
    else
        tb_DisposePtr(blocks[i].g);
    blocks[i].g = 0;
}

static int block_new(gaddr chan, gaddr g, bool handle)
{
    for (int i = 0; i < MAX_BLOCKS; i++)
        if (!blocks[i].g) {
            blocks[i].chan = chan;
            blocks[i].g = g;
            blocks[i].handle = handle;
            return i;
        }
    return -1;
}

static void unkeep(sdk_channel *c, int i)
{
    if (c->kept[i].handle)
        tb_DisposeHandle(c->kept[i].g);
    else
        tb_DisposePtr(c->kept[i].g);
}

static void keep(sdk_channel *c, gaddr g, bool handle)
{
    if (c->nkept == MAX_KEPT) { /* the oldest goes */
        unkeep(c, 0);
        memmove(c->kept, c->kept + 1, sizeof c->kept[0] * (MAX_KEPT - 1));
        c->nkept--;
    }
    c->kept[c->nkept].g = g;
    c->kept[c->nkept++].handle = handle;
}

static void channel_free(sdk_channel *c)
{
    for (int i = 0; i < c->nkept; i++)
        unkeep(c, i);
    c->nkept = 0;
    for (int i = 0; i < MAX_BLOCKS; i++)
        if (blocks[i].g && blocks[i].chan == c->chan)
            free_block(i);
    for (int i = 0; i < 2; i++)
        if (c->db_guest[i])
            tb_DisposePtr(c->db_guest[i]);
    if (c->db_header)
        tb_DisposePtr(c->db_header);
    c->db = NULL;
    c->db_header = c->db_guest[0] = c->db_guest[1] = 0;
    if (c->our_callback)
        sdk_callback_dispose(kind_callback, c->our_callback);
    for (int i = 0; i < MAX_STUBS; i++)
        if (stubs[i].host && stubs[i].chan == c->chan) {
            free(stubs[i].host);
            stubs[i].host = NULL;
        }
    memset(c, 0, sizeof *c);
}

/* ---------------------------------------------------------------------- */
/* Sound headers */

static uint32_t rd32h(const void *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

/* The bytes a compressed header's samples take. */
static uint64_t cmp_bytes(const CmpSoundHeader *h)
{
    uint64_t f = h->numFrames, n = h->numChannels ? h->numChannels : 1;
    switch (h->format) {
    case 'twos': case 'sowt': return f * n * 2;
    case 'raw ': case 'ulaw': case 'alaw': case 0: return f * n;
    case 'in24': return f * n * 3;
    case 'in32': case 'fl32': return f * n * 4;
    case 'fl64': return f * n * 8;
    case 'MAC3': return (f + 5) / 6 * 2 * n;
    case 'MAC6': return (f + 5) / 6 * n;
    case 'ima4': return (f + 63) / 64 * 34 * n;
    default: return h->sampleSize && h->compressionID == notCompressed ? f * n * ((h->sampleSize + 7u) / 8u) : 0;
    }
}

/* A guest copy of a sound header the program gave a command, with its
 * samples after it: the Mac's bytes when the pointer is into a 'snd '
 * resource's data, else one of the host records.  0 if it is not one. */
static gaddr header_in(const void *p)
{
    if (!p)
        return 0;
    Handle h = sdk_handle_holding(p);
    if (h) {
        const uint8_t *d = (const uint8_t *)*h;
        int format = d[0] << 8 | d[1];
        if (format == 1 || format == 2) {
            /* As it is: the header and all that follows it in the resource. */
            uint32_t n = (uint32_t)(GetHandleSize(h) - ((const char *)p - *h));
            gaddr g = tb_NewPtr((int32_t)(n ? n : 1), false, false);
            if (g)
                gput(g, p, n);
            return g;
        }
    }
    const SoundHeader *sh = p;
    uint64_t bytes;
    uint32_t hsize;
    if (sh->encode == stdSH) {
        bytes = sh->length;
        hsize = SH_sampleArea;
    } else if (sh->encode == extSH) {
        const ExtSoundHeader *e = p;
        bytes = (uint64_t)e->numFrames * (e->numChannels ? e->numChannels : 1) * (e->sampleSize > 8 ? 2 : 1);
        hsize = EH_sampleArea;
    } else if (sh->encode == cmpSH) {
        bytes = cmp_bytes(p);
        hsize = EH_sampleArea;
    } else {
        return 0;
    }
    if (bytes > 0x7FFF0000u)
        return 0;
    gaddr g = tb_NewPtr((int32_t)(hsize + bytes + 2), false, false);
    if (!g)
        return 0;
    gmemset(g, 0, hsize);
    wr32(g + SH_samplePtr, 0); /* the samples follow */
    wr32(g + SH_sampleRate, sh->sampleRate);
    wr32(g + SH_loopStart, sh->loopStart);
    wr32(g + SH_loopEnd, sh->loopEnd);
    wr8(g + SH_encode, sh->encode);
    wr8(g + SH_baseFrequency, sh->baseFrequency);
    const uint8_t *samples;
    if (sh->encode == stdSH) {
        wr32(g + SH_length, sh->length);
        samples = sh->samplePtr ? (const uint8_t *)sh->samplePtr : sh->sampleArea;
        gput(g + hsize, samples, (uint32_t)bytes);
        return g;
    }
    const ExtSoundHeader *e = p;
    wr32(g + 4, e->numChannels);
    wr32(g + EH_numFrames, e->numFrames);
    wr16(g + EH_AIFFSampleRate, (uint16_t)e->AIFFSampleRate.exp);
    for (int i = 0; i < 4; i++)
        wr16(g + EH_AIFFSampleRate + 2 + 2 * (uint32_t)i, e->AIFFSampleRate.man[i]);
    if (sh->encode == extSH) {
        wr16(g + EH_sampleSize, e->sampleSize);
        samples = e->samplePtr ? (const uint8_t *)e->samplePtr : e->sampleArea;
        if (e->sampleSize > 8) { /* host order to the guest's */
            for (uint64_t i = 0; i + 1 < bytes; i += 2) {
                uint16_t v;
                memcpy(&v, samples + i, 2);
                wr16(g + hsize + (uint32_t)i, v);
            }
        } else {
            gput(g + hsize, samples, (uint32_t)bytes);
        }
        return g;
    }
    const CmpSoundHeader *c = p;
    wr32(g + CH_format, c->format);
    wr16(g + CH_compressionID, (uint16_t)c->compressionID);
    wr16(g + CH_packetSize, c->packetSize);
    wr16(g + CH_snthID, c->snthID);
    wr16(g + CH_sampleSize, c->sampleSize);
    samples = c->samplePtr ? (const uint8_t *)c->samplePtr : c->sampleArea;
    gput(g + hsize, samples, (uint32_t)bytes); /* bytes, as the format says */
    return g;
}

/* ---------------------------------------------------------------------- */
/* Commands */

/* Our callBackCmd after a command whose block it frees. */
static int16_t queue_free(gaddr chan, int block, Boolean noWait, sdk_frame *f)
{
    gaddr gc = sdk_alloc(f, CMD_SIZE);
    wr16(gc, callBackCmd);
    wr16(gc + 2, OUR_CALLBACK);
    wr32(gc + 4, BLOCK_TAG | (uint32_t)block);
    return tb_SndDoCommand(chan, gc, (int8_t)noWait);
}

typedef struct {
    gaddr g;      /* the guest's command */
    gaddr block;  /* a header copied for it (0: none) */
    gaddr result; /* a getter's result (0: none) */
    int rsize;
} cmd_copy;

static cmd_copy cmd_in(sdk_frame *f, const SndCommand *cmd)
{
    cmd_copy k = { sdk_alloc(f, CMD_SIZE), 0, 0, 0 };
    uint16_t op = cmd->cmd & 0x7FFF;
    uint32_t p2 = (uint32_t)cmd->param2;
    switch (op) {
    case bufferCmd:
    case soundCmd:
        k.block = header_in((const void *)cmd->param2);
        p2 = k.block;
        break;
    case waveTableCmd: {
        uint32_t n = cmd->param1 > 0 ? (uint32_t)cmd->param1 : 512;
        k.block = cmd->param2 ? tb_NewPtr((int32_t)n, false, false) : 0;
        if (k.block)
            gput(k.block, (const void *)cmd->param2, n);
        p2 = k.block;
        break;
    }
    case getAmpCmd: k.rsize = 2; break;
    case getVolumeCmd: case getRateCmd: case getRateMultiplierCmd: k.rsize = 4; break;
    case callBackCmd: p2 = sdk_refcon_in((const void *)cmd->param2); break;
    default: break;
    }
    if (k.rsize && cmd->param2) {
        k.result = sdk_alloc(f, 4);
        wr32(k.result, 0);
        p2 = k.result;
    }
    wr16(k.g, cmd->cmd);
    wr16(k.g + 2, (uint16_t)cmd->param1);
    wr32(k.g + 4, p2);
    return k;
}

static void result_out(const SndCommand *cmd, cmd_copy *k)
{
    if (!k->result)
        return;
    if (k->rsize == 2) {
        SInt16 v = (SInt16)rd16(k->result);
        memcpy((void *)cmd->param2, &v, 2);
    } else {
        SInt32 v = (SInt32)rd32(k->result);
        memcpy((void *)cmd->param2, &v, 4);
    }
}

/* The native the channels' callBacks are: Pascal (chan, cmd). */
static void callback_native(cpu68k *c, uint16_t trapword)
{
    (void)trapword;
    uint32_t ret = cpu_pop32(c);
    gaddr gc = cpu_pop32(c);
    gaddr chan = cpu_pop32(c);
    uint16_t op = rd16(gc);
    int16_t p1 = (int16_t)rd16(gc + 2);
    uint32_t p2 = rd32(gc + 4);
    if (op == callBackCmd && p1 == OUR_CALLBACK && (p2 & 0xFF000000u) == BLOCK_TAG) {
        int i = (int)(p2 & 0xFFFF);
        if (i < MAX_BLOCKS)
            free_block(i);
    } else {
        /* the program's procedure (its slot gives its context) */
        sdk_channel *sc = chan_of(chan);
        SndCallBackProcPtr proc = sc && sc->proc ? (SndCallBackProcPtr)sdk_callback_proc(
                                                      kind_callback, sdk_callback_slot_of(SDK_G(sc->proc)))
                                                 : NULL;
        if (proc) {
            SndCommand cmd = { op, p1, op == callBackCmd ? (long)(uintptr_t)sdk_refcon_out(p2) : (long)(int32_t)p2 };
            sdk_owner saved = sdk_callback_enter();
            proc((SndChannelPtr)SDK_N(chan), &cmd);
            sdk_callback_leave(saved);
        }
    }
    cpu_push32(c, ret);
}

/* A double buffer's doubleBack: Pascal (chan, buffer), the guest's buffer
 * given to the program as its own, and its refill back to the guest. */
static void db_to_host(sdk_channel *sc, int i)
{
    SndDoubleBufferPtr hb = sc->db->dbhBufferPtr[i];
    gaddr gb = sc->db_guest[i];
    hb->dbNumFrames = (SInt32)rd32(gb + DB_numFrames);
    hb->dbFlags = (SInt32)rd32(gb + DB_flags);
}

static bool db_to_guest(sdk_channel *sc, int i)
{
    SndDoubleBufferPtr hb = sc->db->dbhBufferPtr[i];
    int nch = sc->db->dbhNumChannels > 0 ? sc->db->dbhNumChannels : 1;
    int bytes = sc->db->dbhSampleSize > 8 ? 2 : 1;
    uint64_t n = hb->dbNumFrames > 0 ? (uint64_t)hb->dbNumFrames * (uint64_t)nch * (uint64_t)bytes : 0;
    if (n > 0x7FFF0000u)
        return false;
    if (n > sc->db_cap[i]) { /* grown: a bigger guest buffer in its place */
        gaddr g = tb_NewPtr((int32_t)(DB_soundData + n), false, true);
        if (!g)
            return false;
        if (sc->db_guest[i])
            tb_DisposePtr(sc->db_guest[i]);
        sc->db_guest[i] = g;
        sc->db_cap[i] = (uint32_t)n;
        wr32(sc->db_header + DBH_bufferPtr + 4 * (uint32_t)i, g);
    }
    gaddr gb = sc->db_guest[i];
    wr32(gb + DB_numFrames, (uint32_t)hb->dbNumFrames);
    if (bytes == 2) {
        for (uint64_t k = 0; k + 1 < n; k += 2) {
            uint16_t v;
            memcpy(&v, (const uint8_t *)hb->dbSoundData + k, 2);
            wr16(gb + DB_soundData + (uint32_t)k, v);
        }
    } else if (n) {
        gput(gb + DB_soundData, hb->dbSoundData, (uint32_t)n);
    }
    wr32(gb + DB_flags, (uint32_t)hb->dbFlags); /* ready last, as the program sets it */
    return true;
}

static void doubleback_native(cpu68k *c, uint16_t trapword)
{
    (void)trapword;
    SndDoubleBackProcPtr proc = (SndDoubleBackProcPtr)sdk_callback_proc(kind_doubleback, (int)(c->d[0] & 0xFFFF));
    uint32_t ret = cpu_pop32(c);
    gaddr gb = cpu_pop32(c);
    gaddr chan = cpu_pop32(c);
    sdk_channel *sc = chan_of(chan);
    int i = sc && sc->db ? (sc->db_guest[0] == gb ? 0 : sc->db_guest[1] == gb ? 1 : -1) : -1;
    if (proc && i >= 0) {
        db_to_host(sc, i);
        sdk_owner saved = sdk_callback_enter();
        proc((SndChannelPtr)SDK_N(chan), sc->db->dbhBufferPtr[i]);
        sdk_callback_leave(saved);
        if (sc->db) /* (the callback may have stopped it) */
            db_to_guest(sc, i);
    }
    cpu_push32(c, ret);
}

/* SndStartFilePlay's completion: Pascal (chan). */
static void fileplay_native(cpu68k *c, uint16_t trapword)
{
    (void)trapword;
    FilePlayCompletionProcPtr proc =
        (FilePlayCompletionProcPtr)sdk_callback_proc(kind_fileplay, (int)(c->d[0] & 0xFFFF));
    uint32_t ret = cpu_pop32(c);
    gaddr chan = cpu_pop32(c);
    if (proc) {
        sdk_owner saved = sdk_callback_enter();
        proc((SndChannelPtr)SDK_N(chan));
        sdk_callback_leave(saved);
    }
    cpu_push32(c, ret);
}

/* A modifier: FUNCTION (chan, VAR cmd, mod): BOOLEAN.  The program's
 * procedure gets a host command (a refcon as the program gave it, other
 * pointers as the Toolbox's guest addresses) and the stub's host record;
 * what it leaves in the command goes on down the chain. */
static ModifierStub *stub_host(gaddr chan, gaddr stub)
{
    if (!stub)
        return NULL;
    int free_slot = -1;
    for (int i = 0; i < MAX_STUBS; i++) {
        if (stubs[i].host && stubs[i].stub == stub && stubs[i].chan == chan)
            return stubs[i].host;
        if (!stubs[i].host && free_slot < 0)
            free_slot = i;
    }
    if (free_slot < 0)
        return NULL;
    ModifierStub *m = calloc(1, sizeof *m);
    if (!m)
        return NULL;
    stubs[free_slot].chan = chan;
    stubs[free_slot].stub = stub;
    stubs[free_slot].host = m;
    return m;
}

static void modifier_native(cpu68k *c, uint16_t trapword)
{
    (void)trapword;
    SndModifierProcPtr proc = (SndModifierProcPtr)sdk_callback_proc(kind_modifier, (int)(c->d[0] & 0xFFFF));
    uint32_t ret = cpu_pop32(c);
    gaddr stub = cpu_pop32(c);
    gaddr gc = cpu_pop32(c);
    gaddr chan = cpu_pop32(c);
    bool more = false;
    uint16_t op = rd16(gc);
    int16_t p1 = (int16_t)rd16(gc + 2);
    uint32_t p2 = rd32(gc + 4);
    ModifierStub *m = stub_host(chan, stub);
    /* our own callBackCmds (that free a block) are not the program's */
    if (proc && m && !(op == callBackCmd && p1 == OUR_CALLBACK)) {
        m->nextStub = stub_host(chan, rd32(stub + STUB_nextStub));
        m->code = (SndModifierUPP)SDK_N(rd32(stub + STUB_code));
        SndCommand cmd = { op, p1, op == callBackCmd ? (long)(uintptr_t)sdk_refcon_out(p2) : (long)(int32_t)p2 };
        long given = cmd.param2;
        sdk_owner saved = sdk_callback_enter();
        more = proc((SndChannelPtr)SDK_N(chan), &cmd, m);
        sdk_callback_leave(saved);
        wr16(gc, cmd.cmd);
        wr16(gc + 2, (uint16_t)cmd.param1);
        if (cmd.param2 != given)
            wr32(gc + 4, op == callBackCmd ? sdk_refcon_in((const void *)cmd.param2) : (uint32_t)cmd.param2);
    }
    wr16(c->a[7], (uint16_t)((more ? 1u : 0u) << 8));
    cpu_push32(c, ret);
}

static void kinds(void)
{
    if (kind_callback < 0) {
        kind_callback = sdk_callback_kind_add("native SndCallBackUPP", callback_native);
        kind_doubleback = sdk_callback_kind_add("native SndDoubleBackUPP", doubleback_native);
        kind_fileplay = sdk_callback_kind_add("native FilePlayCompletionUPP", fileplay_native);
        kind_modifier = sdk_callback_kind_add("native SndModifierUPP", modifier_native);
    }
}

SndCallBackUPP NewSndCallBackUPP(SndCallBackProcPtr proc)
{
    kinds();
    return (SndCallBackUPP)SDK_N(sdk_callback_new(kind_callback, (void (*)(void))proc));
}

void DisposeSndCallBackUPP(SndCallBackUPP upp) { sdk_callback_dispose(kind_callback, SDK_G(upp)); }

SndDoubleBackUPP NewSndDoubleBackUPP(SndDoubleBackProcPtr proc)
{
    kinds();
    return (SndDoubleBackUPP)SDK_N(sdk_callback_new(kind_doubleback, (void (*)(void))proc));
}

void DisposeSndDoubleBackUPP(SndDoubleBackUPP upp) { sdk_callback_dispose(kind_doubleback, SDK_G(upp)); }

FilePlayCompletionUPP NewFilePlayCompletionUPP(FilePlayCompletionProcPtr proc)
{
    kinds();
    return (FilePlayCompletionUPP)SDK_N(sdk_callback_new(kind_fileplay, (void (*)(void))proc));
}

void DisposeFilePlayCompletionUPP(FilePlayCompletionUPP upp) { sdk_callback_dispose(kind_fileplay, SDK_G(upp)); }

SndModifierUPP NewSndModifierUPP(SndModifierProcPtr proc)
{
    kinds();
    return (SndModifierUPP)SDK_N(sdk_callback_new(kind_modifier, (void (*)(void))proc));
}

void DisposeSndModifierUPP(SndModifierUPP upp) { sdk_callback_dispose(kind_modifier, SDK_G(upp)); }

/* The program's procedure behind a UPP of ours, called as the Sound
 * Manager would call it (these UPPs are only ever the program's). */
static void (*proc_of(int kind, const void *upp))(void)
{
    int slot = kind >= 0 && upp ? sdk_callback_slot_of(SDK_G(upp)) : -1;
    return slot >= 0 ? sdk_callback_proc(kind, slot) : NULL;
}

void InvokeSndCallBackUPP(SndChannelPtr chan, SndCommand *cmd, SndCallBackUPP userUPP)
{
    SndCallBackProcPtr proc = (SndCallBackProcPtr)proc_of(kind_callback, userUPP);
    if (proc)
        proc(chan, cmd);
}

void InvokeSndDoubleBackUPP(SndChannelPtr channel, SndDoubleBufferPtr doubleBufferPtr, SndDoubleBackUPP userUPP)
{
    SndDoubleBackProcPtr proc = (SndDoubleBackProcPtr)proc_of(kind_doubleback, userUPP);
    if (proc)
        proc(channel, doubleBufferPtr);
}

void InvokeFilePlayCompletionUPP(SndChannelPtr chan, FilePlayCompletionUPP userUPP)
{
    FilePlayCompletionProcPtr proc = (FilePlayCompletionProcPtr)proc_of(kind_fileplay, userUPP);
    if (proc)
        proc(chan);
}

/* ---------------------------------------------------------------------- */
/* Channels */

OSErr SndNewChannel(SndChannelPtr *chan, SInt16 synth, long init, SndCallBackUPP userRoutine)
{
    if (!chan)
        return paramErr;
    kinds();
    sdk_channel *sc = NULL;
    for (int i = 0; i < MAX_CHANNELS && !sc; i++)
        if (!channels[i].used)
            sc = &channels[i];
    if (!sc)
        return notEnoughHardwareErr;
    sdk_frame f;
    sdk_enter(&f, "SndNewChannel");
    /* The channel's callBack is a stub of ours: our callBackCmds come
     * to it, and the program's go on to its procedure. */
    gaddr stub = sdk_callback_new(kind_callback, NULL);
    gaddr gp = sdk_alloc(&f, 4);
    wr32(gp, 0);
    OSErr err = tb_SndNewChannel(gp, synth, (int32_t)init, stub);
    if (err == noErr) {
        memset(sc, 0, sizeof *sc);
        sc->used = true;
        sc->chan = rd32(gp);
        sc->proc = userRoutine;
        sc->our_callback = stub;
        *chan = (SndChannelPtr)SDK_N(sc->chan);
    } else {
        sdk_callback_dispose(kind_callback, stub);
    }
    sdk_leave(&f);
    return err;
}

OSErr SndAddModifier(SndChannelPtr chan, SndModifierUPP modifier, SInt16 id, long init)
{
    sdk_frame f;
    sdk_enter(&f, "SndAddModifier");
    /* (the modifier's initCmd comes before this returns) */
    OSErr err = tb_SndAddModifier(SDK_G(chan), SDK_G(modifier), id, (int32_t)init);
    sdk_leave(&f);
    return err;
}

OSErr SndDisposeChannel(SndChannelPtr chan, Boolean quietNow)
{
    sdk_frame f;
    sdk_enter(&f, "SndDisposeChannel");
    OSErr err = tb_SndDisposeChannel(SDK_G(chan), (int8_t)quietNow);
    sdk_channel *sc = chan_of(SDK_G(chan));
    if (sc)
        channel_free(sc);
    sdk_leave(&f);
    return err;
}

OSErr SndDoCommand(SndChannelPtr chan, const SndCommand *cmd, Boolean noWait)
{
    if (!cmd)
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, "SndDoCommand");
    sdk_channel *sc = chan_of(SDK_G(chan));
    cmd_copy k = cmd_in(&f, cmd);
    uint16_t op = cmd->cmd & 0x7FFF;
    if ((op == bufferCmd || op == soundCmd) && cmd->param2 && !k.block) {
        sdk_leave(&f);
        return badFormat;
    }
    OSErr err = tb_SndDoCommand(SDK_G(chan), k.g, (int8_t)noWait);
    if (k.block) {
        if (err != noErr) {
            tb_DisposePtr(k.block);
        } else if (op == bufferCmd || !sc) {
            /* freed when our callBackCmd after it comes (if there is room
             * for it: else when the channel goes) */
            int b = block_new(SDK_G(chan), k.block, false);
            if (b < 0 || queue_free(SDK_G(chan), b, noWait, &f) != noErr) {
                if (b < 0 && sc)
                    keep(sc, k.block, false);
            }
        } else {
            keep(sc, k.block, false);
        }
    }
    result_out(cmd, &k);
    sdk_leave(&f);
    return err;
}

OSErr SndDoImmediate(SndChannelPtr chan, const SndCommand *cmd)
{
    if (!cmd)
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, "SndDoImmediate");
    sdk_channel *sc = chan_of(SDK_G(chan));
    cmd_copy k = cmd_in(&f, cmd);
    uint16_t op = cmd->cmd & 0x7FFF;
    OSErr err = tb_SndDoImmediate(SDK_G(chan), k.g);
    result_out(cmd, &k);
    if (k.block) {
        /* bufferCmd's samples went to the host as it ran; soundCmd's
         * header stays for the notes after it */
        if (op == soundCmd && sc && err == noErr)
            keep(sc, k.block, false);
        else
            tb_DisposePtr(k.block);
    }
    SndCommand *out = (SndCommand *)cmd; /* availableCmd's and versionCmd's answers */
    if (op == availableCmd)
        out->param1 = (SInt16)rd16(k.g + 2);
    else if (op == versionCmd)
        out->param2 = (long)(int32_t)rd32(k.g + 4);
    if ((op == flushCmd || op == quietCmd) && sc) /* the queued commands that needed blocks are gone */
        for (int i = 0; i < MAX_BLOCKS; i++)
            if (blocks[i].g && blocks[i].chan == sc->chan)
                free_block(i);
    sdk_leave(&f);
    return err;
}

OSErr SndControl(SInt16 id, SndCommand *cmd)
{
    if (!cmd)
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, "SndControl");
    gaddr g = sdk_alloc(&f, CMD_SIZE);
    wr16(g, cmd->cmd);
    wr16(g + 2, (uint16_t)cmd->param1);
    wr32(g + 4, (uint32_t)cmd->param2);
    OSErr err = tb_SndControl(id, g);
    cmd->param1 = (SInt16)rd16(g + 2);
    cmd->param2 = (long)(int32_t)rd32(g + 4);
    sdk_leave(&f);
    return err;
}

OSErr SndChannelStatus(SndChannelPtr chan, SInt16 theLength, SCStatusPtr theStatus)
{
    if (!theStatus)
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, "SndChannelStatus");
    gaddr g = sdk_alloc(&f, 24);
    gmemset(g, 0, 24);
    /* the length is the host record's: the guest's is 24 bytes too */
    OSErr err = tb_SndChannelStatus(SDK_G(chan), theLength >= (SInt16)sizeof(SCStatus) ? 24 : theLength, g);
    if (err == noErr) {
        theStatus->scStartTime = rd32(g);
        theStatus->scEndTime = rd32(g + 4);
        theStatus->scCurrentTime = rd32(g + 8);
        theStatus->scChannelBusy = rd8(g + 12);
        theStatus->scChannelDisposed = rd8(g + 13);
        theStatus->scChannelPaused = rd8(g + 14);
        theStatus->scUnused = rd8(g + 15);
        theStatus->scChannelAttributes = rd32(g + 16);
        theStatus->scCPULoad = (SInt32)rd32(g + 20);
    }
    sdk_leave(&f);
    return err;
}

OSErr SndManagerStatus(SInt16 theLength, SMStatusPtr theStatus)
{
    if (!theStatus)
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, "SndManagerStatus");
    gaddr g = sdk_alloc(&f, 6);
    gmemset(g, 0, 6);
    OSErr err = tb_SndManagerStatus(theLength >= (SInt16)sizeof(SMStatus) ? 6 : theLength, g);
    theStatus->smMaxCPULoad = (SInt16)rd16(g);
    theStatus->smNumChannels = (SInt16)rd16(g + 2);
    theStatus->smCurCPULoad = (SInt16)rd16(g + 4);
    sdk_leave(&f);
    return err;
}

static NumVersion version_of(uint32_t v)
{
    NumVersion n = { .majorRev = (UInt8)(v >> 24), .minorAndBugRev = (UInt8)(v >> 16), .stage = (UInt8)(v >> 8), .nonRelRev = (UInt8)v };
    return n;
}

NumVersion SndSoundManagerVersion(void)
{
    sdk_frame f;
    sdk_enter(&f, "SndSoundManagerVersion");
    uint32_t v = (uint32_t)tb_SndSoundManagerVersion();
    sdk_leave(&f);
    return version_of(v);
}

SRefCon GetSndChannelUserInfo(SndChannelPtr chan)
{
    sdk_channel *sc = chan_of(SDK_G(chan));
    return sc ? sc->user_info : NULL;
}

void SetSndChannelUserInfo(SndChannelPtr chan, SRefCon userInfo)
{
    sdk_channel *sc = chan_of(SDK_G(chan));
    if (!sc)
        return;
    sc->user_info = userInfo;
    sdk_frame f;
    sdk_enter(&f, "SetSndChannelUserInfo");
    wr32(sc->chan + CHAN_userInfo, sdk_refcon_in(userInfo));
    sdk_leave(&f);
}

/* ---------------------------------------------------------------------- */
/* Playing */

/* A guest handle holding a copy of a native handle's data. */
static gaddr handle_in(Handle h)
{
    Size n = h ? GetHandleSize(h) : 0;
    if (!h || !*h || n <= 0 || n > 0x7FFF0000)
        return 0;
    gaddr g = tb_NewHandle((int32_t)n, false, false);
    if (g && rd32(g))
        gput(rd32(g), *h, (uint32_t)n);
    return g;
}

OSErr SndPlay(SndChannelPtr chan, SndListHandle sndHandle, Boolean async)
{
    sdk_frame f;
    sdk_enter(&f, "SndPlay");
    gaddr g = handle_in(sndHandle);
    if (!g) {
        sdk_leave(&f);
        return badFormat;
    }
    sdk_channel *sc = chan ? chan_of(SDK_G(chan)) : NULL;
    bool later = async && sc;
    OSErr err = tb_SndPlay(SDK_G(chan), g, (int8_t)later);
    if (later && err == noErr) {
        int b = block_new(SDK_G(chan), g, true);
        if (b < 0 || queue_free(SDK_G(chan), b, false, &f) != noErr) {
            if (b >= 0)
                blocks[b].g = 0;
            keep(sc, g, true);
        }
    } else {
        tb_DisposeHandle(g);
    }
    sdk_leave(&f);
    return err;
}

OSErr SndPlayDoubleBuffer(SndChannelPtr chan, SndDoubleBufferHeaderPtr theParams)
{
    sdk_channel *sc = chan_of(SDK_G(chan));
    if (!sc)
        return badChannel;
    if (!theParams || !theParams->dbhBufferPtr[0] || !theParams->dbhBufferPtr[1])
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, "SndPlayDoubleBuffer");
    for (int i = 0; i < 2; i++) { /* the last play's buffers go */
        if (sc->db_guest[i])
            tb_DisposePtr(sc->db_guest[i]);
        sc->db_guest[i] = 0;
        sc->db_cap[i] = 0;
    }
    if (!sc->db_header)
        sc->db_header = tb_NewPtr(DBH_SIZE, false, true);
    gaddr h = sc->db_header;
    OSErr err = h ? noErr : memFullErr;
    if (h) {
        sc->db = theParams;
        wr16(h + DBH_numChannels, (uint16_t)theParams->dbhNumChannels);
        wr16(h + DBH_sampleSize, (uint16_t)theParams->dbhSampleSize);
        wr16(h + DBH_compressionID, (uint16_t)theParams->dbhCompressionID);
        wr16(h + DBH_packetSize, (uint16_t)theParams->dbhPacketSize);
        wr32(h + DBH_sampleRate, theParams->dbhSampleRate);
        wr32(h + DBH_doubleBack, SDK_G(theParams->dbhDoubleBack));
        for (int i = 0; i < 2 && err == noErr; i++) {
            /* room for what the program's buffer holds (a NewPtr says its
             * size), else for what it holds now */
            SndDoubleBufferPtr hb = theParams->dbhBufferPtr[i];
            Size room = GetPtrSize((Ptr)hb);
            uint32_t cap = room > DB_soundData ? (uint32_t)(room - (Size)offsetof(SndDoubleBuffer, dbSoundData)) : 0;
            gaddr g = tb_NewPtr((int32_t)(DB_soundData + (cap ? cap : 1)), false, true);
            if (!g) {
                err = memFullErr;
                break;
            }
            sc->db_guest[i] = g;
            sc->db_cap[i] = cap;
            wr32(h + DBH_bufferPtr + 4 * (uint32_t)i, g);
            if (!db_to_guest(sc, i))
                err = memFullErr;
        }
        if (err == noErr)
            err = tb_SndPlayDoubleBuffer(sc->chan, h);
        for (int i = 0; i < 2 && sc->db_guest[i]; i++) /* the first may have played already */
            db_to_host(sc, i);
    }
    sdk_leave(&f);
    return err;
}

OSErr SndStartFilePlay(SndChannelPtr chan, SInt16 fRefNum, SInt16 resNum, long bufferSize, void *theBuffer,
                       AudioSelectionPtr theSelection, FilePlayCompletionUPP theCompletion, Boolean async)
{
    (void)theBuffer; /* the Sound Manager's own */
    sdk_frame f;
    sdk_enter(&f, "SndStartFilePlay");
    gaddr gs = 0;
    if (theSelection) {
        gs = sdk_alloc(&f, 12);
        wr32(gs, (uint32_t)theSelection->unitType);
        wr32(gs + 4, theSelection->selStart);
        wr32(gs + 8, theSelection->selEnd);
    }
    OSErr err = tb_SndStartFilePlay(SDK_G(chan), fRefNum, resNum, (int32_t)bufferSize, 0, gs, SDK_G(theCompletion),
                                    (int8_t)async);
    sdk_leave(&f);
    return err;
}

OSErr SndPauseFilePlay(SndChannelPtr chan)
{
    sdk_frame f;
    sdk_enter(&f, "SndPauseFilePlay");
    OSErr err = tb_SndPauseFilePlay(SDK_G(chan));
    sdk_leave(&f);
    return err;
}

OSErr SndStopFilePlay(SndChannelPtr chan, Boolean quietNow)
{
    sdk_frame f;
    sdk_enter(&f, "SndStopFilePlay");
    OSErr err = tb_SndStopFilePlay(SDK_G(chan), (int8_t)quietNow);
    sdk_leave(&f);
    return err;
}

/* ---------------------------------------------------------------------- */
/* 'snd ' resources */

OSErr GetSoundHeaderOffset(SndListHandle sndHandle, long *offset)
{
    sdk_frame f;
    sdk_enter(&f, "GetSoundHeaderOffset");
    gaddr g = handle_in(sndHandle), go = sdk_alloc(&f, 4);
    wr32(go, 0);
    OSErr err = g ? tb_GetSoundHeaderOffset(g, go) : nilHandleErr;
    if (offset)
        *offset = (long)(int32_t)rd32(go);
    if (g)
        tb_DisposeHandle(g);
    sdk_leave(&f);
    return err;
}

OSErr SetupSndHeader(SndListHandle sndHandle, SInt16 numChannels, UnsignedFixed sampleRate, SInt16 sampleSize,
                     OSType compressionType, SInt16 baseNote, unsigned long numBytes, SInt16 *headerLen)
{
    sdk_frame f;
    sdk_enter(&f, "SetupSndHeader");
    gaddr gl = sdk_alloc(&f, 2);
    wr16(gl, 0);
    gaddr g = 0;
    if (sndHandle) { /* a guest handle the header is written to, then copied back in front of the samples */
        g = tb_NewHandle(0, false, false);
        if (!g) {
            sdk_leave(&f);
            return memFullErr;
        }
    }
    OSErr err = tb_SetupSndHeader(g, numChannels, (int32_t)sampleRate, sampleSize, (int32_t)compressionType,
                                  baseNote, (int32_t)numBytes, gl);
    SInt16 len = (SInt16)rd16(gl);
    if (headerLen)
        *headerLen = len;
    if (g && err == noErr) {
        if (GetHandleSize(sndHandle) < len)
            SetHandleSize(sndHandle, len);
        if (MemError() == noErr)
            gget(*sndHandle, rd32(g), (uint32_t)len);
        else
            err = MemError();
    }
    if (g)
        tb_DisposeHandle(g);
    sdk_leave(&f);
    return err;
}

/* ---------------------------------------------------------------------- */
/* Settings */

void SndGetSysBeepState(SInt16 *sysBeepState)
{
    sdk_frame f;
    sdk_enter(&f, "SndGetSysBeepState");
    gaddr g = sdk_alloc(&f, 2);
    tb_SndGetSysBeepState(g);
    if (sysBeepState)
        *sysBeepState = (SInt16)rd16(g);
    sdk_leave(&f);
}

OSErr SndSetSysBeepState(SInt16 sysBeepState)
{
    sdk_frame f;
    sdk_enter(&f, "SndSetSysBeepState");
    OSErr err = tb_SndSetSysBeepState(sysBeepState);
    sdk_leave(&f);
    return err;
}

static OSErr get_long(const char *name, int16_t (*fn)(gaddr), long *level)
{
    sdk_frame f;
    sdk_enter(&f, name);
    gaddr g = sdk_alloc(&f, 4);
    wr32(g, 0);
    OSErr err = fn(g);
    if (level)
        *level = (long)(int32_t)rd32(g);
    sdk_leave(&f);
    return err;
}

static OSErr set_long(const char *name, int16_t (*fn)(int32_t), long level)
{
    sdk_frame f;
    sdk_enter(&f, name);
    OSErr err = fn((int32_t)level);
    sdk_leave(&f);
    return err;
}

OSErr GetSysBeepVolume(long *level) { return get_long("GetSysBeepVolume", tb_GetSysBeepVolume, level); }
OSErr SetSysBeepVolume(long level) { return set_long("SetSysBeepVolume", tb_SetSysBeepVolume, level); }
OSErr GetDefaultOutputVolume(long *level) { return get_long("GetDefaultOutputVolume", tb_GetDefaultOutputVolume, level); }
OSErr SetDefaultOutputVolume(long level) { return set_long("SetDefaultOutputVolume", tb_SetDefaultOutputVolume, level); }

/* How a selector's information is laid out: a word, a long, or a list. */
typedef enum { INFO_WORD, INFO_LONG, INFO_LIST, INFO_NONE } info_kind;

static info_kind info_of(OSType sel, int *item_size)
{
    *item_size = 0;
    switch (sel) {
    case siSampleSize: case siNumberChannels: case siHardwareMute: case siSpeakerMute: return INFO_WORD;
    case siSampleRate: case siCompressionType: case siQuality: case siVolume: case siHardwareVolume:
    case siRateMultiplier: case siPreMixerSoundComponent: return INFO_LONG;
    case siSampleRateAvailable: case siCompressionAvailable: *item_size = 4; return INFO_LIST;
    case siSampleSizeAvailable: case siChannelAvailable: *item_size = 2; return INFO_LIST;
    default: return INFO_NONE;
    }
}

static void info_out(OSType sel, gaddr g, void *infoPtr)
{
    int size;
    switch (info_of(sel, &size)) {
    case INFO_WORD: {
        SInt16 v = (SInt16)rd16(g);
        memcpy(infoPtr, &v, 2);
        break;
    }
    case INFO_LONG: {
        UInt32 v = rd32(g);
        memcpy(infoPtr, &v, 4);
        break;
    }
    case INFO_LIST: { /* the guest's handle of items, as a native one in host order */
        SoundInfoList *l = infoPtr;
        int n = (SInt16)rd16(g);
        gaddr h = rd32(g + 2);
        l->count = (SInt16)n;
        l->infoHandle = NewHandle(n > 0 ? (Size)n * size : 0);
        for (int i = 0; l->infoHandle && h && rd32(h) && i < n; i++) {
            if (size == 2) {
                SInt16 v = (SInt16)rd16(rd32(h) + (uint32_t)i * 2);
                memcpy(*l->infoHandle + i * 2, &v, 2);
            } else {
                UInt32 v = rd32(rd32(h) + (uint32_t)i * 4);
                memcpy(*l->infoHandle + i * 4, &v, 4);
            }
        }
        if (h)
            tb_DisposeHandle(h);
        break;
    }
    case INFO_NONE: break;
    }
}

static gaddr info_in(sdk_frame *f, OSType sel, const void *infoPtr)
{
    int size;
    gaddr g = sdk_alloc(f, 16);
    gmemset(g, 0, 16);
    if (!infoPtr)
        return g;
    switch (info_of(sel, &size)) {
    case INFO_WORD: {
        SInt16 v;
        memcpy(&v, infoPtr, 2);
        wr16(g, (uint16_t)v);
        break;
    }
    case INFO_LONG: wr32(g, rd32h(infoPtr)); break;
    default: break;
    }
    return g;
}

OSErr SndGetInfo(SndChannelPtr chan, OSType selector, void *infoPtr)
{
    if (!infoPtr)
        return paramErr;
    int size;
    if (info_of(selector, &size) == INFO_NONE)
        return siUnknownInfoType;
    sdk_frame f;
    sdk_enter(&f, "SndGetInfo");
    gaddr g = info_in(&f, selector, NULL);
    OSErr err = tb_SndGetInfo(SDK_G(chan), (int32_t)selector, g);
    if (err == noErr)
        info_out(selector, g, infoPtr);
    sdk_leave(&f);
    return err;
}

OSErr SndSetInfo(SndChannelPtr chan, OSType selector, const void *infoPtr)
{
    int size;
    if (info_of(selector, &size) == INFO_NONE || info_of(selector, &size) == INFO_LIST)
        return siUnknownInfoType;
    sdk_frame f;
    sdk_enter(&f, "SndSetInfo");
    gaddr g = info_in(&f, selector, infoPtr);
    OSErr err = tb_SndSetInfo(SDK_G(chan), (int32_t)selector, infoPtr ? g : 0);
    sdk_leave(&f);
    return err;
}

OSErr GetSoundOutputInfo(void *outputDevice, OSType selector, void *infoPtr)
{
    (void)outputDevice;
    if (!infoPtr)
        return paramErr;
    int size;
    if (info_of(selector, &size) == INFO_NONE)
        return siUnknownInfoType;
    sdk_frame f;
    sdk_enter(&f, "GetSoundOutputInfo");
    gaddr g = info_in(&f, selector, NULL);
    OSErr err = tb_GetSoundOutputInfo(0, (int32_t)selector, g);
    if (err == noErr)
        info_out(selector, g, infoPtr);
    sdk_leave(&f);
    return err;
}

OSErr SetSoundOutputInfo(void *outputDevice, OSType selector, const void *infoPtr)
{
    (void)outputDevice;
    int size;
    if (info_of(selector, &size) == INFO_NONE || info_of(selector, &size) == INFO_LIST)
        return siUnknownInfoType;
    sdk_frame f;
    sdk_enter(&f, "SetSoundOutputInfo");
    gaddr g = info_in(&f, selector, infoPtr);
    OSErr err = tb_SetSoundOutputInfo(0, (int32_t)selector, infoPtr ? g : 0);
    sdk_leave(&f);
    return err;
}

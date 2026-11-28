/*
 * The native SDK's File Manager glue (docs/SDK.md): the high-level calls a
 * classic program linked in (FSOpen, FSRead, HCreate ...), written as the
 * glue was, on the parameter block calls (sdk_gen.c's PB...Sync, which
 * copy the block into the guest and back).  The FSSpec calls, FindFolder
 * and Standard File are generated; this is only what was glue.
 */
#include <string.h>

#include "sdk_internal.h"

/* ---- Opening ---- */

/* FSOpen, OpenDF and OpenRF on a working directory or volume. */
static OSErr open_pb(OSErr (*call)(ParamBlockRec *), ConstStr255Param name, SInt16 vRefNum, SInt8 perm,
                     SInt16 *refNum)
{
    ParamBlockRec pb;
    memset(&pb, 0, sizeof pb);
    pb.ioParam.ioNamePtr = (StringPtr)name;
    pb.ioParam.ioVRefNum = vRefNum;
    pb.ioParam.ioPermssn = perm;
    OSErr e = call(&pb);
    if (refNum)
        *refNum = pb.ioParam.ioRefNum;
    return e;
}

OSErr FSOpen(ConstStr255Param fileName, SInt16 vRefNum, SInt16 *refNum)
{
    return open_pb(PBOpenSync, fileName, vRefNum, fsCurPerm, refNum);
}

OSErr OpenDF(ConstStr255Param fileName, SInt16 vRefNum, SInt16 *refNum)
{
    return open_pb(PBOpenDFSync, fileName, vRefNum, fsCurPerm, refNum);
}

OSErr OpenRF(ConstStr255Param fileName, SInt16 vRefNum, SInt16 *refNum)
{
    return open_pb(PBOpenRFSync, fileName, vRefNum, fsCurPerm, refNum);
}

static OSErr hopen_pb(OSErr (*call)(HParamBlockRec *), SInt16 vRefNum, long dirID, ConstStr255Param name,
                      SInt8 perm, SInt16 *refNum)
{
    HParamBlockRec pb;
    memset(&pb, 0, sizeof pb);
    pb.fileParam.ioNamePtr = (StringPtr)name;
    pb.fileParam.ioVRefNum = vRefNum;
    pb.fileParam.ioDirID = (SInt32)dirID;
    pb.ioParam.ioPermssn = perm;
    OSErr e = call(&pb);
    if (refNum)
        *refNum = pb.ioParam.ioRefNum;
    return e;
}

OSErr HOpen(SInt16 vRefNum, long dirID, ConstStr255Param fileName, SInt8 permission, SInt16 *refNum)
{
    return hopen_pb(PBHOpenSync, vRefNum, dirID, fileName, permission, refNum);
}

OSErr HOpenDF(SInt16 vRefNum, long dirID, ConstStr255Param fileName, SInt8 permission, SInt16 *refNum)
{
    return hopen_pb(PBHOpenDFSync, vRefNum, dirID, fileName, permission, refNum);
}

OSErr HOpenRF(SInt16 vRefNum, long dirID, ConstStr255Param fileName, SInt8 permission, SInt16 *refNum)
{
    return hopen_pb(PBHOpenRFSync, vRefNum, dirID, fileName, permission, refNum);
}

/* ---- An open file ---- */

static void ref_pb(ParamBlockRec *pb, SInt16 refNum)
{
    memset(pb, 0, sizeof *pb);
    pb->ioParam.ioRefNum = refNum;
}

/* Reads and writes are a long's worth at a time; a count beyond what the
 * File Manager takes in one call (2 GB) goes in several. */
static OSErr read_write(OSErr (*call)(ParamBlockRec *), SInt16 refNum, long *count, const void *buf)
{
    if (!count)
        return paramErr;
    long want = *count > 0 ? *count : 0, done = 0;
    OSErr e = noErr;
    do {
        ParamBlockRec pb;
        ref_pb(&pb, refNum);
        long n = want - done > 0x7FFFFFFF ? 0x7FFFFFFF : want - done;
        pb.ioParam.ioBuffer = (Ptr)buf + done;
        pb.ioParam.ioReqCount = (SInt32)n;
        pb.ioParam.ioPosMode = fsAtMark;
        e = call(&pb);
        done += pb.ioParam.ioActCount;
        if (e || pb.ioParam.ioActCount < n)
            break;
    } while (done < want);
    *count = done;
    return e;
}

OSErr FSRead(SInt16 refNum, long *count, void *buffPtr) { return read_write(PBReadSync, refNum, count, buffPtr); }

OSErr FSWrite(SInt16 refNum, long *count, const void *buffPtr)
{
    return read_write(PBWriteSync, refNum, count, buffPtr);
}

OSErr FSClose(SInt16 refNum)
{
    ParamBlockRec pb;
    ref_pb(&pb, refNum);
    return PBCloseSync(&pb);
}

OSErr GetEOF(SInt16 refNum, long *logEOF)
{
    ParamBlockRec pb;
    ref_pb(&pb, refNum);
    OSErr e = PBGetEOFSync(&pb);
    if (logEOF)
        *logEOF = (long)(intptr_t)pb.ioParam.ioMisc;
    return e;
}

OSErr SetEOF(SInt16 refNum, long logEOF)
{
    ParamBlockRec pb;
    ref_pb(&pb, refNum);
    pb.ioParam.ioMisc = (Ptr)(intptr_t)logEOF;
    return PBSetEOFSync(&pb);
}

OSErr GetFPos(SInt16 refNum, long *filePos)
{
    ParamBlockRec pb;
    ref_pb(&pb, refNum);
    OSErr e = PBGetFPosSync(&pb);
    if (filePos)
        *filePos = pb.ioParam.ioPosOffset;
    return e;
}

OSErr SetFPos(SInt16 refNum, SInt16 posMode, long posOff)
{
    ParamBlockRec pb;
    ref_pb(&pb, refNum);
    pb.ioParam.ioPosMode = posMode;
    pb.ioParam.ioPosOffset = (SInt32)posOff;
    return PBSetFPosSync(&pb);
}

static OSErr allocate(OSErr (*call)(ParamBlockRec *), SInt16 refNum, long *count)
{
    ParamBlockRec pb;
    ref_pb(&pb, refNum);
    pb.ioParam.ioReqCount = count ? (SInt32)*count : 0;
    OSErr e = call(&pb);
    if (count)
        *count = pb.ioParam.ioActCount;
    return e;
}

OSErr Allocate(SInt16 refNum, long *count) { return allocate(PBAllocateSync, refNum, count); }
OSErr AllocContig(SInt16 refNum, long *count) { return allocate(PBAllocContigSync, refNum, count); }

/* The volume an open file is on. */
OSErr GetVRefNum(SInt16 refNum, SInt16 *vRefNum)
{
    FCBPBRec pb;
    memset(&pb, 0, sizeof pb);
    pb.ioRefNum = refNum;
    OSErr e = PBGetFCBInfoSync(&pb);
    if (vRefNum)
        *vRefNum = pb.ioFCBVRefNum;
    return e;
}

/* ---- Files by name ---- */

/* Create and HCreate: the file, then its type and creator. */
OSErr Create(ConstStr255Param fileName, SInt16 vRefNum, OSType creator, OSType fileType)
{
    ParamBlockRec pb;
    memset(&pb, 0, sizeof pb);
    pb.fileParam.ioNamePtr = (StringPtr)fileName;
    pb.fileParam.ioVRefNum = vRefNum;
    OSErr e = PBCreateSync(&pb);
    if (e)
        return e;
    pb.fileParam.ioFDirIndex = 0;
    if ((e = PBGetFInfoSync(&pb)) != noErr)
        return e;
    pb.fileParam.ioFlFndrInfo.fdType = fileType;
    pb.fileParam.ioFlFndrInfo.fdCreator = creator;
    return PBSetFInfoSync(&pb);
}

OSErr HCreate(SInt16 vRefNum, long dirID, ConstStr255Param fileName, OSType creator, OSType fileType)
{
    HParamBlockRec pb;
    memset(&pb, 0, sizeof pb);
    pb.fileParam.ioNamePtr = (StringPtr)fileName;
    pb.fileParam.ioVRefNum = vRefNum;
    pb.fileParam.ioDirID = (SInt32)dirID;
    OSErr e = PBHCreateSync(&pb);
    if (e)
        return e;
    pb.fileParam.ioFDirIndex = 0;
    if ((e = PBHGetFInfoSync(&pb)) != noErr)
        return e;
    /* GetFInfo leaves the file's number where the directory was. */
    pb.fileParam.ioDirID = (SInt32)dirID;
    pb.fileParam.ioFlFndrInfo.fdType = fileType;
    pb.fileParam.ioFlFndrInfo.fdCreator = creator;
    return PBHSetFInfoSync(&pb);
}

OSErr FSDelete(ConstStr255Param fileName, SInt16 vRefNum)
{
    ParamBlockRec pb;
    memset(&pb, 0, sizeof pb);
    pb.ioParam.ioNamePtr = (StringPtr)fileName;
    pb.ioParam.ioVRefNum = vRefNum;
    return PBDeleteSync(&pb);
}

OSErr HDelete(SInt16 vRefNum, long dirID, ConstStr255Param fileName)
{
    HParamBlockRec pb;
    memset(&pb, 0, sizeof pb);
    pb.fileParam.ioNamePtr = (StringPtr)fileName;
    pb.fileParam.ioVRefNum = vRefNum;
    pb.fileParam.ioDirID = (SInt32)dirID;
    return PBHDeleteSync(&pb);
}

OSErr Rename(ConstStr255Param oldName, SInt16 vRefNum, ConstStr255Param newName)
{
    ParamBlockRec pb;
    memset(&pb, 0, sizeof pb);
    pb.ioParam.ioNamePtr = (StringPtr)oldName;
    pb.ioParam.ioVRefNum = vRefNum;
    pb.ioParam.ioMisc = (Ptr)newName;
    return PBRenameSync(&pb);
}

OSErr HRename(SInt16 vRefNum, long dirID, ConstStr255Param oldName, ConstStr255Param newName)
{
    HParamBlockRec pb;
    memset(&pb, 0, sizeof pb);
    pb.fileParam.ioNamePtr = (StringPtr)oldName;
    pb.fileParam.ioVRefNum = vRefNum;
    pb.fileParam.ioDirID = (SInt32)dirID;
    pb.ioParam.ioMisc = (Ptr)newName;
    return PBHRenameSync(&pb);
}

OSErr GetFInfo(ConstStr255Param fileName, SInt16 vRefNum, FInfo *fndrInfo)
{
    ParamBlockRec pb;
    memset(&pb, 0, sizeof pb);
    pb.fileParam.ioNamePtr = (StringPtr)fileName;
    pb.fileParam.ioVRefNum = vRefNum;
    OSErr e = PBGetFInfoSync(&pb);
    if (!e && fndrInfo)
        *fndrInfo = pb.fileParam.ioFlFndrInfo;
    return e;
}

OSErr SetFInfo(ConstStr255Param fileName, SInt16 vRefNum, const FInfo *fndrInfo)
{
    ParamBlockRec pb;
    memset(&pb, 0, sizeof pb);
    pb.fileParam.ioNamePtr = (StringPtr)fileName;
    pb.fileParam.ioVRefNum = vRefNum;
    OSErr e = PBGetFInfoSync(&pb);
    if (e || !fndrInfo)
        return e;
    pb.fileParam.ioFlFndrInfo = *fndrInfo;
    return PBSetFInfoSync(&pb);
}

OSErr HGetFInfo(SInt16 vRefNum, long dirID, ConstStr255Param fileName, FInfo *fndrInfo)
{
    HParamBlockRec pb;
    memset(&pb, 0, sizeof pb);
    pb.fileParam.ioNamePtr = (StringPtr)fileName;
    pb.fileParam.ioVRefNum = vRefNum;
    pb.fileParam.ioDirID = (SInt32)dirID;
    OSErr e = PBHGetFInfoSync(&pb);
    if (!e && fndrInfo)
        *fndrInfo = pb.fileParam.ioFlFndrInfo;
    return e;
}

OSErr HSetFInfo(SInt16 vRefNum, long dirID, ConstStr255Param fileName, const FInfo *fndrInfo)
{
    HParamBlockRec pb;
    memset(&pb, 0, sizeof pb);
    pb.fileParam.ioNamePtr = (StringPtr)fileName;
    pb.fileParam.ioVRefNum = vRefNum;
    pb.fileParam.ioDirID = (SInt32)dirID;
    OSErr e = PBHGetFInfoSync(&pb);
    if (e || !fndrInfo)
        return e;
    pb.fileParam.ioDirID = (SInt32)dirID;
    pb.fileParam.ioFlFndrInfo = *fndrInfo;
    return PBHSetFInfoSync(&pb);
}

OSErr DirCreate(SInt16 vRefNum, long parentDirID, ConstStr255Param directoryName, long *createdDirID)
{
    HParamBlockRec pb;
    memset(&pb, 0, sizeof pb);
    pb.fileParam.ioNamePtr = (StringPtr)directoryName;
    pb.fileParam.ioVRefNum = vRefNum;
    pb.fileParam.ioDirID = (SInt32)parentDirID;
    OSErr e = PBDirCreateSync(&pb);
    if (createdDirID)
        *createdDirID = pb.fileParam.ioDirID;
    return e;
}

OSErr CatMove(SInt16 vRefNum, long dirID, ConstStr255Param oldName, long newDirID, ConstStr255Param newName)
{
    CMovePBRec pb;
    memset(&pb, 0, sizeof pb);
    pb.ioNamePtr = (StringPtr)oldName;
    pb.ioVRefNum = vRefNum;
    pb.ioDirID = (SInt32)dirID;
    pb.ioNewDirID = (SInt32)newDirID;
    pb.ioNewName = (StringPtr)newName;
    return PBCatMoveSync(&pb);
}

/* ---- Volumes and the default directory ---- */

OSErr GetVol(StringPtr volName, SInt16 *vRefNum)
{
    ParamBlockRec pb;
    memset(&pb, 0, sizeof pb);
    pb.ioParam.ioNamePtr = volName;
    OSErr e = PBGetVolSync(&pb);
    if (vRefNum)
        *vRefNum = pb.ioParam.ioVRefNum;
    return e;
}

OSErr SetVol(ConstStr255Param volName, SInt16 vRefNum)
{
    ParamBlockRec pb;
    memset(&pb, 0, sizeof pb);
    pb.ioParam.ioNamePtr = (StringPtr)volName;
    pb.ioParam.ioVRefNum = vRefNum;
    return PBSetVolSync(&pb);
}

OSErr FlushVol(ConstStr255Param volName, SInt16 vRefNum)
{
    ParamBlockRec pb;
    memset(&pb, 0, sizeof pb);
    pb.ioParam.ioNamePtr = (StringPtr)volName;
    pb.ioParam.ioVRefNum = vRefNum;
    return PBFlushVolSync(&pb);
}

OSErr HGetVol(StringPtr volName, SInt16 *vRefNum, long *dirID)
{
    WDPBRec pb;
    memset(&pb, 0, sizeof pb);
    pb.ioNamePtr = volName;
    OSErr e = PBHGetVolSync(&pb);
    if (vRefNum)
        *vRefNum = pb.ioWDVRefNum;
    if (dirID)
        *dirID = pb.ioWDDirID;
    return e;
}

OSErr HSetVol(ConstStr255Param volName, SInt16 vRefNum, long dirID)
{
    WDPBRec pb;
    memset(&pb, 0, sizeof pb);
    pb.ioNamePtr = (StringPtr)volName;
    pb.ioVRefNum = vRefNum;
    pb.ioWDDirID = (SInt32)dirID;
    return PBHSetVolSync(&pb);
}

/* GetVInfo(drvNum, volName, *vRefNum, *freeBytes) */
OSErr GetVInfo(SInt16 drvNum, StringPtr volName, SInt16 *vRefNum, long *freeBytes)
{
    ParamBlockRec pb;
    memset(&pb, 0, sizeof pb);
    pb.volumeParam.ioNamePtr = volName;
    pb.volumeParam.ioVRefNum = drvNum;
    OSErr e = PBGetVInfoSync(&pb);
    if (vRefNum)
        *vRefNum = pb.volumeParam.ioVRefNum;
    if (freeBytes)
        *freeBytes = (long)pb.volumeParam.ioVFrBlk * pb.volumeParam.ioVAlBlkSiz;
    return e;
}

/* ---- Volume parameters ---- */

/* PBHGetVolParms's reply: the Mac's 20 bytes (version, attributes, the
 * local handle, server address, grade, foreign ID) as the program's host
 * record, whose handle is a pointer; as much of it as the buffer holds. */
long sdk_volparms_out(char *hb, long want, gaddr gb)
{
    GetVolParmsInfoBuffer v;
    memset(&v, 0, sizeof v);
    v.vMVersion = (SInt16)rd16(gb);
    v.vMAttrib = (SInt32)rd32(gb + 2);
    v.vMServerAdr = (SInt32)rd32(gb + 10);
    v.vMVolumeGrade = (SInt32)rd32(gb + 14);
    v.vMForeignPrivID = (SInt16)rd16(gb + 18);
    long n = want < (long)sizeof v ? want : (long)sizeof v;
    memcpy(hb, &v, (size_t)n);
    return n;
}

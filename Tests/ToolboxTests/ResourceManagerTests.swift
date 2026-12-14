import CCore
import Foundation
import ForkStore
import Testing
import Toolbox

extension BlueBox {
    @Suite struct ResourceManager {
        let refnum: Int16

        init() {
            bootMachine()
            var fork = buildFork([
                TestResource(type: "TEST", id: 128, name: "hello", data: Array("first".utf8)),
                TestResource(type: "TEST", id: 129, attrs: 0x01, // compressed
                             data: dcmp0Resource(decompressedSize: 4, body: cat([0x02], Array("WXYZ".utf8), [0xFF]))),
                TestResource(type: "STR ", id: 1, data: cat([3], Array("abc".utf8))),
                TestResource(type: "PURG", id: 7, attrs: 0x20, data: [1, 2, 3]),
            ])
            refnum = rm_open_host_file(nil, &fork, UInt32(fork.count), true)
        }

        func bytes(_ h: UInt32) -> [UInt8] {
            let n = Int(tb_GetHandleSize(h))
            return (0..<n).map { rd8(rd32(h) + UInt32($0)) }
        }

        /// A resource file's reference number reads its fork through the
        /// File Manager (installers read their compressed resources so).
        @Test func resourceFileReadsThroughTheFileManager() {
            let pb = tb_NewPtr(Int32(IOParam_SIZEOF), false, true)
            let buf = tb_NewPtr(16, false, true)
            wr16(pb + UInt32(IOParam_ioRefNum_off), UInt16(bitPattern: refnum))
            wr32(pb + UInt32(IOParam_ioBuffer_off), buf)
            wr32(pb + UInt32(IOParam_ioReqCount_off), 16)
            wr16(pb + UInt32(IOParam_ioPosMode_off), 1) // fsFromStart
            wr32(pb + UInt32(IOParam_ioPosOffset_off), 0)
            #expect(tb_PBRead(pb, false) == 0)
            #expect(rd32(pb + UInt32(IOParam_ioActCount_off)) == 16)
            let map = rd32(rd32(0xA50)) // TopMapHndl: its map starts with the fork's header
            #expect((0..<16).allSatisfy { rd8(buf + UInt32($0)) == rd8(map + UInt32($0)) })
            #expect(tb_PBGetEOF(pb, false) == 0)
            #expect(rd32(pb + UInt32(IOParam_ioMisc_off)) > 16)
            #expect(tb_PBFlushFile(pb, false) == 0) // ZTerm flushes its phone book so
        }

        @Test func openedFileBecomesCurrentAndTopOfChain() {
            #expect(refnum > 0)
            #expect(tb_CurResFile() == refnum)
            #expect(rd32(UInt32(LM_TopMapHndl)) != rd32(UInt32(LM_SysMapHndl)))
        }

        @Test func getResourceLoadsAndCaches() {
            let h = tb_GetResource(Int32(bitPattern: fourCC("TEST")), 128)
            #expect(h != 0)
            #expect(resErr() == 0)
            #expect(bytes(h) == Array("first".utf8))
            #expect(tb_GetResource(Int32(bitPattern: fourCC("TEST")), 128) == h)
            #expect(tb_HomeResFile(h) == refnum)
            #expect(UInt8(bitPattern: tb_HGetState(h)) & 0x20 != 0) // resource bit
        }

        @Test func compressedResourcesAreExpanded() {
            let h = tb_GetResource(Int32(bitPattern: fourCC("TEST")), 129)
            #expect(bytes(h) == Array("WXYZ".utf8))
            #expect(tb_GetMaxResourceSize(h) == 4)
        }

        @Test func missingResourceLeavesResErrorAlone() {
            #expect(tb_GetResource(Int32(bitPattern: fourCC("TEST")), 999) == 0)
            #expect(resErr() == 0) // as on real System 7.1 (oracle probe)
            #expect(tb_GetIndResource(Int32(bitPattern: fourCC("TEST")), 99) == 0)
            #expect(resErr() == -192)
        }

        /// Finding a resource already loaded clears an error left by the call
        /// before (Apple's Installer 4 quit on it).
        @Test func foundResourceClearsResError() {
            let h = tb_GetResource(Int32(bitPattern: fourCC("TEST")), 128)
            #expect(h != 0)
            #expect(tb_GetIndResource(Int32(bitPattern: fourCC("TEST")), 99) == 0 && resErr() == -192)
            #expect(tb_Get1Resource(Int32(bitPattern: fourCC("TEST")), 128) == h)
            #expect(resErr() == 0)
        }

        @Test func namedAndIndexedAccess() {
            let name = tb_NewPtr(256, false, true)
            guestPString("HELLO", at: name) // names compare case-insensitively
            let h = tb_GetNamedResource(Int32(bitPattern: fourCC("TEST")), name)
            #expect(bytes(h) == Array("first".utf8))
            #expect(tb_CountResources(Int32(bitPattern: fourCC("TEST"))) == 2)
            #expect(tb_Count1Resources(Int32(bitPattern: fourCC("TEST"))) == 2)
            #expect(tb_GetIndResource(Int32(bitPattern: fourCC("TEST")), 2) != 0)
            #expect(tb_GetIndResource(Int32(bitPattern: fourCC("TEST")), 3) == 0)
            #expect(tb_Count1Types() == 3)
            #expect(tb_CountTypes() > 3) // the chain includes the System file
            let t = tb_NewPtr(4, false, true)
            tb_GetIndType(t, 2)
            #expect(rd32(t) == fourCC("STR "))
        }

        @Test func resourceInfo() {
            let h = tb_GetResource(Int32(bitPattern: fourCC("TEST")), 128)
            let id = tb_NewPtr(2, false, true), type = tb_NewPtr(4, false, true), name = tb_NewPtr(256, false, true)
            tb_GetResInfo(h, id, type, name)
            #expect(Int16(bitPattern: rd16(id)) == 128)
            #expect(rd32(type) == fourCC("TEST"))
            #expect(rd8(name) == 5)
            #expect(tb_GetResourceSizeOnDisk(h) == 5)
        }

        /// SizeResource (GetResourceSizeOnDisk) is a loaded resource's
        /// handle size and an unloaded one's size in the file, as the
        /// Resource Manager's was: DeadEnd walks a resource it has just
        /// added up to that size.
        @Test func sizeOnDiskIsTheHandlesWhileLoaded() {
            tb_SetResLoad(0)
            let unloaded = tb_GetResource(Int32(bitPattern: fourCC("STR ")), 1)
            tb_SetResLoad(1)
            #expect(rd32(unloaded) == 0)
            #expect(tb_GetResourceSizeOnDisk(unloaded) == 4)
            let h = tb_GetResource(Int32(bitPattern: fourCC("TEST")), 128)
            tb_SetHandleSize(h, 9)
            #expect(tb_GetResourceSizeOnDisk(h) == 9)
            let added = tb_NewHandle(3, false, true)
            let name = tb_NewPtr(256, false, true)
            guestPString("", at: name)
            tb_AddResource(added, Int32(bitPattern: fourCC("LEVL")), 200, name)
            #expect(tb_GetResourceSizeOnDisk(added) == 3)
            #expect(tb_GetResourceSizeOnDisk(tb_NewHandle(3, false, true)) == -1) // not a resource
        }

        @Test func purgeableAttributeMakesHandlePurgeable() {
            let h = tb_GetResource(Int32(bitPattern: fourCC("PURG")), 7)
            #expect(UInt8(bitPattern: tb_HGetState(h)) & 0x40 != 0)
        }

        /// RsrcMapEntry is the offset of the resource's reference entry in
        /// its map (Mac OS 8's Disk Tools Finder reads its segments' file
        /// offsets from there).
        @Test func rsrcMapEntryFindsTheReference() {
            let h = tb_GetResource(Int32(bitPattern: fourCC("TEST")), 128)
            let off = UInt32(bitPattern: tb_RsrcMapEntry(h))
            let map = rd32(rd32(UInt32(LM_TopMapHndl)))
            #expect(off > 0 && resErr() == 0)
            #expect(Int16(bitPattern: rd16(map + off)) == 128 && rd32(map + off + 8) == h)
            #expect(tb_RsrcMapEntry(tb_NewHandle(4, false, true)) == 0 && resErr() == -192)
        }

        /// The System's 'dcmp' 0 and 2 can be called as the Resource
        /// Manager calls them: dcmp 0 with (source, destination, working
        /// buffer, its size) and the data after the header; dcmp 2 with
        /// (size, source, destination, header).
        @Test func systemDecompressorsCanBeCalled() {
            launchTestApp()
            let stack = tb_NewPtr(65536, false, true)
            g_cpu!.pointee.a.7 = stack + 65536 - 16
            func put(_ b: [UInt8]) -> UInt32 {
                let p = tb_NewPtr(Int32(b.count + 16), false, true)
                for (i, v) in b.enumerated() { wr8(p + UInt32(i), v) }
                return p
            }
            func call(_ id: Int16, _ args: [UInt32]) {
                let dcmp = tb_GetResource(Int32(bitPattern: fourCC("dcmp")), id)
                #expect(dcmp != 0 && rd32(rd32(dcmp) + 4) == fourCC("dcmp"))
                var w = [UInt16]()
                for a in args { w += [0x2F3C, UInt16(a >> 16), UInt16(a & 0xFFFF)] }
                w += [0x4EB9, UInt16(rd32(dcmp) >> 16), UInt16(rd32(dcmp) & 0xFFFF), 0x4E75]
                let code = tb_NewPtr(Int32(w.count * 2), false, false)
                for (i, v) in w.enumerated() { wr16(code + UInt32(i * 2), v) }
                let sp = g_cpu!.pointee.a.7
                guest_call(code)
                #expect(g_cpu!.pointee.a.7 == sp) // it took its arguments
            }
            // dcmp 0: literal ABCD, table word 00 00, end.
            let src = put([0x02, 0x41, 0x42, 0x43, 0x44, 0x4B, 0xFF])
            let dst = tb_NewPtr(16, false, true), work = tb_NewPtr(256, false, true)
            call(0, [src, dst, work, 256])
            #expect((0..<6).map { rd8(dst + UInt32($0)) } == [0x41, 0x42, 0x43, 0x44, 0, 0])
            // dcmp 2: untagged, default table entries 1 and 2.
            let hdr = put(cat([0xA8, 0x9F, 0x65, 0x72], be16(0x12), be16(0x0901), be32(4), be16(2), [0, 0, 0, 0], [1, 2]))
            let dst2 = tb_NewPtr(16, false, true)
            call(2, [0x200, hdr + 18, dst2, hdr])
            #expect((0..<4).map { rd8(dst2 + UInt32($0)) } == [0x00, 0x08, 0x4E, 0xBA])
        }

        @Test func resLoadFalseGivesEmptyHandleUntilLoadResource() {
            tb_SetResLoad(0)
            let h = tb_GetResource(Int32(bitPattern: fourCC("STR ")), 1)
            tb_SetResLoad(1)
            #expect(h != 0)
            #expect(rd32(h) == 0)
            tb_LoadResource(h)
            #expect(bytes(h) == cat([3], Array("abc".utf8)))
        }

        /// ReadPartialResource reads the file, not the handle the program
        /// may have changed (PopChar Pro's installer checksums its own
        /// code, relocated in memory), and leaves an empty handle empty;
        /// a resource marked changed comes from memory.
        @Test func readPartialResourceReadsTheFile() {
            let buf = tb_NewPtr(8, false, true)
            let h = tb_GetResource(Int32(bitPattern: fourCC("TEST")), 128)
            wr8(rd32(h), UInt8(ascii: "F"))
            tb_ReadPartialResource(h, 1, buf, 4)
            #expect(resErr() == 0 && (0..<4).map { rd8(buf + UInt32($0)) } == Array("irst".utf8))
            tb_ReadPartialResource(h, 0, buf, 1)
            #expect(rd8(buf) == UInt8(ascii: "f"))
            tb_ReadPartialResource(h, 2, buf, 4)
            #expect(resErr() == -39) // eofErr
            tb_SetResLoad(0)
            let s = tb_GetResource(Int32(bitPattern: fourCC("STR ")), 1)
            tb_SetResLoad(1)
            tb_ReadPartialResource(s, 1, buf, 3)
            #expect((0..<3).map { rd8(buf + UInt32($0)) } == Array("abc".utf8) && rd32(s) == 0)
            tb_SetResAttrs(h, Int16(tb_GetResAttrs(h)) | 2) // resChanged
            tb_ReadPartialResource(h, 0, buf, 1)
            #expect(rd8(buf) == UInt8(ascii: "F"))
        }

        @Test func releaseAndDetach() {
            let h = tb_GetResource(Int32(bitPattern: fourCC("STR ")), 1)
            tb_DetachResource(h)
            #expect(tb_HomeResFile(h) == -1)
            let again = tb_GetResource(Int32(bitPattern: fourCC("STR ")), 1)
            #expect(again != h)
            tb_ReleaseResource(again)
            #expect(resErr() == 0)
        }

        /// A changed resource isn't released (noErr all the same) or detached
        /// (resAttrErr): it stays to be written (ResEdit releases what an
        /// editor changed before Save).
        @Test func changedResourceIsKept() {
            let h = tb_GetResource(Int32(bitPattern: fourCC("TEST")), 128)
            tb_SetResAttrs(h, Int16(tb_GetResAttrs(h)) | 2) // resChanged, as ResEdit sets it
            tb_ReleaseResource(h)
            #expect(resErr() == 0)    // kept, but noErr, as Inside Macintosh says
            tb_DetachResource(h)
            #expect(resErr() == -198)
            #expect(tb_HomeResFile(h) == refnum && bytes(h) == Array("first".utf8))
            #expect(tb_GetResource(Int32(bitPattern: fourCC("TEST")), 128) == h)
        }

        /// A purgeable resource added to a file or changed stays until it is
        /// written (SoundApp adds its purgeable default PREF to its prefs).
        @Test func addedAndChangedResourcesAreNotPurged() {
            let h = tb_GetResource(Int32(bitPattern: fourCC("PURG")), 7)
            tb_ChangedResource(h)
            #expect(UInt8(bitPattern: tb_HGetState(h)) & 0x40 == 0)
            let added = tb_NewHandle(3, false, true)
            tb_HPurge(added)
            tb_AddResource(added, Int32(bitPattern: fourCC("PREF")), 300, 0)
            #expect(UInt8(bitPattern: tb_HGetState(added)) & 0x40 == 0)
        }

        @Test func uniqueIDAvoidsExistingIDs() {
            let id = tb_UniqueID(Int32(bitPattern: fourCC("TEST")))
            #expect(id != 128 && id != 129 && id >= 128)
        }

        @Test func closingRemovesTheFileFromTheChain() {
            tb_CloseResFile(refnum)
            #expect(resErr() == 0)
            #expect(tb_GetResource(Int32(bitPattern: fourCC("TEST")), 128) == 0)
            #expect(tb_CurResFile() != refnum)
        }
    
    @Suite struct ResourceWriting {
        let type = Int32(bitPattern: fourCC("PREF"))

        func handle(_ bytes: [UInt8]) -> UInt32 {
            let h = tb_NewHandle(Int32(bytes.count), false, false)
            for (i, b) in bytes.enumerated() { wr8(rd32(h) + UInt32(i), b) }
            return h
        }

        func bytes(_ h: UInt32) -> [UInt8] {
            (0..<Int(tb_GetHandleSize(h))).map { rd8(rd32(h) + UInt32($0)) }
        }

        func pname(_ s: String) -> UInt32 {
            let p = tb_NewPtr(256, false, true)
            guestPString(s, at: p)
            return p
        }

        @Test func createAddCloseAndReopen() throws {
            let dir = launchTestApp()
            let name = pname("Test Prefs")
            tb_CreateResFile(name)
            #expect(tb_ResError() == 0)
            tb_CreateResFile(name)
            #expect(tb_ResError() == -48) // already has a resource fork
            let rn = tb_OpenResFile(name)
            #expect(rn > 0)
            tb_AddResource(handle([1, 2, 3]), type, 128, pname("one"))
            #expect(tb_ResError() == 0)
            tb_AddResource(handle(Array("hello".utf8)), Int32(bitPattern: fourCC("STR ")), 200, 0)
            tb_AddResource(handle([9]), type, 129, 0)
            tb_CloseResFile(rn)
            #expect(FileManager.default.fileExists(atPath: dir.appendingPathComponent("._Test Prefs").path))

            let rn2 = tb_OpenResFile(name)
            #expect(rn2 > 0)
            #expect(tb_Count1Resources(type) == 2)
            let one = tb_Get1NamedResource(type, pname("one"))
            #expect(one != 0 && bytes(one) == [1, 2, 3])
            // Change one resource, remove another, rename a third.
            tb_SetHandleSize(one, 4)
            wr8(rd32(one) + 3, 4)
            tb_ChangedResource(one)
            let nine = tb_Get1Resource(type, 129)
            tb_RemoveResource(nine)
            #expect(tb_ResError() == 0)
            tb_DisposeHandle(nine)
            let str = tb_Get1Resource(Int32(bitPattern: fourCC("STR ")), 200)
            tb_SetResInfo(str, 201, pname("greeting"))
            tb_UpdateResFile(rn2)
            #expect(tb_ResError() == 0)
            tb_CloseResFile(rn2)

            let rn3 = tb_OpenResFile(name)
            #expect(bytes(tb_Get1Resource(type, 128)) == [1, 2, 3, 4])
            #expect(tb_Get1Resource(type, 129) == 0)
            let greeting = tb_Get1NamedResource(Int32(bitPattern: fourCC("STR ")), pname("greeting"))
            #expect(greeting != 0 && bytes(greeting) == Array("hello".utf8))
            let id = tb_NewPtr(2, false, true)
            tb_GetResInfo(greeting, id, 0, 0)
            #expect(rd16(id) == 201)
            tb_CloseResFile(rn3)
        }

        /// A resource added and then disposed of with DisposeHandle (after a
        /// ReleaseResource that keeps changed resources): Bubblomania does
        /// so with its preferences, and closing the file read the dead
        /// handle's error as a size and crashed the host.
        @Test func addedResourceDisposedBeforeClose() throws {
            _ = launchTestApp()
            let name = pname("Disposed Prefs")
            tb_CreateResFile(name)
            let rn = tb_OpenResFile(name)
            #expect(rn > 0)
            let h = handle([5, 6, 7])
            tb_AddResource(h, type, 128, 0)
            tb_AddResource(handle([8]), type, 129, 0)
            tb_ReleaseResource(h)
            tb_DisposeHandle(h)
            tb_CloseResFile(rn)
            let rn2 = tb_OpenResFile(name)
            #expect(rn2 > 0)
            #expect(bytes(tb_Get1Resource(type, 129)) == [8])
            tb_CloseResFile(rn2)
        }

        /// A resource fork copied in by FSRead and FSWrite through the
        /// numbers OpenResFile gave: Starry Night Backyard makes its
        /// preferences so from its "Factory Defaults", and wrote nothing,
        /// round its copying loop for ever.
        @Test func forkCopiedThroughResourceFileNumbers() {
            launchTestApp()
            let from = pname("Defaults"), to = pname("Copy")
            tb_CreateResFile(from)
            let src = tb_OpenResFile(from)
            tb_AddResource(handle(Array("factory".utf8)), type, 128, 0)
            tb_CloseResFile(src)
            tb_CreateResFile(to)
            let a = tb_OpenResFile(from), b = tb_OpenResFile(to)
            #expect(a > 0 && b > 0)
            let pb = tb_NewPtr(Int32(IOParam_SIZEOF), false, true)
            func io(_ rn: Int16, _ buf: UInt32, _ n: UInt32) {
                wr16(pb + UInt32(IOParam_ioRefNum_off), UInt16(bitPattern: rn))
                wr32(pb + UInt32(IOParam_ioBuffer_off), buf)
                wr32(pb + UInt32(IOParam_ioReqCount_off), n)
                wr16(pb + UInt32(IOParam_ioPosMode_off), 0) // fsAtMark
            }
            wr16(pb + UInt32(IOParam_ioRefNum_off), UInt16(bitPattern: a))
            #expect(tb_PBGetEOF(pb, false) == 0)
            let len = rd32(pb + UInt32(IOParam_ioMisc_off))
            let buf = tb_NewPtr(Int32(len), false, true)
            io(a, buf, len)
            #expect(tb_PBRead(pb, false) == 0)
            io(b, buf, len)
            #expect(tb_PBWrite(pb, false) == 0)
            #expect(rd32(pb + UInt32(IOParam_ioActCount_off)) == len)
            #expect(tb_PBGetEOF(pb, false) == 0 && rd32(pb + UInt32(IOParam_ioMisc_off)) == len)
            tb_CloseResFile(a)
            tb_CloseResFile(b)
            let c = tb_OpenResFile(to)
            let res = tb_Get1Resource(type, 128)
            #expect(res != 0 && bytes(res) == Array("factory".utf8))
            tb_CloseResFile(c)
            // Opened read-only, the fork can't be written.
            let ro = tb_OpenRFPerm(to, 0, 1) // fsRdPerm
            io(ro, buf, 4)
            #expect(tb_PBWrite(pb, false) == -61) // wrPermErr
            tb_CloseResFile(ro)
        }

        @Test func fspCreateResFileSetsTypeAndCreator() {
            let dir = launchTestApp()
            let spec = tb_NewPtr(70, false, true)
            #expect(tb_FSMakeFSSpec(0, 0, pname("Doc"), spec) == -43)
            tb_FSpCreateResFile(spec, Int32(bitPattern: fourCC("CRea")), Int32(bitPattern: fourCC("TYpe")), 0)
            #expect(tb_ResError() == 0)
            var f = mac_file()
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_read(dir.appendingPathComponent("Doc").path, &f, &err, err.count))
            #expect(mac_file_type(&f) == fourCC("TYpe") && mac_file_creator(&f) == fourCC("CRea"))
            #expect(f.rsrc_len > 0)
            mac_file_free(&f)
            let rn = tb_FSpOpenResFile(spec, 0)
            #expect(rn > 0 && tb_Count1Types() == 0)
            tb_CloseResFile(rn)
        }

        /// Opening a resource file that is already open (for writing)
        /// gives its refnum and makes its map the current one (Technote
        /// 1120): ChordLab opens its preferences again and reads them with
        /// Get1Resource, which found nothing in the application's map.
        @Test func reopeningAResourceFileMakesItCurrent() {
            launchTestApp()
            let app = tb_CurResFile()
            let spec = tb_NewPtr(70, false, true)
            _ = tb_FSMakeFSSpec(0, 0, pname("Prefs"), spec)
            tb_FSpCreateResFile(spec, Int32(bitPattern: fourCC("CRea")), Int32(bitPattern: fourCC("pref")), 0)
            let rn = tb_FSpOpenResFile(spec, 3)                  // fsRdWrPerm
            #expect(rn > 0 && tb_CurResFile() == rn)
            tb_UseResFile(app)
            #expect(tb_FSpOpenResFile(spec, 3) == rn && tb_ResError() == 0)
            #expect(tb_CurResFile() == rn)
            tb_CloseResFile(rn)
        }

        /// OpenResFile (fsCurPerm) of a file already open opens a read-only
        /// map of its own on top of the chain and makes it current
        /// (Technote 1120's "complete success"): Nisus Compact reopens a
        /// module, keeps it as its current file and loads segments from a
        /// module opened after the first.
        @Test func reopeningWithOpenResFileAddsAMapOnTop() {
            launchTestApp()
            let a = pname("Module A"), b = pname("Module B")
            tb_CreateResFile(a)
            tb_CreateResFile(b)
            let ra = tb_OpenResFile(a)
            let rb = tb_OpenResFile(b)
            #expect(ra > 0 && rb > 0)
            tb_AddResource(handle([7]), type, 11, 0)       // in B, above A
            tb_UpdateResFile(rb)
            let again = tb_OpenResFile(a)
            #expect(again > 0 && again != ra && tb_ResError() == 0)
            #expect(tb_CurResFile() == again)
            #expect(tb_GetResource(type, 11) != 0)         // B is below the new map
            tb_CloseResFile(again)
            #expect(tb_CurResFile() == rb)
            tb_CloseResFile(rb)
            tb_CloseResFile(ra)
        }

        /// A file kept as its AppleDouble sidecar alone (an empty data fork,
        /// as archives give "Icon\r") resolves as an alias file to itself:
        /// ShatterBat walks its folder that way and stopped at its icon file.
        @Test func resolveAliasFileFindsASidecarOnlyFile() throws {
            let dir = launchTestApp()
            let spec = tb_NewPtr(70, false, true)
            #expect(tb_FSMakeFSSpec(0, 0, pname("Icon"), spec) == -43)
            tb_FSpCreateResFile(spec, Int32(bitPattern: fourCC("MACS")), Int32(bitPattern: fourCC("icon")), 0)
            try? FileManager.default.removeItem(at: dir.appendingPathComponent("Icon")) // the data fork goes
            #expect(tb_FSMakeFSSpec(0, 0, pname("Icon"), spec) == 0)
            let folder = tb_NewPtr(2, false, true), aliased = tb_NewPtr(2, false, true)
            #expect(tb_ResolveAliasFile(spec, 1, folder, aliased) == 0)
            #expect(rd8(folder) == 0 && rd8(aliased) == 0)
        }
    }

    @Suite struct SystemFolder {
        @Test func findFolderGivesPreferencesInsideTheSystemFolder() {
            launchTestApp()
            let vref = tb_NewPtr(2, false, true), dir = tb_NewPtr(4, false, true)
            #expect(tb_FindFolder(-1, Int32(bitPattern: fourCC("pref")), 1, vref, dir) == 0)
            let prefs = URL(fileURLWithPath: testSystemFolder).appendingPathComponent("Preferences")
            var isDir: ObjCBool = false
            #expect(FileManager.default.fileExists(atPath: prefs.path, isDirectory: &isDir) && isDir.boolValue)
            // A preferences file made there lands in the host folder.
            let name = tb_NewPtr(256, false, true)
            guestPString("App Prefs", at: name)
            tb_HCreateResFile(Int16(bitPattern: rd16(vref)), Int32(bitPattern: rd32(dir)), name)
            #expect(tb_ResError() == 0)
            #expect(FileManager.default.fileExists(atPath: prefs.appendingPathComponent("App Prefs").path))
            #expect(tb_FindFolder(-1, Int32(bitPattern: fourCC("zzzz")), 1, vref, dir) == -43)
        }

        @Test func sysEnvironsPointsAtTheSystemFolder() {
            launchTestApp()
            let env = tb_NewPtr(16, false, true)
            _ = tb_SysEnvirons(2, env)
            let vref = Int16(bitPattern: rd16(env + 14))
            #expect(vref != -1)
            #expect(rd16(UInt32(LM_BootDrive)) == UInt16(bitPattern: vref))
            let pb = tb_NewPtr(128, false, true)
            let buf = tb_NewPtr(32, false, true)
            wr16(pb + 22, rd16(UInt32(LM_BootDrive)))
            wr32(pb + 32, buf)
            wr32(pb + 36, 32)
            #expect(tb_PBHGetVolParms(pb, false) == 0)
            #expect(rd16(buf) == 2 && rd32(pb + 40) == 20)
        }
    }

    @Suite struct ResourceStubPatch {
        /// Installers patch OS trap A0FC to expand resources as they load.
        @Test func patchedStubSeesEveryLoad() {
            bootMachine()
            var fork = buildFork([TestResource(type: "TEST", id: 128, data: [10, 20])])
            #expect(rm_open_host_file(nil, &fork, UInt32(fork.count), true) > 0)
            let original = tb_GetTrapAddress(0xA0FC, true, false)
            let words: [UInt16] = [
                0x4EB9, UInt16(original >> 16), UInt16(original & 0xFFFF), // JSR original
                0x2250,                                                     // MOVEA.L (A0),A1
                0x5211,                                                     // ADDQ.B #1,(A1)
                0x4E75,                                                     // RTS
            ]
            let patch = tb_NewPtr(Int32(words.count * 2), false, false)
            for (i, w) in words.enumerated() { wr16(patch + UInt32(i * 2), w) }
            let stack = tb_NewPtr(65536, false, true)
            g_cpu!.pointee.a.7 = stack + 65536 - 16
            tb_SetTrapAddress(patch, 0xA0FC, true, false)
            defer { tb_SetTrapAddress(original, 0xA0FC, true, false) }
            let h = tb_GetResource(Int32(bitPattern: fourCC("TEST")), 128)
            #expect(h != 0 && rd8(rd32(h)) == 11 && rd8(rd32(h) + 1) == 20)
            // Loaded already, it goes through the stub again, as the ROM's
            // CheckLoad does: AutoDoubler's patch expands a CODE 1 that was
            // preloaded before it was installed.
            #expect(tb_GetResource(Int32(bitPattern: fourCC("TEST")), 128) == h && rd8(rd32(h)) == 12)
        }
    }

    @Suite struct DefaultDirectory {
        /// GetVol gives the application's folder as a working directory, so a
        /// bare name opens files next to the application.
        @Test func getVolGivesTheApplicationsFolder() {
            launchTestApp()
            let pb = tb_NewPtr(128, false, true)
            #expect(tb_PBGetVol(pb, false) == 0)
            let vref = Int16(bitPattern: rd16(pb + 22))
            #expect(vref != -1)
            let name = tb_NewPtr(64, false, true), spec = tb_NewPtr(70, false, true)
            guestPString("Test App", at: name)
            #expect(tb_FSMakeFSSpec(vref, 0, name, spec) == 0)
        }
    }

    @Suite struct FileControlBlocks {
        /// Applications read the FCB table and the volume's VCB directly.
        @Test func fcbTableDescribesOpenFiles() {
            launchTestApp()
            let table = rd32(UInt32(LM_FCBSPtr))
            #expect(table != 0 && rd16(UInt32(LM_FSFCBLen)) == 94)
            // The application's resource file is in the table, found from CurResFile.
            let rn = UInt32(UInt16(bitPattern: tb_CurResFile()))
            let fcb = table + rn
            let vcb = rd32(fcb + 20)
            #expect(vcb != 0 && Int16(bitPattern: rd16(vcb + 78)) == -1)
            #expect(rd8(fcb + 4) & 0x02 != 0) // resource fork
            #expect(rd32(UInt32(LM_VCBQHdr) + 2) == vcb)
            // GetFCBInfo on it gives the application's name.
            let pb = tb_NewPtr(128, false, true), name = tb_NewPtr(64, false, true)
            wr32(pb + 18, name)
            wr16(pb + 24, UInt16(rn))
            #expect(tb_PBGetFCBInfo(pb, false) == 0)
            #expect(pstring(at: name) == "Test App")
            // A data fork opened through the File Manager appears too, and goes on close.
            wr32(pb + 18, name)
            wr16(pb + 22, 0)
            wr8(pb + 27, 1)
            #expect(tb_PBOpen(pb, false) == 0)
            let drn = UInt32(rd16(pb + 24))
            #expect(rd32(table + drn) != 0 && rd8(table + drn + 4) & 0x02 == 0)
            #expect(tb_PBClose(pb, false) == 0)
            #expect(rd32(table + drn) == 0)
        }

        /// The System file's resource fork is open at SysMap's refnum, and
        /// GetFCBInfo says it is the System file in the System Folder
        /// (CoolType walks the resource chain so, for Photoshop 6's fonts).
        @Test func systemFileHasItsFCB() {
            launchTestApp()
            let sys = rd16(UInt32(LM_SysMap))
            let pb = tb_NewPtr(128, false, true), name = tb_NewPtr(64, false, true)
            wr32(pb + 18, name)
            wr16(pb + 24, sys)
            #expect(tb_PBGetFCBInfo(pb, false) == 0)
            #expect(pstring(at: name) == "System")
            #expect(rd16(pb + 36) & 0x0200 != 0) // a resource fork
            let vref = tb_NewPtr(2, false, true), dir = tb_NewPtr(4, false, true)
            #expect(tb_FindFolder(-1, 0x6D61_6373, 0, vref, dir) == 0) // 'macs'
            #expect(rd16(pb + 52) == rd16(vref))
            #expect(rd32(pb + 58) == rd32(dir))
            // Indexed, the System file is among the open files.
            var found = false
            for i in 1...40 {
                wr16(pb + 24, 0)
                wr16(pb + 28, UInt16(i))
                if tb_PBGetFCBInfo(pb, false) != 0 { break }
                if rd16(pb + 24) == sys { found = true }
            }
            #expect(found)
        }
    }

    @Suite struct RelativeLaunch {
        /// Launched by a relative path, the program still finds its own file
        /// by name in the folder GetFCBInfo gives (CCaption's copy protection).
        @Test func findsItsOwnFile() {
            launchTestApp(relative: true)
            let rn = rd16(UInt32(LM_CurApRefNum))
            let pb = tb_NewPtr(128, false, true), name = tb_NewPtr(64, false, true)
            wr32(pb + 18, name)
            wr16(pb + 24, rn)
            #expect(tb_PBGetFCBInfo(pb, false) == 0)
            let vref = Int16(bitPattern: rd16(pb + 52)), parID = Int32(bitPattern: rd32(pb + 58))
            let spec = tb_NewPtr(70, false, true)
            #expect(tb_FSMakeFSSpec(vref, parID, name, spec) == 0)
            let info = tb_NewPtr(128, false, true)
            wr32(info + 18, name)
            wr16(info + 22, UInt16(bitPattern: vref))
            wr32(info + 48, UInt32(bitPattern: parID))
            #expect(tb_PBHGetFInfo(info, false) == 0)
        }
    }

    @Suite struct IndexedListing {
        /// A folder gone through by index is listed once while nothing in it
        /// changes (Final Draft's), and again when a file comes or goes.
        @Test func filesByIndexFollowTheFolder() throws {
            let dir = launchTestApp()
            let pb = tb_NewPtr(128, false, true), out = tb_NewPtr(64, false, true)
            func names() -> [String] {
                var all: [String] = []
                for i in 1...50 {
                    gmemset(pb, 0, 128)
                    wr32(pb + 18, out)
                    wr16(pb + 28, UInt16(i))
                    if tb_PBHGetFInfo(pb, false) != 0 { break }
                    all.append(pstring(at: out))
                }
                return all
            }
            let before = names()
            #expect(before.contains("Test App"))
            #expect(names() == before)
            let extra = dir.appendingPathComponent("Aardvark")
            try Data("x".utf8).write(to: extra)
            #expect(names() == (["Aardvark"] + before).sorted { $0.lowercased() < $1.lowercased() })
            try FileManager.default.removeItem(at: extra)
            #expect(names() == before)
            try FileManager.default.createDirectory(at: dir.appendingPathComponent("Zebra"), withIntermediateDirectories: false)
            #expect(names() == before) // a folder is no file
        }
    }

    @Suite struct SidecarOnlyFiles {
        /// A file with an empty data fork may be stored as just its sidecar.
        @Test func sidecarOnlyFileIsFoundAndListed() throws {
            let dir = launchTestApp()
            let side = dir.appendingPathComponent("._Lonely")
            try FileManager.default.copyItem(at: dir.appendingPathComponent("._Test App"), to: side)
            let name = tb_NewPtr(64, false, true), spec = tb_NewPtr(70, false, true)
            guestPString("Lonely", at: name)
            #expect(tb_FSMakeFSSpec(0, 0, name, spec) == 0)
            // Indexed: "Lonely" and "Test App" are the folder's two files.
            let pb = tb_NewPtr(128, false, true), out = tb_NewPtr(64, false, true)
            wr32(pb + 18, out)
            wr16(pb + 28, 1)
            #expect(tb_PBGetCatInfo(pb, false) == 0)
            #expect(pstring(at: out) == "Lonely")
        }
    }

    @Suite struct RootParent {
        /// Walking up parents ends at the root: its parent (directory 1)
        /// has no record of its own.
        @Test func rootParentIsNotFound() {
            launchTestApp()
            let pb = tb_NewPtr(128, false, true), name = tb_NewPtr(64, false, true)
            wr32(pb + 18, name)
            wr16(pb + 28, UInt16(bitPattern: -1))
            wr32(pb + 48, 2)
            #expect(tb_PBGetCatInfo(pb, false) == 0)
            #expect(rd32(pb + 100) == 1) // ioDrParID
            wr32(pb + 48, 1)
            #expect(tb_PBGetCatInfo(pb, false) == -43)
        }

        /// In it, the volume's name names the root, as in a volume's FSSpec
        /// (Greg's Browser looks the disk up that way).
        @Test func volumeNameInTheRootParentIsTheRoot() {
            launchTestApp()
            let pb = tb_NewPtr(128, false, true), name = tb_NewPtr(64, false, true)
            guestPString("Macintosh HD", at: name)
            wr32(pb + 18, name)
            wr32(pb + 48, 1)
            #expect(tb_PBGetCatInfo(pb, false) == 0)
            #expect(rd8(pb + 30) & 0x10 != 0 && rd32(pb + 48) == 2) // a directory, the root
            guestPString("Elsewhere", at: name)
            wr32(pb + 48, 1)
            #expect(tb_PBGetCatInfo(pb, false) == -43)
        }
    }

    @Suite struct LongNames {
        /// Host names longer than HFS's 31 characters get a stable short form
        /// that resolves back; names also match ignoring case.
        @Test func longNamesShortenAndResolve() throws {
            let dir = launchTestApp()
            let long = "A very long folder name that HFS could never hold"
            let sub = dir.appendingPathComponent(long)
            try FileManager.default.createDirectory(at: sub, withIntermediateDirectories: true)
            try Data("hi".utf8).write(to: sub.appendingPathComponent("Note"))
            // Index the folder to learn its Mac name.
            let pb = tb_NewPtr(128, false, true), name = tb_NewPtr(64, false, true)
            wr32(pb + 18, name)
            var found = ""
            for idx in 1...3 {
                wr16(pb + 28, UInt16(idx))
                wr16(pb + 22, 0); wr32(pb + 48, 0)
                if tb_PBGetCatInfo(pb, false) != 0 { break }
                let n = pstring(at: name)
                if n.hasPrefix("A very long") { found = n }
            }
            #expect(found.count == 31 && found.contains("#"))
            // ":<short>:note" (lower case) finds the file.
            let path = tb_NewPtr(256, false, true)
            guestPString(":" + found + ":note", at: path)
            let spec = tb_NewPtr(70, false, true)
            #expect(tb_FSMakeFSSpec(0, 0, path, spec) == 0)
        }
    }

    @Suite struct CatalogOrder {
        /// Indexed entries come in HFS catalog order, which ignores case:
        /// programs that look for a file by walking a folder (Bad Day on
        /// the Midway's CD check) expect "badday.dxr" before "CREDIT.DIR".
        @Test func indexingIgnoresCase() throws {
            let dir = launchTestApp()
            let sub = dir.appendingPathComponent("Disc")
            try FileManager.default.createDirectory(at: sub, withIntermediateDirectories: true)
            for n in ["CRXC.DIR", "credits.aif", "badday.dxr", "CREDIT.DIR"] {
                try Data("x".utf8).write(to: sub.appendingPathComponent(n))
            }
            let pb = tb_NewPtr(128, false, true), name = tb_NewPtr(64, false, true)
            guestPString("Disc", at: name)
            wr32(pb + 18, name)
            #expect(tb_PBGetCatInfo(pb, false) == 0)
            let dirID = rd32(pb + 48)
            var names: [String] = []
            for idx in 1...4 {
                wr32(pb + 18, name)
                wr16(pb + 22, 0); wr16(pb + 28, UInt16(idx)); wr32(pb + 48, dirID)
                #expect(tb_PBGetCatInfo(pb, false) == 0)
                names.append(pstring(at: name))
            }
            #expect(names == ["badday.dxr", "CREDIT.DIR", "credits.aif", "CRXC.DIR"])
        }
    }

    @Suite struct HostFolder {
        /// The volume's own folder is not listed again inside Host, even
        /// where a granted file beside it makes its host folder visible
        /// (as the library beside Macintosh HD does): Greg's Browser adds up
        /// a folder's size by walking it, and went round Macintosh HD:Host:
        /// ...:Macintosh HD until its thread's stack overflowed.
        @Test func volumeFolderIsNotInsideHost() throws {
            // A short path: its names go through Host one by one, HFS names.
            let tmp = realpath("/tmp", nil).map { p in defer { free(p) }; return String(cString: p) } ?? "/tmp"
            let base = URL(fileURLWithPath: tmp + "/bluebox-\(UUID().uuidString.prefix(8))")
            defer { try? FileManager.default.removeItem(at: base) }
            let disk = base.appendingPathComponent("Macintosh HD")
            try FileManager.default.createDirectory(at: disk, withIntermediateDirectories: true)
            let doc = base.appendingPathComponent("Doc")
            try Data("x".utf8).write(to: doc)
            testDiskPath = disk.path
            defer { testDiskPath = testDisk }
            launchTestApp(documents: [doc.path])
            // The folder holding both, by its path through Host.
            let pb = tb_NewPtr(128, false, true), name = tb_NewPtr(256, false, true)
            guestPString(":Host" + base.path.replacingOccurrences(of: "/", with: ":"), at: name)
            wr32(pb + 18, name)
            wr16(pb + 22, UInt16(bitPattern: -1)); wr32(pb + 48, 2)
            #expect(tb_PBGetCatInfo(pb, false) == 0)
            let dirID = rd32(pb + 48)
            #expect(dirID != 2)
            var names: [String] = []
            for idx in 1...4 {
                wr32(pb + 18, name)
                wr16(pb + 22, UInt16(bitPattern: -1)); wr16(pb + 28, UInt16(idx)); wr32(pb + 48, dirID)
                if tb_PBGetCatInfo(pb, false) != 0 { break }
                names.append(pstring(at: name))
                #expect(rd32(pb + 48) != 2) // no entry is the volume's root
            }
            #expect(names.contains("Doc") && !names.contains("Macintosh HD"))
        }

        /// Nor is a folder mounted as a volume of its own (the application's
        /// disk): its root is that volume's directory 2, and listed inside
        /// Host it made Macintosh HD's root a folder of its own.  Fastback
        /// Plus walked the disk to back it up and went round until it gave
        /// up deeper than 111 folders.
        @Test func mountedFolderIsNotInsideHost() throws {
            let tmp = realpath("/tmp", nil).map { p in defer { free(p) }; return String(cString: p) } ?? "/tmp"
            let base = URL(fileURLWithPath: tmp + "/bluebox-\(UUID().uuidString.prefix(8))")
            defer { try? FileManager.default.removeItem(at: base) }
            let vol = base.appendingPathComponent("Vol")
            try FileManager.default.createDirectory(at: vol, withIntermediateDirectories: true)
            try Data("x".utf8).write(to: vol.appendingPathComponent("Inside"))
            let doc = base.appendingPathComponent("Doc")
            try Data("x".utf8).write(to: doc)
            machine_mount_folder(vol.path, "Vol")
            launchTestApp(documents: [doc.path])
            let pb = tb_NewPtr(128, false, true), name = tb_NewPtr(256, false, true)
            guestPString(":Host" + base.path.replacingOccurrences(of: "/", with: ":"), at: name)
            wr32(pb + 18, name)
            wr16(pb + 22, UInt16(bitPattern: -1)); wr32(pb + 48, 2)
            #expect(tb_PBGetCatInfo(pb, false) == 0)
            let dirID = rd32(pb + 48)
            var names: [String] = []
            for idx in 1...4 {
                wr32(pb + 18, name)
                wr16(pb + 22, UInt16(bitPattern: -1)); wr16(pb + 28, UInt16(idx)); wr32(pb + 48, dirID)
                if tb_PBGetCatInfo(pb, false) != 0 { break }
                names.append(pstring(at: name))
                #expect(rd32(pb + 48) != 2) // no entry is a volume's root
            }
            #expect(names.contains("Doc") && !names.contains("Vol"))
        }

        /// The home folder is "~" at the volume's root, so its files' paths
        /// stay short: Alpha reads its folder's full path length as a
        /// signed byte, and from 128 characters overran a buffer.  Each
        /// object keeps one place: Host does not list the home folder, an
        /// old path through Host leads to the same IDs, and the parents of
        /// the files in it lead up through ~ to the root.
        @Test func homeFolderIsTilde() throws {
            let tmp = realpath("/tmp", nil).map { p in defer { free(p) }; return String(cString: p) } ?? "/tmp"
            let base = URL(fileURLWithPath: tmp + "/bluebox-\(UUID().uuidString.prefix(8))")
            defer { try? FileManager.default.removeItem(at: base) }
            let home = base.appendingPathComponent("home")
            let inner = home.appendingPathComponent("a/b")
            try FileManager.default.createDirectory(at: inner, withIntermediateDirectories: true)
            let doc = inner.appendingPathComponent("Doc")
            try Data("x".utf8).write(to: doc)
            let out = base.appendingPathComponent("out")
            try FileManager.default.createDirectory(at: out, withIntermediateDirectories: true)
            let other = out.appendingPathComponent("Other")
            try Data("y".utf8).write(to: other)
            machine_set_home_folder(home.path)
            defer { machine_set_home_folder(nil) }
            launchTestApp(documents: [doc.path, other.path])
            let viaHost = "Host" + base.path.replacingOccurrences(of: "/", with: ":")

            // Host paths as Mac paths and back.
            func macPath(_ host: String) -> String {
                var buf = [UInt8](repeating: 0, count: 1024)
                let n = fm_mac_path_of_host(host, &buf, buf.count)
                return String(decoding: buf.prefix(n), as: UTF8.self)
            }
            func hostPath(_ mac: String) -> String? {
                let bytes = Array(mac.utf8)
                var out = [CChar](repeating: 0, count: 1024)
                guard fm_host_of_mac_path(bytes, bytes.count, &out, out.count) else { return nil }
                return String(cString: out)
            }
            #expect(macPath(doc.path) == "Macintosh HD:~:a:b:Doc")
            #expect(macPath(home.path) == "Macintosh HD:~")
            #expect(macPath(other.path) == "Macintosh HD:" + viaHost + ":out:Other")
            #expect(hostPath("Macintosh HD:~:a:b:Doc") == doc.path)
            #expect(hostPath("Macintosh HD:" + viaHost + ":home:a:b:Doc") == doc.path)
            #expect(hostPath("Macintosh HD:" + viaHost + ":out:Other") == other.path)

            let pb = tb_NewPtr(128, false, true), name = tb_NewPtr(256, false, true)
            func dirID(_ path: String) -> UInt32? {
                guestPString(path, at: name)
                wr32(pb + 18, name)
                wr16(pb + 22, UInt16(bitPattern: -1)); wr16(pb + 28, 0); wr32(pb + 48, 2)
                return tb_PBGetCatInfo(pb, false) == 0 ? rd32(pb + 48) : nil
            }
            // One folder, one ID, by either path.
            let b = try #require(dirID(":~:a:b"))
            #expect(dirID(":" + viaHost + ":home:a:b") == b)
            #expect(dirID(":~") == dirID(":" + viaHost + ":home"))
            #expect(dirID(":~:a:b:::") == dirID(":~") && dirID(":~:a:b::::") == 2) // up from ~ is the root

            // Up from a folder by index -1: through ~ to the root, whose
            // parent is 1.
            func walk(from start: UInt32) -> [String] {
                var names: [String] = [], id = start
                for _ in 0..<64 {
                    wr32(pb + 18, name)
                    wr16(pb + 22, UInt16(bitPattern: -1)); wr16(pb + 28, UInt16(bitPattern: -1)); wr32(pb + 48, id)
                    guard tb_PBGetCatInfo(pb, false) == 0 else { return names + ["error"] }
                    names.append(pstring(at: name))
                    if id == 2 {
                        #expect(rd32(pb + 100) == 1)
                        break
                    }
                    id = rd32(pb + 100)
                }
                return names
            }
            #expect(walk(from: b) == ["b", "a", "~", "Macintosh HD"])
            // A file outside the home folder: up through Host.
            let outID = try #require(dirID(":" + viaHost + ":out"))
            let outside = walk(from: outID)
            #expect(outside.first == "out" && outside.contains(base.lastPathComponent))
            #expect(outside.suffix(2) == ["Host", "Macintosh HD"] && !outside.contains("~"))

            // An FSSpec: the file's folder is b; ~'s is the root, by its name.
            let spec = tb_NewPtr(80, false, true)
            guestPString(":~:a:b:Doc", at: name)
            #expect(tb_FSMakeFSSpec(-1, 2, name, spec) == 0)
            #expect(rd32(spec + 2) == b && pstring(at: spec + 6) == "Doc")
            fm_spec_for_path(home.path, spec)
            #expect(rd32(spec + 2) == 2 && pstring(at: spec + 6) == "~")
            fm_spec_for_path(doc.path, spec)
            #expect(rd32(spec + 2) == b)

            // The root lists ~ and Host; Host does not list the home folder.
            func list(_ id: UInt32) -> [String] {
                var names: [String] = []
                for idx in 1...64 {
                    wr32(pb + 18, name)
                    wr16(pb + 22, UInt16(bitPattern: -1)); wr16(pb + 28, UInt16(idx)); wr32(pb + 48, id)
                    if tb_PBGetCatInfo(pb, false) != 0 { break }
                    names.append(pstring(at: name))
                    if pstring(at: name) == "~" { #expect(rd32(pb + 48) == dirID(":~")) }
                }
                return names
            }
            let root = list(2)
            #expect(root.contains("~") && root.contains("Host"))
            let baseID = try #require(dirID(":" + viaHost))
            let inBase = list(baseID)
            #expect(inBase.contains("out") && !inBase.contains("home"))
            // ~ can be neither renamed nor deleted.
            guestPString(":~", at: name)
            let newName = tb_NewPtr(32, false, true)
            guestPString("Away", at: newName)
            wr32(pb + 18, name); wr16(pb + 22, UInt16(bitPattern: -1)); wr32(pb + 28, newName); wr32(pb + 48, 2)
            #expect(tb_PBHRename(pb, false) != 0)
            wr32(pb + 18, name); wr16(pb + 22, UInt16(bitPattern: -1)); wr32(pb + 48, 2)
            #expect(tb_PBHDelete(pb, false) != 0)
            #expect(FileManager.default.fileExists(atPath: home.path))
        }

        /// The application's folder, outside ~ and the volume, is a folder
        /// at the volume's root under its own name, so its paths stay short
        /// as ~'s do: run from a deep folder (the hibernate sweep's), Alpha's
        /// path through Host passed 127 characters, and read as a signed
        /// byte its length asked TempNewHandle for a negative size.  Host
        /// does not list it, an old path through Host leads to the same
        /// IDs, and it can be neither renamed nor deleted.
        @Test func applicationFolderIsAtTheRoot() throws {
            let home = tempDir()
            defer { try? FileManager.default.removeItem(at: home) }
            machine_set_home_folder(home.path)
            defer { machine_set_home_folder(nil) }
            let dir = launchTestApp()
            defer { try? FileManager.default.removeItem(at: dir) }
            let app = realpath(dir.path, nil).map { p in defer { free(p) }; return String(cString: p) } ?? dir.path
            let sub = app + "/Sub", doc = sub + "/Doc"
            try FileManager.default.createDirectory(atPath: sub, withIntermediateDirectories: true)
            try Data("x".utf8).write(to: URL(fileURLWithPath: doc))
            func macPath(_ host: String) -> String {
                var buf = [UInt8](repeating: 0, count: 1024)
                let n = fm_mac_path_of_host(host, &buf, buf.count)
                return String(decoding: buf.prefix(n), as: UTF8.self)
            }
            // Its name: its own, made a Mac name (31 bytes at most).
            let name = String(macPath(app).dropFirst("Macintosh HD:".count))
            #expect(!name.isEmpty && !name.contains(":") && name.utf8.count <= 31)
            #expect(name.hasPrefix(String(dir.lastPathComponent.prefix(25))))
            func hostPath(_ mac: String) -> String? {
                let bytes = Array(mac.utf8)
                var out = [CChar](repeating: 0, count: 1024)
                guard fm_host_of_mac_path(bytes, bytes.count, &out, out.count) else { return nil }
                return String(cString: out)
            }
            #expect(macPath(doc) == "Macintosh HD:\(name):Sub:Doc")
            #expect(hostPath("Macintosh HD:\(name):Sub:Doc") == doc)

            let pb = tb_NewPtr(128, false, true), pname = tb_NewPtr(256, false, true)
            func dirID(_ path: String) -> UInt32? {
                guestPString(path, at: pname)
                wr32(pb + 18, pname)
                wr16(pb + 22, UInt16(bitPattern: -1)); wr16(pb + 28, 0); wr32(pb + 48, 2)
                return tb_PBGetCatInfo(pb, false) == 0 ? rd32(pb + 48) : nil
            }
            let viaHost = ":Host" + app.replacingOccurrences(of: "/", with: ":")
            let subID = try #require(dirID(":\(name):Sub"))
            #expect(dirID(viaHost + ":Sub") == subID)
            #expect(dirID(":\(name):Sub:::") == 2) // up from it is the root
            func walk(from start: UInt32) -> [String] {
                var names: [String] = [], id = start
                for _ in 0..<64 {
                    wr32(pb + 18, pname)
                    wr16(pb + 22, UInt16(bitPattern: -1)); wr16(pb + 28, UInt16(bitPattern: -1)); wr32(pb + 48, id)
                    guard tb_PBGetCatInfo(pb, false) == 0 else { return names + ["error"] }
                    names.append(pstring(at: pname))
                    if id == 2 { break }
                    id = rd32(pb + 100)
                }
                return names
            }
            #expect(walk(from: subID) == ["Sub", name, "Macintosh HD"])
            func list(_ id: UInt32) -> [String] {
                var names: [String] = []
                for idx in 1...64 {
                    wr32(pb + 18, pname)
                    wr16(pb + 22, UInt16(bitPattern: -1)); wr16(pb + 28, UInt16(idx)); wr32(pb + 48, id)
                    if tb_PBGetCatInfo(pb, false) != 0 { break }
                    names.append(pstring(at: pname))
                }
                return names
            }
            #expect(list(2).contains(name))
            let parent = (app as NSString).deletingLastPathComponent
            let parentID = try #require(dirID(":Host" + parent.replacingOccurrences(of: "/", with: ":")))
            #expect(!list(parentID).contains(name))
            // The folder can be neither renamed nor deleted.
            guestPString(":\(name)", at: pname)
            let newName = tb_NewPtr(32, false, true)
            guestPString("Away", at: newName)
            wr32(pb + 18, pname); wr16(pb + 22, UInt16(bitPattern: -1)); wr32(pb + 28, newName); wr32(pb + 48, 2)
            #expect(tb_PBHRename(pb, false) != 0)
            wr32(pb + 18, pname); wr16(pb + 22, UInt16(bitPattern: -1)); wr32(pb + 48, 2)
            #expect(tb_PBHDelete(pb, false) != 0)
            #expect(FileManager.default.fileExists(atPath: app))
        }
    }
}
}

extension BlueBox {
    /// Damaged resource forks: the parser and the Resource Manager refuse
    /// or read what they can, and never crash or read past the fork.
    @Suite struct DamagedForks {
        @Test func mutatedForksDoNotCrash() {
            bootMachine()
            let good = buildFork([
                TestResource(type: "TEST", id: 128, name: "hello", data: Array("first".utf8)),
                TestResource(type: "TEST", id: 129, attrs: 0x01, // compressed
                             data: dcmp0Resource(decompressedSize: 4, body: cat([0x02], Array("WXYZ".utf8), [0xFF]))),
                TestResource(type: "STR ", id: 1, data: cat([3], Array("abc".utf8))),
                TestResource(type: "PURG", id: 7, attrs: 0x20, data: [1, 2, 3]),
            ])
            var seed: UInt64 = 0x9E37_79B9_7F4A_7C15
            func next() -> Int {
                seed = seed &* 6364136223846793005 &+ 1442695040888963407
                return Int(truncatingIfNeeded: seed >> 33)
            }
            var opened = 0
            for round in 0..<20000 {
                var fork = good
                switch round % 4 {
                case 0: // a few bytes anywhere
                    for _ in 0..<(1 + next() % 4) { fork[next() % fork.count] = UInt8(truncatingIfNeeded: next()) }
                case 1: // the header or the map, where offsets and counts live
                    let mapAt = Int(fork[4]) << 24 | Int(fork[5]) << 16 | Int(fork[6]) << 8 | Int(fork[7])
                    for _ in 0..<(1 + next() % 3) {
                        let i = round % 8 == 1 ? next() % 16 : mapAt + next() % max(1, fork.count - mapAt)
                        if i < fork.count { fork[i] = UInt8(truncatingIfNeeded: next()) }
                    }
                case 2: // cut short
                    fork = Array(fork.prefix(next() % fork.count))
                default: // extreme values in the map's words
                    let mapAt = Int(fork[7]) | Int(fork[6]) << 8
                    let i = min(fork.count - 2, mapAt + 22 + next() % 40)
                    if i >= 0 { fork[i] = 0xFF; fork[i + 1] = 0xFF }
                }
                var idx = rsrc_index()
                var err = [CChar](repeating: 0, count: 256)
                if rsrc_parse(fork, fork.count, &idx, &err, err.count) {
                    for k in 0..<idx.count {
                        var e = idx.entries[Int(k)]
                        _ = rsrc_data(fork, &idx, &e)
                    }
                    rsrc_index_free(&idx)
                }
                let rn = rm_open_host_file(nil, &fork, UInt32(fork.count), true)
                guard rn > 0 else { continue }
                opened += 1
                tb_UseResFile(rn)
                let types = tb_Count1Types()
                for t in 0..<max(0, min(Int(types), 8)) {
                    let tp = tb_NewPtr(4, false, true)
                    tb_Get1IndType(tp, Int16(t + 1))
                    let type = Int32(bitPattern: rd32(tp))
                    tb_DisposePtr(tp)
                    for k in 0..<max(0, min(Int(tb_Count1Resources(type)), 8)) {
                        let h = tb_Get1IndResource(type, Int16(k + 1))
                        if h != 0 { _ = tb_GetHandleSize(h) }
                    }
                    _ = tb_Get1Resource(type, 128)
                }
                tb_CloseResFile(rn)
            }
            #expect(opened > 0) // some damage leaves a usable map
        }
    }
}

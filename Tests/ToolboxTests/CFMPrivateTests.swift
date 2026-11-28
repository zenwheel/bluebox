import CCore
import CPUPPC
import ForkStore
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// The Code Fragment Manager's init routines and its private calls
    /// (PrivateInterfaceLib): FragGetSectionInfo, FragGetConnectionInfo,
    /// FragGetClosureInfo and the notify routines.
    @Suite(.serialized) struct CFMPrivate {
        func be32(_ v: UInt32) -> [UInt8] { [UInt8(v >> 24), UInt8((v >> 16) & 0xFF), UInt8((v >> 8) & 0xFF), UInt8(v & 0xFF)] }
        func be16(_ v: UInt16) -> [UInt8] { [UInt8(v >> 8), UInt8(v & 0xFF)] }
        func words(_ w: [UInt32]) -> [UInt8] { w.flatMap { be32($0) } }

        /// A PEF container: a code section, a data section relocated by
        /// `relocs`, one import library (with `imports`, routines), init and
        /// main transition vectors at the data offsets given (-1: none).
        func container(code: [UInt32], data: [UInt8], relocs: [UInt16], library: String,
                       imports: [String], main: Int32, initAt: Int32) -> [UInt8] {
            var strings = Array(library.utf8) + [0]
            var importWords: [UInt8] = []
            for name in imports {
                importWords += be32(2 << 24 | UInt32(strings.count))
                strings += Array(name.utf8) + [0]
            }
            let libsOff: UInt32 = 56, importsOff = libsOff + 24
            let relocHeadOff = importsOff + UInt32(4 * imports.count)
            let relocInstrOff = relocHeadOff + 12
            let stringsOff = relocInstrOff + UInt32(2 * relocs.count)
            let hashOff = (stringsOff + UInt32(strings.count) + 3) & ~3
            var loader = be32(main < 0 ? UInt32(bitPattern: -1) : 1) + be32(main < 0 ? 0 : UInt32(main))
            loader += be32(initAt < 0 ? UInt32(bitPattern: -1) : 1) + be32(initAt < 0 ? 0 : UInt32(initAt))
            loader += be32(UInt32(bitPattern: -1)) + be32(0)
            loader += be32(1) + be32(UInt32(imports.count)) + be32(1) + be32(relocInstrOff) + be32(stringsOff)
            loader += be32(hashOff) + be32(0) + be32(0)
            loader += be32(0) + be32(0) + be32(0) + be32(UInt32(imports.count)) + be32(0) + [0, 0] + be16(0)
            loader += importWords
            loader += be16(1) + be16(0) + be32(UInt32(relocs.count)) + be32(0) // relocations for the data
            loader += relocs.flatMap { be16($0) }
            loader += strings
            while loader.count < Int(hashOff) { loader.append(0) }
            loader += be32(0)                                                     // one empty hash slot
            let codeBytes = words(code)
            let codeOff = UInt32(40 + 3 * 28), dataOff = codeOff + UInt32(codeBytes.count)
            let loaderOff = dataOff + UInt32(data.count)
            var pef = Array("Joy!peffpwpc".utf8) + be32(1) + be32(0) + be32(0) + be32(0) + be32(0) + be16(3) + be16(2) + be32(0)
            let cn = UInt32(codeBytes.count), dn = UInt32(data.count)
            pef += be32(UInt32(bitPattern: -1)) + be32(0) + be32(cn) + be32(cn) + be32(cn) + be32(codeOff) + [0, 1, 4, 0]
            pef += be32(UInt32(bitPattern: -1)) + be32(0) + be32(dn) + be32(dn) + be32(dn) + be32(dataOff) + [1, 1, 4, 0]
            pef += be32(UInt32(bitPattern: -1)) + be32(0) + be32(0) + be32(0) + be32(UInt32(loader.count))
            pef += be32(loaderOff) + [4, 1, 0, 0]
            return pef + codeBytes + data + loader
        }

        /// A file holding one fragment (a 'cfrg' 0 naming it, the whole
        /// data fork): usage 1 an application's, 0 a library's.
        func writeFragment(_ path: String, type: String, usage: UInt8, name: String, pef: [UInt8]) {
            var member = Array("pwpc".utf8) + [0, 0, 0, 0] + be32(0) + be32(0) + be32(0) + be16(0) + [usage, 1]
            member += be32(0) + be32(0) + be32(0) + be32(0)
            let size = (member.count + 2 + 1 + name.utf8.count + 3) & ~3
            member += be16(UInt16(size)) + [UInt8(name.utf8.count)] + Array(name.utf8)
            while member.count < size { member.append(0) }
            let cfrg = be32(0) + be32(0) + be32(1) + be32(0) + be32(0) + be32(0) + be32(0) + be32(1) + member
            var fork = buildFork([TestResource(type: "cfrg", id: 0, data: cfrg)])
            var data = pef
            var f = mac_file()
            var err = [CChar](repeating: 0, count: 256)
            data.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = $0.count }
            fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
            withUnsafeMutableBytes(of: &f.finder_info) { $0.copyBytes(from: Array((type + "test").utf8)) }
            f.has_finder_info = true
            #expect(appledouble_write(path, &f, &err, err.count))
        }

        /// An application importing from "Init Lib", whose init routine
        /// calls GetSharedLibrary as it runs; the application's own init
        /// routine keeps its CFragInitBlock's address at `mark`.
        func launch(mark: UInt32, package: Bool = false) -> Bool {
            let top = tempDir()
            // In a package: the library in Contents/Libraries, the
            // application in Contents/MacOS.
            let dir = package ? top.appendingPathComponent("Pkg/Contents/MacOS") : top
            let libDir = package ? top.appendingPathComponent("Pkg/Contents/Libraries") : top
            try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
            try? FileManager.default.createDirectory(at: libDir, withIntermediateDirectories: true)
            // The library: data [0] GetSharedLibrary's vector, [4] the init
            // routine's (code, TOC), [16] "\pInterfaceLib", [32] its connection.
            let libCode: [UInt32] = [
                0x7C08_02A6, 0x9001_0008, 0x9421_FFC0,  // mflr r0; stw r0,8(r1); stwu r1,-64(r1)
                0x3862_0010,                            // addi r3,r2,16: the name
                0x3C80_7077, 0x6084_7063,               // lis r4,'pw'; ori r4,r4,'pc'
                0x38A0_0002,                            // li r5,2 (kFindCFrag)
                0x38C2_0020, 0x38E0_0000, 0x3900_0000,  // addi r6,r2,32; li r7,0; li r8,0
                0x8182_0000, 0x800C_0000, 0x9041_0014,  // lwz r12,0(r2); lwz r0,0(r12); stw r2,20(r1)
                0x7C09_03A6, 0x804C_0004, 0x4E80_0421,  // mtctr r0; lwz r2,4(r12); bctrl
                0x8041_0014, 0x3821_0040, 0x8001_0008,  // lwz r2,20(r1); addi r1,r1,64; lwz r0,8(r1)
                0x7C08_03A6, 0x3860_0000, 0x4E80_0020,  // mtlr r0; li r3,0; blr
            ]
            var libData = be32(0) + be32(0) + be32(0) + be32(0)
            libData += [12] + Array("InterfaceLib".utf8) + [0, 0, 0]
            libData += be32(0) + be32(0)
            // RelocSmByImport 0; RelocBySectC 1; RelocBySectD 1.
            let lib = container(code: libCode, data: libData, relocs: [0x6000, 0x4000, 0x4200],
                                library: "InterfaceLib", imports: ["GetSharedLibrary"], main: -1, initAt: 4)
            writeFragment(libDir.appendingPathComponent("Init Lib").path, type: "shlb", usage: 0, name: "Init Lib", pef: lib)
            // The application: main (li r3,0; blr) at code 0, its init at
            // code 8 storing r3 at mark; data [0] main's vector, [8] init's.
            let appCode: [UInt32] = [
                0x3860_0000, 0x4E80_0020,
                0x3CA0_0000 | (mark >> 16), 0x60A5_0000 | (mark & 0xFFFF), 0x9065_0000, // lis r5; ori r5; stw r3,0(r5)
                0x3860_0000, 0x4E80_0020,
            ]
            let appData = be32(0) + be32(0) + be32(8) + be32(0)
            let app = container(code: appCode, data: appData, relocs: [0x4000, 0x4200, 0x4000, 0x4200],
                                library: "Init Lib", imports: [], main: 0, initAt: 8)
            let tool = dir.appendingPathComponent("Tool").path
            writeFragment(tool, type: "APPL", usage: 1, name: "Tool", pef: app)
            var err = [CChar](repeating: 0, count: 256)
            guard cfm_launch(tool, &err, err.count) else {
                Issue.record("launch: \(String(cString: err))")
                return false
            }
            g_ppc.halted = false
            _ = ppc_run(&g_ppc, 2000)
            return true
        }

        /// A library whose init routine loads another (GetSharedLibrary)
        /// as the application starts leaves the application's own init
        /// routine still to run: Macintosh Common Lisp's kernel loads
        /// DriverServicesLib, and Igor Engraver started at main with its
        /// Lisp world never set up.  The init block names the context and
        /// the application's connection.
        @Test func initRoutineAfterALibraryLoadsAnother() {
            bootMachine()
            let mark = tb_NewPtr(4, false, true)
            guard launch(mark: mark) else { return }
            let block = rd32(mark)
            #expect(block != 0, "the application's init routine ran")
            if block != 0 {
                #expect(rd32(block) != 0)          // the context
                #expect(rd32(block + 8) == 1)      // the application's connection
                #expect(rd32(block + 12) == 1)     // kDataForkCFragLocator
            }
        }

        /// GetDiskFragment of a fragment prepared already (the application's own, which
        /// RealPlayer G2's libraries ask for from its file to call back into it) gives
        /// that one, its globals the application's; kPrivateCFragCopy a new copy.
        @Test func diskFragmentPreparedAlreadyIsTheSame() {
            bootMachine()
            let mark = tb_NewPtr(4, false, true)
            guard launch(mark: mark) else { return }
            let block = rd32(mark)
            guard block != 0 else { Issue.record("no init block"); return }
            let spec = rd32(block + 16) // the application's file, as its init block names it
            let conn = tb_NewPtr(4, false, true), main = tb_NewPtr(4, false, true), err = tb_NewPtr(256, false, true)
            #expect(ppcErr("GetDiskFragment", [spec, 0, 0, 0, 1, conn, main, err]) == 0) // kReferenceCFrag
            #expect(rd32(conn) == rd32(block + 8)) // the application's connection
            #expect(ppcErr("GetDiskFragment", [spec, 0, 0, 0, 5, conn, main, err]) == 0) // kPrivateCFragCopy
            #expect(rd32(conn) != rd32(block + 8))
        }

        /// An application package's libraries, in the folders beside its
        /// Contents/MacOS (MacInstall Editor's MoreFilesLib, in Libraries;
        /// Tape's MoreFilesCarbonLib, in Frameworks).
        @Test func libraryInTheApplicationPackage() {
            bootMachine()
            let mark = tb_NewPtr(4, false, true)
            guard launch(mark: mark, package: true) else { return }
            let block = rd32(mark)
            guard block != 0 else { Issue.record("no init block"); return }
            let context = rd32(block), info = tb_NewPtr(256, false, true)
            var at = rd32(block + 8), names: [String] = []
            while ppcErr("FragGetConnectionInfo", [context, at, 1, info]) == 0 {
                at = rd32(info)
                names.append(pstring(at: info + 76))
            }
            #expect(names.contains("Init Lib"))
        }

        /// FragGetSectionInfo gives a section's address and size;
        /// FragGetConnectionInfo walks the connections and says where each
        /// came from and where its data is; FragGetClosureInfo counts and
        /// lists a closure's connections.
        @Test func sectionConnectionAndClosureInfo() {
            bootMachine()
            let mark = tb_NewPtr(4, false, true)
            guard launch(mark: mark) else { return }
            let block = rd32(mark)
            guard block != 0 else { Issue.record("no init block"); return }
            let context = rd32(block), app = rd32(block + 8)
            let info = tb_NewPtr(256, false, true)
            // Section 0, the code (28 bytes), its flag set; section 1 the
            // data (16 bytes); none after.
            #expect(ppcErr("FragGetSectionInfo", [context, app, 0, 1, info]) == 0)
            #expect(rd32(info) != 0 && rd32(info + 4) == 28 && rd8(info + 8) != 0)
            #expect(ppcErr("FragGetSectionInfo", [context, app, 1, 1, info]) == 0)
            let data = rd32(info)
            #expect(data != 0 && rd32(info + 4) == 16)
            #expect(ppcErr("FragGetSectionInfo", [context, app, 2, 1, info]) == -2803) // cfragNoSectionErr
            #expect(ppcErr("FragGetSectionInfo", [context, 99, 0, 1, info]) == -2801)  // cfragConnectionIDErr
            // The connections from the first: the application, its data
            // section, its file in the FSSpec given.
            let spec = tb_NewPtr(80, false, true)
            wr32(info + 24, spec)
            #expect(ppcErr("FragGetConnectionInfo", [context, 0, 1, info]) == 0)
            #expect(rd32(info) == app && rd32(info + 20) == 1 && rd32(info + 36) == data && rd32(info + 40) == 16)
            #expect(rd32(info + 52) == 2)                     // its sections
            #expect(pstring(at: spec + 6) == "Tool")
            var seen: [UInt32] = [app]
            var names: [String] = []
            while ppcErr("FragGetConnectionInfo", [context, seen.last!, 1, info]) == 0 {
                seen.append(rd32(info))
                names.append(pstring(at: info + 76))
            }
            #expect(names.contains("Init Lib") && names.contains("InterfaceLib"))
            // The application's closure: it, Init Lib and InterfaceLib.
            let ids = tb_NewPtr(64, false, true)
            #expect(ppcErr("FragGetClosureInfo", [context, app, 0, info, 0, 0, 0]) == 0)
            #expect(rd32(info + 8) == 3)
            #expect(ppcErr("FragGetClosureInfo", [context, app, 0, info, 1, 2, ids]) == 0)
            #expect(rd32(ids) != app && rd32(ids + 4) != app && rd32(ids) != rd32(ids + 4))
            #expect(ppcErr("FragGetClosureInfo", [context, 0, 0, info, 0, 0, 0]) == -2829) // cfragClosureIDErr
        }

        /// 68k code loading a fragment with an init routine through the
        /// Code Fragment Manager's trap ($AA5A) before any PowerPC code has
        /// run: the processor is set up for the init routine (the StuffIt
        /// InstallerMaker installers' PowerPC code ran with no stack and
        /// no natives, and stopped at its first call).
        @Test func initRoutineFrom68kLoadRuns() {
            bootMachine()
            gestalt_powerpc()
            cfm_reset()
            g_ppc = ppc_cpu()                      // a fresh process's: never set up
            let mark = tb_NewPtr(4, false, true)
            let code: [UInt32] = [
                0x3CA0_0000 | (mark >> 16), 0x60A5_0000 | (mark & 0xFFFF), 0x9065_0000, // lis r5; ori r5; stw r3,0(r5)
                0x3860_0000, 0x4E80_0020,
            ]
            let pef = container(code: code, data: be32(0) + be32(0), relocs: [0x4000, 0x4200],
                                library: "InterfaceLib", imports: [], main: -1, initAt: 0)
            let mem = tb_NewPtr(Int32(pef.count), false, false)
            for (i, b) in pef.enumerated() { wr8(mem + UInt32(i), b) }
            let out = tb_NewPtr(300, false, true)
            func hi(_ a: UInt32) -> UInt16 { UInt16(a >> 16) }
            func lo(_ a: UInt32) -> UInt16 { UInt16(a & 0xFFFF) }
            let reason = run68k([
                0x4267,                                                 // CLR.W -(SP)
                0x2F3C, hi(mem), lo(mem),
                0x2F3C, hi(UInt32(pef.count)), lo(UInt32(pef.count)),
                0x42A7,                                                 // fragName nil
                0x2F3C, 0x0000, 0x0001,                                 // kReferenceCFrag
                0x2F3C, hi(out), lo(out),                               // *connID
                0x2F3C, hi(out + 4), lo(out + 4),                       // *mainAddr
                0x2F3C, hi(out + 8), lo(out + 8),                       // errMessage
                0x3F3C, 0x0003, 0xAA5A,                                 // GetMemFragment
                0x33DF, hi(out + 280), lo(out + 280),                   // MOVE.W (SP)+,out+280
                0xA9F4,
            ])
            #expect(reason.hasPrefix("ExitToShell"))
            #expect(rd16(out + 280) == 0)
            #expect(rd32(mark) != 0, "the init routine ran")
        }

        /// Notify routines are kept until removed (SOMobjects installs one
        /// as it starts: CMTools Installer & Helper).
        @Test func notifyProcsAddAndRemove() {
            bootMachine()
            cfm_reset()
            let proc = tb_NewPtr(8, false, true)
            #expect(ppcErr("FragAddNotifyProc", [proc]) == 0)
            #expect(ppcErr("FragRemoveNotifyProc", [proc]) == 0)
            #expect(ppcErr("FragRemoveNotifyProc", [proc]) == -50)
            #expect(ppcErr("FragAddNotifyProc", [0]) == -50)
        }

        /// IUMagWString orders texts by their letters alone, case and
        /// diacritical marks ignored: Office 98's lstrcmpi (MS Organization
        /// Chart and Clip Gallery comparing font names).
        @Test func weakOrderingIgnoresCaseAndMarks() {
            bootMachine()
            func text(_ b: [UInt8]) -> UInt32 {
                let p = tb_NewPtr(Int32(max(b.count, 1)), false, true)
                for (i, x) in b.enumerated() { wr8(p + UInt32(i), x) }
                return p
            }
            func order(_ a: [UInt8], _ b: [UInt8]) -> Int16 {
                ppcErr("IUMagWString", [text(a), text(b), UInt32(a.count), UInt32(b.count)])
            }
            #expect(order(Array("Helv".utf8), Array("MS Sans Serif".utf8)) == -1)
            #expect(order(Array("helvetica".utf8), Array("HELVETICA".utf8)) == 0)
            #expect(order([0x8E], Array("e".utf8)) == 0)  // é (MacRoman) and e
            #expect(order(Array("abc".utf8), Array("ab".utf8)) == 1)
            #expect(order(Array("Zed".utf8), Array("apple".utf8)) == 1)
        }
    }
}

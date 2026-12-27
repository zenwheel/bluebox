import CCore
import CPUPPC
import ForkStore
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// CFM-68K: 68k code in PEF containers, loaded by the Code Fragment
    /// Manager, its imports from InterfaceLib handed to the PowerPC exports,
    /// its routines called through transition vectors (code, A5) by 68k
    /// code, by native code and through Mixed Mode's routine descriptors.
    @Suite(.serialized) struct CFM68K {
        func bytes(_ b: [UInt8]) -> UInt32 {
            let p = tb_NewPtr(Int32(max(b.count, 1)), false, true)
            for (i, x) in b.enumerated() { wr8(p + UInt32(i), x) }
            return p
        }

        func be32(_ v: UInt32) -> [UInt8] { [UInt8(v >> 24), UInt8((v >> 16) & 0xFF), UInt8((v >> 8) & 0xFF), UInt8(v & 0xFF)] }
        func be16(_ v: UInt16) -> [UInt8] { [UInt8(v >> 8), UInt8(v & 0xFF)] }
        func words(_ w: [UInt16]) -> [UInt8] { w.flatMap { be16($0) } }

        func pstr(_ s: String) -> UInt32 {
            let p = tb_NewPtr(256, false, true)
            guestPString(s, at: p)
            return p
        }

        /// A 68k PEF container: a code section, an unpacked data section
        /// (relocated by `relocs`), and a loader section with the imports
        /// (library, [(symbol, class)]), the exports (name, class, offset in
        /// the data section), main and the init routine (data offsets of
        /// their transition vectors).
        func pef68(code: [UInt8], data: [UInt8], imports: [(String, [(String, UInt8)])], relocs: [UInt16],
                   exports: [(String, UInt8, UInt32)], main: UInt32?, initRoutine: UInt32?,
                   term: UInt32? = nil) -> [UInt8] {
            var strings = [UInt8]()
            func str(_ s: String) -> UInt32 {
                let off = UInt32(strings.count)
                strings += Array(s.utf8) + [0]
                return off
            }
            let nsyms = imports.reduce(0) { $0 + $1.1.count }
            var libs = [UInt8](), syms = [UInt8]()
            var first: UInt32 = 0
            for (lib, symbols) in imports {
                libs += be32(str(lib)) + be32(0) + be32(0) + be32(UInt32(symbols.count)) + be32(first) + [0, 0] + be16(0)
                for (s, cls) in symbols { syms += be32(UInt32(cls) << 24 | str(s)) }
                first += UInt32(symbols.count)
            }
            var expNames = [UInt32]()
            for e in exports { expNames.append(str(e.0)) }
            let relocHeadersOff = UInt32(56 + libs.count + syms.count)
            let relocInstrOff = relocHeadersOff + 12
            let stringsOff = relocInstrOff + UInt32(relocs.count * 2)
            let hashOff = (stringsOff + UInt32(strings.count) + 3) & ~3
            var loader = be32(main != nil ? 1 : UInt32(bitPattern: -1)) + be32(main ?? 0)
            loader += be32(initRoutine != nil ? 1 : UInt32(bitPattern: -1)) + be32(initRoutine ?? 0)
            loader += be32(term != nil ? 1 : UInt32(bitPattern: -1)) + be32(term ?? 0)
            loader += be32(UInt32(imports.count)) + be32(UInt32(nsyms)) + be32(1) + be32(relocInstrOff) + be32(stringsOff)
            loader += be32(hashOff) + be32(0) + be32(UInt32(exports.count))
            loader += libs + syms
            loader += be16(1) + be16(0) + be32(UInt32(relocs.count)) + be32(0)              // the data section's
            loader += relocs.flatMap { be16($0) }
            loader += strings
            while loader.count < Int(hashOff) { loader.append(0) }
            loader += be32(0)                                                               // one hash slot
            for (i, e) in exports.enumerated() { loader += be32(UInt32(e.0.utf8.count) << 16) ; _ = i }
            for (i, e) in exports.enumerated() { loader += be32(UInt32(e.1) << 24 | expNames[i]) + be32(e.2) + be16(1) }
            let codeOff = UInt32(40 + 3 * 28), dataOff = codeOff + UInt32(code.count)
            let loaderOff = dataOff + UInt32(data.count)
            var pef = Array("Joy!peffm68k".utf8) + be32(1) + be32(0) + be32(0) + be32(0) + be32(0) + be16(3) + be16(2) + be32(0)
            let c = UInt32(code.count), d = UInt32(data.count)
            pef += be32(UInt32(bitPattern: -1)) + be32(0) + be32(c) + be32(c) + be32(c) + be32(codeOff) + [0, 1, 2, 0]
            pef += be32(UInt32(bitPattern: -1)) + be32(0) + be32(d) + be32(d) + be32(d) + be32(dataOff) + [1, 1, 2, 0]
            pef += be32(UInt32(bitPattern: -1)) + be32(0) + be32(0) + be32(0) + be32(UInt32(loader.count)) + be32(loaderOff) + [4, 1, 0, 0]
            return pef + code + data + loader
        }

        /// "Lib68": an init routine that sets its global to 42, and AddTen
        /// (exported), which adds the global (through a pointer the loader
        /// relocates) to its argument and calls InterfaceLib's BitAnd with
        /// $FF.  Its A5 is its data + $20: the global at -$20(A5), BitAnd's
        /// import at -$1C, AddTen's and the init routine's vectors at -$18
        /// and -$10, the pointer to the global at -8.
        func libraryPEF(term: Bool = false) -> [UInt8] {
            let initCode = words([0x2A51,                                 // MOVEA.L (A1),A5
                                  0x2B7C, 0x0000, 0x002A, 0xFFE0,         // MOVE.L #42,-$20(A5)
                                  0x7000,                                 // MOVEQ #0,D0
                                  0x4E74, 0x0004])                        // RTD #4
            let addTen = words([0x2A51,                                   // MOVEA.L (A1),A5
                                0x202F, 0x0004,                           // MOVE.L 4(A7),D0
                                0x206D, 0xFFF8,                           // MOVEA.L -8(A5),A0
                                0xD090,                                   // ADD.L (A0),D0
                                0x2F0D,                                   // MOVE.L A5,-(A7)
                                0x2F3C, 0x0000, 0x00FF,                   // MOVE.L #$FF,-(A7)
                                0x2F00,                                   // MOVE.L D0,-(A7)
                                0x226D, 0xFFE4,                           // MOVEA.L -$1C(A5),A1
                                0x2059,                                   // MOVEA.L (A1)+,A0
                                0x4E90,                                   // JSR (A0): BitAnd pops its two
                                0x2A5F,                                   // MOVEA.L (A7)+,A5
                                0x4E74, 0x0004])                          // RTD #4
            // The term routine: MOVEA.L (A1),A5; MOVE.W #$7E7E,$0A7C.W; RTS
            let termCode = words([0x2A51, 0x31FC, 0x7E7E, 0x0A7C, 0x4E75])
            var code = initCode + [UInt8](repeating: 0x4E, count: 0x10 - initCode.count) + addTen
            code += [UInt8](repeating: 0x4E, count: 0x40 - code.count) + termCode
            var data = [UInt8](repeating: 0, count: 0x40)
            func put(_ off: Int, _ v: UInt32) { data.replaceSubrange(off..<off + 4, with: be32(v)) }
            put(0x08, 0x10); put(0x0C, 0x20)                              // AddTen's vector (code, A5)
            put(0x10, 0x00); put(0x14, 0x20)                              // the init routine's
            put(0x18, 0x00)                                               // the global's address
            put(0x28, 0x40); put(0x2C, 0x20)                              // the term routine's vector
            return pef68(code: code, data: data, imports: [("InterfaceLib", [("BitAnd", 2)])],
                         relocs: [0x8003,                                 // RelocIncrPosition 4
                                  0x6000,                                 // RelocSmByImport 0
                                  0x4601,                                 // RelocTVector8 x2
                                  0x4200,                                 // RelocBySectD
                                  0x800B,                                 // RelocIncrPosition 12
                                  0x4600],                                // RelocTVector8
                         exports: [("AddTen", 2, 0x08)], main: nil, initRoutine: 0x10, term: term ? 0x28 : nil)
        }

        /// "App68": main calls Lib68's AddTen(5) and keeps the result in its
        /// global (data + $0C), and for a launch in ApplScratch with its A5.
        /// Its A5 is its data + $10.
        func applicationPEF(launched: Bool = false) -> [UInt8] {
            var main = words([0x2A51,                                     // MOVEA.L (A1),A5
                              0x2F0D,                                     // MOVE.L A5,-(A7)
                              0x4878, 0x0005,                             // PEA 5.W
                              0x226D, 0xFFF0,                             // MOVEA.L -$10(A5),A1
                              0x2059,                                     // MOVEA.L (A1)+,A0
                              0x4E90,                                     // JSR (A0)
                              0x2A5F,                                     // MOVEA.L (A7)+,A5
                              0x2B40, 0xFFFC])                            // MOVE.L D0,-4(A5)
            if launched {
                main += words([0x21C0, 0x0A78,                            // MOVE.L D0,$0A78.W
                               0x21CD, 0x0A80])                           // MOVE.L A5,$0A80.W
            }
            main += words([0x4E75])                                       // RTS
            var data = [UInt8](repeating: 0, count: 0x20)
            data.replaceSubrange(0x08..<0x0C, with: be32(0x10))           // main's vector's A5
            return pef68(code: main, data: data, imports: [("Lib68", [("AddTen", 2)])],
                         relocs: [0x6000,                                 // RelocSmByImport 0
                                  0x4600],                                // RelocTVector8
                         exports: [], main: 0x04, initRoutine: nil)
        }

        func setUp() {
            launchTestApp()
            g_cpu!.pointee.halted = false
            let stack = tb_NewPtr(65536, false, true)
            g_cpu!.pointee.a.7 = stack + 65536 - 64
        }

        /// A _CodeFragmentDispatch call as 68k code makes it, its arguments
        /// given as a PowerPC caller's; the OSErr.
        func dispatch(_ sel: UInt16, _ args: [UInt32]) -> Int16 {
            withUnsafeMutableBytes(of: &g_ppc.gpr) { gpr in
                for i in 0..<8 { gpr.storeBytes(of: i < args.count ? args[i] : 0, toByteOffset: (3 + i) * 4, as: UInt32.self) }
            }
            #expect(cfm68k_dispatch(sel, &g_ppc))
            return Int16(truncatingIfNeeded: withUnsafeBytes(of: g_ppc.gpr) { $0.load(fromByteOffset: 12, as: UInt32.self) })
        }

        /// GetMemFragment: the connection and main.
        func load(_ pef: [UInt8], _ name: String) -> (conn: UInt32, main: UInt32) {
            let mem = bytes(pef)
            let out = tb_NewPtr(8, false, true), err = tb_NewPtr(256, false, true)
            #expect(dispatch(3, [mem, UInt32(pef.count), pstr(name), 1, out, out + 4, err]) == 0)
            return (rd32(out), rd32(out + 4))
        }

        func findSymbol(_ conn: UInt32, _ name: String) -> (UInt32, UInt8)? {
            let out = tb_NewPtr(8, false, true)
            guard dispatch(5, [conn, pstr(name), out, out + 4]) == 0 else { return nil }
            return (rd32(out), rd8(out + 4))
        }

        /// A library's init routine runs as it loads, its global set; its
        /// export is found by name and by index; an application importing it
        /// calls it across fragments (A5 switched by the vector), and it
        /// calls InterfaceLib's BitAnd, which pops its arguments.
        @Test func loadsAndCallsAcrossFragments() {
            setUp()
            let lib = load(libraryPEF(), "Lib68")
            #expect(lib.conn != 0 && lib.main == 0)
            guard let (addTen, cls) = findSymbol(lib.conn, "AddTen") else {
                Issue.record("no AddTen")
                return
            }
            #expect(cls == 2)
            let libData = addTen - 8
            #expect(rd32(libData) == 42)                                  // the init routine ran
            #expect(rd32(addTen + 4) == libData + 0x20)                   // the vector's A5, relocated
            #expect(rd32(libData + 0x18) == libData)                      // the data pointer, relocated
            #expect(rd32(rd32(libData + 4)) != 0)                         // BitAnd's vector
            let count = tb_NewPtr(4, false, true)
            #expect(dispatch(6, [lib.conn, count]) == 0 && rd32(count) == 1)
            let name = tb_NewPtr(256, false, true), out = tb_NewPtr(8, false, true)
            #expect(dispatch(7, [lib.conn, 0, name, out, out + 4]) == 0)
            #expect(rd8(name) == 6 && rd32(out) == addTen && rd8(out + 4) == 2)
            #expect(findSymbol(lib.conn, "Nothing") == nil)

            let app = load(applicationPEF(), "App68")
            #expect(app.main != 0)
            let appData = app.main - 4
            #expect(rd32(appData) == addTen)                              // the import, bound to the export
            let a5 = g_cpu!.pointee.a.5, sp = g_cpu!.pointee.a.7
            _ = cfm68k_call(app.main, 0, nil, 0)
            #expect(!g_cpu!.pointee.halted)
            #expect(rd32(appData + 0x0C) == 47)                           // (5 + 42) & $FF
            #expect(g_cpu!.pointee.a.5 == a5 && g_cpu!.pointee.a.7 == sp)
        }

        /// A CFM-68K routine in a routine descriptor (kM68kISA | kCFM68kRTA):
        /// called by 68k code with Pascal's convention (the result's room,
        /// then the argument, the caller's A5 kept), and from native code.
        @Test func routineDescriptorsCallCFM68KRoutines() {
            setUp()
            let lib = load(libraryPEF(), "Lib68")
            guard let (addTen, _) = findSymbol(lib.conn, "AddTen") else {
                Issue.record("no AddTen")
                return
            }
            // kPascalStackBased, a long result, one long argument.
            let procInfo: UInt32 = 0x00F0
            let rd = tb_NewRoutineDescriptor(addTen, procInfo, 0x10)
            #expect(rd8(rd + 12 + 5) == 0x10)                             // the runtime kept with the ISA
            var arg: UInt32 = 7
            #expect(mm_call(rd, procInfo, &arg, 1) == 49)
            // MOVEA.L #$12345678,A5; CLR.L -(A7); PEA 9.W; JSR rd; MOVE.L (A7)+,D0;
            // MOVE.L A5,D1; RTS
            let out = tb_NewPtr(8, false, true)
            let code = bytes(words([0x2A7C, 0x1234, 0x5678, 0x42A7, 0x4878, 0x0009,
                                    0x4EB9, UInt16(rd >> 16), UInt16(rd & 0xFFFF), 0x201F,
                                    0x23C0, UInt16(out >> 16), UInt16(out & 0xFFFF),
                                    0x23CD, UInt16((out + 4) >> 16), UInt16((out + 4) & 0xFFFF), 0x4E75]))
            let sp = g_cpu!.pointee.a.7
            guest_call_regs(code)
            #expect(!g_cpu!.pointee.halted)
            #expect(rd32(out) == 51)                                      // (9 + 42) & $FF
            #expect(rd32(out + 4) == 0x1234_5678)                         // the caller's A5 put back
            #expect(g_cpu!.pointee.a.7 == sp)
        }

        /// The argument counts InterfaceLib's glue pops come from the
        /// interface definitions: a routine's longs, a PB call's Sync form
        /// without the async flag, a low-memory accessor's.
        @Test func argumentCountsFromTheDefinitions() {
            func longs(_ name: String) -> Int { Int(cfm68k_arg_longs(name)) }
            #expect(longs("WaitNextEvent") == 4)
            #expect(longs("GetResource") == 2)
            #expect(longs("PBGetCatInfoSync") == 1 && longs("PBGetCatInfo") == 2)
            #expect(longs("NewPtrClear") == 1)
            #expect(longs("LMGetTicks") == 0 && longs("LMSetTicks") == 1)
            #expect(longs("NAPlayNote") == 4)
            #expect(longs("p2cstr") == 1 && longs("NoSuchRoutine") == -1)
        }

        /// A CFM-68K application launched: its file has the classic CODE 0
        /// and a 'cfrg' naming its fragment and a library's, both in its
        /// data fork.  The library's init routine runs first, then main,
        /// whose A5 is CurrentA5; main calls the library and returns, and
        /// the library's term routine runs before ExitToShell.
        @Test func launchesAnApplication() {
            bootMachine()
            let app = applicationPEF(launched: true), lib = libraryPEF(term: true)
            let libOff = (app.count + 15) & ~15
            func member(_ usage: UInt8, _ off: Int, _ len: Int, _ name: String) -> [UInt8] {
                var m = Array("m68k".utf8) + [0, 0, 0, 0] + be32(0) + be32(0) + be32(0) + be16(0) + [usage, 1]
                m += be32(UInt32(off)) + be32(UInt32(len)) + be32(0) + be32(0)
                let size = (m.count + 2 + 1 + name.utf8.count + 3) & ~3
                m += be16(UInt16(size)) + [UInt8(name.utf8.count)] + Array(name.utf8)
                while m.count < size { m.append(0) }
                return m
            }
            let cfrg = be32(0) + be32(0) + be32(1) + be32(0) + be32(0) + be32(0) + be32(0) + be32(2)
                + member(1, 0, app.count, "App68") + member(0, libOff, lib.count, "Lib68")
            // CODE 0 as CFM-68K's linker wrote it: its jump table's one entry
            // the launcher (CODE 1, which asks the runtime to prepare the
            // fragment; never run here).
            let code0 = be32(0x28) + be32(0) + be32(8) + be32(0x20) + be16(0) + be16(0x3F3C) + be16(1) + be16(0xA9F0)
            let code1 = be16(0) + be16(1) + be16(0xA9F4)
            var fork = buildFork([TestResource(type: "CODE", id: 0, data: code0),
                                  TestResource(type: "CODE", id: 1, data: code1),
                                  TestResource(type: "cfrg", id: 0, data: cfrg)])
            var data = app + [UInt8](repeating: 0, count: libOff - app.count) + lib
            let path = tempDir().appendingPathComponent("App68").path
            var f = mac_file()
            var err = [CChar](repeating: 0, count: 256)
            data.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = $0.count }
            fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
            withUnsafeMutableBytes(of: &f.finder_info) { $0.copyBytes(from: Array("APPLtest".utf8)) }
            f.has_finder_info = true
            #expect(appledouble_write(path, &f, &err, err.count))
            wr32(0xA78, 0); wr32(0xA7C, 0); wr32(0xA80, 0)
            guard machine_launch(path, &err, err.count) else {
                Issue.record("launch: \(String(cString: err))")
                return
            }
            _ = machine_run(5_000_000)
            #expect(rd32(0xA78) == 47)                                    // (5 + 42) & $FF: the init ran first
            #expect(rd32(0xA80) != 0 && rd32(0xA80) == rd32(UInt32(LM_CurrentA5)))
            #expect(rd16(0xA7C) == 0x7E7E)                                // the term routine
            #expect(g_cpu!.pointee.halted)
            let reason = withUnsafeBytes(of: g_cpu!.pointee.halt_reason) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
            #expect(reason.hasPrefix("ExitToShell"))
            #expect(gestalt_value(0x6366_7267, 0) & 1 == 1)               // 'cfrg': the Code Fragment Manager
        }

        /// A library of ours calling a CFM-68K program's routine pointer
        /// (its transition vector, as a PowerPC program's would be): the
        /// 68k routine runs (Open Transport's notifiers, NetSprocket's
        /// handlers, a thread's entry).
        @Test func routinePointersRunAs68kCode() {
            setUp()
            let lib = load(libraryPEF(), "Lib68")
            guard let (addTen, _) = findSymbol(lib.conn, "AddTen") else {
                Issue.record("no AddTen")
                return
            }
            #expect(cfm68k_is_tvector(addTen))
            #expect(!cfm68k_is_tvector(addTen + 2) && !cfm68k_is_tvector(0x1000))
            var arg: UInt32 = 1
            #expect(ppc_call(addTen, &arg, 1) == 43)
            #expect(mm_call(addTen, 0x00F1, &arg, 1) == 43)
        }

        /// An init routine that fails stops the load: GetMemFragment
        /// answers cfragInitFunctionErr.
        @Test func failingInitRoutine() {
            setUp()
            var pef = libraryPEF()
            // MOVEQ #-1,D0 in place of MOVEQ #0,D0.
            if let i = (0..<(pef.count - 1)).first(where: { pef[$0] == 0x70 && pef[$0 + 1] == 0x00 && $0 >= 124 }) { pef[i + 1] = 0xFF }
            let mem = bytes(pef)
            let out = tb_NewPtr(8, false, true), err = tb_NewPtr(256, false, true)
            #expect(dispatch(3, [mem, UInt32(pef.count), pstr("Bad68"), 1, out, out + 4, err]) == -2833)
        }
    }
}

extension BlueBox.CFM68K {
    /// A CFM-68K program's NewPtrSys and NewHandleSys (InterfaceLib's, as
    /// it imports them) come from the shared system heap in a run sharing
    /// it, as the 68k traps and the PowerPC imports do; NewPtr stays the
    /// program's.
    @Test func systemHeapImportsComeFromTheSharedHeap() {
        setUp()
        let folder = testTempRoot.path + "/bbr-" + UUID().uuidString.prefix(8).lowercased()
        aem_set_socket_folder(folder) // a heap of the test's own
        #expect(machine_share_system_heap())
        defer {
            sharedheap_reset()
            aem_set_socket_folder(nil)
            try? FileManager.default.removeItem(atPath: folder)
        }
        let lib = pef68(code: words([0x4E75]), data: [UInt8](repeating: 0, count: 16),
                        imports: [("InterfaceLib", [("NewPtrSys", 2), ("NewHandleSys", 2), ("NewPtr", 2)])],
                        relocs: [0x6000, 0x6001, 0x6002],                 // RelocSmByImport 0, 1, 2
                        exports: [("Data", 1, 0)], main: nil, initRoutine: nil)
        let conn = load(lib, "Sys68").conn
        guard let (data, _) = findSymbol(conn, "Data") else {
            Issue.record("no Data")
            return
        }
        var size: UInt32 = 16
        let procInfo: UInt32 = 0x00F1 // C, a long result, one long argument
        let p = cfm68k_call(rd32(data), procInfo, &size, 1)
        #expect(p >= 0xE000_1000 && p < 0xE080_0000 && tb_GetPtrSize(p) == 16)
        let h = cfm68k_call(rd32(data + 4), procInfo, &size, 1)
        #expect(h >= 0xE000_1000 && h < 0xE080_0000 && rd32(h) >= 0xE000_1000 && tb_GetHandleSize(h) == 16)
        let own = cfm68k_call(rd32(data + 8), procInfo, &size, 1)
        #expect(own != 0 && own < 0xE000_0000)
        tb_DisposePtr(p)
        tb_DisposeHandle(h)
    }

    /// MathLib's floating-point calls across the CFM-68K boundary: a
    /// fragment importing sqrt and rinttol, whose exported routines pass a
    /// double on the stack and take a double result back through the hidden
    /// pointer (sqrt) or a long in D0 (rinttol), and a routine returning a
    /// small record in D0.
    @Test func floatingPointAndStructResults() {
        setUp()
        // sqrtOf(double x) -> double: calls MathLib's sqrt, pointing its
        // hidden result pointer at sqrtOf's own, so the double is stored
        // straight into the caller's storage.
        let sqrtOf = words([0x2A51,                                   // MOVEA.L (A1),A5
                            0x2F2F, 0x000C,                           // MOVE.L 12(A7),-(A7)  x low
                            0x2F2F, 0x000C,                           // MOVE.L 12(A7),-(A7)  x high
                            0x2F2F, 0x000C,                           // MOVE.L 12(A7),-(A7)  result pointer
                            0x226D, 0xFFF8,                           // MOVEA.L -8(A5),A1    sqrt's import
                            0x2059,                                   // MOVEA.L (A1)+,A0
                            0x4E90,                                   // JSR (A0)
                            0x4E74, 0x000C])                          // RTD #12
        // roundOf(double x) -> long: rinttol(x).
        let roundOf = words([0x2A51,                                  // MOVEA.L (A1),A5
                             0x2F2F, 0x0008,                          // MOVE.L 8(A7),-(A7)  x low
                             0x2F2F, 0x0008,                          // MOVE.L 8(A7),-(A7)  x high
                             0x226D, 0xFFFC,                          // MOVEA.L -4(A5),A1   rinttol's import
                             0x2059,                                  // MOVEA.L (A1)+,A0
                             0x4E90,                                  // JSR (A0)
                             0x4E74, 0x0008])                         // RTD #8
        // makePoint(short v, short h) -> Point (a 4-byte record in D0).
        let makePoint = words([0x2A51,                                // MOVEA.L (A1),A5
                               0x302F, 0x0006,                        // MOVE.W 6(A7),D0   v
                               0x4840,                                // SWAP D0
                               0x302F, 0x000A,                        // MOVE.W 10(A7),D0  h
                               0x4E74, 0x0008])                       // RTD #8
        var code = sqrtOf + [UInt8](repeating: 0x4E, count: 0x40 - sqrtOf.count) + roundOf
        code += [UInt8](repeating: 0x4E, count: 0x80 - code.count) + makePoint
        var data = [UInt8](repeating: 0, count: 0x40)
        func put(_ off: Int, _ v: UInt32) { data.replaceSubrange(off..<off + 4, with: be32(v)) }
        put(0x00, 0x00); put(0x04, 0x20)                              // sqrtOf's vector (code, A5)
        put(0x08, 0x40); put(0x0C, 0x20)                              // roundOf's
        put(0x10, 0x80); put(0x14, 0x20)                              // makePoint's
        let pef = pef68(code: code, data: data,
                        imports: [("MathLib", [("sqrt", 2), ("rinttol", 2)])],
                        relocs: [0x4602,                              // RelocTVector8 x3
                                 0x6000, 0x6001],                     // RelocSmByImport 0, 1
                        exports: [("sqrtOf", 2, 0x00), ("roundOf", 2, 0x08), ("makePoint", 2, 0x10)],
                        main: nil, initRoutine: nil)
        let conn = load(pef, "Math68").conn
        guard let (sqrtTV, _) = findSymbol(conn, "sqrtOf"),
              let (roundTV, _) = findSymbol(conn, "roundOf"),
              let (pointTV, _) = findSymbol(conn, "makePoint") else {
            Issue.record("exports missing")
            return
        }
        let procInfo: UInt32 = 0x00F1                                 // a long (here the pointer) in D0
        // sqrt(16) = 4, returned as a double through the hidden pointer.
        let rp = tb_NewPtr(8, false, true)
        let xbits = (16.0).bitPattern
        var args = [rp, UInt32(xbits >> 32), UInt32(xbits & 0xFFFF_FFFF)]
        let got = args.withUnsafeMutableBufferPointer { cfm68k_call(sqrtTV, procInfo, $0.baseAddress, 3) }
        #expect(!g_cpu!.pointee.halted)
        #expect(got == rp)
        #expect(Double(bitPattern: UInt64(rd32(rp)) << 32 | UInt64(rd32(rp + 4))) == 4.0)
        // rinttol(2.7) = 3: a double argument, a long result in D0.
        let ybits = (2.7).bitPattern
        var yargs = [UInt32(ybits >> 32), UInt32(ybits & 0xFFFF_FFFF)]
        let r = yargs.withUnsafeMutableBufferPointer { cfm68k_call(roundTV, procInfo, $0.baseAddress, 2) }
        #expect(!g_cpu!.pointee.halted)
        #expect(Int32(bitPattern: r) == 3)
        // makePoint(5, 9): the record packed into D0 (first field high).
        var pargs: [UInt32] = [5, 9]
        let pt = pargs.withUnsafeMutableBufferPointer { cfm68k_call(pointTV, procInfo, $0.baseAddress, 2) }
        #expect(!g_cpu!.pointee.halted)
        #expect(pt == (5 << 16) | 9)
    }
}

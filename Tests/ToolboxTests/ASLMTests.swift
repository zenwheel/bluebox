import CCore
import CPU68K
import CPUPPC
import Foundation
import ForkStore
import Testing
import Toolbox

extension BlueBox {
    /// The Apple Shared Library Manager: a library of 68k code made here (its 'libr', its
    /// jump table and a far-model segment) loaded from beside the program, its functions
    /// bound through the glue's stub records and called; the PowerPC glue's global, the
    /// root's functions and its standard pool.
    @Suite struct ASLM {
        /// The library's one segment, hand-assembled: its entry (selector 1 keeps the
        /// library's record, 3 gives the export list through the manager's NewExportList
        /// and AddExport), the set's initProc (SetExportTable), Double(x) and Add(a, b),
        /// and the export table and the routines' names, whose pointers the segment's own
        /// relocations make.
        static let segment = hexBytes(
            "ffff0000000000000000000100000000000000000000010000000000000001020000000000000000"
                + "202f00046700000e53806700000c55806700001270004e7541fa007620af000870004e7548e70030"
                + "207a0066246800142652487800012f0a206b004c4e90508f487a0052487a00162f002f0a206b0050"
                + "4e904fef00104cdf0c004e75207a00322068001442a7487a00602f2f000c2f082050206800584e90"
                + "4fef00104e75202f0004d0804e75202f0004d0af00084e7500000000000000000000000000000000"
                + "01000100746573742441726974680000446f75626c65004164640000000000b0000000b700000000"
                + "000000bc0000007e0000008600000000000072020402020000")
        /// Where things are in it (from its start).
        static let doubleAt: UInt32 = 0xA6, recordAt: UInt32 = 0xB8

        static func hexBytes(_ s: String) -> [UInt8] {
            var out = [UInt8]()
            var i = s.startIndex
            while i < s.endIndex {
                let j = s.index(i, offsetBy: 2)
                out.append(UInt8(s[i..<j], radix: 16)!)
                i = j
            }
            return out
        }

        func cstr(_ s: String) -> [UInt8] {
            var b = Array(s.utf8) + [0]
            if b.count % 2 == 1 { b.append(0) }
            return b
        }

        /// The library's file, beside the program: 'libr' 1 naming the function set
        /// test$Arith, and its code ('tcod' 0 the jump table, 1 the segment).
        func writeLibrary(in dir: URL) {
            let libr = cat(cstr("test$ArithLib,1.0"), Array("tcod".utf8), be16(0x0110), be16(0x0100), be16(0x8000),
                           be16(1), be32(0), be32(0), be16(0), be16(1),
                           be32(4), be16(0x0100), be16(0x0100), cstr("test$Arith"), be16(0))
            let jt = cat(be16(0), be16(0xFFFF), be32(0), be16(1), be16(0xA9F0), be32(0x28))
            let code0 = cat(be32(0x40), be32(0x100), be32(UInt32(jt.count)), be32(0x20), jt)
            _ = writeResourceFile([
                TestResource(type: "libr", id: 1, data: libr),
                TestResource(type: "tcod", id: 0, data: code0),
                TestResource(type: "tcod", id: 1, data: Self.segment),
            ], name: "Arith Library", in: dir)
        }

        func block(_ n: Int) -> UInt32 { tb_NewPtr(Int32(n), false, true) }

        /// A stub record for a set's function, as the glue lays them out, and its ID record.
        func stubRecord(_ id: String, _ index: Int) -> UInt32 {
            let idrec = block(48), rec = block(16)
            wr32(idrec + 12, 0x0100_0100)
            for (i, b) in id.utf8.enumerated() { wr8(idrec + 16 + UInt32(i), b) }
            wr32(rec + 4, idrec)
            wr16(rec + 12, UInt16(index))
            return rec
        }

        /// Call through a stub record as the glue does (A0 the record, on to the global's
        /// dispatcher at $88 the first time, to what it bound after), the arguments C's.
        func call68(_ rec: UInt32, _ args: [UInt32], client: UInt32 = 0, dispatcher: UInt16 = 0x88) -> UInt32 {
            let c = g_cpu!
            let sp = c.pointee.a.7
            c.pointee.d.0 = client // the caller's TLibraryManager, as a stub passes it
            for a in args.reversed() { cpu_push32(c, a) }
            // LEA rec,A0; MOVE.L (A0),D1; BEQ.S +4; MOVEA.L D1,A1; JMP (A1);
            // MOVEA.L $2B6,A1; MOVEA.L $10C(A1),A1; MOVEA.L $88(A1),A1; JMP (A1)
            let words: [UInt16] = [0x41F9, UInt16(rec >> 16), UInt16(rec & 0xFFFF), 0x2210, 0x6704, 0x2241, 0x4ED1,
                                   0x2278, 0x02B6, 0x2269, 0x010C, 0x2269, dispatcher, 0x4ED1]
            let stub = block(words.count * 2)
            for (i, w) in words.enumerated() { wr16(stub + UInt32(i * 2), w) }
            guest_call_regs(stub)
            let r = c.pointee.d.0
            c.pointee.a.7 = sp
            return r
        }

        @Test func a68kLibrarysFunctionsAreBoundAndCalled() {
            let dir = launchTestApp()
            writeLibrary(in: dir)
            let stack = tb_NewPtr(65536, false, true)
            g_cpu!.pointee.a.7 = stack + 65536 - 16
            ot_68k_prepare()
            let double = stubRecord("test$Arith", 1), add = stubRecord("test$Arith", 2)
            #expect(call68(double, [21]) == 42)
            #expect(rd32(double) != 0) // bound
            #expect(call68(add, [40, 2]) == 42)
            #expect(call68(double, [50]) == 100) // straight to the routine now
            // By name, as Open Transport asks for a module's routines.
            let byName = aslm_function68("test$Arith", "Add")
            #expect(byName == rd32(add))
            var args: [UInt32] = [7, 8]
            #expect(aslm_call68(byName, 2, &args) == 15)
            #expect(aslm_function68("test$Arith", "Subtract") == 0)
            // The library kept its record (entry selector 1), whose object at $14 its code
            // gave its exports to: one of the manager's, not a client's TLibraryManager.
            let fn = aslm_function68("test$Arith", "Double")
            let record = rd32(fn - Self.doubleAt + Self.recordAt)
            let global = rd32(rd32(0x2B6) + 0x10C)
            let side = rd32(record + 0x14)
            #expect(record != 0 && side != 0 && rd32(side) != 0 && rd32(side) != rd32(rd32(global + 0x10)))
            // A set nobody exports: the stub's call answers an error and stays unbound.
            let none = stubRecord("test$Nothing", 1)
            #expect(Int32(bitPattern: call68(none, [1])) == -3120)
            #expect(rd32(none) == 0)
            #expect(!aslm_has_set68("test$Nothing") && aslm_has_set68("test$Arith"))
        }

        /// A 68k library of one class, test$Counter (TDynamic's subclass, 12 bytes, that
        /// NewObject may make): its entry (selector 2, its static destructors, counts in
        /// ApplScratch), the class's initProc (its parent's record from the library side's
        /// +$64, TDynamic's methods copied into its vtable, SetClassExports), its
        /// constructor (its vtable, 42 at +4), destructor and Get (vtable +$24).
        static let classSegment = hexBytes(
            "ffff00000000000000000001000000000000000000000188000000000000018a0000000000000000"
                + "202f00046700001453806700001253806700001853806700001a70004e7541fa00ce20af00087000"
                + "4e7552b80a7870004e7548e70030207a00b6246800142652487800012f0a206b004c4e90508f487a"
                + "00a2487a00162f002f0a206b00504e904fef00104cdf0c004e7548e70038207a007e246800144878"
                + "0001487a00942f0a2052206800644e904fef000c20402050508843fa00945089700622d851c8fffc"
                + "42a74878000c487a0068487a00a4487a00782f2f00242f0a2052206800544e904fef001c4cdf1c00"
                + "4e75206f000443fa00582089217c0000002a000420084e7570004e75206f0004202800044e750000"
                + "0000000000000000000000000000010001007465737424436f756e74657200000000000000000000"
                + "0000000001000100212464796e61000000000000000000e000000000000000000000000000000000"
                + "000000000000000000000000000000e400000000000000ca000000e0000000ca000080aa10040202"
                + "0000")

        func writeClassLibrary(in dir: URL) {
            let libr = cat(cstr("test$CounterLib,1.0"), Array("tcls".utf8), be16(0x0110), be16(0x0100), be16(0x8000),
                           be16(1), be32(0), be32(0), be16(0), be16(1),
                           be32(0x102), be16(0x0100), be16(0x0100), cstr("test$Counter"), be16(1), cstr("!$dyna"))
            let jt = cat(be16(0), be16(0xFFFF), be32(0), be16(1), be16(0xA9F0), be32(0x28))
            let code0 = cat(be32(0x40), be32(0x100), be32(UInt32(jt.count)), be32(0x20), jt)
            _ = writeResourceFile([
                TestResource(type: "libr", id: 1, data: libr),
                TestResource(type: "tcls", id: 0, data: code0),
                TestResource(type: "tcls", id: 1, data: Self.classSegment),
            ], name: "Counter Library", in: dir)
        }

        func cString(_ s: String) -> UInt32 {
            let p = block(s.utf8.count + 1)
            for (i, b) in s.utf8.enumerated() { wr8(p + UInt32(i), b) }
            return p
        }

        func readCString(_ p: UInt32) -> String {
            var b = [UInt8]()
            var i: UInt32 = 0
            while p != 0 && rd8(p + i) != 0 && i < 256 { b.append(rd8(p + i)); i += 1 }
            return String(decoding: b, as: UTF8.self)
        }

        /// A TLibraryManager method of 68k code's (its vtable's offset), C's arguments.
        func method68(_ obj: UInt32, _ slot: UInt32, _ args: [UInt32]) -> UInt32 {
            var a = [obj] + args
            return aslm_call68(rd32(rd32(obj) + slot), Int32(a.count), &a)
        }

        /// A client's TLibraryManager, as the 1.1 glue's InitLibraryManager makes it on the root.
        func newClient68() -> UInt32 {
            let root = rd32(rd32(rd32(0x2B6) + 0x10C) + 0x10)
            let variable = block(4)
            #expect(method68(root, 0x9C, [variable, 0, 0, 0, 0, 0]) == 0)
            return rd32(variable)
        }

        func cleanup68(_ client: UInt32) {
            let root = rd32(rd32(rd32(0x2B6) + 0x10C) + 0x10)
            let variable = block(4)
            wr32(variable, client)
            _ = method68(root, 0xA0, [variable, 0])
        }

        /// NewObject and the other methods by class ID, on a 68k library's class.
        @Test func newObjectMakesALibrarysClass() {
            let dir = launchTestApp()
            writeClassLibrary(in: dir)
            let stack = tb_NewPtr(65536, false, true)
            g_cpu!.pointee.a.7 = stack + 65536 - 16
            let client = newClient68()
            #expect(client != 0)
            let err = block(2)
            let obj = method68(client, 0x24, [cString("test$Counter"), err, 0])
            #expect(obj != 0 && rd16(err) == 0)
            #expect(rd32(obj + 4) == 42) // its constructor ran
            let vt = rd32(obj)
            #expect(method68(obj, 0x24, []) == 42) // Get, its own method
            // TDynamic's methods copied in from its parent's record, and the class's record
            // in the vtable's head, leading back to the vtable.
            #expect(rd32(vt + 8) != 0 && rd32(vt + 0x20) != 0)
            #expect(rd32(rd32(vt)) == vt)
            // The pool's block: the glue's operator delete finds the pool at -4.
            #expect(rd32(obj - 4) != 0)
            // Derived from TDynamic, not from TStandardPool; a class nobody exports.
            #expect(method68(client, 0x34, [cString("test$Counter"), cString("!$dyna")]) == 0)
            #expect(Int16(truncatingIfNeeded: method68(client, 0x34, [cString("!$stdp"), cString("test$Counter")])) == -3123)
            #expect(Int16(truncatingIfNeeded: method68(client, 0x34, [cString("test$Counter"), cString("test$None")])) == -3120)
            #expect(method68(client, 0x28, [cString("test$Counter"), cString("!$dyna"), err, 0]) != 0)
            #expect(method68(client, 0x28, [cString("test$Counter"), cString("!$stdp"), err, 0]) == 0)
            #expect(Int16(bitPattern: rd16(err)) == -3123)
            // CastObject: to its parent, not to another class.
            #expect(method68(client, 0x38, [obj, cString("!$dyna"), err]) == obj && rd16(err) == 0)
            #expect(method68(client, 0x38, [obj, cString("!$stdp"), err]) == 0)
            #expect(Int16(bitPattern: rd16(err)) == -3123)
            #expect(method68(client, 0x3C, [obj]) == obj)
            #expect(method68(client, 0x24, [cString("test$None"), err, 0]) == 0)
            #expect(Int16(bitPattern: rd16(err)) == -3120)
            // GetClassInfo: Apple's TClassInfo, a TIterator whose fields (read inline by
            // code built with Apple's headers) are the class's ID at +$108, its library's
            // ID through +$20C, its version at +$210, NewObject's flag at +$214, whether a
            // function set at +$216, its size at +$218; Next (slot 10) gives the classes
            // derived from it, itself first, then IterationComplete (11); slot 13 a parent.
            let info = method68(client, 0x30, [cString("test$Counter"), err])
            #expect(info != 0 && rd16(err) == 0)
            #expect(readCString(info + 0x108) == "test$Counter")
            #expect(readCString(rd32(info + 0x20C)) == "test$CounterLib,1.0")
            #expect(rd16(info + 0x210) == 0x0100 && rd8(info + 0x214) == 1 && rd8(info + 0x216) == 0)
            #expect(rd32(info + 0x218) == 12)
            #expect(method68(info, 0x28, []) == info + 0x108 && readCString(info + 0x108) == "test$Counter")
            #expect(readCString(method68(info, 0x34, [])) == "!$dyna")
            #expect(method68(info, 0x2C, []) == 0)
            #expect(method68(info, 0x28, []) == 0) // no other class derives from it
            #expect(method68(info, 0x2C, []) == 1)
            _ = method68(info, 0x24, []) // Reset
            #expect(method68(info, 0x28, []) == info + 0x108)
            _ = method68(info, 4, [1])
            // Loaded, and kept while an object of its class is left.
            #expect(method68(client, 0x48, [cString("test$Counter")]) == 1)
            wr32(0xA78, 0)
            cleanup68(client)
            #expect(rd32(0xA78) == 0)
        }

        /// A method stub's index, as Apple's manager takes it: a virtual method's (the
        /// global's $80 dispatcher) its vtable slot, a class's other method's ($84) its
        /// place in the export table's +0 list, a constructor's ($7C) its place in the
        /// table; for a library's class and for the root's.
        @Test func methodStubsIndexTheVtableAndTheMethodList() {
            let dir = launchTestApp()
            writeClassLibrary(in: dir)
            let stack = tb_NewPtr(65536, false, true)
            g_cpu!.pointee.a.7 = stack + 65536 - 16
            let client = newClient68()
            let err = block(2)
            let obj = method68(client, 0x24, [cString("test$Counter"), err, 0])
            #expect(obj != 0)
            // Get is its vtable's slot 9 (+$24).
            let get = stubRecord("test$Counter", 9)
            #expect(call68(get, [obj], client: client, dispatcher: 0x80) == 42)
            #expect(rd32(get) == rd32(rd32(obj) + 0x24))
            // Its export table's +0 list (the class's record's +4 the table): Get as #0.
            let table = rd32(rd32(rd32(obj)) + 4)
            let list = block(8)
            wr32(list, rd32(rd32(obj) + 0x24))
            wr32(table, list)
            let nonVirtual = stubRecord("test$Counter", 0)
            #expect(call68(nonVirtual, [obj], client: client, dispatcher: 0x84) == 42)
            // The root's: TSimpleList's constructor #3 (a pool), AddLast (slot 37), and
            // THashList's Init (#0 of its list) on one made empty (#3).
            let pool = method68(client, 0x24, [cString("!$stdp"), err, 0])
            let listObj = block(32)
            _ = call68(stubRecord("!$slst", 3), [listObj, pool], client: client, dispatcher: 0x7C)
            #expect(rd32(listObj + 0x1C) == pool)
            #expect(call68(stubRecord("!$slst", 37), [listObj, 0x1234], client: client, dispatcher: 0x80) == 0)
            #expect(rd32(listObj + 8) == 1 && rd32(rd32(listObj + 0x14) + 4) == 0x1234)
            let hl = block(46)
            _ = call68(stubRecord("!$hsls", 3), [hl], client: client, dispatcher: 0x7C)
            #expect(rd32(hl + 0x20) == 0)
            _ = call68(stubRecord("!$hsls", 0), [hl, 0, pool, 20], client: client, dispatcher: 0x84)
            #expect(rd32(hl + 0x20) == 23 && rd32(hl + 0x18) == pool)
            cleanup68(client)
        }

        /// A library goes when its last client lets it go: its static destructors run
        /// (entry selector 2), the stub records bound to it are unbound, and it loads
        /// again when next asked for.
        @Test func aLibraryUnloadsWhenItsLastClientGoes() {
            let dir = launchTestApp()
            writeLibrary(in: dir)
            writeClassLibrary(in: dir)
            let stack = tb_NewPtr(65536, false, true)
            g_cpu!.pointee.a.7 = stack + 65536 - 16
            let a = newClient68(), b = newClient68()
            wr32(0xA78, 0)
            let counter = cString("test$Counter")
            #expect(method68(a, 0x40, [counter, 0]) == 0)
            #expect(method68(b, 0x40, [counter, 0]) == 0)
            #expect(method68(a, 0x48, [counter]) == 1)
            cleanup68(a)
            #expect(method68(b, 0x48, [counter]) == 1) // b still holds it
            #expect(method68(b, 0x44, [counter]) == 0) // UnloadClass: b's last use
            #expect(method68(b, 0x48, [counter]) == 0)
            #expect(rd32(0xA78) == 1) // its static destructors ran
            // A function set's library, held through a stub a client called.
            let double = stubRecord("test$Arith", 1)
            #expect(call68(double, [21], client: b) == 42)
            #expect(rd32(double) != 0)
            #expect(method68(b, 0x48, [cString("test$Arith")]) == 1)
            cleanup68(b)
            #expect(rd32(double) == 0) // unbound
            #expect(method68(newClient68(), 0x48, [cString("test$Arith")]) == 0)
            // Asked for again, it loads again.
            let c = newClient68()
            #expect(call68(double, [50], client: c) == 100)
            let err = block(2)
            let fn = method68(c, 0x50, [cString("test$Arith"), 2, err])
            var args: [UInt32] = [40, 2]
            #expect(fn != 0 && aslm_call68(fn, 2, &args) == 42)
        }

        /// The root function set's exceptions for 68k code: a TRY's frame pushed, Fail
        /// unwinding to it, the error in the frame and D0 1 where its setjmp went on.
        @Test func failUnwindsToTheTry() {
            launchTestApp()
            let stack = tb_NewPtr(65536, false, true)
            g_cpu!.pointee.a.7 = stack + 65536 - 16
            ot_68k_prepare()
            let push = stubRecord("!$fset", 19), fail = stubRecord("!$fset", 21)
            let frame = block(0xA0), landed = block(4)
            // Where the TRY goes on: MOVE.L D0,landed; RTS
            let landing = block(8)
            for (i, w) in [0x23C0, UInt16(landed >> 16), UInt16(landed & 0xFFFF), 0x4E75].enumerated() {
                wr16(landing + UInt32(i * 2), UInt16(w))
            }
            let c = g_cpu!
            let sp = c.pointee.a.7
            _ = call68(push, [frame])
            #expect(rd32(frame) == 0) // nothing below it
            // The frame's registers as the TRY saved them (D2-D7, A1 where to go on, A2-A4,
            // A6, A7): its A7 where Fail's caller's return address is (Fail called with
            // two arguments), so the landing's RTS returns from the call.
            wr32(frame + 8 + 24, landing)
            wr32(frame + 8 + 44, sp - 12)
            _ = call68(fail, [UInt32(bitPattern: -42), 0])
            #expect(c.pointee.a.7 == sp)
            #expect(rd32(landed) == 1)
            #expect(Int16(bitPattern: rd16(frame + 0x94)) == -42)
            // Popped: another Fail has nothing to go to, and returns.
            _ = call68(fail, [UInt32(bitPattern: -43), 0])
            #expect(Int16(bitPattern: rd16(frame + 0x94)) == -42)
        }

        /// A folder of libraries registered as DataViz's translators register theirs (the
        /// root function set's #35 a TFileSpec, #23 RegisterLibraryFile, #24 Unregister...),
        /// a set asked for with the version it wants after its ID ("test$Arith,1.0"), and
        /// the glue's EnterCodeResource and LeaveCodeResource (#30 SetCurrentClient, the
        /// root's +$94 putting back the A5 and client it replaced).
        @Test func aFolderOfLibrariesIsRegistered() {
            launchTestApp()
            let libs = tempDir().appendingPathComponent("Libraries")
            try? FileManager.default.createDirectory(at: libs, withIntermediateDirectories: true)
            writeLibrary(in: libs)
            fm_grant(libs.path, true)
            let stack = tb_NewPtr(65536, false, true)
            g_cpu!.pointee.a.7 = stack + 65536 - 16
            ot_68k_prepare()
            let client = newClient68()
            let arith = cString("test$Arith,1.0")
            #expect(Int32(bitPattern: method68(client, 0x40, [arith, 0])) == -3120) // not known yet
            let folder = svcPtr(70), spec = block(72)
            fm_spec_for_path(libs.path, folder)
            #expect(call68(stubRecord("!$fset", 35), [spec, UInt32(rd16(folder)), rd32(folder + 2), folder + 6]) == spec)
            let register = stubRecord("!$fset", 23), unregister = stubRecord("!$fset", 24)
            #expect(call68(register, [spec]) == 0)
            #expect(call68(unregister, [spec, 0]) == 0)
            #expect(Int32(bitPattern: method68(client, 0x40, [arith, 0])) == -3120) // forgotten
            #expect(call68(register, [spec]) == 0)
            #expect(method68(client, 0x40, [arith, 0]) == 0)
            #expect(Int32(bitPattern: method68(client, 0x40, [cString("test$Arith,2.0"), 0])) == -3120) // too new
            #expect(method68(client, 0x40, [cString("test$Arith"), 0]) == 0)
            let missing = block(72)
            fm_spec_for_path(libs.appendingPathComponent("Nothing").path, folder)
            _ = call68(stubRecord("!$fset", 35), [missing, UInt32(rd16(folder)), rd32(folder + 2), folder + 6])
            #expect(Int32(bitPattern: call68(register, [missing])) == -43)
            // EnterCodeResource: SetCurrentClient(the code's client) answers the one before
            let setClient = stubRecord("!$fset", 30), getClient = stubRecord("!$fset", 29)
            let before = call68(getClient, [])
            let was = call68(setClient, [client])
            #expect(call68(getClient, []) == client)
            // LeaveCodeResource on the root: the A5 and the client put back, the code's A5 answered
            let root = rd32(rd32(rd32(0x2B6) + 0x10C) + 0x10)
            let c = g_cpu!
            let a5 = c.pointee.a.5
            c.pointee.a.5 = 0x123400
            let leave = rd32(rd32(root) + 0x94)
            // MOVE.L #was,-(A7); MOVE.L #a5,-(A7); MOVE.L #root,-(A7); JSR leave; LEA 12(A7),A7; RTS
            var words: [UInt16] = []
            for v in [was, a5, root] { words += [0x2F3C, UInt16(v >> 16), UInt16(v & 0xFFFF)] }
            words += [0x4EB9, UInt16(leave >> 16), UInt16(leave & 0xFFFF), 0x4FEF, 0x000C, 0x4E75]
            let code = block(words.count * 2)
            for (i, w) in words.enumerated() { wr16(code + UInt32(i * 2), w) }
            guest_call_regs(code)
            #expect(c.pointee.d.0 == 0x123400)
            #expect(c.pointee.a.5 == a5)
            #expect(call68(getClient, []) == before)
            cleanup68(client)
        }

        /// A library unregistered and registered again is found again however
        /// many libraries there are: MacLinkPlus 9.0's 68k translators (more
        /// than a hundred libraries) filled the table, and its "kas" library,
        /// registered again when its translator registered its folder a second
        /// time, stayed hidden ("KAS Error(11002): A DataViz component is
        /// corrupt or maybe missing").
        @Test func aLibraryRegisteredAgainWhenTheTableIsFull() {
            launchTestApp()
            let libs = tempDir().appendingPathComponent("Libraries")
            let many = tempDir().appendingPathComponent("Many")
            for d in [libs, many] { try? FileManager.default.createDirectory(at: d, withIntermediateDirectories: true) }
            writeLibrary(in: libs)
            for i in 0..<300 { // more than the table holds, none with a set
                let libr = cat(cstr("test$Filler\(i)Lib"), Array("tcod".utf8), be16(0x0110), be16(0x0100), be16(0x8000),
                               be16(1), be32(0), be32(0), be16(0), be16(0))
                _ = writeResourceFile([TestResource(type: "libr", id: 1, data: libr)], name: "Filler \(i)", in: many)
            }
            fm_grant(libs.path, true)
            fm_grant(many.path, true)
            let stack = tb_NewPtr(65536, false, true)
            g_cpu!.pointee.a.7 = stack + 65536 - 16
            ot_68k_prepare()
            let client = newClient68()
            let arith = cString("test$Arith")
            let register = stubRecord("!$fset", 23), unregister = stubRecord("!$fset", 24)
            func spec(_ url: URL) -> UInt32 {
                let fs = svcPtr(70), s = block(72)
                fm_spec_for_path(url.path, fs)
                _ = call68(stubRecord("!$fset", 35), [s, UInt32(rd16(fs)), rd32(fs + 2), fs + 6])
                return s
            }
            let lib = spec(libs.appendingPathComponent("Arith Library")), filler = spec(many)
            #expect(call68(register, [lib]) == 0)
            #expect(call68(register, [filler]) == 0)
            #expect(method68(client, 0x40, [arith, 0]) == 0)
            _ = method68(client, 0x44, [arith])
            #expect(call68(unregister, [lib, 0]) == 0)
            #expect(Int32(bitPattern: method68(client, 0x40, [arith, 0])) == -3120)
            #expect(call68(register, [lib]) == 0)
            #expect(method68(client, 0x40, [arith, 0]) == 0)
            cleanup68(client)
        }

        /// The PowerPC glue's global through SLMGlobal's __gSLMGlobal: the root
        /// TLibraryManager's InitLibraryManager (vtable $74) makes the client's, and a
        /// function stub through the dispatcher at $88 binds the root's GetCurrentA5.
        @Test func powerPCGlueFindsTheManager() {
            launchTestApp()
            _ = cfm_ppc_cpu()
            let variable = ppc_data_export("__gSLMGlobal")
            #expect(variable != 0)
            let global = rd32(variable)
            let root = rd32(global + 0x10), vtable = rd32(root)
            #expect(root != 0 && vtable != 0)
            #expect([0x78, 0x7C, 0x80, 0x88].allSatisfy { rd32(global + UInt32($0)) != 0 })
            let lmVar = block(4), frame = block(0x90)
            var args: [UInt32] = [root, lmVar, frame, 0, 0, 0, 0]
            #expect(ppc_call(rd32(vtable + 0x74), &args, 7) == 0)
            let lm = rd32(lmVar)
            #expect(lm != 0 && rd32(lm) == vtable)
            // A stub's call: the first argument where the stub stores it, r12 the record,
            // on through the dispatcher's transition vector.
            let rec = stubRecord("!$fset", 49)
            let disp = rd32(global + 0x88)
            let words: [UInt32] = [0x9061_0018, 0x3D80_0000 | (rec >> 16), 0x618C_0000 | (rec & 0xFFFF),
                                   0x3D60_0000 | (disp >> 16), 0x616B_0000 | (disp & 0xFFFF), 0x800B_0000,
                                   0x7C09_03A6, 0x4E80_0420]
            let code = block(words.count * 4), tv = block(8)
            for (i, w) in words.enumerated() { wr32(code + UInt32(i * 4), w) }
            wr32(tv, code)
            var none: [UInt32] = [0]
            g_cpu!.pointee.a.5 = 0x0012_3450
            #expect(ppc_call(tv, &none, 1) == 0x0012_3450)
            #expect(rd32(rec) != 0) // bound to the root's routine
        }

        /// TStandardPool as RealPlayer's installer makes it: NewPoolMemory, the
        /// constructor, then blocks from its vtable's Allocate (slot 9) that the glue's
        /// operator delete can free (the pool at -4 of each).
        @Test func aStandardPoolGivesBlocks() {
            launchTestApp()
            _ = cfm_ppc_cpu()
            _ = ppc_data_export("__gSLMGlobal")
            var args: [UInt32] = [0x78, 0x100000, 5, 1]
            let newMem = aslm_root_routine_ppc("!$fset", 12)
            let pool = ppc_call(newMem, &args, 4)
            #expect(pool != 0)
            var p: [UInt32] = [pool]
            _ = ppc_call(aslm_root_routine_ppc("!$stdp", 1), &p, 1)
            let vtable = rd32(pool)
            #expect(vtable != 0)
            var a: [UInt32] = [pool, 100]
            let blk = ppc_call(rd32(vtable + 9 * 4), &a, 2)
            #expect(blk != 0 && (rd32(blk - 4) & ~0xF) == (pool & ~0xF))
            for i in 0..<100 { wr8(blk + UInt32(i), UInt8(i)) }
            var f: [UInt32] = [pool, blk]
            _ = ppc_call(rd32(vtable + 11 * 4), &f, 2)
            #expect(rd32(blk - 4) == 0) // freed
            // Its destructor (slot 1, as a program's delete calls it) frees what is left,
            // and every slot answers (none is a nil routine).
            #expect((1..<32).allSatisfy { rd32(vtable + UInt32($0 * 4)) != 0 })
            var b: [UInt32] = [pool, 50]
            let left = ppc_call(rd32(vtable + 9 * 4), &b, 2)
            #expect(left != 0 && rd32(pool + 0x30) == 1)
            var d: [UInt32] = [pool, 0]
            _ = ppc_call(rd32(vtable + 4), &d, 2)
            #expect(rd32(pool + 0x30) == 0 && rd32(left - 4) == 0)
        }
    }
}

extension BlueBox {
    /// Apple's own ASLM libraries when the user has them (the Shared Library Manager 2.0
    /// files, for 68k and PowerPC code: BLUEBOX_ASLM names their folder, else the corpus's
    /// copy), loaded by our manager beside the program: NewObject makes their support
    /// libraries' classes, whose vtables take TDynamic's methods from our root.
    @Suite(.serialized) struct AppleASLMLibraries {
        static var folder: String? {
            let env = ProcessInfo.processInfo.environment["BLUEBOX_ASLM"]
            let corpus = NSHomeDirectory()
                + "/VAM/corpus/batch-0001/ASLM Installer 2.0/ASLM Installer 2.0/ASLM Installer/Shared Library Manager Files"
            let path = env ?? corpus
            return FileManager.default.fileExists(atPath: path + "/Shared Library Manager") ? path : nil
        }

        func install(_ name: String, in dir: URL) throws {
            let src = Self.folder! + "/" + name
            try FileManager.default.copyItem(atPath: src, toPath: dir.path + "/" + name)
            let side = Self.folder! + "/._" + name
            if FileManager.default.fileExists(atPath: side) {
                try FileManager.default.copyItem(atPath: side, toPath: dir.path + "/._" + name)
            }
        }

        func cString(_ s: String) -> UInt32 {
            let p = tb_NewPtr(Int32(s.utf8.count + 1), false, true)
            for (i, b) in s.utf8.enumerated() { wr8(p + UInt32(i), b) }
            return p
        }

        @Test(.enabled(if: folder != nil)) func the68kSupportLibrariesClasses() throws {
            let dir = launchTestApp()
            try install("Shared Library Manager", in: dir)
            let stack = tb_NewPtr(65536, false, true)
            g_cpu!.pointee.a.7 = stack + 65536 - 16
            func method(_ obj: UInt32, _ slot: UInt32, _ args: [UInt32]) -> UInt32 {
                var a = [obj] + args
                return aslm_call68(rd32(rd32(obj) + slot), Int32(a.count), &a)
            }
            let root = rd32(rd32(rd32(0x2B6) + 0x10C) + 0x10)
            let variable = tb_NewPtr(4, false, true)
            #expect(method(root, 0x9C, [variable, 0, 0, 0, 0, 0]) == 0)
            let client = rd32(variable)
            let err = tb_NewPtr(2, false, true)
            // TFastRandom (TDynamic's), TSimpleRandom (TFastRandom's), TArray (TCollection's).
            for id in ["slm:supp$frnd", "slm:supp$srnd", "slm:coll$arry"] {
                let obj = method(client, 0x24, [cString(id), err, 0])
                #expect(obj != 0 && rd16(err) == 0, "\(id)")
                guard obj != 0 else { continue }
                let vt = rd32(obj)
                #expect(vt != 0 && rd32(rd32(vt)) == vt, "\(id)") // its class's record in the head
                #expect(method(client, 0x38, [obj, cString("!$dyna"), err]) == obj, "\(id)")
            }
            let srnd = method(client, 0x24, [cString("slm:supp$srnd"), err, 0])
            let frnd = method(client, 0x24, [cString("slm:supp$frnd"), err, 0])
            #expect(rd32(rd32(srnd) + 8) == rd32(rd32(frnd) + 8)) // TDynamic's methods, as TFastRandom has them
            #expect(method(client, 0x34, [cString("slm:supp$srnd"), cString("slm:supp$frnd")]) == 0)
            #expect(method(client, 0x38, [frnd, cString("slm:supp$srnd"), err]) == 0)
            // TBitmap's 'libr' doesn't let NewObject make one.
            #expect(method(client, 0x24, [cString("slm:supp$bmap"), err, 0]) == 0)
            #expect(Int16(bitPattern: rd16(err)) == -3167)
        }

        /// Apple's subclasses of the root's collections on ours: TArray (a TCollection) and
        /// its TArrayIterator (a TIterator), TLinkedList (a TSimpleList of links).
        @Test(.enabled(if: folder != nil), arguments: [false, true])
        func appleCollectionsOnTheRootsClasses(ppc: Bool) throws {
            let dir = launchTestApp()
            try install(ppc ? "Shared Library Manager PPC" : "Shared Library Manager", in: dir)
            var client: UInt32 = 0
            func call(_ fn: UInt32, _ args: [UInt32]) -> UInt32 {
                var a = args
                return ppc ? ppc_call(fn, &a, Int32(a.count)) : aslm_call68(fn, Int32(a.count), &a)
            }
            func m(_ o: UInt32, _ slot: UInt32, _ args: [UInt32] = []) -> UInt32 { call(rd32(rd32(o) + 4 * slot), [o] + args) }
            if ppc {
                _ = cfm_ppc_cpu()
                let root = rd32(rd32(ppc_data_export("__gSLMGlobal")) + 0x10)
                let v = tb_NewPtr(4, false, true), frame = tb_NewPtr(0x90, false, true)
                _ = call(rd32(rd32(root) + 0x74), [root, v, frame, 0, 0, 0, 0])
                client = rd32(v)
            } else {
                let stack = tb_NewPtr(65536, false, true)
                g_cpu!.pointee.a.7 = stack + 65536 - 16
                let root = rd32(rd32(rd32(0x2B6) + 0x10C) + 0x10)
                let v = tb_NewPtr(4, false, true)
                _ = call(rd32(rd32(root) + 0x9C), [root, v, 0, 0, 0, 0, 0])
                client = rd32(v)
            }
            let err = tb_NewPtr(2, false, true)
            let array = m(client, 9, [cString("slm:coll$arry"), err, 0])
            #expect(array != 0 && rd16(err) == 0)
            guard array != 0 else { return }
            for i in 1...5 { #expect(m(array, 10, [UInt32(i * 16)]) == 0) } // TCollection's Add, on TArray's
            #expect(rd32(array + 8) == 5)
            let it = m(array, 9, [0]) // its own iterator, a TIterator of ours
            var seen: [UInt32] = []
            while seen.count < 10 { let x = m(it, 10); if x == 0 { break }; seen.append(x) }
            #expect(seen == [16, 32, 48, 64, 80] && m(it, 11) & 0xFF == 1)
            _ = m(it, 1, [1])
            #expect(m(array, 18, [48]) & 0xFF == 1 && m(array, 16, [48]) & 0xFF == 1 && rd32(array + 8) == 4)
            #expect(m(array, 19, [1]) == 32) // TCollection's At, through TArray's iterator
            _ = m(array, 13) // RemoveAll
            #expect(rd32(array + 8) == 0)
            // TLinkedList: NewObject's has no pool, as Apple's TSimpleList(): links only.
            let list = m(client, 9, [cString("slm:coll$llst"), err, 0])
            #expect(list != 0 && rd32(list + 0x1C) == 0)
            let link = tb_NewPtr(8, false, true)
            wr32(link + 4, 0x99)
            _ = m(list, 31, [link]) // AddLastLink
            #expect(rd32(list + 8) == 1 && m(list, 32) == 0x99 && m(list, 28) == link)
            _ = m(list, 1, [1])
            _ = m(array, 1, [1])
        }

        @Test(.enabled(if: folder != nil)) func thePowerPCSupportLibrariesClasses() throws {
            let dir = launchTestApp()
            try install("Shared Library Manager PPC", in: dir)
            _ = cfm_ppc_cpu()
            func method(_ obj: UInt32, _ slot: UInt32, _ args: [UInt32]) -> UInt32 {
                var a = [obj] + args
                return ppc_call(rd32(rd32(obj) + slot), &a, Int32(a.count))
            }
            let root = rd32(rd32(ppc_data_export("__gSLMGlobal")) + 0x10)
            let variable = tb_NewPtr(4, false, true), frame = tb_NewPtr(0x90, false, true)
            #expect(method(root, 0x74, [variable, frame, 0, 0, 0, 0]) == 0)
            let client = rd32(variable)
            let err = tb_NewPtr(2, false, true)
            let dyna = aslm_root_routine_ppc("!$dyna", 2)
            for id in ["slm:supp$frnd", "slm:supp$srnd", "slm:coll$arry", "slm:coll$llst"] {
                let obj = method(client, 0x24, [cString(id), err, 0])
                #expect(obj != 0 && rd16(err) == 0, "\(id)")
                guard obj != 0 else { continue }
                let vt = rd32(obj)
                #expect(vt != 0 && rd32(rd32(vt)) == vt, "\(id)")
                #expect(method(client, 0x38, [obj, cString("!$dyna"), err]) == obj, "\(id)")
                if id.hasPrefix("slm:supp") { #expect(rd32(vt + 8) == dyna, "\(id)") } // TDynamic's, from our root
            }
            #expect(method(client, 0x48, [cString("slm:coll$arry")]) == 1)
        }
    }
}

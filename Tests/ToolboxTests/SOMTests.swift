import CCore
import CPUPPC
import ForkStore
import Foundation
import Testing
import Toolbox

/// What the tests' SOM methods (natives standing for a class's routines)
/// were called with, in order.
nonisolated(unsafe) var somLog: [String] = []

func somArg(_ c: UnsafeMutablePointer<ppc_cpu>, _ n: Int) -> UInt32 {
    withUnsafeBytes(of: c.pointee.gpr) { $0.load(fromByteOffset: (3 + n) * 4, as: UInt32.self) }
}

func somReturn(_ c: UnsafeMutablePointer<ppc_cpu>, _ v: UInt32) {
    c.pointee.gpr.3 = v
    c.pointee.pc = c.pointee.lr
}

func somFourCC(_ s: String) -> Int32 { Int32(bitPattern: s.utf8.reduce(0) { $0 << 8 | UInt32($1) }) }

/// A command record (keyAEName, keyContextualMenuCommandID) put at the end
/// of a list, as a plug-in's ExamineContext adds one.
func somAddCommand(_ list: UInt32, _ text: String, _ id: Int32?, submenu: UInt32 = 0) {
    let rec = tb_NewPtr(8, false, true), buf = tb_NewPtr(256, false, true)
    _ = tb_AECreateList(0, 0, 1, rec)
    let bytes = Array(text.utf8)
    for (i, b) in bytes.enumerated() { wr8(buf + UInt32(i), b) }
    _ = tb_AEPutParamPtr(rec, somFourCC("pnam"), somFourCC("TEXT"), buf, Int32(bytes.count))
    if let id {
        wr32(buf, UInt32(bitPattern: id))
        _ = tb_AEPutParamPtr(rec, somFourCC("cmcd"), somFourCC("long"), buf, 4)
    }
    if submenu != 0 { _ = tb_AEPutParamDesc(rec, somFourCC("cmsb"), submenu) }
    _ = tb_AEPutDesc(list, 0, rec)
    _ = tb_AEDisposeDesc(rec)
    tb_DisposePtr(buf)
    tb_DisposePtr(rec)
}

let somInitialize: @convention(c) (UnsafeMutablePointer<ppc_cpu>?) -> Void = { c in
    guard let c else { return }
    somLog.append("Initialize \(somArg(c, 2) != 0 ? "a file" : "none")")
    somReturn(c, 0)
}

/// ExamineContext: a command, and a submenu of one.
let somExamine: @convention(c) (UnsafeMutablePointer<ppc_cpu>?) -> Void = { c in
    guard let c else { return }
    let list = somArg(c, 4), more = somArg(c, 5)
    somLog.append("Examine \(somArg(c, 3) > 0 ? "timed" : "untimed")")
    somAddCommand(list, "Plug Item", 7)
    let sub = tb_NewPtr(8, false, true)
    _ = tb_AECreateList(0, 0, 0, sub)
    somAddCommand(sub, "Sub One", 8)
    somAddCommand(list, "More", nil, submenu: sub)
    _ = tb_AEDisposeDesc(sub)
    if more != 0 { wr8(more, 0) }
    somReturn(c, 0)
}

let somHandle: @convention(c) (UnsafeMutablePointer<ppc_cpu>?) -> Void = { c in
    guard let c else { return }
    somLog.append("Handle \(somArg(c, 3))")
    somReturn(c, 0)
}

let somCleanup: @convention(c) (UnsafeMutablePointer<ppc_cpu>?) -> Void = { c in
    guard let c else { return }
    somLog.append("Cleanup")
    somReturn(c, 0)
}

let somHelloA: @convention(c) (UnsafeMutablePointer<ppc_cpu>?) -> Void = { c in
    guard let c else { return }
    somReturn(c, 1)
}

let somHelloB: @convention(c) (UnsafeMutablePointer<ppc_cpu>?) -> Void = { c in
    guard let c else { return }
    somReturn(c, 2)
}

let somCtorA: @convention(c) (UnsafeMutablePointer<ppc_cpu>?) -> Void = { c in
    guard let c else { return }
    somLog.append("ctor A")
    somReturn(c, 0)
}

let somCtorB: @convention(c) (UnsafeMutablePointer<ppc_cpu>?) -> Void = { c in
    guard let c else { return }
    somLog.append("ctor B")
    somReturn(c, 0)
}

let somDtorA: @convention(c) (UnsafeMutablePointer<ppc_cpu>?) -> Void = { c in
    guard let c else { return }
    somLog.append("dtor A")
    somReturn(c, 0)
}

let somDtorB: @convention(c) (UnsafeMutablePointer<ppc_cpu>?) -> Void = { c in
    guard let c else { return }
    somLog.append("dtor B")
    somReturn(c, 0)
}

extension BlueBox {
    /// SOMobjects for Mac OS (som.c): classes from Direct-to-SOM static
    /// class information (layout 70) as Metrowerks' compiler wrote it,
    /// method and data tokens, constructors, the class objects' and
    /// objects' methods, and the Contextual Menu Manager's plug-ins built
    /// on AbstractCMPlugin (cmplugins.c).
    @Suite(.serialized) struct SOMRuntime {
        init() {
            launchTestApp()
            _ = initToolbox()
            _ = cfm_ppc_cpu()
            g_ppc_mode = true
            somLog = []
        }

        func block(_ n: Int) -> UInt32 { tb_NewPtr(Int32(max(n, 4)), true, true) }

        func words(_ w: [UInt32]) -> UInt32 {
            let p = block(4 * w.count)
            for (i, v) in w.enumerated() { wr32(p + 4 * UInt32(i), v) }
            return p
        }

        func halves(_ h: [UInt16]) -> UInt32 {
            let p = block(2 * h.count)
            for (i, v) in h.enumerated() { wr16(p + 2 * UInt32(i), v) }
            return p
        }

        func cString(_ s: String) -> UInt32 {
            let bytes = Array(s.utf8) + [0]
            let p = block(bytes.count)
            for (i, b) in bytes.enumerated() { wr8(p + UInt32(i), b) }
            return p
        }

        func native(_ fn: @convention(c) (UnsafeMutablePointer<ppc_cpu>?) -> Void, _ name: String) -> UInt32 {
            cfm_native_tvector(fn, name)
        }

        /// A class's ClassData and static information as the compiler lays
        /// them out: names in release order (an introduced one's routine in
        /// `intro`, nil for one it overrides), the ancestors (the parents
        /// first), the override groups taking `procs` in turn, and each
        /// overriding name's (ancestor, index, own name).
        func dtsClass(_ name: String, ancestors: [UInt32], parents: Int = 1, names: [String], intro: [UInt32?],
                      groups: [(Int, [Int])], procs: [UInt32], mapped: [(Int, Int, Int)],
                      dataSize: UInt32 = 1) -> UInt32 {
            let cds = block(0x18 + 4 * names.count)
            for (i, p) in intro.enumerated() { wr32(cds + 0x18 + 4 * UInt32(i), p ?? 0) }
            var flags = [UInt8](repeating: 0, count: (names.count + 1) / 2)
            for (i, p) in intro.enumerated() where p == nil { flags[i / 2] |= i % 2 == 0 ? 0x30 : 0x03 }
            let flagBlock = block(flags.count)
            for (i, b) in flags.enumerated() { wr8(flagBlock + UInt32(i), b) }
            var g: [UInt16] = []
            for (a, idx) in groups { g += [UInt16(a), UInt16(idx.count)] + idx.map { UInt16($0) } }
            var t: [UInt16] = []
            for (a, n, own) in mapped { t += [UInt16(a), UInt16(n), UInt16(own)] }
            let counts = block(24)
            wr32(counts + 8, UInt32(parents))
            wr16(counts + 12, dataSize > 1 ? 2 : 0)
            wr16(counts + 14, UInt16(names.count))
            wr16(counts + 16, 1)
            wr16(counts + 20, UInt16(groups.count))
            wr16(counts + 22, UInt16(mapped.count))
            let sci = block(0x5C)
            wr32(sci, 70)
            wr32(sci + 0x04, cds)
            wr32(sci + 0x08, procs.isEmpty ? 0 : words(procs))
            wr32(sci + 0x0C, words(ancestors))
            wr32(sci + 0x34, counts)
            wr32(sci + 0x38, cString(name))
            wr32(sci + 0x3C, dataSize)
            wr32(sci + 0x44, flagBlock)
            wr32(sci + 0x4C, cString(names.joined(separator: "\0")))
            wr32(sci + 0x50, g.isEmpty ? 0 : halves(g))
            wr32(sci + 0x54, t.isEmpty ? 0 : halves(t))
            wr32(cds + 4, sci)
            return cds
        }

        /// Call a SOM export as a PowerPC caller does.
        @discardableResult
        func call(_ name: String, _ args: [UInt32] = []) -> UInt32 {
            guard let fn = cfm_export_fn(name) else {
                Issue.record("\(name) is not exported")
                return 0
            }
            var a = args
            return ppc_call(cfm_native_tvector(fn, name), &a, Int32(a.count))
        }

        /// Call through a method or data token.
        @discardableResult
        func through(_ token: UInt32, _ args: [UInt32]) -> UInt32 {
            var a = args
            return ppc_call(token, &a, Int32(a.count))
        }

        func plugin(_ name: String) -> UInt32 {
            let acp = ppc_data_export("AbstractCMPluginClassData")
            return dtsClass(name, ancestors: [acp], names: ["Initialize", "ExamineContext", "HandleSelection", "PostMenuCleanup"],
                            intro: [nil, nil, nil, nil], groups: [(0, [0, 1, 2, 3])],
                            procs: [native(somInitialize, "T::Initialize"), native(somExamine, "T::ExamineContext"),
                                    native(somHandle, "T::HandleSelection"), native(somCleanup, "T::PostMenuCleanup")],
                            mapped: [(0, 0, 0), (0, 1, 1), (0, 2, 2), (0, 3, 3)], dataSize: 4)
        }

        /// A plug-in class made as its fragment's init routine makes it
        /// (somNewClassByTT), then by name as the Contextual Menu Manager
        /// makes it; AbstractCMPlugin's tokens reach its overrides, and its
        /// ClassData has its tokens and data token.
        @Test func aPluginClassIsBuiltAndCalled() {
            let acp = ppc_data_export("AbstractCMPluginClassData")
            #expect(acp != 0 && rd32(acp + 0x18) != 0)
            let cds = plugin("TestPlugin")
            let cls = call("somNewClassByTT", [cds])
            #expect(cls != 0)
            #expect(rd32(cds + 8) != 0)
            for i in 0..<4 { #expect(rd32(cds + 0x18 + 4 * UInt32(i)) == rd32(acp + 0x18 + 4 * UInt32(i))) }
            let name = cString("TestPlugin")
            let obj = call("somNewObjectByName", [name, 0, 0])
            #expect(obj != 0)
            let ev = call("somGetGlobalEnvironment")
            #expect(through(rd32(acp + 0x18), [obj, ev, 0x1234]) == 0)
            #expect(somLog == ["Initialize a file"])
            // The data token gives the object's own part, after its table.
            let part = through(rd32(cds + 8), [obj])
            #expect(part > obj && part < obj + 32)
            #expect(call("somDataResolve", [obj, rd32(cds + 8)]) == part)
            // SOMObject's methods through SOMObjectClassData's tokens.
            let so = ppc_data_export("SOMObjectClassData")
            let className = through(rd32(so + 0x18 + 4 * 8), [obj])
            #expect(className != 0 && rd8(className) == UInt8(ascii: "T"))
            #expect(through(rd32(so + 0x18 + 4 * 7), [obj]) == cls) // somGetClass
            #expect(call("somIsObj", [obj]) != 0)
            through(rd32(so + 0x2C), [obj]) // somFree, as the Manager frees a plug-in
            #expect(call("somIsObj", [obj]) == 0)
        }

        /// A method introduced by one class and overridden by its subclass:
        /// the introducer's token gives each instance its class's routine;
        /// the subclass's own ClassData slot is the same token; the parts
        /// of each class are apart; somResolve, somIsA and somRespondsTo.
        @Test func overridesReachThroughTheIntroducersToken() {
            let so = ppc_data_export("SOMObjectClassData")
            let a = dtsClass("ClassA", ancestors: [so], names: ["Hello", "Abstract"],
                             intro: [native(somHelloA, "A::Hello"), 0], groups: [], procs: [], mapped: [], dataSize: 8)
            let b = dtsClass("ClassB", ancestors: [a], names: ["Hello"], intro: [nil], groups: [(0, [0])],
                             procs: [native(somHelloB, "B::Hello")], mapped: [(0, 0, 0)], dataSize: 4)
            let ca = call("somNewClassByTT", [a]), cb = call("somNewClassByTT", [b])
            #expect(ca != 0 && cb != 0)
            let oa = call("somNewObjectInstance", [a, 0, 0]), ob = call("somNewObjectInstance", [b, 0, 0])
            #expect(oa != 0 && ob != 0)
            let hello = rd32(a + 0x18)
            #expect(rd32(b + 0x18) == hello)
            #expect(through(hello, [oa]) == 1)
            #expect(through(hello, [ob]) == 2)
            #expect(rd32(call("somResolve", [ob, hello])) == rd32(native(somHelloB, "B::Hello")))
            #expect(through(rd32(a + 0x1C), [oa]) == 0) // abstract: nothing to call
            let pa = through(rd32(a + 8), [ob]), pb = through(rd32(b + 8), [ob])
            #expect(pa != 0 && pb >= pa + 8)
            let so18 = so + 0x18
            #expect(through(rd32(so18 + 4 * 10), [ob, ca]) != 0) // somIsA
            #expect(through(rd32(so18 + 4 * 10), [oa, cb]) == 0)
            #expect(through(rd32(so18 + 4 * 12), [ob, cb]) != 0) // somIsInstanceOf
            let id = call("somIdFromString", [cString("Hello")])
            #expect(through(rd32(so18 + 4 * 11), [oa, id]) != 0) // somRespondsTo
            #expect(through(rd32(so18 + 4 * 11), [oa, call("somIdFromString", [cString("Nope")])]) == 0)
            // SOMClass's: the instance size, and a new instance from the class object.
            let sc = ppc_data_export("SOMClassClassData") + 0x18
            #expect(through(rd32(sc + 4 * 10), [cb]) >= 16)
            let oc = through(rd32(sc), [cb]) // somNew
            #expect(through(hello, [oc]) == 2)
        }

        /// A C++ constructor overrides SOMObject's somInit (an ancestor of
        /// the class's own after its parents) and a destructor somUninit:
        /// they run base first, and destructors derived first, at somFree.
        @Test func constructorsAndDestructors() {
            let so = ppc_data_export("SOMObjectClassData")
            let a = dtsClass("CtorA", ancestors: [so], names: ["CtorA", "~CtorA"], intro: [nil, nil],
                             groups: [(0, [0, 1])], procs: [native(somCtorA, "A::ctor"), native(somDtorA, "A::dtor")],
                             mapped: [])
            let b = dtsClass("CtorB", ancestors: [a, so], names: ["CtorB", "~CtorB"], intro: [nil, nil],
                             groups: [(1, [0, 1])], procs: [native(somCtorB, "B::ctor"), native(somDtorB, "B::dtor")],
                             mapped: [])
            let ob = call("somNewObjectInstance", [b, 0, 0])
            #expect(somLog == ["ctor A", "ctor B"])
            somLog = []
            call("somReleaseObjectReference", [ob]) // the last reference: freed
            #expect(somLog == ["dtor B", "dtor A"])
            #expect(call("somIsObj", [ob]) == 0)
        }

        /// The older compiler's form: no names of its own, the overrides
        /// in the groups alone.
        @Test func overridesWithoutNames() {
            let acp = ppc_data_export("AbstractCMPluginClassData")
            let cds = dtsClass("Unnamed", ancestors: [acp], names: [], intro: [], groups: [(0, [0, 1, 2, 3])],
                               procs: [native(somInitialize, "U::Initialize"), native(somExamine, "U::ExamineContext"),
                                       native(somHandle, "U::HandleSelection"), native(somCleanup, "U::PostMenuCleanup")],
                               mapped: [], dataSize: 0x400)
            let obj = call("somNewObjectInstance", [cds, 0, 0])
            #expect(obj != 0)
            #expect(through(rd32(acp + 0x18), [obj, call("somGetGlobalEnvironment"), 0]) == 0)
            #expect(somLog == ["Initialize none"])
        }

        // ---- A plug-in file in the Contextual Menu Items folder ----

        func be32(_ v: UInt32) -> [UInt8] { [UInt8(v >> 24), UInt8((v >> 16) & 0xFF), UInt8((v >> 8) & 0xFF), UInt8(v & 0xFF)] }
        func be16(_ v: UInt16) -> [UInt8] { [UInt8(v >> 8), UInt8(v & 0xFF)] }

        enum Word { case plain(UInt32), code(UInt32), data(UInt32), imported(Int) }

        /// A PEF container: code, data words relocated as marked, imports
        /// from several libraries (class 1 data, 2 code), an init routine.
        func container(code: [UInt32], data: [Word], imports: [(lib: String, name: String, data: Bool)],
                       initAt: UInt32) -> [UInt8] {
            var relocs: [UInt16] = []
            var skip = 0
            func flush() {
                while skip > 0 {
                    let n = min(skip, 4096)
                    relocs.append(0x8000 | UInt16(n - 1))
                    skip -= n
                }
            }
            var dataBytes: [UInt8] = []
            for w in data {
                switch w {
                case .plain(let v): dataBytes += be32(v); skip += 4
                case .code(let v): flush(); dataBytes += be32(v); relocs.append(0x4000)
                case .data(let v): flush(); dataBytes += be32(v); relocs.append(0x4200)
                case .imported(let i): flush(); dataBytes += be32(0); relocs.append(0x6000 | UInt16(i))
                }
            }
            var strings: [UInt8] = []
            var libs: [(String, Int, Int)] = []
            for (i, imp) in imports.enumerated() where libs.last?.0 != imp.lib {
                let count = imports[i...].prefix { $0.lib == imp.lib }.count
                libs.append((imp.lib, i, count))
            }
            var libEntries: [UInt8] = []
            for (name, first, count) in libs {
                libEntries += be32(UInt32(strings.count)) + be32(0) + be32(0) + be32(UInt32(count)) + be32(UInt32(first))
                libEntries += [0, 0] + be16(0)
                strings += Array(name.utf8) + [0]
            }
            var symbols: [UInt8] = []
            for imp in imports {
                symbols += be32((imp.data ? 1 : 2) << 24 | UInt32(strings.count))
                strings += Array(imp.name.utf8) + [0]
            }
            let relocHeadOff = UInt32(56 + libEntries.count + symbols.count)
            let relocInstrOff = relocHeadOff + 12
            let stringsOff = relocInstrOff + UInt32(2 * relocs.count)
            let hashOff = (stringsOff + UInt32(strings.count) + 3) & ~3
            var loader = be32(UInt32(bitPattern: -1)) + be32(0) + be32(1) + be32(initAt)
            loader += be32(UInt32(bitPattern: -1)) + be32(0)
            loader += be32(UInt32(libs.count)) + be32(UInt32(imports.count)) + be32(1) + be32(relocInstrOff) + be32(stringsOff)
            loader += be32(hashOff) + be32(0) + be32(0)
            loader += libEntries + symbols
            loader += be16(1) + be16(0) + be32(UInt32(relocs.count)) + be32(0)
            loader += relocs.flatMap { be16($0) }
            loader += strings
            while loader.count < Int(hashOff) { loader.append(0) }
            loader += be32(0)
            let codeBytes = code.flatMap { be32($0) }
            let codeOff = UInt32(40 + 3 * 28), dataOff = codeOff + UInt32(codeBytes.count)
            let loaderOff = dataOff + UInt32(dataBytes.count)
            var pef = Array("Joy!peffpwpc".utf8) + be32(1) + be32(0) + be32(0) + be32(0) + be32(0) + be16(3) + be16(2) + be32(0)
            let cn = UInt32(codeBytes.count), dn = UInt32(dataBytes.count)
            pef += be32(UInt32(bitPattern: -1)) + be32(0) + be32(cn) + be32(cn) + be32(cn) + be32(codeOff) + [0, 1, 4, 0]
            pef += be32(UInt32(bitPattern: -1)) + be32(0) + be32(dn) + be32(dn) + be32(dn) + be32(dataOff) + [1, 1, 4, 0]
            pef += be32(UInt32(bitPattern: -1)) + be32(0) + be32(0) + be32(0) + be32(UInt32(loader.count))
            pef += be32(loaderOff) + [4, 1, 0, 0]
            return pef + codeBytes + dataBytes + loader
        }

        /// A plug-in file: its class "FilePlugin" made by its init routine
        /// (somNewClassByTT), its four methods stubs that go on to the
        /// routines whose vectors are at `routines` (four words).
        func pluginFile(_ path: String, routines: UInt32) {
            var code: [UInt32] = [
                0x7C08_02A6, 0x9001_0008, 0x9421_FFC0,  // mflr r0; stw r0,8(r1); stwu r1,-64(r1)
                0x3862_0000,                            // addi r3,r2,ClassData (patched below)
                0x8182_0000, 0x800C_0000, 0x9041_0014,  // lwz r12,0(r2); lwz r0,0(r12); stw r2,20(r1)
                0x7C09_03A6, 0x804C_0004, 0x4E80_0421,  // mtctr r0; lwz r2,4(r12); bctrl
                0x8041_0014, 0x3821_0040, 0x8001_0008,  // lwz r2,20(r1); addi r1,r1,64; lwz r0,8(r1)
                0x7C08_03A6, 0x3860_0000, 0x4E80_0020,  // mtlr r0; li r3,0; blr
            ]
            var stubs: [UInt32] = []
            for i in 0..<4 {
                stubs.append(UInt32(code.count * 4))
                let at = routines + 4 * UInt32(i)
                code += [0x3D80_0000 | (at >> 16), 0x618C_0000 | (at & 0xFFFF), // lis r12; ori r12
                         0x818C_0000, 0x800C_0000, 0x804C_0004,                // lwz r12,0(r12); lwz r0,0(r12); lwz r2,4(r12)
                         0x7C09_03A6, 0x4E80_0420]                              // mtctr r0; bctr
            }
            // Data: [0] somNewClassByTT, [4] AbstractCMPluginClassData (the
            // ancestors' list), [8] the init routine's vector, [16] the
            // stubs' vectors, then the procedures' list, the ClassData, the
            // static information and what it points to.
            var d: [Word] = [.imported(0), .imported(1), .code(0), .data(0)]
            for s in stubs { d += [.code(s), .data(0)] }
            let procs = UInt32(d.count * 4)
            for i in 0..<4 { d.append(.data(16 + 8 * UInt32(i))) }
            let cds = UInt32(d.count * 4)
            let sciAt = cds + 0x28
            d += [.plain(0), .data(sciAt), .plain(0), .plain(0), .plain(0), .plain(0)] + Array(repeating: .plain(0), count: 4)
            let after = sciAt + 0x5C
            let counts = after, name = counts + 24, flags = name + 12, names = flags + 4
            let nameBytes = Array("Initialize\0ExamineContext\0HandleSelection\0PostMenuCleanup\0".utf8)
            let groups = names + UInt32((nameBytes.count + 3) & ~3), triples = groups + 12
            var sci: [Word] = Array(repeating: .plain(0), count: 0x5C / 4)
            sci[0] = .plain(70); sci[1] = .data(cds); sci[2] = .data(procs); sci[3] = .data(4)
            sci[0x34 / 4] = .data(counts); sci[0x38 / 4] = .data(name); sci[0x3C / 4] = .plain(4)
            sci[0x44 / 4] = .data(flags); sci[0x4C / 4] = .data(names); sci[0x50 / 4] = .data(groups)
            sci[0x54 / 4] = .data(triples)
            d += sci
            d += [.plain(0), .plain(0), .plain(1), .plain(0x0002_0004), .plain(0x0001_0000), .plain(0x0001_0004)]
            func text(_ b: [UInt8]) -> [Word] {
                var p = b
                while p.count % 4 != 0 { p.append(0) }
                return stride(from: 0, to: p.count, by: 4).map { .plain(UInt32(p[$0]) << 24 | UInt32(p[$0 + 1]) << 16 | UInt32(p[$0 + 2]) << 8 | UInt32(p[$0 + 3])) }
            }
            d += text(Array("FilePlugin".utf8) + [0, 0])
            d += [.plain(0x3333_0000)]
            d += text(nameBytes)
            d += [.plain(0x0000_0004), .plain(0x0000_0001), .plain(0x0002_0003)]
            d += [.plain(0), .plain(0), .plain(0x0001_0001), .plain(0x0000_0002), .plain(0x0002_0000), .plain(0x0003_0003)]
            code[3] |= cds
            let pef = container(code: code, data: d,
                                imports: [("SOM", "somNewClassByTT", false), ("AbstractCMPlugin", "AbstractCMPluginClassData", true)],
                                initAt: 8)
            // 'cfrg' 0: one library, the class's name.
            var member = Array("pwpc".utf8) + [0, 0, 0, 0] + be32(0) + be32(0) + be32(0) + be16(0) + [0, 1]
            member += be32(0) + be32(0) + be32(0) + be32(0)
            let cname = "FilePlugin"
            let size = (member.count + 2 + 1 + cname.utf8.count + 3) & ~3
            member += be16(UInt16(size)) + [UInt8(cname.utf8.count)] + Array(cname.utf8)
            while member.count < size { member.append(0) }
            let cfrg = be32(0) + be32(0) + be32(1) + be32(0) + be32(0) + be32(0) + be32(0) + be32(1) + member
            var fork = buildFork([TestResource(type: "cfrg", id: 0, data: cfrg)])
            var data = pef
            var f = mac_file()
            var err = [CChar](repeating: 0, count: 256)
            data.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = $0.count }
            fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
            withUnsafeMutableBytes(of: &f.finder_info) { $0.copyBytes(from: Array("cmpicmnu".utf8)) }
            f.has_finder_info = true
            #expect(appledouble_write(path, &f, &err, err.count))
        }

        /// A plug-in in the Contextual Menu Items folder is loaded as a
        /// contextual menu first comes up and told its file; it examines
        /// the selection; its command and its submenu follow the program's
        /// items under a line; the chosen command is its to carry out (the
        /// program told nothing was chosen); it cleans up; and the
        /// program's menu is as it was.
        @Test func aPluginInTheFolderAddsItsCommands() {
            let folder = testSystemFolder + "/Contextual Menu Items"
            try? FileManager.default.createDirectory(atPath: folder, withIntermediateDirectories: true)
            let path = folder + "/Test Plug-in"
            defer {
                try? FileManager.default.removeItem(atPath: path)
                try? FileManager.default.removeItem(atPath: folder + "/._Test Plug-in")
            }
            let routines = words([native(somInitialize, "F::Initialize"), native(somExamine, "F::ExamineContext"),
                                  native(somHandle, "F::HandleSelection"), native(somCleanup, "F::PostMenuCleanup")])
            pluginFile(path, routines: routines)
            let title = tb_NewPtr(256, false, true)
            guestPString("Ctx", at: title)
            let m = tb_NewMenu(310, title)
            guestPString("Cut;Copy;Paste", at: title)
            tb_AppendMenu(m, title)
            // The selection: some text.
            let sel = tb_NewPtr(8, false, true)
            guestPString("x", at: title)
            _ = tb_AECreateDesc(somFourCC("TEXT"), title + 1, 1, sel)

            #expect(cm_plugins_add(m, sel) == 3)
            #expect(cm_plugins_count() == 1)
            #expect(somLog == ["Initialize a file", "Examine timed"])
            #expect(tb_CountMItems(m) == 6)
            tb_GetMenuItemText(m, 5, title)
            #expect(pstring(at: title) == "Plug Item")
            tb_GetMenuItemText(m, 6, title)
            #expect(pstring(at: title) == "More")
            let id = tb_NewPtr(2, false, true)
            _ = tb_GetMenuItemHierarchicalID(m, 6, id)
            let sub = tb_GetMenuHandle(Int16(bitPattern: rd16(id)))
            #expect(sub != 0 && tb_CountMItems(sub) == 1)
            somLog = []
            #expect(cm_plugins_done(m, 310 << 16 | 5, sel))
            #expect(somLog == ["Handle 7", "Cleanup"])
            #expect(tb_CountMItems(m) == 3)
            #expect(tb_GetMenuHandle(Int16(bitPattern: rd16(id))) == 0)

            // From the submenu; and nothing chosen.
            somLog = []
            #expect(cm_plugins_add(m, sel) == 3)
            _ = tb_GetMenuItemHierarchicalID(m, 6, id)
            #expect(cm_plugins_done(m, UInt32(rd16(id)) << 16 | 1, sel))
            #expect(somLog == ["Examine timed", "Handle 8", "Cleanup"])
            somLog = []
            let type = tb_NewPtr(4, false, true), mid = tb_NewPtr(2, false, true), item = tb_NewPtr(2, false, true)
            machine_post_mouse(10, 10, -1) // outside the menu
            #expect(tb_ContextualMenuSelect(m, 100 << 16 | 100, 0, 0, 0, sel, type, mid, item) == -128)
            #expect(somLog == ["Examine timed", "Cleanup"])
            #expect(tb_CountMItems(m) == 3)
        }
    }
}

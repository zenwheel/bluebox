import CCore
import CPU68K
import Foundation
import ForkStore
import Testing
import Toolbox

/// Our own AppleScript (M14) writing compiled scripts: OSAStore and an
/// applet saving its properties when it quits.  The scripts are built here
/// in the shape AppleScript 1.1-1.4 gives them (what the corpus's applets
/// hold): objects numbered as their references are written, positive for
/// what can be shared and negative for the rest, lists as a count and a
/// block of items, records as chains of bindings, AppleScript's trailer.
extension BlueBox {
    @Suite struct AppleScriptStore {
        typealias AS = BlueBox.AppleScript

        indirect enum R {
            case null
            case int(Int)
            case real(Double)
            case text(String)
            case ident(String)
            case const4(String)
            case bool(Bool)
            case event(String, String)
            case code([UInt8])
            case block(Int, [R])
            case pointers([R])
            case emptyPair                    // an empty list cell (a handler's)
            case list([R])
            case record([(R, R)])
            case date(Int64)
        }

        final class Writer {
            var out: [UInt8] = Array("FasdUAS 1.101.10".utf8)
            var pos = 1, neg = -1

            static func positive(_ v: R) -> Bool {
                switch v {
                case .real, .text, .block, .pointers, .list, .date: return true
                case .record(let p): return !p.isEmpty
                default: return false
                }
            }

            func number(_ v: R) -> Int {
                if Self.positive(v) {
                    defer { pos += 1 }
                    return pos
                }
                defer { neg -= 1 }
                return neg
            }

            func header(_ index: Int, _ ref: Int, _ size: Int) {
                out += [UInt8(index)] + be16(ref & 0xFFFF) + be16(size & 0xFFFF)
            }

            func kids(_ items: [R]) {
                let refs = items.map { number($0) }
                for r in refs { out += be16(r & 0xFFFF) }
                for (item, r) in zip(items, refs) { emit(item, r) }
            }

            func emit(_ v: R, _ ref: Int) {
                switch v {
                case .null: header(1, ref, 0)
                case .int(let n):
                    if n >= -32768 && n <= 32767 {
                        header(3, ref, n)
                    } else {
                        header(7, ref, 4)
                        out += be32(UInt32(bitPattern: Int32(n)))
                    }
                case .real(let d):
                    header(8, ref, 8)
                    out += be32(UInt32(d.bitPattern >> 32)) + be32(UInt32(d.bitPattern & 0xFFFF_FFFF))
                case .text(let s):
                    let b = Array(s.utf8)
                    header(12, ref, 6 + b.count)
                    out += be16(b.count) + b + [0, 2, 0, 0]
                case .ident(let s):
                    let b = Array(s.utf8), low = Array(s.lowercased().utf8)
                    let written = low == b ? [] : b
                    header(11, ref, 4 + b.count + written.count)
                    out += [0x30] + be16(low.count) + low + be16(written.count) + written
                case .const4(let s):
                    header(10, ref, 4)
                    out += [10] + be32(fourCC(s))
                case .bool(let b):
                    header(10, ref, 8)
                    out += [11] + be32(fourCC("boov")) + be32(fourCC(b ? "true" : "fals"))
                case .event(let c, let i):
                    header(10, ref, 24)
                    out += [46] + be32(fourCC(c)) + be32(fourCC(i)) + be32(0) + be32(0) + be32(0) + be32(0)
                case .code(let b):
                    header(17, ref, b.count)
                    out += b
                case .block(let t, let items):
                    header(14, ref, items.count)
                    out += [UInt8(t)]
                    kids(items)
                case .pointers(let items):
                    header(16, ref, items.count)
                    kids(items)
                case .emptyPair:
                    header(2, ref, 0)
                case .list(let items):
                    header(14, ref, 2)
                    out += [4]
                    kids([.int(items.count), items.isEmpty ? .null : .block(0, items)])
                case .record(let pairs):
                    guard let (k, val) = pairs.first else {
                        header(6, ref, 0)
                        return
                    }
                    header(6, ref, 3)
                    kids([k, val, .record(Array(pairs.dropFirst()))])
                case .date(let secs):
                    header(15, ref, 16)
                    out += [13] + Array("ldt ".utf8) + be32(0)
                        + be32(UInt32(truncatingIfNeeded: secs >> 32)) + be32(UInt32(truncatingIfNeeded: secs))
                }
            }
        }

        static func handler(_ name: R, locals: [String], literals: [R], code: [UInt8]) -> R {
            .block(16, [name, .null, .null, .emptyPair, .pointers(locals.map { .ident($0) }), .pointers(literals),
                        .code(code)])
        }

        /// A script: its properties and handlers, as AppleScript writes it.
        static func script(_ props: [(R, R)]) -> [UInt8] {
            let w = Writer()
            w.emit(.block(15, [.null, .null, .block(15, []),
                               .pointers([.null, .pointers(props.map { $0.0 })] + props.map { $0.1 })]), 0)
            return trailed(w.out)
        }

        /// AppleScript's trailer after the objects: a pad byte first when
        /// they are odd, so the whole is even, and its length counting it.
        static func trailed(_ out: [UInt8]) -> [UInt8] {
            let odd = out.count % 2 == 1
            return out + (odd ? [0] : []) + Array("ascr".utf8) + [0, 1, 0, odd ? 13 : 12, 0xFA, 0xDE, 0xDE, 0xAD]
        }

        static let run: R = .event("aevt", "oapp")
        static let popGlobal: UInt8 = 0xD0

        /// The run handler: set score to score + 1, set flag to true, set
        /// items to {1, 2, "three", 3.5, 70000}, set newg to "hi" (a global
        /// the script makes), and return the score.
        static func runHandler() -> R {
            let a = AS.Asm()
            a.op(AS.pushGlobal | 0, AS.push1, 0x1E, AS.getData, Self.popGlobal | 0)
            a.op(AS.pushLit | 1, AS.getData, popGlobal | 2)
            a.op(AS.push1, AS.push2, AS.pushLit | 3, AS.pushLit | 4, AS.pushLit | 5, AS.pushLit | 6, AS.makeVector)
            a.op(AS.getData, popGlobal | 7)
            a.op(AS.pushLit | 8, AS.getData, popGlobal | 9)
            a.op(AS.pushGlobal | 0, AS.ret)
            let lits: [R] = [.ident("score"), .bool(true), .ident("flag"), .text("three"), .real(3.5), .int(70000),
                             .int(5), .ident("items"), .text("hi"), .ident("newg")]
            return handler(run, locals: [], literals: lits, code: a.done())
        }

        static func props(score: Int, flag: Bool, items: [R], newg: Bool) -> [(R, R)] {
            var p: [(R, R)] = [
                (.ident("score"), .int(score)),
                (.ident("name"), .text("Ann")),
                (.ident("flag"), .bool(flag)),
                (.ident("items"), .list(items)),
                (.ident("rec"), .record([(.const4("pnam"), .text("x")), (.ident("lbl"), .int(2))])),
                (.ident("when"), .date(3_000_000_000)),
                (.ident("empty"), .list([])),
                (run, runHandler()),
            ]
            if newg { p.append((.ident("newg"), .text("hi"))) }
            return p
        }

        static let before = script(props(score: 5, flag: false, items: [.int(1), .text("two")], newg: false))
        static let after = script(props(score: 6, flag: true,
                                        items: [.int(1), .int(2), .text("three"), .real(3.5), .int(70000)],
                                        newg: true))

        func load(_ data: [UInt8]) -> UInt32 {
            var id: UInt32 = 0
            let err = data.withUnsafeBufferPointer { as_load_script($0.baseAddress, $0.count, &id) }
            #expect(err == 0)
            return id
        }

        func store(_ id: UInt32) -> (data: [UInt8], changed: Bool) {
            var p: UnsafeMutablePointer<UInt8>? = nil
            var len = 0
            var changed = false
            #expect(as_store_script(id, &p, &len, &changed) == 0)
            defer { bb_free(p) }
            return (p.map { Array(UnsafeBufferPointer(start: $0, count: len)) } ?? [], changed)
        }

        func display(_ id: UInt32) -> String {
            var buf = [CChar](repeating: 0, count: 1024)
            _ = as_display(id, &buf, buf.count)
            return String(cString: buf)
        }

        func prepare() {
            launchTestApp()
            machine_set_script_dialog_handler(nil, nil)
        }

        /// The data built here is what the writer writes, unchanged: the
        /// same bytes, and in AppleScript's own numbering.
        @Test func unchangedScriptIsStoredByteForByte() {
            prepare()
            #expect(Self.before.withUnsafeBufferPointer { as_fasdump_check($0.baseAddress, $0.count) })
            #expect(Self.after.withUnsafeBufferPointer { as_fasdump_check($0.baseAddress, $0.count) })
            let id = load(Self.before)
            defer { as_dispose(id) }
            let s = store(id)
            #expect(!s.changed)
            #expect(s.data == Self.before)
            #expect(!as_script_modified(id))
        }

        /// Running the script changes properties and makes a global; the
        /// stored script is the one AppleScript would write with those
        /// values, byte for byte, and it loads and runs on from them.
        @Test func changedPropertiesAreWrittenAndPersist() {
            prepare()
            let id = load(Self.before)
            defer { as_dispose(id) }
            var r: UInt32 = 0
            #expect(as_run_script(id, &r) == 0)
            #expect(display(r) == "6")
            as_dispose(r)
            #expect(as_script_modified(id))
            let s = store(id)
            #expect(s.changed)
            #expect(s.data == Self.after)
            #expect(!as_script_modified(id))       // stored: its own data now
            let twice = store(id)
            #expect(!twice.changed && twice.data == Self.after)

            // Loaded again, the values are there and the next run counts on.
            let again = load(s.data)
            defer { as_dispose(again) }
            var v: UInt32 = 0
            for (name, shown) in [("items", "{1, 2, \"three\", 3.5, 70000}"), ("flag", "true"), ("newg", "\"hi\""),
                                  ("name", "\"Ann\""), ("empty", "{}")] {
                let n = Array(name.utf8)
                #expect(n.withUnsafeBufferPointer { as_context_get(again, $0.baseAddress, n.count, false, &v) } == 0)
                #expect(display(v) == shown)
                as_dispose(v)
            }
            #expect(as_run_script(again, &r) == 0)
            #expect(display(r) == "7")
            as_dispose(r)
            // Stored again: only the score differs from the first store.
            let third = store(again)
            #expect(third.changed && third.data.count == s.data.count)
            #expect(zip(third.data, s.data).filter { $0 != $1 }.count == 1)
        }

        /// OSAStore through the component: the script as it is now; a
        /// script value (a result) stored and loaded back; and
        /// OSAGetScriptInfo's kOSAScriptIsModified.
        @Test func osaStoreAndLoadRoundTrip() {
            prepare()
            let q = QTTune()
            q.install()
            let ci = q.call([0x7021, 0xA82A], [fourCC("osa "), fourCC("ascr")])   // OpenDefaultComponent
            #expect(ci != 0)
            let desc = tb_NewPtr(8, false, true), out = tb_NewPtr(8, false, true), idp = tb_NewPtr(4, false, true)
            let buf = q.guestBytes(Self.before)
            #expect(tb_AECreateDesc(Int32(bitPattern: fourCC("scpt")), buf, Int32(Self.before.count), desc) == 0)
            #expect(q.component(ci, 1, [desc, 0, idp]) == 0)                               // OSALoad
            let script = rd32(idp)
            func stored() -> [UInt8] {
                #expect(q.component(ci, 2, [script, fourCC("scpt"), 0, out]) == 0)        // OSAStore
                let h = rd32(out + 4)
                return (0..<Int(tb_GetHandleSize(h))).map { rd8(rd32(h) + UInt32($0)) }
            }
            func modified() -> UInt32 {
                #expect(q.component(ci, 8, [script, fourCC("modi"), idp]) == 0)           // OSAGetScriptInfo
                return rd32(idp)
            }
            #expect(stored() == Self.before)
            #expect(modified() == 0)
            #expect(q.component(ci, 3, [script, 0, 0, idp]) == 0)                          // OSAExecute
            let result = rd32(idp)
            #expect(modified() == 1)
            #expect(stored() == Self.after)
            #expect(modified() == 0)

            // A value: stored on its own, loaded back as the same value.
            #expect(q.component(ci, 2, [result, fourCC("scpt"), 0, out]) == 0)
            #expect(q.component(ci, 1, [out, 0, idp]) == 0)
            let back = rd32(idp)
            #expect(display(back) == "6")
            #expect(q.component(ci, 8, [back, fourCC("valu"), idp]) == 0)
            #expect(rd32(idp) == 1)
            // A list, a record and text as values of their own.
            for (v, shown) in [(R.list([.int(1), .text("a"), .list([])]), "{1, \"a\", {}}"),
                               (R.record([(.ident("k"), .real(2.5))]), "{k:2.5}"),
                               (R.text("Blue Box"), "\"Blue Box\"")] {
                let w = Writer()
                w.emit(v, 0)
                let data = Self.trailed(w.out)
                let id = load(data)
                #expect(display(id) == shown)
                let s = store(id)
                #expect(s.data == data)             // our writer writes it as built here
                as_dispose(id)
            }
            _ = q.component(ci, 6, [result])                                               // OSADispose
            _ = q.component(ci, 6, [script])
        }

        /// The applet shell writes the script back into the applet when it
        /// quits, with what the run changed; a locked applet keeps its own.
        @Test func appletSavesItsPropertiesWhenItQuits() {
            func runApplet(locked: Bool) -> [UInt8] {
                let dir = launchTestApp([TestResource(type: "scpt", id: 128, data: Self.before)])
                let path = dir.appendingPathComponent("Test App").path
                let files = [path, dir.appendingPathComponent("._Test App").path]
                    .filter { FileManager.default.fileExists(atPath: $0) }
                #if canImport(Darwin)
                if locked {
                    for f in files { try? FileManager.default.setAttributes([.immutable: true], ofItemAtPath: f) }
                }
                defer {
                    for f in files { try? FileManager.default.setAttributes([.immutable: false], ofItemAtPath: f) }
                }
                #else
                _ = files
                if locked { #expect(fork_set_locked(path, true)) } // the lock in its sidecar
                defer { fork_set_locked(path, false) }
                #endif
                machine_set_script_dialog_handler(nil, nil)
                let q = QTTune()
                q.install()
                let ci = q.call([0x7021, 0xA82A], [fourCC("aplt"), fourCC("scpt")])   // OpenDefaultComponent
                #expect(ci != 0)
                machine_set_instruction_limit(machine_instruction_count() + 50_000_000)
                defer { machine_set_instruction_limit(0) }
                #expect(q.component(ci, 1, []) == 0)                                     // run the applet
                #expect(!g_cpu!.pointee.halted)
                var mf = mac_file()
                var err = [CChar](repeating: 0, count: 256)
                #expect(appledouble_read(path, &mf, &err, err.count))
                defer { mac_file_free(&mf) }
                var idx = rsrc_index()
                #expect(rsrc_parse(mf.rsrc, mf.rsrc_len, &idx, &err, err.count))
                defer { rsrc_index_free(&idx) }
                for i in 0..<idx.count {
                    var e = idx.entries[i]
                    if e.type == fourCC("scpt") && e.id == 128, let d = rsrc_data(mf.rsrc, &idx, &e) {
                        return Array(UnsafeBufferPointer(start: d, count: Int(e.data_len)))
                    }
                }
                return []
            }
            #expect(runApplet(locked: false) == Self.after)
            #expect(runApplet(locked: true) == Self.before)
        }

        /// A stay-open applet's File menu Quit runs its quit handler, which
        /// counts and continues the quit; what it counted is saved.
        @Test func appletQuitMenuRunsTheQuitHandler() {
            func applet(score: Int) -> [UInt8] {
                let r = AS.Asm()
                r.op(AS.pushLit | 0, AS.ret)
                let q = AS.Asm()
                q.op(AS.pushGlobal | 0, AS.push1, 0x1E, AS.getData, Self.popGlobal | 0)
                q.op(AS.pushMe, AS.push0, 0x10); q.word(1)                   // continue quit
                q.op(AS.pushGlobal | 0, AS.ret)
                let quit: R = .event("aevt", "quit")
                return Self.script([(.ident("score"), .int(score)),
                                    (Self.run, Self.handler(Self.run, locals: [], literals: [.text("hi")],
                                                            code: r.done())),
                                    (quit, Self.handler(quit, locals: [], literals: [.ident("score"), quit],
                                                        code: q.done()))])
            }
            let dir = launchTestApp([TestResource(type: "scpt", id: 128, data: applet(score: 5)),
                                     TestResource(type: "pref", id: 128, data: be16(1))]) // stay open
            machine_set_script_dialog_handler(nil, nil)
            let q = QTTune()
            q.install()
            let ci = q.call([0x7021, 0xA82A], [fourCC("aplt"), fourCC("scpt")])
            #expect(ci != 0)
            machine_choose_menu(129, 1)                                              // File: Quit
            machine_set_instruction_limit(machine_instruction_count() + 50_000_000)
            defer { machine_set_instruction_limit(0) }
            #expect(q.component(ci, 1, []) == 0)
            #expect(!g_cpu!.pointee.halted)
            var mf = mac_file()
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_read(dir.appendingPathComponent("Test App").path, &mf, &err, err.count))
            defer { mac_file_free(&mf) }
            var idx = rsrc_index()
            #expect(rsrc_parse(mf.rsrc, mf.rsrc_len, &idx, &err, err.count))
            defer { rsrc_index_free(&idx) }
            var saved: [UInt8] = []
            for i in 0..<idx.count {
                var e = idx.entries[i]
                if e.type == fourCC("scpt") && e.id == 128, let d = rsrc_data(mf.rsrc, &idx, &e) {
                    saved = Array(UnsafeBufferPointer(start: d, count: Int(e.data_len)))
                }
            }
            #expect(saved == applet(score: 6))
        }

        /// BLUEBOX_SCPT_DIR: a folder of compiled scripts (the corpus's
        /// 'scpt' resources, extracted): each is read and written again
        /// unchanged, and AppleScript 1.1-1.4's come out the same bytes.
        @Test func corpusScriptsWriteBackTheSame() throws {
            guard let dir = ProcessInfo.processInfo.environment["BLUEBOX_SCPT_DIR"] else { return }
            prepare()
            var same = 0, other = [String](), rebuilt = 0, notRebuilt = [String]()
            for name in try FileManager.default.contentsOfDirectory(atPath: dir) where name.hasSuffix(".scpt") {
                let data = [UInt8](try Data(contentsOf: URL(fileURLWithPath: dir).appendingPathComponent(name)))
                if data.withUnsafeBufferPointer({ as_fasdump_check($0.baseAddress, $0.count) }) {
                    same += 1
                } else if data.count >= 16, String(decoding: data[8..<12], as: UTF8.self) != "1.00" {
                    other.append(name)
                }
                if data.withUnsafeBufferPointer({ as_fasdump_rebuild_check($0.baseAddress, $0.count) }) {
                    rebuilt += 1
                } else {
                    notRebuilt.append(name)
                }
                var id: UInt32 = 0
                if data.withUnsafeBufferPointer({ as_load_script($0.baseAddress, $0.count, &id) }) == 0 {
                    #expect(store(id).data == data, "\(name)")
                    as_dispose(id)
                }
            }
            print("scpt: \(same) written back the same; not: \(other)")
            print("scpt: \(rebuilt) written anew read back the same; not: \(notRebuilt)")
            #expect(other.isEmpty)
        }
    }
}

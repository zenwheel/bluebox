import CCore
import CPU68K
import Foundation
import Testing
import Toolbox

/// Compiled scripts as AppleScript 1.1 (System 7.5 to Mac OS 8.1) reads
/// them.  Its OSALoad takes the data only when the handle's size is even
/// and it ends in the 12-byte trailer: the component's type, 1, the
/// trailer's length, 0xFADEDEAD.  AppleScript writes the trailer after
/// growing an odd handle by a byte, and the length then says 13.  Ours
/// once always wrote the 13-byte form, so half of what Blue Box saved was
/// odd and refused on a real Mac.
extension BlueBox {
    @Suite struct AppleScriptOldFormat {
        func prepare() {
            launchTestApp()
            machine_set_script_dialog_handler(nil, nil)
        }

        func macRoman(_ source: String) -> [UInt8] {
            [UInt8](source.replacingOccurrences(of: "\n", with: "\r").data(using: .macOSRoman)!)
        }

        /// The script compiled, as it is stored (its data); nil if it
        /// doesn't compile.
        func compiled(_ src: [UInt8]) -> [UInt8]? {
            var id: UInt32 = 0
            guard src.withUnsafeBufferPointer({ as_compile_script($0.baseAddress, $0.count, &id) }) == 0 else { return nil }
            defer { as_dispose(id) }
            var len = 0
            guard let d = as_script_data(id, &len) else { return nil }
            return Array(UnsafeBufferPointer(start: d, count: len))
        }

        /// What AppleScript 1.1.2 checks when it loads a script (its
        /// version header, and the trailer as OSALoad finds it), and the
        /// root a script has: nil when it would take it, else why not.
        func refusal(_ d: [UInt8]) -> String? {
            guard d.count >= 28, Array(d[0..<16]) == Array("FasdUAS 1.101.10".utf8) else { return "header" }
            guard d.count % 2 == 0 else { return "odd size \(d.count)" }
            let n = d.count
            guard Array(d[(n - 4)...]) == [0xFA, 0xDE, 0xDE, 0xAD], d[n - 8] == 0, d[n - 7] == 1 else { return "no trailer" }
            guard d[n - 6] == 0, d[n - 5] == 12 || d[n - 5] == 13 else { return "trailer length \(d[n - 5])" }
            guard Array(d[(n - 12)..<(n - 8)]) == Array("ascr".utf8) else { return "not AppleScript's" }
            // the body before the trailer: odd when it was padded
            let body = n - Int(d[n - 5])
            guard (d[n - 5] == 13) == (body % 2 == 1) else { return "pad" }
            // the root: a script's value block, its four parts
            guard d[16] == 14, d[17] == 0, d[18] == 0, d[19] == 0, d[20] == 4, d[21] == 15 else { return "root" }
            return nil
        }

        /// Scripts of every length are saved in a form AppleScript 1.1
        /// loads, and load back here the same.
        @Test func compiledScriptsHaveAnEvenSizeAndTheTrailer() {
            prepare()
            var trailers = Set<UInt8>()
            for k in 0..<12 {
                let pad = String(repeating: "x", count: k)
                let src = macRoman("set t to \"\(pad)\"\nset n to \(k)\ndisplay dialog t & n")
                guard let d = compiled(src) else {
                    Issue.record("\(k) doesn't compile")
                    continue
                }
                #expect(refusal(d) == nil, "\(k): \(refusal(d) ?? "")")
                trailers.insert(d[d.count - 5])
                var id: UInt32 = 0
                #expect(d.withUnsafeBufferPointer { as_load_script($0.baseAddress, $0.count, &id) } == 0)
                var len = 0
                if let back = as_script_data(id, &len) {
                    #expect(Array(UnsafeBufferPointer(start: back, count: len)) == d)
                }
                as_dispose(id)
            }
            // both forms were needed
            #expect(trailers == [12, 13])
        }

        /// A script whose properties changed is stored with the trailer
        /// its new length needs, whichever it was compiled with.
        @Test func storedScriptsKeepAnEvenSize() {
            prepare()
            let src = macRoman("property p : \"\"\non run\nset p to p & \"x\"\nreturn p\nend run")
            guard let d = compiled(src) else {
                Issue.record("doesn't compile")
                return
            }
            var id: UInt32 = 0
            #expect(d.withUnsafeBufferPointer { as_load_script($0.baseAddress, $0.count, &id) } == 0)
            var trailers = Set<UInt8>()
            for _ in 0..<4 {
                var r: UInt32 = 0
                #expect(as_run_script(id, &r) == 0)
                as_dispose(r)
                var p: UnsafeMutablePointer<UInt8>? = nil
                var len = 0
                var changed = false
                #expect(as_store_script(id, &p, &len, &changed) == 0 && changed)
                guard let p else { continue }
                let data = Array(UnsafeBufferPointer(start: p, count: len))
                bb_free(p)
                #expect(refusal(data) == nil, "\(refusal(data) ?? "")")
                trailers.insert(data[len - 5])
                // and it loads with the value it had
                var again: UInt32 = 0
                #expect(data.withUnsafeBufferPointer { as_load_script($0.baseAddress, $0.count, &again) } == 0)
                as_dispose(again)
            }
            as_dispose(id)
            #expect(trailers == [12, 13])
        }

        /// The references the reference kit stores (every form) are written
        /// in a form AppleScript 1.1 loads.
        @Test func storedReferencesHaveAnEvenSize() {
            prepare()
            for spec in ["every word of \"one two three\"", "some item of {7, 7}", "middle item of {1, 2, 3}",
                         "every item of {1, 5, 3, 8} whose it > 2 and it < 8"] {
                let src = macRoman("property r : missing value\non run\nif r is missing value then\nset r to a reference to (\(spec))\nreturn \"set\"\nend if\nreturn contents of r\nend run")
                var id: UInt32 = 0
                #expect(src.withUnsafeBufferPointer { as_compile_script($0.baseAddress, $0.count, &id) } == 0)
                var r: UInt32 = 0
                #expect(as_run_script(id, &r) == 0)
                as_dispose(r)
                var p: UnsafeMutablePointer<UInt8>? = nil
                var len = 0
                var changed = false
                #expect(as_store_script(id, &p, &len, &changed) == 0)
                as_dispose(id)
                guard let p else { continue }
                let data = Array(UnsafeBufferPointer(start: p, count: len))
                bb_free(p)
                #expect(refusal(data) == nil, "\(spec): \(refusal(data) ?? "")")
            }
        }

        /// The bytes as they are compared with the Mac's: an event's
        /// parameter types and flags (they come from the dictionaries of
        /// the machine that compiled it) and the trailer's pad byte (what
        /// the handle held) left out.
        func comparable(_ d: [UInt8]) -> [UInt8] {
            var d = d
            var i = 3
            while i + 27 <= d.count {
                // a constant of 24 bytes, '.' then an event's class and ID
                if d[i - 3] == 0x0A && d[i] == 0 && d[i + 1] == 0x18 && d[i + 2] == 0x2E {
                    for k in (i + 11)..<(i + 27) { d[k] = 0 }
                }
                i += 1
            }
            if d.count >= 13 && d[d.count - 5] == 13 { d[d.count - 13] = 0 }
            return d
        }

        /// BLUEBOX_SCPT_DIR: the corpus's scripts (their 'scpt' data):
        /// those AppleScript 1.1-1.4 saved without their source's
        /// structure (run-only, the form ours take), decompiled and
        /// compiled again, come out as the Mac's AppleScript saved them,
        /// trailer and all, where nothing changed since (no property
        /// changed by a run, the same literals).
        @Test func corpusScriptsCompileToTheSameFile() throws {
            guard let dir = ProcessInfo.processInfo.environment["BLUEBOX_SCPT_DIR"] else { return }
            prepare()
            var same = [String](), tried = 0, refused = [String](), trailers = Set<UInt8>()
            for name in try FileManager.default.contentsOfDirectory(atPath: dir).sorted() where name.hasSuffix(".scpt") {
                let data = [UInt8](try Data(contentsOf: URL(fileURLWithPath: dir).appendingPathComponent(name)))
                // run-only: no statement objects (index 13) in it
                guard data.count > 20, refusal(data) == nil, !data.withUnsafeBufferPointer({ as_fas_has_statements($0.baseAddress, $0.count) }) else { continue }
                var id: UInt32 = 0
                guard data.withUnsafeBufferPointer({ as_load_script($0.baseAddress, $0.count, &id) }) == 0 else { continue }
                var n = 0
                let text = as_source_text(id, &n)
                as_dispose(id)
                guard let text else { continue }
                let src = Array(UnsafeBufferPointer(start: UnsafeRawPointer(text).assumingMemoryBound(to: UInt8.self), count: n))
                bb_host_free(text)
                guard let ours = compiled(src) else { continue }
                tried += 1
                if refusal(ours) != nil { refused.append(name) }
                if comparable(ours) == comparable(data) {
                    same.append(name)
                    trailers.insert(data[data.count - 5])
                }
            }
            print("oldformat: \(same.count) of \(tried) run-only scripts compile to the same bytes: \(same)")
            #expect(refused.isEmpty, "\(refused)")
            #expect(same.count >= 11)
            #expect(trailers == [12, 13])
        }
    }
}

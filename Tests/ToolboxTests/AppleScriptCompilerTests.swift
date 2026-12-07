import CCore
import CPU68K
import Foundation
import Testing
import Toolbox

/// Our own AppleScript's compiler and decompiler (M14): compiled scripts
/// decompiled and compiled again give their own bytecode back, and source
/// compiled here runs.
extension BlueBox {
    @Suite struct AppleScriptCompiler {
        func prepare() {
            launchTestApp()
            machine_set_script_dialog_handler(nil, nil)
        }

        /// Source compiled and run: the result as AppleScript shows it, or
        /// the error.
        func run(_ source: String) -> String {
            let bytes = [UInt8](source.replacingOccurrences(of: "\n", with: "\r").data(using: .macOSRoman)!)
            var id: UInt32 = 0
            let err = bytes.withUnsafeBufferPointer { as_compile_script($0.baseAddress, $0.count, &id) }
            if err != 0 { return "compile error \(err): " + String(cString: as_error_message()) }
            defer { as_dispose(id) }
            var r: UInt32 = 0
            let rerr = as_run_script(id, &r)
            if rerr != 0 { return "error \(rerr): " + String(cString: as_error_message()) }
            defer { as_dispose(r) }
            var text = [CChar](repeating: 0, count: 1024)
            _ = as_display(r, &text, text.count)
            return String(data: Data(bytes: text, count: strlen(text)), encoding: .macOSRoman) ?? ""
        }

        /// info for: a file's name, size, kind and dates, and a folder's
        /// (the README listed it among the Standard Additions; it answered
        /// nothing).
        @Test func infoForDescribesAFile() {
            prepare()
            let made = """
            set p to (path to startup disk as string) & "info test"
            set f to open for access file p with write permission
            write "hello" to f
            close access f
            set i to info for file p
            {name of i, size of i, folder of i, alias of i, locked of i, visible of i}
            """
            #expect(run(made) == "{\"info test\", 5, false, false, false, true}")
            #expect(run("folder of (info for (path to startup disk))") == "true")
            #expect(run("class of (modification date of (info for (path to startup disk)))") == "date")
        }

        /// References of every form kept in a property: written into the
        /// stored script, loaded back and still the same reference. A
        /// filter or a before/after on the script's own values is one
        /// AppleScript 1.1 can't get when run again (-1728), as Mac OS
        /// 8.1's AppleScript 1.1.2 said running these.
        @Test func referencesOfEveryFormAreStored() {
            prepare()
            let cases: [(String, String)] = [
                ("every word of \"one two three\"", "{\"one\", \"two\", \"three\"}"),
                ("some item of {7, 7}", "7"),
                ("words 2 thru 3 of \"one two three\"", "{\"two\", \"three\"}"),
                ("every item of {1, 5, 3, 8} whose it > 2", "error -1728: Can't get {1, 5, 3, 8} whose it > 2."),
                ("every item of {1, 5, 3, 8} whose it > 2 and it < 8",
                 "error -1728: Can't get {1, 5, 3, 8} whose it > 2 and it < 8."),
                ("every item of {1, 5, 3, 8} whose not (it = 5)", "error -1728: Can't get {1, 5, 3, 8} whose not 32."),
                ("middle item of {1, 2, 3}", "2"),
                ("item after item 1 of {4, 5, 6}", "error -1728: Can't get item after 4."),
                ("item before item 3 of {4, 5, 6}", "error -1728: Can't get item before 6."),
            ]
            for (spec, shown) in cases {
                let source = "property r : missing value\non run\nif r is missing value then\nset r to a reference to (\(spec))\nreturn \"set\"\nend if\nreturn contents of r\nend run"
                let bytes = [UInt8](source.replacingOccurrences(of: "\n", with: "\r").data(using: .macOSRoman)!)
                var id: UInt32 = 0
                #expect(bytes.withUnsafeBufferPointer { as_compile_script($0.baseAddress, $0.count, &id) } == 0, "\(spec)")
                var r: UInt32 = 0
                #expect(as_run_script(id, &r) == 0, "\(spec): \(String(cString: as_error_message()))")
                as_dispose(r)
                var p: UnsafeMutablePointer<UInt8>? = nil
                var len = 0
                var changed = false
                let err = as_store_script(id, &p, &len, &changed)
                #expect(err == 0 && changed, "\(spec): \(String(cString: as_error_message()))")
                as_dispose(id)
                guard err == 0, let data = p else { continue }
                if let kit = ProcessInfo.processInfo.environment["BLUEBOX_REF_KIT"] {
                    /* for the hand check on a real AppleScript: each stored
                     * script, and what running it again shows */
                    let n = String(format: "%02d", (cases.firstIndex { $0.0 == spec } ?? 0) + 1)
                    try? Data(bytes: data, count: len).write(to: URL(fileURLWithPath: "\(kit)/ref\(n).scpt"))
                    let line = "ref\(n): set r to a reference to (\(spec)); run again: \(shown)\n"
                    if let h = FileHandle(forWritingAtPath: "\(kit)/README.txt") {
                        h.seekToEndOfFile()
                        h.write(line.data(using: .utf8)!)
                        h.closeFile()
                    } else {
                        try? line.write(toFile: "\(kit)/README.txt", atomically: false, encoding: .utf8)
                    }
                }
                var again: UInt32 = 0
                #expect(as_load_script(data, len, &again) == 0)
                bb_free(p)
                let rerr = as_run_script(again, &r)
                if shown.hasPrefix("error ") {
                    #expect("error \(rerr): \(String(cString: as_error_message()))" == shown, "\(spec)")
                } else {
                    #expect(rerr == 0, "\(spec)")
                    var text = [CChar](repeating: 0, count: 1024)
                    _ = as_display(r, &text, text.count)
                    #expect(String(cString: text) == shown, "\(spec)")
                    as_dispose(r)
                }
                as_dispose(again)
            }
        }

        /// The language compiled from source runs: arithmetic, text, lists
        /// and records, handlers of both kinds, repeats, try, considering.
        @Test func compiledSourceRuns() {
            prepare()
            #expect(run("1 + 2 * 3") == "7")
            #expect(run("set x to {1, 2, 3}\nset y to 0\nrepeat with i in x\nset y to y + i\nend repeat\ny") == "6")
            #expect(run("on sq(n)\nreturn n * n\nend sq\nsq(7)") == "49")
            #expect(run("on pick of x from a thru b\nreturn (a + b) * x\nend pick\npick of 2 from 3 thru 4") == "14")
            #expect(run("set r to {name:\"x\", size:3}\nsize of r") == "3")
            #expect(run("try\nerror \"bad\" number 42\non error m number n\nm & n\nend try") == "\"bad42\"")
            #expect(run("considering case\n\"A\" = \"a\"\nend considering") == "false")
            #expect(run("ignoring case\n\"A\" = \"a\"\nend ignoring") == "true")
            #expect(run("set t to \"one two three\"\nword 2 of t") == "\"two\"")
            #expect(run("items 2 thru 3 of {1, 2, 3, 4}") == "{2, 3}")
            #expect(run("set {a, b} to {1, 2}\nb - a") == "1")
            #expect(run("property p : 10\non run\nset p to p + 1\np\nend run") == "11")
            #expect(run("script s\nproperty v : 5\non get_v()\nreturn v\nend get_v\nend script\ns's get_v()") == "5")
            #expect(run("set x to 0\nrepeat 5 times\nset x to x + 2\nend repeat\nx") == "10")
            #expect(run("if 3 > 2 then\n\"yes\"\nelse\n\"no\"\nend if") == "\"yes\"")
            #expect(run("run script \"6 * 7\"") == "42")
            #expect(run("set x to ") .hasPrefix("compile error -27"))
        }

        /// A whose filter or a before/after on the script's own values
        /// (lists, records, text) is no answer but -1728, as in AppleScript
        /// 1.1, which resolves them only in applications: the container or
        /// the element next to which is got as a value, and the message
        /// says what can't be got from it (Mac OS 8.1's AppleScript 1.1.2:
        /// "Can't get {1, 5, 3, 8} whose it > 2.", "Can't get item after 4.").
        @Test func filtersAndRelativesOnTheScriptsValuesCantBeGot() {
            prepare()
            let cases: [(String, String)] = [
                ("every item of {1, 5, 3, 8} whose it > 2", "Can't get {1, 5, 3, 8} whose it > 2."),
                ("set l to {1, 5, 3, 8}\nitems of l where it > 2 and it < 8", "Can't get {1, 5, 3, 8} whose it > 2 and it < 8."),
                ("every item of {1, 5, 3, 8} whose not (it = 5)", "Can't get {1, 5, 3, 8} whose not 32."),
                ("every item of {1, 5} whose it > 2 or (it < 1 and it = 0)",
                 "Can't get {1, 5} whose it > 2 or (it < 1 and it = 0)."),
                ("every word of \"one two three\" whose it starts with \"t\"",
                 "Can't get {\"one\", \"two\", \"three\"} whose it starts with \"t\"."),
                ("every item of {{name:\"a\"}, {name:\"b\"}} whose name is \"a\"",
                 "Can't get {{name:\"a\"}, {name:\"b\"}} whose name = \"a\"."),
                ("first item of {1, 5, 3, 8} whose it > 2", "Can't get 1 whose it > 2."),
                ("count (every item of {1, 5} whose it > 2)", "Can't get {1, 5} whose it > 2."),
                ("item after item 1 of {4, 5, 6}", "Can't get item after 4."),
                ("item before item 3 of {4, 5, 6}", "Can't get item before 6."),
                ("word after word 1 of \"one two\"", "Can't get word after \"one\"."),
                ("item after item 9 of {4, 5, 6}", "Can't get item 9 of {4, 5, 6}."),
            ]
            for (src, message) in cases {
                #expect(run(src) == "error -1728: " + message, "\(src)")
            }
            // a script catches it as any error
            #expect(run("try\nevery item of {1, 2} whose it > 1\non error m number n\nn\nend try") == "-1728")
        }

        /// A script compiled from source is stored (OSAStore's data) and
        /// loaded back, and runs the same; BLUEBOX_AS_KIT: a folder to
        /// write each as a compiled script's data (.scpt), for trying them
        /// in the Mac's own AppleScript.
        @Test func compiledSourceStoresAndLoads() throws {
            prepare()
            let kit = ProcessInfo.processInfo.environment["BLUEBOX_AS_KIT"]
            let sources: [(String, String, String)] = [
                ("Arithmetic", "set x to 6\nx * 7", "42"),
                ("Handlers", "on sq(n)\nreturn n * n\nend sq\non pick of x from a thru b\nreturn (a + b) * x\nend pick\nsq(3) + (pick of 2 from 3 thru 4)", "23"),
                ("Lists", "set l to {1, 5, 3, 8}\nset c to 0\nrepeat with i in (items 2 thru 4 of l)\nset c to c + i\nend repeat\nc", "16"),
                ("Text", "set AppleScript's text item delimiters to {\",\"}\nset t to text items of \"a,b,c\"\nset AppleScript's text item delimiters to {\"\"}\n(count t) & (item 2 of t)", "{3, \"b\"}"),
                ("Script object", "script counter\nproperty n : 0\non bump()\nset n to n + 1\nreturn n\nend bump\nend script\ncounter's bump()\ncounter's bump()", "2"),
                ("Try", "try\nerror \"no\" number 7\non error m number e\nreturn m & e\nend try", "\"no7\""),
            ]
            for (name, src, want) in sources {
                let bytes = [UInt8](src.replacingOccurrences(of: "\n", with: "\r").data(using: .macOSRoman)!)
                var id: UInt32 = 0
                #expect(bytes.withUnsafeBufferPointer { as_compile_script($0.baseAddress, $0.count, &id) } == 0, "\(name)")
                var data: UnsafeMutablePointer<UInt8>? = nil
                var len = 0
                var changed = false
                #expect(as_store_script(id, &data, &len, &changed) == 0, "\(name)")
                let stored = Array(UnsafeBufferPointer(start: data, count: len))
                bb_free(data)
                as_dispose(id)
                if let kit {
                    try Data(stored).write(to: URL(fileURLWithPath: kit).appendingPathComponent(name + ".scpt"))
                }
                var back: UInt32 = 0
                #expect(stored.withUnsafeBufferPointer { as_load_script($0.baseAddress, $0.count, &back) } == 0, "\(name)")
                var r: UInt32 = 0
                let rerr = as_run_script(back, &r)
                if rerr != 0 { print("stored \(name): error \(rerr) " + String(cString: as_error_message())) }
                #expect(rerr == 0, "\(name)")
                var text = [CChar](repeating: 0, count: 256)
                _ = as_display(r, &text, text.count)
                #expect(String(cString: text) == want, "\(name)")
                as_dispose(r)
                as_dispose(back)
            }
        }

        /// Source compiled, decompiled, compiled and decompiled again: the
        /// second source (the same as the first when the round trip holds).
        func throughSource(_ source: String) -> (String, String) {
            func decompile(_ text: String) -> String {
                let bytes = [UInt8](text.replacingOccurrences(of: "\n", with: "\r").data(using: .macOSRoman)!)
                var id: UInt32 = 0
                let err = bytes.withUnsafeBufferPointer { as_compile_script($0.baseAddress, $0.count, &id) }
                if err != 0 { return "compile error \(err): " + String(cString: as_error_message()) }
                defer { as_dispose(id) }
                var n = 0
                guard let t = as_source_text(id, &n) else { return "no source" }
                defer { bb_host_free(t) }
                return (String(data: Data(bytes: t, count: n), encoding: .macOSRoman) ?? "").replacingOccurrences(of: "\r", with: "\n")
            }
            let once = decompile(source)
            return (once, decompile(once))
        }

        /// Forms the decompiler writes that the compiler has to read back:
        /// labelled calls of handlers another script has, a raw class as a
        /// command's direct parameter, end transaction as a command, a
        /// parameter named as a term, codes that aren't text.
        @Test func decompiledFormsCompileBack() {
            prepare()
            let cases: [(String, String)] = [
                ("wait for 5000", "wait for 5000"),
                ("set n to nameFromPath of \"a:b\" given isFolder:true", "nameFromPath of \"a:b\" given isFolder:true"),
                ("getFront from \"abc\" at \"b\"", "getFront from \"abc\" at \"b\""),
                ("tell application \"Finder\"\nmake «class cfol» at «property macs»\nend tell", "make «class cfol» at «property macs»"),
                ("«event TXEDPSND» («class MOOV» 1 of window \"x\")", "«event TXEDPSND» («class MOOV» 1 of window \"x\")"),
                ("«event AkusPrcQ» «class as  » «class prcs»", "«event AkusPrcQ» «class as  » «class prcs»"),
                ("begin transaction\nend transaction", "end transaction"),
                ("on f(name)\nreturn name\nend f\nf(3)", "on f(name)"),
                ("set c to «constant Altp$00000001»", "«constant Altp$00000001»"),
                ("set x to «class cfol» my g()", "«class cfol» my g()"),
                ("set n to |long name| of {|long name|:2}", "|long name| of"),
            ]
            for (src, part) in cases {
                let (once, twice) = throughSource(src)
                #expect(once.contains(part), "\(src): \(once)")
                #expect(once == twice, "\(src): \(once) / \(twice)")
            }
            #expect(run("on f(name)\nreturn name + 1\nend f\nf(3)") == "4")
        }

        /// Forms the corpus's scripts were compiled from that read back as
        /// they were (the source round trip of 2026-11-30): pattern
        /// parameters, a label a command has had already as a container's
        /// `of`, read's `from`, ranges whose boundaries are values or
        /// elements followed by the range's container, a negative index as
        /// a boundary, a whose on a parenthesized reference, a slot named
        /// by a term's code, an application as an element, a raw label
        /// with given.
        @Test func corpusFormsCompileBack() {
            prepare()
            #expect(run("on f({a, b, {c, d}}, e)\nreturn a + b + c + d + e\nend f\nf({1, 2, {3, 4}}, 5)") == "15")
            #expect(run("on f({a, b})\nreturn b\nend f\nf({1})").hasPrefix("error -1728"))
            #expect(run("on g given pair:{a, b} given k:c\nreturn a * b + c\nend g\ng given pair:{3, 4}, k:1") == "13")
            #expect(run("offset of item 2 of {\"a\", \"b\"} in \"xyb\"") == "3")
            #expect(run("set f to \"abcdef\"\ncharacters 2 thru (length of f) of f as string") == "\"bcdef\"")
            #expect(run("set h to \"ab cd efg\"\ntext from word 2 to character -3 of h") == "\"cd e\"")
            #expect(run("set l to {}\nrepeat with x in {1, 2}\nset l to l & x\nend repeat\nl") == "{1, 2}")
            #expect(run("set s to {1, 2, 3}\nitem from 2 to length of s") == "{2, 3}")
            let cases: [(String, String)] = [
                ("on f({a, b}, c)\nreturn a\nend f", "on f({a, b}, c)"),
                ("set f to \"abcdef\"\nset x to characters 2 thru (length of f) of f", "thru (length of f) of f"),
                ("tell application \"Finder\"\nset x to (name of every file of «class cfol» 1) whose «property fitp» = \"x\"\nend tell",
                 "(name of every file of «class cfol» 1) whose"),
                ("tell application \"Finder\"\nset x to name of every file of «class cfol» 1 whose «property fitp» = \"x\"\nend tell",
                 "set x to name of every file"),
                ("tell application \"Scriptable Text Editor\"\nselect text from paragraph 1 to paragraph 2 of window 1\nend tell",
                 "from paragraph 1 to paragraph 2 of window 1"),
                ("property «property rslt» : 4\nreturn 1", "property «property rslt» : 4"),
                ("set m to application \"Finder\" of machine \"Mac\"", "application \"Finder\" of machine \"Mac\""),
                ("tell application \"Finder\"\nprint given «class NCOP»:2\nend tell", "print given «class NCOP»:2"),
                ("tell application \"Finder\"\nselect (startup disk of application \"Finder\")\nend tell",
                 "select (startup disk of application \"Finder\")"),
                ("tell application \"Finder\"\nmake («class alis») «class to  » x\nend tell", "make («class alis») «class to  » x"),
                ("set f to choose file with prompt p of type {\"TEXT\"}", "with prompt p of type"),
                ("using terms from application \"Finder\"\nbeep\nend using terms from", "using terms from application \"Finder\"\n\tbeep\nend using terms from"),
            ]
            for (src, part) in cases {
                let (once, twice) = throughSource(src)
                #expect(once.contains(part), "\(src): \(once)")
                #expect(once == twice, "\(src): \(once) / \(twice)")
            }
        }

        /// Source compiled, then its data through the source round trip
        /// (decompiled to text, compiled again, each handler's bytecode
        /// and literals compared): nil when it holds, else why not.
        func sourceRoundTrip(_ source: String) -> String? {
            let bytes = [UInt8](source.replacingOccurrences(of: "\n", with: "\r").data(using: .macOSRoman)!)
            var id: UInt32 = 0
            let err = bytes.withUnsafeBufferPointer { as_compile_script($0.baseAddress, $0.count, &id) }
            if err != 0 { return "compile error \(err): " + String(cString: as_error_message()) }
            defer { as_dispose(id) }
            var len = 0
            guard let d = as_script_data(id, &len) else { return "no data" }
            let data = Array(UnsafeBufferPointer(start: d, count: len))
            var h: Int32 = 0, s: Int32 = 0
            var why = [CChar](repeating: 0, count: 256)
            var src: UnsafeMutablePointer<CChar>? = nil
            let ok = data.withUnsafeBufferPointer { as_source_roundtrip_check($0.baseAddress, $0.count, &h, &s, &why, why.count, &src) }
            bb_host_free(src)
            return ok ? nil : String(cString: why)
        }

        /// The last 32 of the corpus's 1,876 scripts that didn't come back
        /// through source (round 13): names used as properties (a record's
        /// label, `x of y`) read and set in a tell as the target's, lists
        /// of variables in a set's list and `set [a, b] to`, the names a
        /// command is given as its returning parameter by set {a, b} to,
        /// `whose x of item 1`, an element of a filtered reference, a
        /// handler setting its own name, `copy x to result`, continue's
        /// direct parameter, an error's message variable named by a term,
        /// a parenthesized boundary before the range's container, a
        /// parenthesized application reference set into a variable, a
        /// parameter named by a code set, a property of the script a
        /// script object is in, a handler's locals in a script object it
        /// makes, a property of such an object sent as `x of y`.
        @Test func lastCorpusFormsCompileBack() {
            prepare()
            let cases: [(String, String)] = [
                ("on f(r)\nset x to {k:1}\ntell r\nset y to k\nset k to 2\nend tell\nreturn y\nend f\nf({k:5})", "5"),
                ("set {a, {b, c}} to {1, {2, 3}}\na + b + c", "6"),
                ("set [a, b] to [1, 2]\nb", "2"),
                ("on g of x given k:y\nreturn {x, y}\nend g\nset {a, b} to g of 1 given k:2\nb", "2"),
                ("on m()\nset m to 3\nend m\nm()\nm", "3"),
                ("try\nerror \"x\" number 7\non error «class RAms» number n\nend try\nn", "7"),
                ("on f()\ntry\nerror \"boom\"\non error «class RAms»\nreturn «class RAms»\nend try\nend f\nf()", "\"boom\""),
                ("set s to \"abcdef\"\ntext from character 2 to (length of s) of s", "\"bcdef\""),
                ("on f(«class CONT»)\nset «class CONT» to «class CONT» + 1\nreturn «class CONT»\nend f\nf(1)", "2"),
                ("property p : 7\nscript s\non g()\nreturn p\nend g\nend script\ntell s to g()", "7"),
                ("on f()\nset a to 5\nscript o\non g()\nreturn a + 1\nend g\nend script\ntell o to g()\nend f\nf()", "6"),
                ("on run\nscript Prefs\nproperty StoredPassword : 3\nend script\nreturn StoredPassword of Prefs\nend run", "3"),
                ("on open x\nreturn x\nend open\nscript c\non open y\ncontinue open y\nend open\nend script\ntell c to open {1}", "{1}"),
            ]
            for (src, want) in cases {
                #expect(sourceRoundTrip(src) == nil, "\(src): \(sourceRoundTrip(src) ?? "")")
                #expect(run(src) == want, "\(src)")
            }
            // set {a, b} to a command: its returning parameter, the names
            let bytes = [UInt8]("on g of x given k:y\nreturn {x, y}\nend g\nset {a, b} to g of 1 given k:2".replacingOccurrences(of: "\n", with: "\r").utf8)
            var id: UInt32 = 0
            #expect(bytes.withUnsafeBufferPointer { as_compile_script($0.baseAddress, $0.count, &id) } == 0)
            var len = 0
            let d = as_script_data(id, &len)
            #expect(d != nil && Data(bytes: d!, count: len).range(of: Data("Krtn".utf8)) != nil)
            as_dispose(id)
            let shown: [(String, String)] = [
                ("tell application \"Finder\"\nget every item of «class cfol» \"x\" whose name of item 1 contains \"a\"\nend tell",
                 "whose name of item 1 contains"),
                ("tell application \"Finder\"\nget «class ccel» 3 of («class crow» 1 whose «class ccel» 1 = 2)\nend tell",
                 "cell 3 of (row 1 whose cell 1 = 2)"),
                ("set v to (version of application \"Finder\")", "set v to (version of application \"Finder\")"),
                ("copy 5 to result", "copy 5 to result"),
                ("set [a, b] to «event abcdefgh» 1", "set [a, b] to «event abcdefgh» 1"),
            ]
            for (src, part) in shown {
                let (once, twice) = throughSource(src)
                #expect(once.contains(part), "\(src): \(once)")
                #expect(once == twice, "\(src): \(once) / \(twice)")
                #expect(sourceRoundTrip(src) == nil, "\(src): \(sourceRoundTrip(src) ?? "")")
            }
        }

        /// Object specifiers of every form as Apple Event descriptors
        /// (OSACoerceToDesc, as sent to an application) and read back
        /// (OSACoerceFromDesc, as an application's answer): the documented
        /// formats of formRange (boundaries in the current container),
        /// formRelativePosition, formTest (comparison and logical
        /// descriptors on the examined object) and formAbsolutePosition.
        @Test func specifiersOfEveryFormGoThroughDescriptors() {
            prepare()
            let cases = [
                "every file of startup disk",
                "files 2 thru 3 of startup disk",
                "items \"a\" thru \"c\" of startup disk",
                "some file of startup disk",
                "middle file of startup disk",
                "file after file 1 of startup disk",
                "file before file 3 of startup disk",
                "every file of startup disk whose name contains \"a\"",
                "every file of startup disk whose name starts with \"S\" and size > 3",
                "every file of startup disk whose name is not \"x\" or size < 2",
                "every file of startup disk whose name is in \"abc\"",
                "name of file 1 of startup disk",
            ]
            for spec in cases {
                let src = "tell application \"Finder\" to a reference to (\(spec))"
                let bytes = [UInt8](src.data(using: .macOSRoman)!)
                var id: UInt32 = 0
                #expect(bytes.withUnsafeBufferPointer { as_compile_script($0.baseAddress, $0.count, &id) } == 0, "\(spec)")
                var r: UInt32 = 0
                #expect(as_run_script(id, &r) == 0, "\(spec): \(String(cString: as_error_message()))")
                as_dispose(id)
                var shown = [CChar](repeating: 0, count: 512)
                _ = as_display(r, &shown, shown.count)
                let desc = tb_NewPtr(8, false, true)
                #expect(as_coerce_to_desc(r, 0x2A2A_2A2A, desc) == 0, "\(spec)")
                let back = as_new_from_desc(desc)
                var again = [CChar](repeating: 0, count: 512)
                _ = as_display(back, &again, again.count)
                let want = String(cString: shown).replacingOccurrences(of: " of application \"Finder\"", with: "")
                #expect(String(cString: again) == want, "\(spec): \(String(cString: shown)) came back \(String(cString: again))")
                tb_AEDisposeDesc(desc)
                tb_DisposePtr(desc)
                as_dispose(back)
                as_dispose(r)
            }
        }

        /// A compiled script decompiles to source that compiles to the
        /// same bytecode.
        @Test func compiledSourceDecompiles() {
            prepare()
            let src = "property count_ : 0\non bump(n)\nset count_ to count_ + n\nreturn count_\nend bump\nbump(3)\n"
            let bytes = [UInt8](src.replacingOccurrences(of: "\n", with: "\r").data(using: .macOSRoman)!)
            var id: UInt32 = 0
            #expect(bytes.withUnsafeBufferPointer { as_compile_script($0.baseAddress, $0.count, &id) } == 0)
            defer { as_dispose(id) }
            var n = 0
            let text = as_source_text(id, &n)
            #expect(text != nil)
            let s = String(data: Data(bytes: text!, count: n), encoding: .macOSRoman) ?? ""
            bb_host_free(text)
            #expect(s.contains("on bump(n)"))
            #expect(s.contains("property count_ : 0"))
            var id2: UInt32 = 0
            let b2 = [UInt8](s.data(using: .macOSRoman)!)
            #expect(b2.withUnsafeBufferPointer { as_compile_script($0.baseAddress, $0.count, &id2) } == 0)
            as_dispose(id2)
        }

        /// BLUEBOX_SCPT_DIR: a folder of compiled scripts (the corpus's
        /// 'scpt' resources): every handler of each decompiles and
        /// compiles back to the same bytecode and literals.
        @Test func corpusScriptsDecompileAndCompileBack() throws {
            guard let dir = ProcessInfo.processInfo.environment["BLUEBOX_SCPT_DIR"] else { return }
            prepare()
            var scripts = 0, good = 0, handlers = 0, same = 0
            var reasons: [String: [String]] = [:]
            for name in try FileManager.default.contentsOfDirectory(atPath: dir).sorted() where name.hasSuffix(".scpt") {
                let data = [UInt8](try Data(contentsOf: URL(fileURLWithPath: dir).appendingPathComponent(name)))
                var h: Int32 = 0, s: Int32 = 0
                var why = [CChar](repeating: 0, count: 256)
                let ok = data.withUnsafeBufferPointer { as_roundtrip_check($0.baseAddress, $0.count, &h, &s, &why, why.count) }
                scripts += 1
                handlers += Int(h)
                same += Int(s)
                if ok {
                    good += 1
                } else {
                    let w = String(cString: why)
                    let key = w.replacingOccurrences(of: #"^[^:]*: "#, with: "", options: .regularExpression)
                        .replacingOccurrences(of: #"[0-9A-F]{4}"#, with: "#", options: .regularExpression)
                        .replacingOccurrences(of: #"[0-9]+"#, with: "#", options: .regularExpression)
                    reasons[key, default: []].append("\(name.prefix(12)) \(w)")
                }
            }
            print("roundtrip: \(good)/\(scripts) scripts, \(same)/\(handlers) handlers")
            for (k, v) in reasons.sorted(by: { $0.value.count > $1.value.count }) {
                print("roundtrip: \(v.count) \(k)")
                for e in v.prefix(3) { print("roundtrip:    \(e)") }
            }
        }

        /// BLUEBOX_SCPT_DIR: the same through source: each script
        /// decompiled to text and compiled again gives its handlers'
        /// bytecode and literals back (BLUEBOX_SRC_DIR: where to write the
        /// text of those that don't).
        @Test func corpusScriptsDecompileToSourceAndCompileBack() throws {
            guard let dir = ProcessInfo.processInfo.environment["BLUEBOX_SCPT_DIR"] else { return }
            let out = ProcessInfo.processInfo.environment["BLUEBOX_SRC_DIR"]
            prepare()
            var scripts = 0, good = 0, handlers = 0, same = 0
            var reasons: [String: [String]] = [:]
            for name in try FileManager.default.contentsOfDirectory(atPath: dir).sorted() where name.hasSuffix(".scpt") {
                let data = [UInt8](try Data(contentsOf: URL(fileURLWithPath: dir).appendingPathComponent(name)))
                var h: Int32 = 0, s: Int32 = 0
                var why = [CChar](repeating: 0, count: 256)
                var src: UnsafeMutablePointer<CChar>? = nil
                if ProcessInfo.processInfo.environment["BLUEBOX_SRC_TRACE"] != nil {
                    FileHandle.standardError.write(("source: at " + name + "\n").data(using: .utf8)!)
                }
                if let dump = ProcessInfo.processInfo.environment["BLUEBOX_RT_DUMP"],
                   let fh = FileHandle(forWritingAtPath: dump) ?? (FileManager.default.createFile(atPath: dump, contents: nil) ? FileHandle(forWritingAtPath: dump) : nil) {
                    fh.seekToEndOfFile()
                    fh.write(("source: at " + name + "\n").data(using: .utf8)!)
                    fh.closeFile()
                }
                let ok = data.withUnsafeBufferPointer {
                    as_source_roundtrip_check($0.baseAddress, $0.count, &h, &s, &why, why.count, &src)
                }
                scripts += 1
                handlers += Int(h)
                same += Int(s)
                if ok, let out, let src, ProcessInfo.processInfo.environment["BLUEBOX_SRC_ALL"] != nil {
                    let text = String(data: Data(bytes: src, count: strlen(src)), encoding: .macOSRoman) ?? ""
                    try? text.replacingOccurrences(of: "\r", with: "\n")
                        .write(toFile: out + "/" + name.prefix(12) + ".txt", atomically: false, encoding: .utf8)
                }
                if ok {
                    good += 1
                } else {
                    let w = String(cString: why)
                    if w == "not read" { scripts -= 1 }
                    let key = w.replacingOccurrences(of: #"^[^:]*: "#, with: "", options: .regularExpression)
                        .replacingOccurrences(of: #"[0-9A-F]{4}"#, with: "#", options: .regularExpression)
                        .replacingOccurrences(of: #"[0-9]+"#, with: "#", options: .regularExpression)
                    if w != "not read" { reasons[key, default: []].append("\(name.prefix(12)) \(w)") }
                    if let out, let src {
                        let text = String(data: Data(bytes: src, count: strlen(src)), encoding: .macOSRoman) ?? ""
                        try? (text.replacingOccurrences(of: "\r", with: "\n") + "\n-- " + w + "\n")
                            .write(toFile: out + "/" + name.prefix(12) + ".txt", atomically: false, encoding: .utf8)
                    }
                }
                bb_host_free(src)
            }
            print("source: \(good)/\(scripts) scripts, \(same)/\(handlers) handlers, events with other flags \(as_roundtrip_event_flag_diffs())")
            for (k, v) in reasons.sorted(by: { $0.value.count > $1.value.count }).prefix(40) {
                print("source: \(v.count) \(k)")
                for e in v.prefix(3) { print("source:    \(e)") }
            }
        }
    
        /// BLUEBOX_AS_SOURCE: a file of AppleScript source (UTF-8), compiled
        /// and reported (for working on the compiler).
        @Test func compileSourceFile() throws {
            guard let path = ProcessInfo.processInfo.environment["BLUEBOX_AS_SOURCE"] else { return }
            prepare()
            let text = try String(contentsOfFile: path, encoding: .utf8).replacingOccurrences(of: "\n", with: "\r")
            let bytes = [UInt8](text.data(using: .macOSRoman, allowLossyConversion: true)!)
            let r = bytes.withUnsafeBufferPointer { as_compile_report($0.baseAddress, $0.count) }
            print("compile:\n" + (String(data: Data(bytes: r!, count: strlen(r!)), encoding: .macOSRoman) ?? ""))
            bb_host_free(r)
        }
    }
}

import CCore
import CPU68K
import Foundation
import Testing
import Toolbox

/// Our own AppleScript (M14): script objects as values.  A `script` block
/// in a handler compiles to a handler that defines the script object (its
/// locals are the object's properties and handlers, 4C puts a handler in
/// its place, 4E sets a property by name, its parent), run by 4B and named
/// by 53; PushParent (64) and continue send a command on to the parent.
/// The scripts are built here in AppleScript 1.1's shape (the corpus's
/// Fetch-O-Matic, guestbook and Do with Every Window hold such), and the
/// scripting additions load, store and run them as files.
extension BlueBox {
    @Suite struct AppleScriptObjects {
        typealias AS = BlueBox.AppleScript
        typealias Fas = AS.Fas

        static let pushParentVar: UInt8 = 0x62, popParentVar: UInt8 = 0x63, positionalSend: UInt8 = 0x2B
        static let makeProperty: UInt8 = 0x2C, makeIndex: UInt8 = 0x2F, clone: UInt8 = 0x51
        static let defineScript: UInt8 = 0x4B, defineHandler: UInt8 = 0x4C, defineProperty: UInt8 = 0x4E
        static let nameScript: UInt8 = 0x53, pushParent: UInt8 = 0x64, positionalContinue: UInt8 = 0x4A
        static let endTell: UInt8 = 0x55, add: UInt8 = 0x1E, multiply: UInt8 = 0x20, quote: UInt8 = 0x11

        /// A positional handler: name(params) with its locals, literals and code.
        static func handler(_ name: String, params: [String] = [], locals: [String], literals: [Fas],
                            code: [UInt8]) -> Fas {
            AS.handler(.ident(name), params: params, locals: locals, literals: literals, code: code)
        }

        /// The handler that defines a script object: its locals are the
        /// object's properties and handlers (block 17, AppleScript's ascr/init).
        static func definition(_ locals: [Fas], literals: [Fas], code: [UInt8]) -> Fas {
            .block(17, [.event("ascr", "init"), .null, .null, .list([]), .pointers(locals), .pointers(literals),
                        .code(code)])
        }

        /// script counter: property n : 0, on bump() (n + 1, returned), and
        /// a run handler returning n * 10.
        static func counterDefinition() -> Fas {
            let b = AS.Asm()
            b.op(pushParentVar); b.word(1); b.word(0)
            b.op(AS.push1, add, AS.getData, popParentVar); b.word(1); b.word(0)
            b.op(AS.ret)
            let bump = handler("bump", locals: [], literals: [], code: b.done())
            let r = AS.Asm()
            r.op(pushParentVar); r.word(1); r.word(0)
            r.op(AS.pushLit | 0, multiply, AS.ret)
            let run = AS.handler(AS.run, locals: [], literals: [.int(10)], code: r.done())
            let d = AS.Asm()
            d.op(AS.push0, AS.popVar | 0, AS.storeResult)
            d.op(defineHandler); d.word(0)
            d.op(AS.storeResult, defineHandler); d.word(1)
            d.op(AS.ret)
            return definition([.ident("n"), .ident("bump"), AS.run], literals: [bump, run], code: d.done())
        }

        /// on makeCounter(): script counter ... end script; return counter.
        static func makeCounter() -> Fas {
            let a = AS.Asm()
            a.op(AS.pushLit | 0, AS.pushLit | 1, defineScript); a.word(2)
            a.op(nameScript, AS.popVar | 0, AS.storeResult, AS.pushVar | 0, AS.ret)
            return handler("makeCounter", locals: ["counter"],
                           literals: [.ident("counter"), .null, counterDefinition()], code: a.done())
        }

        func prepare() {
            launchTestApp()
            let q = QTTune()
            q.install()
            machine_set_script_dialog_handler(nil, nil)
        }

        func runScript(_ data: [UInt8]) -> (text: String, error: Int32) {
            AS().runScript(data)
        }

        /// A script object a handler makes is a value: `set` shares it,
        /// `copy` makes one of its own, and its handlers see its properties
        /// (told, or by `obj's handler()`).
        @Test func scriptObjectsAreValuesSharedBySetAndDuplicatedByCopy() {
            prepare()
            let a = AS.Asm()
            // set a to makeCounter(); set b to a; copy a to c
            a.op(AS.pushIt, AS.push0, Self.positionalSend); a.word(0)
            a.op(AS.getData, AS.popVar | 0, AS.storeResult)
            a.op(AS.pushVar | 0, AS.popVar | 1, AS.storeResult)
            a.op(AS.pushVar | 0, Self.clone, AS.popVar | 2, AS.storeResult)
            // a's bump(); b's bump(); c's bump()
            for v: UInt8 in [0, 1, 2] {
                a.op(AS.pushVar | v, AS.push0, Self.positionalSend); a.word(1)
                a.op(AS.storeResult)
            }
            // tell a to bump()
            a.op(AS.pushVar | 0, AS.tell); a.word(0)
            a.op(AS.pushIt, AS.push0, Self.positionalSend); a.word(1)
            a.op(AS.storeResult, Self.endTell)
            // return {n of a, n of c, class of a, a's run}
            a.op(AS.pushVar | 0, AS.pushLit | 2, Self.makeProperty)
            a.op(AS.pushVar | 2, AS.pushLit | 2, Self.makeProperty)
            a.op(AS.pushVar | 0, AS.pushLit | 3, Self.makeProperty)
            a.op(AS.pushVar | 0, AS.push0, AS.messageSend); a.word(4)
            a.op(AS.pushLit | 5, AS.makeVector, AS.ret)
            let lits: [Fas] = [.ident("makeCounter"), .ident("bump"), .ident("n"), .const4("pcls"),
                               AS.run, .int(4)]
            let data = AS.script([(.ident("makeCounter"), Self.makeCounter()),
                                  (AS.run, AS.handler(AS.run, locals: ["a", "b", "c"], literals: lits,
                                                      code: a.done()))])
            let r = runScript(data)
            #expect(r.error == 0, "\(r.text)")
            #expect(r.text == "{3, 1, script, 30}")
        }

        /// Inheritance: a script object whose parent is another inherits
        /// its properties and handlers; `my` in an inherited handler is the
        /// child (its own override answers), and continue hands a command
        /// on to the parent.
        @Test func parentsInheritanceAndContinue() {
            prepare()
            // script base: property kind : "base"; on describe() return "I am " & my nm(); on nm() "base";
            // on greet(x) return "hello " & x
            let describe = AS.Asm()
            describe.op(AS.pushLit | 0, AS.pushMe, AS.push0, Self.positionalSend); describe.word(1)
            describe.op(AS.concat, AS.ret)
            let nmBase = AS.Asm()
            nmBase.op(AS.pushLit | 0, AS.ret)
            let greetBase = AS.Asm()
            greetBase.op(AS.pushLit | 0, AS.pushVar | 0, AS.concat, AS.ret)
            let baseDef = AS.Asm()
            baseDef.op(AS.pushLit | 0, AS.popVar | 0, AS.storeResult)
            for k: Int in 1...3 { baseDef.op(Self.defineHandler); baseDef.word(k); baseDef.op(AS.storeResult) }
            baseDef.op(AS.pushUndefined, AS.ret)
            let base = Self.definition(
                [.ident("kind"), .ident("describe"), .ident("nm"), .ident("greet")],
                literals: [.text("base"),
                           Self.handler("describe", locals: [], literals: [.text("I am "), .ident("nm")],
                                        code: describe.done()),
                           Self.handler("nm", locals: [], literals: [.text("base")], code: nmBase.done()),
                           Self.handler("greet", params: ["x"], locals: ["x"], literals: [.text("hello ")],
                                        code: greetBase.done())],
                code: baseDef.done())
            // script child: property parent : base; on nm() "child"; on greet(x) continue greet(x & "!")
            let nmChild = AS.Asm()
            nmChild.op(AS.pushLit | 0, AS.ret)
            let greetChild = AS.Asm()
            greetChild.op(AS.pushMe, AS.pushVar | 0, AS.pushLit | 0, AS.concat, AS.push1, Self.pushParent, AS.pushIt)
            greetChild.op(Self.positionalContinue); greetChild.word(1)
            greetChild.op(AS.ret)
            let childDef = AS.Asm()
            childDef.op(AS.pushGlobal | 0, AS.getData, Self.defineProperty)
            childDef.word(1)
            childDef.op(AS.storeResult, Self.defineHandler); childDef.word(2)
            childDef.op(AS.storeResult, Self.defineHandler); childDef.word(3)
            childDef.op(AS.ret)
            let child = Self.definition(
                [.const4("pare"), .ident("nm"), .ident("greet")],
                literals: [.ident("base"), .const4("pare"),
                           Self.handler("nm", locals: [], literals: [.text("child")], code: nmChild.done()),
                           Self.handler("greet", params: ["x"], locals: ["x"], literals: [.text("!"), .ident("greet")],
                                        code: greetChild.done())],
                code: childDef.done())
            // run: set base to (script base); set child to (script child)
            // return {child's describe(), child's greet("you"), kind of child, base's describe(), nm() of child's parent}
            let a = AS.Asm()
            a.op(AS.pushLit | 0, AS.pushLit | 1, Self.defineScript); a.word(2)
            a.op(Self.nameScript, AS.getData, 0xD0 | 3, AS.storeResult)            // PopGlobal base
            a.op(AS.pushLit | 4, AS.pushLit | 1, Self.defineScript); a.word(5)
            a.op(Self.nameScript, AS.popVar | 0, AS.storeResult)
            a.op(AS.pushVar | 0, AS.push0, Self.positionalSend); a.word(6)        // child's describe()
            a.op(AS.pushVar | 0, AS.pushLit | 7, AS.push1, Self.positionalSend); a.word(8)
            a.op(AS.pushVar | 0, AS.pushLit | 9, Self.makeProperty)              // kind of child
            a.op(AS.pushGlobal | 3, AS.push0, Self.positionalSend); a.word(6)     // base's describe()
            a.op(AS.pushVar | 0, AS.pushLit | 10, Self.makeProperty, AS.push0, Self.positionalSend); a.word(11)
            a.op(AS.pushLit | 12, AS.makeVector, AS.ret)
            let lits: [Fas] = [.ident("base"), .null, base, .ident("base"), .ident("child"), child,
                               .ident("describe"), .text("you"), .ident("greet"), .ident("kind"), .const4("pare"),
                               .ident("nm"), .int(5)]
            let data = AS.script([(AS.run, AS.handler(AS.run, locals: ["child"], literals: lits, code: a.done()))])
            let r = runScript(data)
            #expect(r.error == 0, "\(r.text)")
            #expect(r.text == "{\"I am child\", \"hello you!\", \"base\", \"I am base\", \"base\"}")
        }

        /// A script object made at run time and kept in a property is
        /// written with the script (its properties, its handlers), and so
        /// are an application and an object specifier; loaded again, the
        /// object counts on from where it was.
        @Test func scriptObjectsAndReferencesInPropertiesAreStored() {
            prepare()
            let a = AS.Asm()
            // if c is "" then set c to makeCounter()
            a.op(Self.pushParentVar); a.word(1); a.word(0)
            a.op(AS.pushLit | 0, 0x00)
            a.jump(0x1D, "have")
            a.op(AS.pushIt, AS.push0, Self.positionalSend); a.word(1)
            a.op(AS.getData, Self.popParentVar); a.word(1); a.word(0)
            a.op(AS.storeResult)
            a.label("have")
            // set app to application "Mail Box"; set spec to a reference to window 2 of app
            a.op(AS.pushLit | 2, AS.getData, Self.popParentVar); a.word(1); a.word(2)
            a.op(AS.storeResult)
            a.op(AS.pushLit | 2, AS.pushLit | 3, AS.pushLit | 4, Self.makeIndex, Self.quote, AS.getData)
            a.op(Self.popParentVar); a.word(1); a.word(3)
            a.op(AS.storeResult)
            // return c's bump()
            a.op(Self.pushParentVar); a.word(1); a.word(0)
            a.op(AS.push0, Self.positionalSend); a.word(5)
            a.op(AS.ret)
            let lits: [Fas] = [.text(""), .ident("makeCounter"), .app(name: "Mail Box", signature: "MBox"),
                               .const4("cwin"), .int(2), .ident("bump")]
            let data = AS.script([(.ident("c"), .text("")), (.ident("makeCounter"), Self.makeCounter()),
                                  (.ident("app"), .text("")), (.ident("spec"), .text("")),
                                  (AS.run, AS.handler(AS.run, locals: [], literals: lits, code: a.done()))])
            var id: UInt32 = 0
            #expect(data.withUnsafeBufferPointer { as_load_script($0.baseAddress, $0.count, &id) } == 0)
            var saved = data
            for expected in ["1", "2", "3"] {
                var r: UInt32 = 0
                #expect(as_run_script(id, &r) == 0, "\(String(cString: as_error_message()))")
                var buf = [CChar](repeating: 0, count: 256)
                _ = as_display(r, &buf, buf.count)
                #expect(String(cString: buf) == expected)
                as_dispose(r)
                var p: UnsafeMutablePointer<UInt8>? = nil
                var len = 0
                var changed = false
                #expect(as_store_script(id, &p, &len, &changed) == 0)
                #expect(changed)
                saved = p.map { Array(UnsafeBufferPointer(start: $0, count: len)) } ?? []
                bb_free(p)
                #expect(saved.withUnsafeBufferPointer { as_fasdump_check($0.baseAddress, $0.count) })
                // The next run starts from what was stored.
                as_dispose(id)
                #expect(saved.withUnsafeBufferPointer { as_load_script($0.baseAddress, $0.count, &id) } == 0)
            }
            for (name, shown) in [("app", "application \"Mail Box\""),
                                  ("spec", "\u{FFFD}class cwin\u{FFFD} 2 of application \"Mail Box\"")] {
                var v: UInt32 = 0
                let n = Array(name.utf8)
                #expect(n.withUnsafeBufferPointer { as_context_get(id, $0.baseAddress, n.count, false, &v) } == 0)
                var buf = [CChar](repeating: 0, count: 256)
                _ = as_display(v, &buf, buf.count)
                #expect(String(decoding: buf.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }, as: UTF8.self) == shown)
                as_dispose(v)
            }
            // Unchanged, the stored script is its own data, byte for byte.
            var p: UnsafeMutablePointer<UInt8>? = nil
            var len = 0
            var changed = true
            #expect(as_store_script(id, &p, &len, &changed) == 0)
            #expect(!changed && Array(UnsafeBufferPointer(start: p!, count: len)) == saved)
            bb_free(p)
            as_dispose(id)
        }

        /// store script writes a compiled script file (Script Editor's
        /// 'osas', the script in 'scpt' 128); load script reads it back as a
        /// script object; run script runs it, or a script file; source text
        /// needs a compiler, and is refused as AppleScript without one
        /// refuses it.  replacing no keeps a file that is there.
        @Test func loadStoreAndRunScriptFiles() throws {
            prepare()
            func run(_ code: [UInt8], _ lits: [Fas], locals: [String] = ["s", "t"]) -> (text: String, error: Int32) {
                runScript(AS.script([(.ident("makeCounter"), Self.makeCounter()),
                                     (AS.run, AS.handler(AS.run, locals: locals, literals: lits, code: code))]))
            }
            let lits: [Fas] = [.ident("makeCounter"), .ident("bump"), .const4("file"), .text("Counter Script"),
                               .event("syso", "stor"), .const4("fpth"), .const4("savo"), .const8("savo", fourCC("yes ")),
                               .event("syso", "load"), .event("syso", "dsct"), .text("return 1"),
                               .const8("savo", fourCC("no  ")), .int(4)]
            // set s to makeCounter(); s's bump(); s's bump()
            // store script s in file "Counter Script" replacing yes
            // set t to load script file "Counter Script"; t's bump(); return {t's bump(), run script t}
            let a = AS.Asm()
            a.op(AS.pushIt, AS.push0, Self.positionalSend); a.word(0)
            a.op(AS.getData, AS.popVar | 0, AS.storeResult)
            for _ in 0..<2 {
                a.op(AS.pushVar | 0, AS.push0, Self.positionalSend); a.word(1)
                a.op(AS.storeResult)
            }
            a.op(AS.pushVar | 0, AS.pushLit | 5, AS.pushIt, AS.pushLit | 2, AS.pushLit | 3, Self.makeIndex)
            a.op(AS.pushLit | 6, AS.pushLit | 7, AS.pushLit | 12)
            a.op(AS.messageSend); a.word(4)
            a.op(AS.storeResult)
            a.op(AS.pushIt, AS.pushLit | 2, AS.pushLit | 3, Self.makeIndex, AS.push0, AS.messageSend); a.word(8)
            a.op(AS.getData, AS.popVar | 1, AS.storeResult)
            a.op(AS.pushVar | 1, AS.push0, Self.positionalSend); a.word(1)
            a.op(AS.storeResult)
            a.op(AS.pushVar | 1, AS.push0, Self.positionalSend); a.word(1)
            a.op(AS.pushVar | 1, AS.push0, AS.messageSend); a.word(9)
            a.op(AS.push2, AS.makeVector, AS.ret)
            let r = run(a.done(), lits)
            #expect(r.error == 0, "\(r.text)")
            #expect(r.text == "{4, 40}")

            // The file: Script Editor's type and creator, the script in its resource fork.
            let spec = tb_NewPtr(Int32(FSSpec_SIZEOF), false, true), info = tb_NewPtr(16, false, true)
            let name = tb_NewPtr(256, false, true)
            pstr(name, "Counter Script")
            #expect(tb_FSMakeFSSpec(0, 0, name, spec) == 0)
            #expect(tb_FSpGetFInfo(spec, info) == 0)
            #expect(rd32(info) == fourCC("osas") && rd32(info + 4) == fourCC("ToyS"))
            let rn = tb_FSpOpenResFile(spec, 1)
            #expect(rn > 0)
            let h = tb_Get1Resource(Int32(bitPattern: fourCC("scpt")), 128)
            #expect(h != 0)
            let stored = (0..<Int(tb_GetHandleSize(h))).map { rd8(rd32(h) + UInt32($0)) }
            #expect(Array(stored.prefix(8)) == Array("FasdUAS ".utf8))
            tb_CloseResFile(rn)

            // replacing no: the file is there, so it stays (dupFNErr).
            let b = AS.Asm()
            b.op(AS.pushIt, AS.push0, Self.positionalSend); b.word(0)
            b.op(AS.pushLit | 5, AS.pushIt, AS.pushLit | 2, AS.pushLit | 3, Self.makeIndex)
            b.op(AS.pushLit | 6, AS.pushLit | 11, AS.pushLit | 12)
            b.op(AS.messageSend); b.word(4)
            b.op(AS.ret)
            #expect(run(b.done(), lits).error == -48)

            // run script "return 1": source text, and no compiler.
            let c = AS.Asm()
            c.op(AS.pushLit | 10, AS.push0, AS.messageSend); c.word(9)
            c.op(AS.ret)
            #expect(run(c.done(), lits).error == -2741)

            // run script file "Counter Script": loaded and run (n was 2 when stored).
            let d = AS.Asm()
            d.op(AS.pushIt, AS.pushLit | 2, AS.pushLit | 3, Self.makeIndex, AS.push0, AS.messageSend); d.word(9)
            d.op(AS.ret)
            let rd = run(d.done(), lits)
            #expect(rd.error == 0 && rd.text == "20", "\(rd.text)")
        }

        /// The corpus's compiled scripts that define script objects in
        /// handlers (Fetch-O-Matic's, guestbook's) load with their
        /// definitions as handlers; a script that is only a run handler
        /// loads as a script object with it.
        @Test func runHandlerAloneIsAScript() {
            prepare()
            let a = AS.Asm()
            a.op(AS.pushLit | 0, AS.ret)
            let w = AS.FasWriter()
            w.emit(AS.handler(AS.run, locals: [], literals: [.text("alone")], code: a.done()), ref: 0)
            let r = runScript(w.out)
            #expect(r.error == 0 && r.text == "\"alone\"")
        }
    }
}

private func pstr(_ addr: UInt32, _ s: String) {
    let b = Array(s.utf8)
    wr8(addr, UInt8(b.count))
    for (i, c) in b.enumerated() { wr8(addr + 1 + UInt32(i), c) }
}

import BlueBoxHost
import CCore
import Foundation
import Testing
import Toolbox

/// macOS scripting a classic program: the bundle's dictionary from the
/// program's 'aete', host Apple Events converted for the guest and its
/// replies converted back, and the Object Support Library's whose
/// descriptors, marking and selections over a whose clause.

private func code(_ s: String) -> Int32 { Int32(bitPattern: fourCC(s)) }
private func newDesc() -> UInt32 { tb_NewPtr(8, false, true) }
private func descType(_ d: UInt32) -> UInt32 { rd32(d) }
private func descBytes(_ d: UInt32) -> [UInt8] {
    let h = rd32(d + 4)
    guard h != 0 else { return [] }
    return (0..<UInt32(tb_GetHandleSize(h))).map { rd8(rd32(h) + $0) }
}
private func guestBytes(_ bytes: [UInt8]) -> UInt32 {
    let p = tb_NewPtr(Int32(max(bytes.count, 1)), false, true)
    for (i, b) in bytes.enumerated() { wr8(p + UInt32(i), b) }
    return p
}
private func guestLong(_ v: UInt32) -> UInt32 {
    let p = tb_NewPtr(4, false, true)
    wr32(p, v)
    return p
}
private func longs(_ d: UInt32) -> [UInt32] {
    let b = descBytes(d)
    return stride(from: 0, to: b.count - 3, by: 4).map { i in b[i..<i + 4].reduce(0) { $0 << 8 | UInt32($1) } }
}

/// An 'aete' written field by field, as Rez would.
private struct AeteWriter {
    var b: [UInt8] = []
    mutating func u8(_ v: UInt8) { b.append(v) }
    mutating func i16(_ v: Int) { b += be16(v) }
    mutating func code(_ s: String) { b += Array(s.macRomanData!) }
    mutating func pstr(_ s: String) {
        let d = Array(s.macRomanData!)
        b.append(UInt8(d.count))
        b += d
    }
    mutating func align() { if b.count & 1 != 0 { b.append(0) } }
    mutating func header(language: Int = 0, script: Int = 0, suites: Int) {
        u8(1); u8(0); i16(language); i16(script); i16(suites)
    }
    mutating func suite(_ name: String, _ code: String) {
        pstr(name); pstr(""); align(); self.code(code); i16(1); i16(1)
    }
    mutating func emptySuite(_ name: String, _ code: String) {
        suite(name, code)
        i16(0); i16(0); i16(0); i16(0)
    }
}

private func sampleAete() -> [UInt8] {
    var w = AeteWriter()
    w.header(suites: 3)
    w.emptySuite("Required Suite", "reqd")
    w.emptySuite("Text Suite", "TEXT")
    w.suite("Widget Suite", "wdgs")
    w.i16(1) // events
    w.pstr("frob"); w.pstr("Frob widgets"); w.align(); w.code("wdgs"); w.code("frob")
    w.code("TEXT"); w.pstr("what happened"); w.align(); w.i16(0x8000)
    w.code("obj "); w.pstr("the widgets"); w.align(); w.i16(0x4000)
    w.i16(2)
    w.pstr("using"); w.align(); w.code("usng"); w.code("kind"); w.pstr("how"); w.align(); w.i16(0x2000)
    w.pstr("times"); w.align(); w.code("tims"); w.code("long"); w.pstr("how often"); w.align(); w.i16(0x8000)
    w.i16(3) // classes: thing, widget, widgets
    w.pstr("thing"); w.align(); w.code("thng"); w.pstr("A thing"); w.align(); w.i16(0); w.i16(0)
    w.pstr("widget"); w.align(); w.code("wdgt"); w.pstr("A widget"); w.align()
    w.i16(3)
    w.pstr(""); w.align(); w.code("c@#^"); w.code("thng"); w.pstr(""); w.align(); w.i16(0)
    w.pstr("name"); w.align(); w.code("pnam"); w.code("TEXT"); w.pstr("its name"); w.align(); w.i16(0x1000)
    w.pstr("kind"); w.align(); w.code("kind"); w.code("kind"); w.pstr("its kind"); w.align(); w.i16(0x2000)
    w.i16(1); w.code("cwor"); w.i16(3); w.code("indx"); w.code("name"); w.code("test")
    w.pstr("widgets"); w.align(); w.code("wdgt"); w.pstr("Every widget"); w.align()
    w.i16(1); w.pstr(""); w.align(); w.code("c@#!"); w.code("type"); w.pstr(""); w.align(); w.i16(1)
    w.i16(0)
    w.i16(1); w.pstr("is like"); w.align(); w.code("like"); w.pstr("Is like"); w.align() // comparisons
    w.i16(1); w.code("kind"); w.i16(2) // enumerations
    w.pstr("round"); w.align(); w.code("rond"); w.pstr("Round"); w.align()
    w.pstr("square"); w.align(); w.code("squa"); w.pstr(""); w.align()
    return w.b
}

/// Whether xmllint (already on the system) takes the sdef against the
/// system's DTD; nil if either is missing.
private func validates(_ sdef: String) -> Bool? {
    let dtd = "/System/Library/DTDs/sdef.dtd", lint = "/usr/bin/xmllint"
    guard FileManager.default.fileExists(atPath: dtd), FileManager.default.isExecutableFile(atPath: lint) else {
        return nil
    }
    let file = testTempRoot.appendingPathComponent("bluebox-test-\(UUID().uuidString).sdef")
    try? Data(sdef.utf8).write(to: file)
    defer { try? FileManager.default.removeItem(at: file) }
    let p = Process()
    p.executableURL = URL(fileURLWithPath: lint)
    p.arguments = ["--noout", "--nonet", "--dtdvalid", dtd, file.path]
    p.standardError = FileHandle.nullDevice
    try? p.run()
    p.waitUntilExit()
    return p.terminationStatus == 0
}

extension BlueBox {
    @Suite struct ScriptingDictionary {
        @Test func standardSuitesRead() {
            let codes = Terminology.standard.suites.map { $0.code }
            for c in ["reqd", "core", "TEXT", "qdrw", "qdsp", "tbls", "misc", "tpnm"] {
                #expect(codes.contains(fourCC(c)), "\(c)")
            }
            let core = Terminology.standard.suites.first { $0.code == fourCC("core") }!
            #expect(core.events.contains { $0.eventClass == fourCC("core") && $0.eventID == fourCC("crel") })
            #expect(core.classes.contains { $0.name == "document" && $0.code == fourCC("docu") })
            #expect(core.comparisons.contains { $0.code == fourCC("bgwt") })
        }

        @Test func programTermsAsSdef() throws {
            let t = try #require(Terminology(sampleAete()))
            #expect(t.suites.count == 3 && t.suites[2].events[0].parameters.count == 2)
            let sdef = t.sdef(title: "Widgets")
            #expect(sdef.contains("<command name=\"frob\" code=\"wdgsfrob\" description=\"Frob widgets\">"))
            #expect(sdef.contains("<direct-parameter description=\"the widgets\"><type type=\"specifier\" list=\"yes\"/>"))
            #expect(sdef.contains("<parameter name=\"using\" code=\"usng\" type=\"kind\" description=\"how\"/>"))
            #expect(sdef.contains("<parameter name=\"times\" code=\"tims\" type=\"integer\" optional=\"yes\""))
            #expect(sdef.contains("<result type=\"text\" description=\"what happened\"/>"))
            #expect(sdef.contains("<class name=\"widget\" code=\"wdgt\" description=\"A widget\" plural=\"widgets\" inherits=\"thing\">"))
            #expect(sdef.contains("<property name=\"name\" code=\"pnam\" type=\"text\" description=\"its name\"/>"))
            #expect(sdef.contains("<property name=\"kind\" code=\"kind\" type=\"kind\" access=\"r\""))
            #expect(sdef.contains("<element type=\"word\"><accessor style=\"index\"/><accessor style=\"name\"/><accessor style=\"test\"/></element>"))
            #expect(sdef.contains("<enumeration name=\"kind\" code=\"kind\">"))
            #expect(sdef.contains("<enumerator name=\"square\" code=\"squa\"/>"))
            // The empty suites take the standard ones' terms.
            #expect(sdef.contains("<command name=\"open\" code=\"aevtodoc\""))
            #expect(sdef.contains("<class name=\"word\" code=\"cwor\""))
            #expect(sdef.contains("plural=\"paragraphs\""))
            if let ok = validates(sdef) { #expect(ok) }
        }

        @Test func namesBecomeTerms() throws {
            var w = AeteWriter()
            w.header(script: 0, suites: 1)
            w.suite("$$$/AETE/Common/Photoshop=Photoshop", "PHTO")
            w.i16(1)
            w.pstr("$$$/Plugin/Extrude/Name=Extrude"); w.pstr(""); w.align(); w.code("Fltr"); w.code("Extr")
            w.code("null"); w.pstr(""); w.align(); w.i16(0x8000)
            w.code("#ImR"); w.pstr(""); w.align(); w.i16(0x8000)
            w.i16(1)
            w.pstr("$$$/AETE/Extrude/Size=&Size"); w.align(); w.code("ExtS"); w.code("long"); w.pstr(""); w.align(); w.i16(0)
            w.i16(0); w.i16(0); w.i16(0)
            let sdef = try #require(Terminology(w.b)).sdef(title: "Extrude")
            #expect(sdef.contains("<command name=\"Extrude\" code=\"FltrExtr\">"))
            #expect(sdef.contains("<parameter name=\"Size\" code=\"ExtS\" type=\"integer\"/>"))
            #expect(sdef.contains("<value-type name=\"type_23496D52\" code=\"#ImR\" hidden=\"yes\"/>"))
            if let ok = validates(sdef) { #expect(ok) }
        }

        /// A Japanese 'aete' (script 1): its names from Shift-JIS.
        @Test func scriptsOtherThanRoman() throws {
            var w = AeteWriter()
            w.header(language: 11, script: 1, suites: 1)
            let name: [UInt8] = [0x95, 0xB6, 0x8F, 0x91] // 文書
            w.b.append(UInt8(name.count)); w.b += name; w.pstr(""); w.align(); w.code("wdgs"); w.i16(1); w.i16(1)
            w.i16(0); w.i16(0); w.i16(0); w.i16(0)
            let t = try #require(Terminology(w.b))
            #expect(t.suites[0].name == "文書")
        }

        @Test func noTermsGivesDoScript() {
            let sdef = Terminology.minimalSdef(title: "Plain")
            #expect(sdef.contains("code=\"miscdosc\"") && sdef.contains("code=\"aevtquit\""))
            if let ok = validates(sdef) { #expect(ok) }
        }

        @Test func choosingAndScsz() throws {
            var fork = ResourceFork()
            var french = AeteWriter()
            french.header(language: 1, suites: 1)
            french.emptySuite("Suite minimale", "reqd")
            fork.set("aete", 0, french.b)
            fork.set("aete", 1, sampleAete())
            #expect(Terminology.of(fork: fork)?.language == 0) // English over the default
            #expect(!Terminology.launchToGetTerminology(fork: fork))
            fork.set("scsz", 0, [0x80, 0] + [UInt8](repeating: 0, count: 12))
            #expect(Terminology.launchToGetTerminology(fork: fork))
        }

        #if os(macOS) // a program's Get AETE reply is read with the host's Apple events
        /// Get AETE's reply: a list of the program's and its plug-ins' terms.
        @Test func getAETEReply() throws {
            func entry(_ k: String, _ t: String, _ d: [UInt8]) -> [UInt8] {
                be32(fourCC(k)) + be32(fourCC(t)) + be32(UInt32(d.count)) + d + (d.count & 1 == 1 ? [0] : [])
            }
            let one = sampleAete()
            var other = AeteWriter()
            other.header(suites: 1)
            other.emptySuite("Plug-in Suite", "plug")
            let list = be32(fourCC("BLst")) + be32(2) + entry("\0\0\0\0", "aete", one) + entry("\0\0\0\0", "aete", other.b)
            let reply = be32(fourCC("BRec")) + be32(0) + be32(1) + entry("----", "list", list)
            let t = try #require(Terminology.list(flattened: reply))
            #expect(t.suites.map { $0.code } == [fourCC("reqd"), fourCC("TEXT"), fourCC("wdgs"), fourCC("plug")])
        }
        #endif
    }

    #if canImport(AppKit) // the host's Apple event descriptors are Foundation's on macOS alone
    @Suite struct HostDescriptors {
        private func c(_ s: String) -> FourCharCode { fourCC(s) }

        /// word 2 of document 1, with a whose clause and a range inside.
        private func objectSpecifier() -> NSAppleEventDescriptor {
            func obj(_ want: String, _ form: String, _ seld: NSAppleEventDescriptor,
                     from: NSAppleEventDescriptor) -> NSAppleEventDescriptor {
                let r = NSAppleEventDescriptor.record()
                r.setDescriptor(NSAppleEventDescriptor(typeCode: c(want)), forKeyword: c("want"))
                r.setDescriptor(NSAppleEventDescriptor(enumCode: c(form)), forKeyword: c("form"))
                r.setDescriptor(seld, forKeyword: c("seld"))
                r.setDescriptor(from, forKeyword: c("from"))
                return r.coerce(toDescriptorType: c("obj "))!
            }
            let doc = obj("docu", "indx", NSAppleEventDescriptor(int32: 1), from: .null())
            let cmp = NSAppleEventDescriptor.record()
            cmp.setDescriptor(NSAppleEventDescriptor(enumCode: c("bgwt")), forKeyword: c("relo"))
            cmp.setDescriptor(NSAppleEventDescriptor(descriptorType: c("exmn"), data: nil)!, forKeyword: c("obj1"))
            cmp.setDescriptor(NSAppleEventDescriptor(string: "café\n"), forKeyword: c("obj2"))
            let terms = NSAppleEventDescriptor.list()
            terms.insert(cmp.coerce(toDescriptorType: c("cmpd"))!, at: 0)
            let logi = NSAppleEventDescriptor.record()
            logi.setDescriptor(NSAppleEventDescriptor(enumCode: c("NOT ")), forKeyword: c("logc"))
            logi.setDescriptor(terms, forKeyword: c("term"))
            let whose = obj("cwor", "test", logi.coerce(toDescriptorType: c("logi"))!, from: doc)
            let range = NSAppleEventDescriptor.record()
            range.setDescriptor(NSAppleEventDescriptor(int32: 2), forKeyword: c("star"))
            range.setDescriptor(NSAppleEventDescriptor(int32: -1), forKeyword: c("stop"))
            return obj("cha ", "rang", range.coerce(toDescriptorType: c("rang"))!, from: whose)
        }

        @Test func roundTrips() {
            let spec = objectSpecifier()
            let (t, data) = ClassicAppleEvents.encode(spec)
            #expect(t == c("obj ") && Array(data.prefix(4)) == Array("BRec".utf8))
            let back = ClassicAppleEvents.decode(t, data[...])
            #expect(back.description == spec.description.replacingOccurrences(of: "café\n", with: "café\r"))
            // Big-endian codes and numbers, MacRoman text with Mac line ends.
            #expect(ClassicAppleEvents.encode(NSAppleEventDescriptor(int32: 1)).1 == [0, 0, 0, 1])
            #expect(ClassicAppleEvents.encode(NSAppleEventDescriptor(enumCode: c("indx"))).1 == Array("indx".utf8))
            #expect(ClassicAppleEvents.encode(NSAppleEventDescriptor(string: "Café\n")) == (c("TEXT"), [0x43, 0x61, 0x66, 0x8E, 0x0D]))
            #expect(ClassicAppleEvents.encode(NSAppleEventDescriptor(double: 1.5)).1 == [0x3F, 0xF8, 0, 0, 0, 0, 0, 0])
            #expect(ClassicAppleEvents.encode(NSAppleEventDescriptor(boolean: true)) == (c("bool"), [1]))
            let date = NSAppleEventDescriptor(date: Date(timeIntervalSince1970: 0))
            let (dt, dd) = ClassicAppleEvents.encode(date)
            #expect(dt == c("ldt ") && ClassicAppleEvents.decode(dt, dd[...]).dateValue == date.dateValue)
            let point = NSAppleEventDescriptor(descriptorType: c("QDpt"), bytes: [UInt16(10).littleEndian, UInt16(20).littleEndian], length: 4)!
            #expect(ClassicAppleEvents.encode(point).1 == [0, 10, 0, 20])
            // Back: Unicode text, reals for SANE's extended and Fixed.
            #expect(ClassicAppleEvents.decode(c("TEXT"), [0x43, 0x61, 0x66, 0x8E][...]).stringValue == "Café")
            #expect(ClassicAppleEvents.decode(c("itxt"), [0, 0, 0, 0, 0x41][...]).stringValue == "A")
            #expect(ClassicAppleEvents.decode(c("exte"), [0x3F, 0xFF, 0xC0, 0, 0, 0, 0, 0, 0, 0][...]).doubleValue == 1.5)
            #expect(ClassicAppleEvents.decode(c("fixd"), [0, 1, 0x80, 0][...]).doubleValue == 1.5)
        }

        @Test func filesAsHostPaths() {
            let url = URL(fileURLWithPath: "/tmp/some folder/a file.txt")
            let (t, d) = ClassicAppleEvents.encode(NSAppleEventDescriptor(fileURL: url))
            #expect(t == c("bbfp") && Array(d.prefix(4)) == Array("fss ".utf8))
            #expect(String(decoding: d.dropFirst(4), as: UTF8.self) == url.path)
            #expect(ClassicAppleEvents.decode(t, d[...]).fileURLValue?.path == url.path)
        }

        @Test func repliesAndErrors() {
            func entry(_ k: String, _ t: String, _ d: [UInt8]) -> [UInt8] {
                be32(fourCC(k)) + be32(fourCC(t)) + be32(UInt32(d.count)) + d + (d.count & 1 == 1 ? [0] : [])
            }
            let flat = be32(fourCC("BRec")) + be32(1) + be32(2) + entry("evcl", "type", Array("aevt".utf8))
                + entry("errn", "shor", [0xF9, 0x40]) + entry("errs", "TEXT", Array("No such word".utf8))
            let reply = NSAppleEventDescriptor.appleEvent(withEventClass: c("aevt"), eventID: c("ansr"),
                                                          targetDescriptor: nil, returnID: -1, transactionID: 0)
            ClassicAppleEvents.fill(reply: reply, flat: flat, error: 0)
            #expect(reply.paramDescriptor(forKeyword: c("errn"))?.int32Value == -1728)
            #expect(reply.paramDescriptor(forKeyword: c("errs"))?.stringValue == "No such word")
            let unhandled = NSAppleEventDescriptor.appleEvent(withEventClass: c("aevt"), eventID: c("ansr"),
                                                              targetDescriptor: nil, returnID: -1, transactionID: 0)
            ClassicAppleEvents.fill(reply: unhandled, flat: nil, error: 0)
            #expect(unhandled.paramDescriptor(forKeyword: c("errn"))?.int32Value == -1708)
        }
    }
    #endif

    #if canImport(AppKit) // the host's Apple event descriptors are Foundation's on macOS alone
    /// Host events through the Apple Event Manager to a program's handler.
    @Suite struct HostEventsToTheProgram {
        func takeEvent() -> UInt32? {
            let e = tb_NewPtr(Int32(EventRecord_SIZEOF), false, true)
            guard tb_GetNextEvent(0x0400, e) != 0, rd16(e) == 23 else { return nil }
            return e
        }

        func getEvent() -> NSAppleEventDescriptor {
            let e = NSAppleEventDescriptor.appleEvent(withEventClass: fourCC("core"), eventID: fourCC("getd"),
                                                      targetDescriptor: nil, returnID: 7, transactionID: 0)
            let r = NSAppleEventDescriptor.record()
            r.setDescriptor(NSAppleEventDescriptor(typeCode: fourCC("cwor")), forKeyword: fourCC("want"))
            r.setDescriptor(NSAppleEventDescriptor(enumCode: fourCC("indx")), forKeyword: fourCC("form"))
            r.setDescriptor(NSAppleEventDescriptor(int32: 2), forKeyword: fourCC("seld"))
            r.setDescriptor(.null(), forKeyword: fourCC("from"))
            e.setParam(r.coerce(toDescriptorType: fourCC("obj "))!, forKeyword: fourCC("----"))
            return e
        }

        /// The object specifier reaches the handler as one; its result and
        /// error come back to the host's reply.
        @Test func getAWord() {
            launchTestApp(sizeFlags: 0x0040)
            guestStack()
            var form: UInt32 = 0, index: UInt32 = 0
            var fail = false
            let handler = pascalProc([4, 4, 4]) { a in
                let d = newDesc()
                #expect(tb_AEGetParamDesc(a[0], code("----"), code("****"), d) == 0)
                #expect(descType(d) == fourCC("obj "))
                let v = tb_NewPtr(4, false, true)
                _ = tb_AEGetParamPtr(d, code("form"), code("enum"), 0, v, 4, 0)
                form = rd32(v)
                _ = tb_AEGetParamPtr(d, code("seld"), code("long"), 0, v, 4, 0)
                index = rd32(v)
                if fail {
                    let text = Array("Can't get that".utf8)
                    _ = tb_AEPutParamPtr(a[1], code("errs"), code("TEXT"), guestBytes(text), Int32(text.count))
                    return -1728
                }
                let word: [UInt8] = [0x43, 0x61, 0x66, 0x8E] // Café
                _ = tb_AEPutParamPtr(a[1], code("----"), code("TEXT"), guestBytes(word), 4)
                return 0
            }
            _ = tb_AEInstallEventHandler(code("core"), code("getd"), handler, 0, 0)
            for failing in [false, true] {
                fail = failing
                let reply = NSAppleEventDescriptor.appleEvent(withEventClass: fourCC("aevt"), eventID: fourCC("ansr"),
                                                              targetDescriptor: nil, returnID: 7, transactionID: 0)
                let done = DispatchSemaphore(value: 0)
                let queue = DispatchQueue(label: "reply")
                ClassicAppleEvents.send(getEvent(), call: ClassicAppleEventCall(queue: queue) { flat, err in
                    ClassicAppleEvents.fill(reply: reply, flat: flat, error: err)
                    done.signal()
                })
                guard let e = takeEvent() else { Issue.record("no event"); return }
                _ = tb_AEProcessAppleEvent(e)
                #expect(done.wait(timeout: .now() + 5) == .success)
                #expect(form == fourCC("indx") && index == 2)
                if failing {
                    #expect(reply.paramDescriptor(forKeyword: fourCC("errn"))?.int32Value == -1728)
                    #expect(reply.paramDescriptor(forKeyword: fourCC("errs"))?.stringValue == "Can't get that")
                } else {
                    #expect(reply.paramDescriptor(forKeyword: fourCC("----"))?.stringValue == "Café")
                    #expect(reply.paramDescriptor(forKeyword: fourCC("errn")) == nil)
                }
            }
        }

        /// A handler that suspends the event answers when it resumes it; an
        /// event never answered times out.
        @Test func suspendedAndTimedOut() {
            launchTestApp(sizeFlags: 0x0040)
            guestStack()
            let kept = newDesc(), keptReply = newDesc()
            let handler = pascalProc([4, 4, 4]) { a in
                gmemcpy(kept, a[0], 8)
                gmemcpy(keptReply, a[1], 8)
                _ = tb_AESuspendTheCurrentEvent(a[0])
                return 0
            }
            _ = tb_AEInstallEventHandler(code("core"), code("getd"), handler, 0, 0)
            var answer: ([UInt8]?, Int16)?
            let done = DispatchSemaphore(value: 0)
            let queue = DispatchQueue(label: "reply")
            ClassicAppleEvents.send(getEvent(), call: ClassicAppleEventCall(queue: queue) { flat, err in
                answer = (flat, err)
                done.signal()
            })
            guard let e = takeEvent() else { Issue.record("no event"); return }
            _ = tb_AEProcessAppleEvent(e)
            #expect(done.wait(timeout: .now() + 0.2) == .timedOut) // not yet
            _ = tb_AEPutParamPtr(keptReply, code("----"), code("long"), guestLong(5), 4)
            #expect(tb_AEResumeTheCurrentEvent(kept, keptReply, 0, 0) == 0)
            #expect(done.wait(timeout: .now() + 5) == .success)
            let reply = NSAppleEventDescriptor.appleEvent(withEventClass: fourCC("aevt"), eventID: fourCC("ansr"),
                                                          targetDescriptor: nil, returnID: 7, transactionID: 0)
            ClassicAppleEvents.fill(reply: reply, flat: answer?.0, error: answer?.1 ?? 0)
            #expect(reply.paramDescriptor(forKeyword: fourCC("----"))?.int32Value == 5)

            // Timed out: a tick's timeout, and a short grace.
            let grace = ClassicAppleEvents.timeoutGrace
            ClassicAppleEvents.timeoutGrace = 0.1
            defer { ClassicAppleEvents.timeoutGrace = grace }
            let quick = getEvent()
            quick.setAttribute(NSAppleEventDescriptor(int32: 1), forKeyword: fourCC("timo"))
            answer = nil
            ClassicAppleEvents.send(quick, call: ClassicAppleEventCall(queue: queue) { flat, err in
                answer = (flat, err)
                done.signal()
            })
            if let e = takeEvent() { _ = tb_AEProcessAppleEvent(e) } // suspended, and never resumed
            #expect(done.wait(timeout: .now() + 5) == .success)
            #expect(answer?.0 == nil && answer?.1 == -1712)
        }

        /// Files arrive as FSSpecs on Blue Box's volumes.
        @Test func filesArriveAsFSSpecs() throws {
            launchTestApp(sizeFlags: 0x0040)
            guestStack()
            let dir = testTempRoot.appendingPathComponent("bluebox-ae-\(UUID().uuidString)")
            try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
            defer { try? FileManager.default.removeItem(at: dir) }
            let file = dir.appendingPathComponent("Letter")
            try Data("hi".utf8).write(to: file)
            var name = ""
            let handler = pascalProc([4, 4, 4]) { a in
                let spec = tb_NewPtr(Int32(FSSpec_SIZEOF), false, true)
                #expect(tb_AEGetParamPtr(a[0], code("kfil"), code("fss "), 0, spec, Int32(FSSpec_SIZEOF), 0) == 0)
                let n = Int(rd8(spec + 6))
                name = String(decoding: (0..<n).map { rd8(spec + 7 + UInt32($0)) }, as: UTF8.self)
                return 0
            }
            _ = tb_AEInstallEventHandler(code("core"), code("save"), handler, 0, 0)
            let e = NSAppleEventDescriptor.appleEvent(withEventClass: fourCC("core"), eventID: fourCC("save"),
                                                      targetDescriptor: nil, returnID: -1, transactionID: 0)
            e.setParam(NSAppleEventDescriptor(fileURL: file), forKeyword: fourCC("kfil"))
            ClassicAppleEvents.send(e, call: nil)
            guard let ev = takeEvent() else { Issue.record("no event"); return }
            _ = tb_AEProcessAppleEvent(ev)
            #expect(name == "Letter")
        }
    }
    #endif

    /// AEResolve's whose descriptors, marking, and selections over a whose
    /// clause.
    @Suite struct WhoseAndMarking {
        /// Five words; tokens 'Word' with their index.
        func install(_ seen: @escaping (UInt32, UInt32) -> Void) {
            guestStack()
            let words = pascalProc([4, 4, 4, 4, 4, 4, 4]) { a in
                let form = a[3], seld = a[4]
                seen(form, seld)
                var i: UInt32 = 1
                if form == fourCC("indx") { i = rd32(rd32(rd32(seld + 4))) }
                guard i >= 1 && i <= 5 else { return -1728 }
                _ = tb_AECreateDesc(code("Word"), guestLong(i), 4, a[5])
                return 0
            }
            _ = tb_AEInstallObjectAccessor(code("cwor"), code("null"), words, 0, 0)
            // Words 2, 4 and 5 pass any test.
            let compare = pascalProc([4, 4, 4, 4]) { a in
                let i = longs(a[1]).first ?? 0
                wr8(a[3], [2, 4, 5].contains(i) ? 1 : 0)
                return 0
            }
            let count = pascalProc([4, 4, 4, 4]) { a in wr32(a[3], 5); return 0 }
            #expect(tb_AESetObjectCallbacks(compare, count, 0, 0, 0, 0, 0) == 0)
        }

        /// every word whose it = "x" (the operands don't matter here).
        func everyWordWhose() -> UInt32 {
            let exmn = newDesc(), text = newDesc(), cmp = newDesc(), spec = newDesc()
            _ = tb_AECreateDesc(code("exmn"), 0, 0, exmn)
            _ = tb_AECreateDesc(code("TEXT"), guestBytes([0x78]), 1, text)
            #expect(tb_CreateCompDescriptor(code("=   "), exmn, text, 1, cmp) == 0)
            #expect(tb_CreateObjSpecifier(code("cwor"), 0, code("test"), cmp, 1, spec) == 0)
            return spec
        }

        func ordinal(_ o: String, of spec: UInt32) -> UInt32 {
            let key = newDesc(), out = newDesc()
            _ = tb_AECreateDesc(code("abso"), guestLong(fourCC(o)), 4, key)
            #expect(tb_CreateObjSpecifier(code("cwor"), spec, code("abso"), key, 1, out) == 0)
            return out
        }

        /// Without kAEIDoWhose the test runs here; "first word whose" is
        /// taken from the words that pass, not asked of each of them.
        @Test func firstOfTheWordsThatPass() {
            launchTestApp()
            install { _, _ in }
            let token = newDesc()
            #expect(tb_AEResolve(everyWordWhose(), 0, token) == 0)
            #expect(descType(token) == fourCC("list"))
            #expect(tb_AEResolve(ordinal("firs", of: everyWordWhose()), 0, token) == 0)
            #expect(descType(token) == fourCC("Word") && longs(token) == [2])
            #expect(tb_AEResolve(ordinal("last", of: everyWordWhose()), 0, token) == 0)
            #expect(longs(token) == [5])
            let two = newDesc(), spec = newDesc()
            _ = tb_CreateOffsetDescriptor(-2, two)
            _ = tb_CreateObjSpecifier(code("cwor"), everyWordWhose(), code("indx"), two, 1, spec)
            #expect(tb_AEResolve(spec, 0, token) == 0 && longs(token) == [4])
        }

        /// kAEIDoWhose: the accessor gets formWhose and a whose descriptor
        /// of the index and the test.
        @Test func whoseDescriptors() {
            launchTestApp()
            var got: [(UInt32, UInt32, UInt32)] = [] // form, the index's type, its value
            install { form, seld in
                guard form == fourCC("whos") else { return }
                #expect(descType(seld) == fourCC("whos"))
                let index = newDesc(), test = newDesc()
                #expect(tb_AEGetParamDesc(seld, code("kidx"), code("****"), index) == 0)
                #expect(tb_AEGetParamDesc(seld, code("ktst"), code("****"), test) == 0)
                #expect(descType(test) == fourCC("cmpd"))
                got.append((form, descType(index), longs(index).first ?? 0))
            }
            let token = newDesc()
            #expect(tb_AEResolve(everyWordWhose(), 1, token) == 0)
            #expect(tb_AEResolve(ordinal("firs", of: everyWordWhose()), 1, token) == 0)
            #expect(got.count == 2)
            #expect(got.first.map { $0.1 == fourCC("abso") && $0.2 == fourCC("all ") } == true)
            #expect(got.last.map { $0.1 == fourCC("abso") && $0.2 == fourCC("firs") } == true)
        }

        /// kAEIDoMarking: a mark token, each word that passes marked, and the
        /// marks narrowed to the second and third.
        @Test func markingCallbacks() {
            launchTestApp()
            install { _, _ in }
            var marks: [(UInt32, UInt32)] = []
            var adjusted: [UInt32] = []
            let getMark = pascalProc([4, 4, 4]) { a in
                _ = tb_AECreateDesc(code("Mark"), guestLong(0), 4, a[2])
                return 0
            }
            let mark = pascalProc([4, 4, 4]) { a in
                marks.append((longs(a[0]).first ?? 0, a[2]))
                return 0
            }
            let adjust = pascalProc([4, 4, 4]) { a in
                adjusted = [a[0], a[1]]
                return 0
            }
            let count = pascalProc([4, 4, 4, 4]) { a in wr32(a[3], 5); return 0 }
            let compare = pascalProc([4, 4, 4, 4]) { a in
                wr8(a[3], [2, 4, 5].contains(longs(a[1]).first ?? 0) ? 1 : 0)
                return 0
            }
            #expect(tb_AESetObjectCallbacks(compare, count, 0, getMark, mark, adjust, 0) == 0)
            let star = newDesc(), stop = newDesc(), range = newDesc(), spec = newDesc(), ccnt = newDesc()
            _ = tb_AECreateDesc(code("ccnt"), 0, 0, ccnt)
            let k2 = newDesc(), k3 = newDesc()
            _ = tb_CreateOffsetDescriptor(2, k2)
            _ = tb_CreateOffsetDescriptor(3, k3)
            _ = tb_CreateObjSpecifier(code("cwor"), ccnt, code("indx"), k2, 0, star)
            _ = tb_CreateObjSpecifier(code("cwor"), ccnt, code("indx"), k3, 0, stop)
            _ = tb_CreateRangeDescriptor(star, stop, 1, range)
            _ = tb_CreateObjSpecifier(code("cwor"), everyWordWhose(), code("rang"), range, 1, spec)
            let token = newDesc()
            #expect(tb_AEResolve(spec, 4, token) == 0)
            #expect(descType(token) == fourCC("Mark"))
            #expect(marks.map { $0.0 } == [2, 4, 5] && marks.map { $0.1 } == [1, 2, 3])
            #expect(adjusted == [2, 3])
        }
    }

    /// AESend waiting for another run's reply calls the program's idle
    /// procedure meanwhile, which may cancel the wait.
    @Suite(.serialized) struct WaitingForAReply {
        /// A stand-in for another run: answers each event after `delay`.
        final class FakeRun: @unchecked Sendable {
            let path: String
            let fd: Int32
            init(signature: String, delay: TimeInterval) {
                path = String(cString: aem_socket_folder()) + "/1." + String(format: "%08X", fourCC(signature))
                unlink(path)
                fd = socket(AF_UNIX, SOCK_STREAM, 0)
                var sa = sockaddr_un()
                sa.sun_family = sa_family_t(AF_UNIX)
                withUnsafeMutableBytes(of: &sa.sun_path) { p in
                    _ = path.withCString { strncpy(p.baseAddress!.assumingMemoryBound(to: CChar.self), $0, p.count - 1) }
                }
                _ = withUnsafePointer(to: &sa) {
                    $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { bind(fd, $0, socklen_t(MemoryLayout<sockaddr_un>.size)) }
                }
                listen(fd, 4)
                let listener = fd
                Thread.detachNewThread {
                    while true {
                        let c = accept(listener, nil, nil)
                        if c < 0 { return }
                        var head = [UInt8](repeating: 0, count: 8)
                        guard read(c, &head, 8) == 8 else { close(c); continue }
                        let n = Int(UInt32(head[0]) << 24 | UInt32(head[1]) << 16 | UInt32(head[2]) << 8 | UInt32(head[3])) - 4
                        var body = [UInt8](repeating: 0, count: max(n, 1))
                        var got = 0
                        while got < n {
                            let k = body.withUnsafeMutableBytes { read(c, $0.baseAddress! + got, n - got) }
                            if k <= 0 { break }
                            got += k
                        }
                        Thread.sleep(forTimeInterval: delay)
                        // The reply: no error, an empty record.
                        let reply = be32(fourCC("BRec")) + be32(0) + be32(0)
                        let out = be32(UInt32(reply.count + 4)) + be32(0) + reply
                        _ = out.withUnsafeBytes { write(c, $0.baseAddress!, out.count) }
                        close(c)
                    }
                }
            }
            deinit {
                close(fd)
                unlink(path)
            }
        }

        @Test func idleProcedureRunsAndCancels() {
            launchTestApp(sizeFlags: 0x0040)
            guestStack()
            let run = FakeRun(signature: "FaKe", delay: 0.4)
            defer { withExtendedLifetime(run) {} }
            var idles = 0
            var cancel = false
            // FUNCTION (VAR theEvent: EventRecord; VAR sleepTime: LONGINT; VAR mouseRgn: RgnHandle): BOOLEAN
            let idle = pascalProc([4, 4, 4]) { a in
                idles += 1
                wr32(a[1], 1)
                return cancel ? 0x0100 : 0 // a Boolean, in the high byte
            }
            func send() -> Int16 {
                let addr = newDesc(), evt = newDesc(), reply = newDesc()
                _ = tb_AECreateDesc(code("sign"), guestLong(fourCC("FaKe")), 4, addr)
                _ = tb_AECreateAppleEvent(code("core"), code("getd"), addr, -1, 0, evt)
                return tb_AESend(evt, reply, 3, 0, -1, idle, 0) // kAEWaitReply
            }
            #expect(send() == 0)
            #expect(idles > 0)
            cancel = true
            idles = 0
            #expect(send() == -1711) // errAEWaitCanceled
            #expect(idles == 1)
        }
    }
}

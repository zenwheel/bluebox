import CCore
#if canImport(Darwin)
import Darwin
#endif
import ForkStore
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// Open Transport's TCP/IP configuration and link layer: the Network
    /// Setup library (CfgOpenTpt's OTCfg* calls on the configuration
    /// database, the host's TCP/IP read into it), the Ethernet ports' DLPI
    /// drivers on the simulated segment, Ethernet endpoints, and the link
    /// stream TCP/IP builds below IP with the modules its configuration names.
    @Suite(.serialized) struct OpenTransportNetwork {
        static let segmentPort: UInt16 = 19560 + UInt16(getpid() % 400)

        @discardableResult
        func ot(_ name: String, _ args: UInt32...) -> UInt32 {
            withUnsafeMutableBytes(of: &g_ppc.gpr) { raw in
                for (i, a) in args.enumerated() { raw.storeBytes(of: a, toByteOffset: (3 + i) * 4, as: UInt32.self) }
            }
            guard let fn = cfm_export_fn(name) else {
                Issue.record("\(name) is not exported")
                return 0xFFFF_FFFF
            }
            fn(&g_ppc)
            return g_ppc.gpr.3
        }

        func err(_ v: UInt32) -> Int32 { Int32(bitPattern: v) }
        func block(_ n: Int) -> UInt32 {
            // the test app's heap is small: the system heap when it is full
            let p = tb_NewPtr(Int32(n), false, true)
            let q = p != 0 ? p : tb_NewPtr(Int32(n), true, true)
            #expect(q != 0, "no room for \(n) bytes")
            return q
        }
        func fcc(_ s: String) -> UInt32 { s.utf8.reduce(0) { $0 << 8 | UInt32($1) } }
        func long(_ v: UInt32) -> [UInt8] { [UInt8(v >> 24), UInt8((v >> 16) & 255), UInt8((v >> 8) & 255), UInt8(v & 255)] }
        func short(_ v: UInt32) -> [UInt8] { [UInt8((v >> 8) & 255), UInt8(v & 255)] }

        func cstr(_ s: String) -> UInt32 {
            let bytes = Array(s.utf8)
            let p = block(bytes.count + 1)
            for (i, b) in bytes.enumerated() { wr8(p + UInt32(i), b) }
            return p
        }

        func put(_ bytes: [UInt8], at p: UInt32) { for (i, b) in bytes.enumerated() { wr8(p + UInt32(i), b) } }
        func get(_ p: UInt32, _ n: Int) -> [UInt8] { (0..<UInt32(n)).map { rd8(p + $0) } }
        func pstr(_ s: String) -> [UInt8] { [UInt8(s.utf8.count)] + Array(s.utf8) }

        func setUp() {
            setenv("BLUEBOX_ENET_PORT", "\(Self.segmentPort)", 1)
            unlink(testSystemFolder + "/Preferences/Blue Box Network Setup")
            unlink(testSystemFolder + "/Preferences/TCP:IP Preferences")
            unlink(testSystemFolder + "/Preferences/._TCP:IP Preferences")
            launchTestApp()
            _ = initToolbox()
            #expect(cfm_ppc_cpu())
        }

        // ---- PowerPC routines ----

        func routine(_ words: [UInt32]) -> UInt32 {
            let code = block(words.count * 4), tv = block(8)
            for (i, w) in words.enumerated() { wr32(code + UInt32(i * 4), w) }
            wr32(tv, code)
            return tv
        }

        func native(_ name: String) -> UInt32 {
            guard let fn = cfm_export_fn(name) else {
                Issue.record("\(name) is not exported")
                return 0
            }
            return cfm_native_tvector(fn, name)
        }

        func load12(_ a: UInt32) -> [UInt32] { [0x3D80_0000 | (a >> 16), 0x618C_0000 | (a & 0xFFFF)] }
        func tail(_ name: String) -> [UInt32] { load12(native(name)) + [0x800C_0000, 0x7C09_03A6, 0x4E80_0420] }
        func count(_ a: UInt32) -> [UInt32] {
            [0x3D60_0000 | (a >> 16), 0x616B_0000 | (a & 0xFFFF), 0x814B_0000, 0x394A_0001, 0x914B_0000]
        }

        // ---- The configuration database ----

        struct DB {
            let ref: UInt32, area: UInt32
        }

        func openDB() -> DB {
            let db = block(4), area = block(4)
            #expect(ot("OTCfgOpenDatabase", db) == 0 && rd32(db) != 0)
            #expect(ot("OTCfgGetCurrentArea", rd32(db), area) == 0 && rd32(area) != 0)
            return DB(ref: rd32(db), area: rd32(area))
        }

        /// The entities of a kind in an area: their references (264 bytes each).
        func entities(_ db: DB, _ area: UInt32, _ cls: String, _ type: String) -> [UInt32] {
            let n = block(4), refs = block(264 * 16), infos = block(336 * 16)
            wr32(n, 16)
            #expect(ot("OTCfgGetEntitiesList", db.ref, area, fcc(cls), fcc(type), n, refs, infos) == 0)
            tb_DisposePtr(infos)
            let count = min(rd32(n), 16)
            let kept = block(264 * Int(max(count, 1)))
            for i in 0..<(264 * count) { wr8(kept + i, rd8(refs + i)) }
            tb_DisposePtr(refs)
            tb_DisposePtr(n)
            return (0..<count).map { kept + 264 * $0 }
        }

        func prefs(_ db: DB, _ ref: UInt32, write: Bool = false) -> UInt32 {
            let acc = block(4)
            #expect(ot("OTCfgOpenPrefs", db.ref, ref, write ? 1 : 0, acc) == 0)
            return rd32(acc)
        }

        func readPref(_ acc: UInt32, _ type: String) -> [UInt8]? {
            let size = block(4)
            #expect(size != 0)
            defer { tb_DisposePtr(size) }
            guard ot("OTCfgGetPrefsSize", acc, fcc(type), size) == 0 else { return nil }
            let n = Int(rd32(size))
            guard n < 0x10000 else {
                Issue.record("'\(type)' is \(n) bytes")
                return nil
            }
            let buf = block(max(n, 1))
            #expect(buf != 0, "\(type) \(n) bytes: \(memErr())")
            defer { tb_DisposePtr(buf) }
            #expect(ot("OTCfgGetPrefs", acc, fcc(type), buf, UInt32(n)) == 0)
            return get(buf, n)
        }

        func writePref(_ acc: UInt32, _ type: String, _ bytes: [UInt8]) -> Int32 {
            let buf = block(max(bytes.count, 1))
            put(bytes, at: buf)
            return err(ot("OTCfgSetPrefs", acc, fcc(type), buf, UInt32(bytes.count)))
        }

        @Test func tcpipConfigurationIsTheHosts() {
            setUp()
            let db = openDB()
            let n = block(4)
            #expect(ot("OTCfgGetAreasCount", db.ref, n) == 0 && rd32(n) == 1)
            let tcp = entities(db, db.area, "otnc", "tcp4")
            #expect(tcp.count == 1)
            for kind in ["atlk", "modm", "ara "] { #expect(entities(db, db.area, "otnc", kind).count == 1, "\(kind)") }
            #expect(entities(db, db.area, "otsc", "otst").count == 1)
            #expect(entities(db, db.area, "****", "****").count >= 9)
            let acc = prefs(db, tcp[0])
            // 'iitf': one interface, the host's address and mask (OTInetGetInterfaceInfo's).
            let iitf = readPref(acc, "iitf") ?? []
            #expect(iitf.count == 2 + 1 + 4 + 4 + 1 + 36 + 32 + 4 && iitf[1] == 1)
            let info = block(512)
            if ot("OTInetGetInterfaceInfo", info, 0) == 0 {
                #expect(Array(iitf[3..<7]) == get(info, 4))
                #expect(Array(iitf[7..<11]) == get(info + 4, 4))
            }
            #expect(Array(iitf[12..<17]) == pstr("enet"))
            // The router, the name servers and the search domains are there too.
            #expect((readPref(acc, "irte")?.count ?? 0) >= 2)
            let idns = readPref(acc, "idns") ?? []
            #expect(idns.count >= 2 && idns.count == 2 + 4 * (Int(idns[0]) << 8 | Int(idns[1])), "\(idns)")
            #expect(readPref(acc, "ihst") != nil && readPref(acc, "isdm") != nil)
            #expect(readPref(acc, "unld") == short(2), "\(String(describing: readPref(acc, "unld")))")
            // Too small a buffer: as much as fits, and kCfgErrDataTruncated.
            let small = block(4)
            #expect(err(ot("OTCfgGetPrefs", acc, fcc("iitf"), small, 4)) == -3298 && get(small, 4) == Array(iitf[0..<4]))
            #expect(err(ot("OTCfgGetPrefs", acc, fcc("zzzz"), small, 4)) == -3297)
            // The table of contents lists them all.
            #expect(ot("OTCfgGetPrefsTOCCount", acc, n) == 0 && rd32(n) >= 12)
            let toc = block(8 * Int(rd32(n)))
            #expect(ot("OTCfgGetPrefsTOC", acc, n, toc) == 0)
            #expect((0..<rd32(n)).contains { rd32(toc + 8 * $0 + 4) == fcc("iitf") && rd16(toc + 8 * $0) == 84 })
            // Not open to write: no setting.
            #expect(writePref(acc, "crpt", pstr("spy")) == -54)
            #expect(ot("OTCfgClosePrefs", acc) == 0)
            #expect(ot("OTCfgCloseDatabase", block(4)) != 0) // not a database
        }

        @Test func changesAreCommittedKeptAndNotified() {
            setUp()
            let db = openDB()
            let calls = block(4)
            #expect(ot("OTCfgInstallNotifier", db.ref, fcc("otnc"), fcc("tcp4"), routine(count(calls) + [0x4E80_0020]), 0) == 0)
            let w = block(4)
            #expect(ot("OTCfgBeginAreaModifications", db.ref, db.area, w) == 0 && rd32(w) != db.area)
            #expect(err(ot("OTCfgBeginAreaModifications", db.ref, db.area, block(4))) == -3294) // one writer
            let wref = entities(db, rd32(w), "otnc", "tcp4")[0]
            let acc = prefs(db, wref, write: true)
            let before = readPref(acc, "iitf")
            #expect(writePref(acc, "crpt", pstr("spy")) == 0)
            // The host's own settings stay as the host has them.
            #expect(writePref(acc, "iitf", [0, 1, 0, 10, 0, 0, 1]) == 0)
            #expect(readPref(acc, "iitf") == before)
            #expect(ot("OTCfgClosePrefs", acc) == 0)
            // Not seen in the area itself until committed.
            let racc = prefs(db, entities(db, db.area, "otnc", "tcp4")[0])
            #expect(readPref(racc, "crpt") == nil)
            ot("OTCfgClosePrefs", racc)
            #expect(ot("OTCfgCommitAreaModifications", db.ref, db.area, rd32(w)) == 0)
            #expect(rd32(calls) == 1)
            let acc2 = prefs(db, entities(db, db.area, "otnc", "tcp4")[0])
            #expect(readPref(acc2, "crpt") == pstr("spy"))
            ot("OTCfgClosePrefs", acc2)
            // Kept for the next program, in the System Folder's Preferences.
            #expect(FileManager.default.fileExists(atPath: testSystemFolder + "/Preferences/Blue Box Network Setup"))
            // Abandoned changes are gone.
            #expect(ot("OTCfgBeginAreaModifications", db.ref, db.area, w) == 0)
            let acc3 = prefs(db, entities(db, rd32(w), "otnc", "tcp4")[0], write: true)
            #expect(ot("OTCfgDeletePrefs", acc3, fcc("crpt")) == 0)
            ot("OTCfgClosePrefs", acc3)
            #expect(ot("OTCfgAbortAreaModifications", db.ref, db.area) == 0)
            let acc4 = prefs(db, entities(db, db.area, "otnc", "tcp4")[0])
            #expect(readPref(acc4, "crpt") == pstr("spy"))
            ot("OTCfgClosePrefs", acc4)
            #expect(ot("OTCfgRemoveNotifier", db.ref, fcc("otnc"), fcc("tcp4")) == 0)
            let dbp = block(4)
            wr32(dbp, db.ref)
            #expect(ot("OTCfgCloseDatabase", dbp) == 0 && rd32(dbp) == 0)
        }

        @Test func areasAndEntities() {
            setUp()
            let db = openDB()
            let id = block(4), n = block(4), name = block(256)
            put(pstr("Office"), at: name)
            #expect(ot("OTCfgCreateArea", db.ref, name, id) == 0)
            #expect(err(ot("OTCfgCreateArea", db.ref, name, block(4))) == -3292)
            let office = rd32(id)
            #expect(ot("OTCfgDuplicateArea", db.ref, db.area, office) == 0)
            #expect(entities(db, office, "****", "****").count == entities(db, db.area, "****", "****").count)
            let ids = block(16), names = block(256 * 4)
            wr32(n, 4)
            #expect(ot("OTCfgGetAreasList", db.ref, n, ids, names) == 0 && rd32(n) == 2)
            put(pstr("Home"), at: name)
            #expect(ot("OTCfgSetAreaName", db.ref, office, name, id) == 0)
            let got = block(256)
            #expect(ot("OTCfgGetAreaName", db.ref, rd32(id), got) == 0 && get(got, 5) == pstr("Home"))
            #expect(err(ot("OTCfgDeleteArea", db.ref, db.area)) == -3294) // the current one
            #expect(ot("OTCfgDeleteArea", db.ref, rd32(id)) == 0)
            #expect(ot("OTCfgGetAreasCount", db.ref, n) == 0 && rd32(n) == 1)
            #expect(err(ot("OTCfgOpenArea", db.ref, 12345)) == -3291)
            // A second TCP/IP configuration, renamed, filled from the first, deleted.
            let info = block(336), ref = block(264), ref2 = block(264)
            wr32(info, fcc("otnc")); wr32(info + 4, fcc("tcp4")); put(pstr("Second"), at: info + 8)
            #expect(ot("OTCfgCreateEntity", db.ref, db.area, info, ref) == 0)
            #expect(err(ot("OTCfgCreateEntity", db.ref, db.area, info, block(264))) == -3296)
            #expect(entities(db, db.area, "otnc", "tcp4").count == 2)
            put(pstr("Third"), at: name)
            #expect(ot("OTCfgSetEntityName", db.ref, ref, name, ref2) == 0)
            ot("OTCfgGetEntityName", ref2, got)
            #expect(get(got, 6) == pstr("Third"))
            #expect(ot("OTCfgIsSameEntityRef", ref, ref2, 0) & 0xFF == 1)
            #expect(ot("OTCfgIsSameEntityRef", ref, entities(db, db.area, "otnc", "tcp4")[0], 1) & 0xFF == 0)
            ot("OTCfgGetEntityArea", ref2, id)
            #expect(rd32(id) == db.area)
            #expect(ot("OTCfgDuplicateEntity", db.ref, entities(db, db.area, "otnc", "tcp4")[0], ref2) == 0)
            let acc = prefs(db, ref2)
            #expect(readPref(acc, "iitf")?.count == 84) // the host's, copied
            ot("OTCfgClosePrefs", acc)
            #expect(ot("OTCfgDeleteEntity", db.ref, ref2) == 0)
            #expect(err(ot("OTCfgDeleteEntity", db.ref, ref2)) == -3295)
            // Templates and defaults.
            let size = block(4), buf = block(512)
            wr32(size, 512)
            #expect(ot("OTCfgGetTemplate", fcc("otnc"), fcc("atlk"), fcc("atpf"), buf, size) == 0 && rd32(size) == 274)
            let h = ot("OTCfgGetDefault", fcc("tcp4"), fcc("otnc"), fcc("unld"))
            #expect(h != 0 && rd16(rd32(h)) == 2)
            // Remote Access's passwords, scrambled with the user name and back.
            let key = block(16), pw = block(16)
            put(pstr("someone"), at: key)
            put(Array("secret".utf8), at: pw)
            #expect(ot("OTCfgEncrypt", key, pw, 6) == 6 && get(pw, 6) != Array("secret".utf8))
            #expect(ot("OTCfgDecrypt", key, pw, 6) == 6 && get(pw, 6) == Array("secret".utf8))
        }

        // ---- Raw streams on the link ----

        func open(_ name: String) -> UInt32 {
            let e = block(4)
            let s = ot("OTStreamOpen", cstr(name), 0, e)
            #expect(rd32(e) == 0 && s != 0, "\(name)")
            return s
        }

        func strbuf(_ bytes: [UInt8]? = nil, room: Int = 1600) -> UInt32 {
            let sb = block(12), buf = block(max(room, bytes?.count ?? 0, 1))
            wr32(sb, UInt32(room))
            wr32(sb + 4, bytes.map { UInt32($0.count) } ?? 0xFFFF_FFFF)
            wr32(sb + 8, buf)
            for (i, b) in (bytes ?? []).enumerated() { wr8(buf + UInt32(i), b) }
            return sb
        }

        func bytes(of sb: UInt32) -> [UInt8]? {
            let len = Int32(bitPattern: rd32(sb + 4))
            return len < 0 ? nil : get(rd32(sb + 8), Int(len))
        }

        func send(_ s: UInt32, _ ctl: [UInt8]?, _ data: [UInt8]? = nil) {
            #expect(ot("OTStreamPutMessage", s, ctl.map { strbuf($0) } ?? 0, data.map { strbuf($0) } ?? 0, 0) == 0)
        }

        func waiting(_ s: UInt32) -> UInt32 { ot("OTStreamIoctl", s, 0x4101 /* I_NREAD */, block(4)) }

        func receive(_ s: UInt32) -> (ctl: [UInt8]?, data: [UInt8]?) {
            guard waiting(s) > 0 else { return (nil, nil) }
            let c = strbuf(), d = strbuf()
            #expect(ot("OTStreamGetMessage", s, c, d, block(4)) == 0)
            return (bytes(of: c), bytes(of: d))
        }

        func bind(_ s: UInt32, _ sap: UInt32) -> [UInt8] {
            send(s, long(0x01) + long(sap) + long(0) + long(2) + long(0) + long(0))
            let ack = receive(s).ctl ?? []
            #expect(ack.count == 32 && ack[3] == 0x04, "bind \(sap)")
            return ack.count == 32 ? Array(ack[24..<30]) : []
        }

        func unitdata(_ to: [UInt8]) -> [UInt8] { long(0x07) + long(UInt32(to.count)) + long(20) + long(0) + long(0) + to }

        @Test func framesBetweenStreams() {
            setUp()
            let a = open("enet"), b = open("enet")
            // DL_INFO_REQ: an Ethernet, style 1, its station address.
            send(a, long(0))
            let info = receive(a).ctl ?? []
            #expect(info.count >= 90 && info[3] == 0x03 && info[19] == 0x04 && Array(info[52..<56]) == long(0x500))
            let station = bind(a, 0x88B5)
            #expect(station.count == 6 && station[0] & 1 == 0 && Array(info[76..<82]) == station)
            _ = bind(b, 0x88B5)
            // A datagram to everyone: the other stream hears it, the sender doesn't.
            send(a, unitdata([0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x88, 0xB5]), Array("hello".utf8))
            let ind = receive(b)
            // Ethernet II carries no length: the data comes padded to the 46 bytes a frame holds at least.
            #expect(ind.ctl?[3] == 0x08 && ind.data?.count == 46 && ind.data.map { Array($0.prefix(5)) } == Array("hello".utf8))
            if let c = ind.ctl, c.count >= 40 {
                #expect(Array(c[32..<40]) == station + [0x88, 0xB5]) // from a's station and type
                #expect(c[23] == 1) // a group address
            }
            #expect(waiting(a) == 0)
            // Another type isn't b's.
            let c3 = open("enet")
            _ = bind(c3, 0x88B6)
            send(a, unitdata([0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x88, 0xB6]), [1, 2, 3])
            #expect(waiting(b) == 0 && receive(c3).data.map { Array($0.prefix(3)) } == [1, 2, 3])
            // Promiscuous: every frame, whatever its address and type.
            let p = open("enet")
            send(p, long(0x1F) + long(1)); #expect(receive(p).ctl?[3] == 0x06)
            send(p, long(0x1F) + long(2)); #expect(receive(p).ctl?[3] == 0x06)
            send(a, unitdata([0x02, 0, 0, 0, 0, 1, 0x88, 0xB7]), [9])
            #expect(receive(p).data?.first == 9 && waiting(b) == 0)
            // Multicast addresses enabled.
            send(b, long(0x1D) + long(6) + long(12) + [0x09, 0x00, 0x07, 0xFF, 0xFF, 0xFF])
            #expect(receive(b).ctl?[3] == 0x06)
            send(a, unitdata([0x09, 0x00, 0x07, 0xFF, 0xFF, 0xFF, 0x88, 0xB5]), [7])
            #expect(receive(b).data?.first == 7)
            _ = receive(p)
            // SNAP: 802.2's 0xAA with a protocol bound after (AppleTalk's).
            let s1 = open("enet"), s2 = open("enet")
            _ = bind(s1, 0xAA)
            _ = bind(s2, 0xAA)
            let snap: [UInt8] = [0x08, 0x00, 0x07, 0x80, 0x9B]
            for s in [s1, s2] {
                send(s, long(0x1B) + long(16) + long(5) + long(2) + snap)
                #expect(receive(s).ctl?[3] == 0x1C)
            }
            send(s1, unitdata([0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0xAA] + snap), [0x42])
            let si = receive(s2)
            #expect(si.data == [0x42] && si.ctl?[7] == 13)
            _ = receive(p)
            // 802.2 TEST: the other station's indication.
            let t1 = open("enet"), t2 = open("enet")
            _ = bind(t1, 0x42)
            _ = bind(t2, 0x42)
            send(t1, long(0x2D) + long(0) + long(8) + long(16) + [0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x42], [5])
            let ti = receive(t2)
            #expect(ti.ctl?[3] == 0x2E && ti.data == [5])
            _ = receive(p)
            // Addresses and statistics.
            send(a, long(0x31) + long(2))
            #expect(Array((receive(a).ctl ?? [])[12..<18]) == station)
            send(a, long(0x34))
            let stats = receive(a).ctl ?? []
            #expect(stats.count == 12 + 44 && stats[3] == 0x35)
            if stats.count == 56 { #expect(Int(stats[12 + 24]) << 24 | Int(stats[12 + 25]) << 16 | Int(stats[12 + 26]) << 8 | Int(stats[12 + 27]) > 0) }
            // Raw frames up whole once asked for (I_OTSetRawMode).
            #expect(ot("OTStreamIoctl", b, 0x4F03, 0) == 0)
            send(a, unitdata([0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x88, 0xB5]), [1, 2])
            let raw = receive(b)
            #expect(raw.ctl == nil && raw.data?.count == 60 && Array(raw.data![12..<16]) == [0x88, 0xB5, 1, 2])
            _ = receive(p)
            // Errors: an 802.3 length as a SAP, a datagram unbound, unbinding.
            let e = open("enet")
            send(e, long(0x01) + long(0x0400) + long(0) + long(2) + long(0) + long(0))
            let nak = receive(e).ctl ?? []
            #expect(nak.count == 16 && nak[3] == 0x05 && nak[11] == 0x00)
            send(e, unitdata([0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x88, 0xB5]), [1])
            #expect(receive(e).ctl?[11] == 0x03) // DL_OUTSTATE
            send(a, long(0x02))
            #expect(receive(a).ctl?[3] == 0x06)
            for s in [a, b, c3, p, s1, s2, t1, t2, e] { ot("OTStreamClose", s) }
        }

        // ---- Another run on the segment ----

        /// A socket on the segment, as another run's: frames carry its sender
        /// ID, and it hears this one's.
        func segmentSocket() -> Int32 {
            let fd = socket(AF_INET, SOCK_DGRAM, 0)
            var one: Int32 = 1
            setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, socklen_t(MemoryLayout<Int32>.size))
            setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, socklen_t(MemoryLayout<Int32>.size))
            var sa = sockaddr_in()
            sa.sin_family = sa_family_t(AF_INET)
            sa.sin_port = Self.segmentPort.bigEndian
            sa.sin_addr.s_addr = INADDR_ANY
            let bound = withUnsafePointer(to: &sa) {
                $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { Darwin.bind(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size)) }
            }
            #expect(bound == 0)
            var mr = ip_mreq()
            mr.imr_multiaddr.s_addr = inet_addr("239.192.76.86")
            mr.imr_interface.s_addr = inet_addr("127.0.0.1")
            #expect(setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mr, socklen_t(MemoryLayout<ip_mreq>.size)) == 0)
            var lo = in_addr(s_addr: inet_addr("127.0.0.1"))
            setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &lo, socklen_t(MemoryLayout<in_addr>.size))
            var loop: UInt8 = 1
            setsockopt(fd, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, 1)
            _ = fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK)
            return fd
        }

        func segmentSend(_ fd: Int32, _ frame: [UInt8]) {
            var to = sockaddr_in()
            to.sin_family = sa_family_t(AF_INET)
            to.sin_port = Self.segmentPort.bigEndian
            to.sin_addr.s_addr = inet_addr("239.192.76.86")
            let dgram: [UInt8] = Array("TEST".utf8) + [0] + frame
            _ = withUnsafePointer(to: &to) {
                $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                    sendto(fd, dgram, dgram.count, 0, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
                }
            }
        }

        /// The frames the other run hears within a while (Blue Box's polled
        /// meanwhile), its own left out.
        func segmentHear(_ fd: Int32, seconds: Double = 10, until: ([UInt8]) -> Bool) -> [UInt8]? {
            let deadline = Date().addingTimeInterval(seconds)
            repeat {
                opentransport_poll()
                var buf = [UInt8](repeating: 0, count: 2048)
                let n = recv(fd, &buf, buf.count, 0)
                if n > 5, Array(buf[0..<4]) != Array("TEST".utf8) {
                    let f = Array(buf[5..<n])
                    if until(f) { return f }
                    continue
                }
                usleep(5000)
            } while Date() < deadline
            return nil
        }

        func checksum(_ b: [UInt8]) -> [UInt8] {
            var s: UInt32 = 0
            var i = 0
            while i + 1 < b.count { s += UInt32(b[i]) << 8 | UInt32(b[i + 1]); i += 2 }
            if b.count & 1 == 1 { s += UInt32(b[b.count - 1]) << 8 }
            while s >> 16 != 0 { s = (s & 0xFFFF) + (s >> 16) }
            return short(~s & 0xFFFF)
        }

        @Test func framesBetweenRuns() {
            setUp()
            let fd = segmentSocket()
            defer { close(fd) }
            let other: [UInt8] = [0x02, 0xBB, 0xDE, 0xAD, 0xBE, 0xEF]
            let s = open("enet")
            let station = bind(s, 0x88B5)
            // The other run's frame reaches the stream...
            segmentSend(fd, [0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF] + other + [0x88, 0xB5] + Array("from afar".utf8)
                        + [UInt8](repeating: 0, count: 37))
            var got: [UInt8]?
            waitUntil(every: 5000) {
                opentransport_poll()
                if waiting(s) > 0 { got = receive(s).data }
                return got != nil
            }
            #expect(got.map { Array($0.prefix(9)) } == Array("from afar".utf8))
            // ...and the stream's reaches the other run.
            send(s, unitdata(other + [0x88, 0xB5]), Array("back".utf8))
            let heard = segmentHear(fd) { $0.count >= 18 && Array($0[12..<14]) == [0x88, 0xB5] }
            #expect(heard.map { Array($0[0..<6]) } == other && heard.map { Array($0[6..<12]) } == station)
            #expect(heard.map { Array($0[14..<18]) } == Array("back".utf8))
            // This run answers ARP for its address and pings to it.
            let info = block(512)
            guard ot("OTInetGetInterfaceInfo", info, 0) == 0, rd32(info) != 0 else { return }
            let me = get(info, 4)
            let arp: [UInt8] = short(1) + short(0x0800) + [6, 4] + short(1) + other + [10, 99, 99, 99] + [0, 0, 0, 0, 0, 0] + me
            segmentSend(fd, [0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF] + other + [0x08, 0x06] + arp + [UInt8](repeating: 0, count: 18))
            let reply = segmentHear(fd) { $0.count >= 42 && Array($0[12..<14]) == [0x08, 0x06] }
            #expect(reply.map { Array($0[20..<22]) } == short(2) && reply.map { Array($0[22..<28]) } == station)
            var icmp: [UInt8] = [8, 0, 0, 0, 0x42, 0x42, 0, 1] + Array("ping".utf8)
            icmp.replaceSubrange(2..<4, with: checksum(icmp))
            var ip: [UInt8] = [0x45, 0] + short(UInt32(20 + icmp.count)) + [0, 1, 0, 0, 64, 1, 0, 0] + [10, 99, 99, 99] + me
            ip.replaceSubrange(10..<12, with: checksum(ip))
            segmentSend(fd, station + other + [0x08, 0x00] + ip + icmp + [UInt8](repeating: 0, count: 14))
            let pong = segmentHear(fd) { $0.count >= 34 + 8 && Array($0[12..<14]) == [0x08, 0x00] && $0[23] == 1 }
            #expect(pong.map { $0[34] } == 0 && pong.map { Array($0[30..<34]) } == [10, 99, 99, 99])
            ot("OTStreamClose", s)
        }

        // ---- Ethernet endpoints ----

        func tbind(_ sap: UInt32) -> (UInt32, UInt32) {
            let req = block(16), ret = block(16), a = block(20), r = block(20)
            put(long(8200) + [0, 0, 0, 0, 0, 0] + short(sap), at: a)
            wr32(req, 20); wr32(req + 4, 12); wr32(req + 8, a)
            wr32(ret, 20); wr32(ret + 8, r)
            return (req, ret)
        }

        @Test func ethernetEndpoints() {
            setUp()
            let e = block(4), info = block(32)
            let e1 = ot("OTOpenEndpoint", ot("OTCreateConfiguration", cstr("enet")), 0, info, e)
            #expect(e1 != 0 && rd32(e) == 0 && rd32(info + 24) == 3) // T_CLTS
            let e2 = ot("OTOpenEndpoint", ot("OTCreateConfiguration", cstr("enet")), 0, 0, e)
            #expect(e2 != 0 && rd32(e) == 0)
            let (req1, ret1) = tbind(0x88B6)
            #expect(ot("OTBind", e1, req1, ret1) == 0 && rd32(ret1 + 4) == 12)
            let station = get(rd32(ret1 + 8) + 4, 6)
            let (req2, ret2) = tbind(0x88B6)
            #expect(ot("OTBind", e2, req2, ret2) == 0)
            // Asked for, a datagram's packet type comes with it.
            let om = block(16), opt = block(32)
            put(long(20) + long(fcc("ENET")) + long(0x1002) + long(0) + long(1), at: opt)
            wr32(om, 32); wr32(om + 4, 20); wr32(om + 8, opt); wr32(om + 12, 0x4) // T_NEGOTIATE
            #expect(ot("OTOptionManagement", e2, om, om) == 0 && rd32(opt + 12) == 0x20) // T_SUCCESS
            // A datagram to everyone with the type.
            let ud = block(36), to = block(12), payload = cstr("hi there")
            put(long(8200) + [0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF] + short(0x88B6), at: to)
            wr32(ud + 4, 12); wr32(ud + 8, to); wr32(ud + 28, 8); wr32(ud + 32, payload)
            #expect(ot("OTSndUData", e1, ud) == 0)
            #expect(ot("OTLook", e2) == 4) // T_DATA
            let n = block(4)
            #expect(ot("OTCountDataBytes", e2, n) == 0 && rd32(n) == 46) // padded
            let rud = block(36), from = block(20), ropt = block(64), rbuf = block(64), flags = block(4)
            wr32(rud, 20); wr32(rud + 8, from); wr32(rud + 12, 64); wr32(rud + 20, ropt); wr32(rud + 24, 64); wr32(rud + 32, rbuf)
            #expect(ot("OTRcvUData", e2, rud, flags) == 0)
            #expect(rd32(rud + 28) == 46 && get(rbuf, 8) == Array("hi there".utf8) && rd32(flags) == 0)
            #expect(get(from + 4, 6) == station && rd16(from + 10) == 0x88B6)
            #expect(rd32(rud + 16) == 20 && rd32(ropt + 8) == 0x1002 && rd32(ropt + 16) == 2) // kETypeBroadcast
            #expect(err(ot("OTRcvUData", e2, rud, flags)) == -3162) // kOTNoDataErr
            #expect(ot("OTLook", e1) == 0)
            // A multicast address added hears what's sent to it; one not added doesn't.
            put(long(22) + long(fcc("ENET")) + long(0x1000) + long(0) + [0x09, 0x00, 0x2B, 0x00, 0x00, 0x0F], at: opt)
            wr32(om, 32); wr32(om + 4, 22); wr32(om + 12, 0x4) // the reply's flags were over the request's
            #expect(ot("OTOptionManagement", e2, om, om) == 0)
            put(long(8200) + [0x09, 0x00, 0x2B, 0x00, 0x00, 0x0F] + short(0x88B6), at: to)
            #expect(ot("OTSndUData", e1, ud) == 0 && ot("OTLook", e2) == 4)
            #expect(ot("OTRcvUData", e2, rud, flags) == 0)
            put(long(8200) + [0x09, 0x00, 0x2B, 0x00, 0x00, 0x0E] + short(0x88B6), at: to)
            #expect(ot("OTSndUData", e1, ud) == 0 && ot("OTLook", e2) == 0)
            // Its address; and connections aren't Ethernet's.
            let bound = block(16), peer = block(16)
            wr32(bound, 20); wr32(bound + 8, block(20)); wr32(peer, 20); wr32(peer + 8, block(20))
            #expect(ot("OTGetProtAddress", e1, bound, peer) == 0 && rd32(bound + 4) == 12 && rd32(peer + 4) == 0)
            #expect(err(ot("OTConnect", e1, 0, 0)) == -3167)
            #expect(ot("OTUnbind", e1) == 0 && ot("OTGetEndpointState", e1) == 1)
            ot("OTCloseProvider", e1)
            ot("OTCloseProvider", e2)
        }

        // ---- TCP/IP's link stream ----

        @Test func modulesBelowIP() {
            setUp()
            // A module that counts the messages going up and down through it.
            let counters = block(16), ups = block(4), downs = block(4)
            let opener = routine(count(counters) + [0x3860_0000, 0x4E80_0020])
            let closer = routine(count(counters + 4) + [0x3860_0000, 0x4E80_0020])
            let mi = block(24)
            wr16(mi, 9998); wr32(mi + 4, cstr("spy")); wr32(mi + 12, 0xFFFF_FFFF); wr32(mi + 16, 0x10000); wr32(mi + 20, 0x400)
            let rq = block(28), wq = block(28)
            wr32(rq, routine(count(ups) + tail("putnext"))); wr32(rq + 8, opener); wr32(rq + 12, closer); wr32(rq + 20, mi)
            wr32(wq, routine(count(downs) + tail("putnext"))); wr32(wq + 20, mi)
            let stab = block(16)
            wr32(stab, rq); wr32(stab + 4, wq)
            let ii = block(24)
            wr32(ii, stab); wr32(ii + 4, 0x2); wr32(ii + 8, 3)
            #expect(ot_kernel_register("spy", ii) >= 0)
            // TCP/IP's configuration pushes it below IP: the link stream is made with it.
            let db = openDB(), w = block(4)
            #expect(ot("OTCfgBeginAreaModifications", db.ref, db.area, w) == 0)
            let acc = prefs(db, entities(db, rd32(w), "otnc", "tcp4")[0], write: true)
            #expect(writePref(acc, "crpt", pstr("spy")) == 0)
            ot("OTCfgClosePrefs", acc)
            #expect(ot("OTCfgCommitAreaModifications", db.ref, db.area, rd32(w)) == 0)
            #expect(rd32(counters) == 1 && rd32(downs) >= 1 && rd32(ups) >= 1) // opened; the bind and its ack through it
            #expect(rd32(ii + 20) == 1) // the install_info's ref_count: one instance open
            // Ping this run over the segment: the request and the reply go through the module.
            let info = block(512)
            if ot("OTInetGetInterfaceInfo", info, 0) == 0, rd32(info) != 0 {
                let fd = segmentSocket()
                defer { close(fd) }
                let me = get(info, 4), other: [UInt8] = [0x02, 0xBB, 0xDE, 0xAD, 0xBE, 0xEF]
                let (u, d) = (rd32(ups), rd32(downs))
                var icmp: [UInt8] = [8, 0, 0, 0, 0x42, 0x42, 0, 2] + Array("ping".utf8)
                icmp.replaceSubrange(2..<4, with: checksum(icmp))
                var ip: [UInt8] = [0x45, 0] + short(UInt32(20 + icmp.count)) + [0, 2, 0, 0, 64, 1, 0, 0] + [10, 99, 99, 99] + me
                ip.replaceSubrange(10..<12, with: checksum(ip))
                segmentSend(fd, [0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF] + other + [0x08, 0x00] + ip + icmp + [UInt8](repeating: 0, count: 14))
                let pong = segmentHear(fd) { $0.count >= 42 && Array($0[12..<14]) == [0x08, 0x00] && $0[34] == 0 }
                #expect(pong != nil && rd32(ups) > u && rd32(downs) > d)
            }
            // Taken out of the configuration, the stream goes and the module closes.
            #expect(ot("OTCfgBeginAreaModifications", db.ref, db.area, w) == 0)
            let acc2 = prefs(db, entities(db, rd32(w), "otnc", "tcp4")[0], write: true)
            #expect(ot("OTCfgDeletePrefs", acc2, fcc("crpt")) == 0)
            ot("OTCfgClosePrefs", acc2)
            #expect(ot("OTCfgCommitAreaModifications", db.ref, db.area, rd32(w)) == 0)
            #expect(rd32(counters + 4) == 1)
            #expect(rd32(ii + 20) == 0)
        }

        /// The traffic of the run's TCP/IP on the host's sockets goes
        /// through the modules below IP as its frames would (a monitor there,
        /// IPNetMonitor's Proxym, counts it), and no further: nothing of it
        /// reaches the segment.  Traffic to this host's own addresses doesn't.
        @Test func hostTrafficGoesThroughTheModulesBelowIP() {
            setUp()
            let ups = block(4), downs = block(4)
            let mi = block(24)
            wr16(mi, 9997); wr32(mi + 4, cstr("tap")); wr32(mi + 12, 0xFFFF_FFFF); wr32(mi + 16, 0x10000); wr32(mi + 20, 0x400)
            // each put routine counts the messages it passes on
            func keeping(_ n: UInt32) -> [UInt32] { count(n) + tail("putnext") }
            let rq = block(28), wq = block(28)
            wr32(rq, routine(keeping(ups))); wr32(rq + 8, routine([0x3860_0000, 0x4E80_0020])); wr32(rq + 20, mi)
            wr32(wq, routine(keeping(downs))); wr32(wq + 20, mi)
            let stab = block(16), ii = block(24)
            wr32(stab, rq); wr32(stab + 4, wq)
            wr32(ii, stab); wr32(ii + 4, 0x2); wr32(ii + 8, 3)
            #expect(ot_kernel_register("tap", ii) >= 0)
            let db = openDB(), w = block(4)
            #expect(ot("OTCfgBeginAreaModifications", db.ref, db.area, w) == 0)
            let acc = prefs(db, entities(db, rd32(w), "otnc", "tcp4")[0], write: true)
            #expect(writePref(acc, "crpt", pstr("tap")) == 0)
            ot("OTCfgClosePrefs", acc)
            #expect(ot("OTCfgCommitAreaModifications", db.ref, db.area, rd32(w)) == 0)
            let fd = segmentSocket()
            defer { close(fd) }
            let (u, d) = (rd32(ups), rd32(downs))
            let payload = Array("query".utf8)
            ot_mib_test_udp(true, 0x0A01_0203, 53, payload, UInt32(payload.count)) // to 10.1.2.3, a DNS query
            #expect(rd32(downs) == d + 1)
            ot_mib_test_udp(false, 0x0A01_0203, 53, payload, UInt32(payload.count)) // the answer comes up
            #expect(rd32(ups) == u + 1)
            // to this host itself: not through the link
            ot_mib_test_udp(true, 0x7F00_0001, 53, payload, UInt32(payload.count))
            #expect(rd32(downs) == d + 1 && rd32(ups) == u + 1)
            // and none of it on the segment
            #expect(segmentHear(fd, seconds: 1) { $0.count > 14 + 9 && $0[14 + 9] == 17 } == nil)
            #expect(ot("OTCfgBeginAreaModifications", db.ref, db.area, w) == 0)
            let acc2 = prefs(db, entities(db, rd32(w), "otnc", "tcp4")[0], write: true)
            #expect(ot("OTCfgDeletePrefs", acc2, fcc("crpt")) == 0)
            ot("OTCfgClosePrefs", acc2)
            #expect(ot("OTCfgCommitAreaModifications", db.ref, db.area, rd32(w)) == 0)
        }

        // ---- Open Transport 1's TCP/IP Preferences file ----

        typealias Resource = (type: String, id: Int16, name: String, data: [UInt8])
        var legacyPath: String { testSystemFolder + "/Preferences/TCP:IP Preferences" }

        func legacyFile() -> [Resource]? {
            var f = mac_file()
            var err = [CChar](repeating: 0, count: 256)
            guard appledouble_read(legacyPath, &f, &err, err.count) else { return nil }
            defer { mac_file_free(&f) }
            #expect(mac_file_type(&f) == fcc("pref") && mac_file_creator(&f) == fcc("ztcp"))
            var idx = rsrc_index()
            guard rsrc_parse(f.rsrc, f.rsrc_len, &idx, &err, err.count) else { return nil }
            defer { rsrc_index_free(&idx) }
            return (0..<idx.count).map { i in
                var e = idx.entries[i]
                let type = String(decoding: long(e.type), as: UTF8.self)
                let name = withUnsafeBytes(of: &e.name) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
                let p = rsrc_data(f.rsrc, &idx, &e)!
                return (type, e.id, name, Array(UnsafeBufferPointer(start: p, count: Int(e.data_len))))
            }
        }

        /// The file written again with resources a program changed, as the
        /// Resource Manager would leave it.
        func writeLegacy(_ res: [Resource]) {
            var specs: [rsrc_spec] = []
            var keep: [UnsafeMutableRawPointer] = []
            for r in res {
                let n = strdup(r.name)!, d = malloc(max(r.data.count, 1))!
                d.copyMemory(from: r.data, byteCount: r.data.count)
                keep += [UnsafeMutableRawPointer(n), d]
                specs.append(rsrc_spec(type: fcc(r.type), id: r.id, name: n, attrs: 0,
                                       data: d.assumingMemoryBound(to: UInt8.self), len: UInt32(r.data.count),
                                       name_len: 0))
            }
            defer { keep.forEach { free($0) } }
            var fork: UnsafeMutablePointer<UInt8>?
            var len = 0
            #expect(rsrc_build(specs, specs.count, &fork, &len))
            var f = mac_file()
            var err = [CChar](repeating: 0, count: 256)
            #expect(appledouble_read(legacyPath, &f, &err, err.count))
            bb_free(f.rsrc)
            f.rsrc = fork
            f.rsrc_len = len
            #expect(appledouble_write(legacyPath, &f, &err, err.count))
            mac_file_free(&f)
        }

        func activeTCP(_ db: DB) -> UInt32 {
            prefs(db, entities(db, db.area, "otnc", "tcp4")[0])
        }

        /// Open Transport 1's "TCP/IP Preferences" is kept with the database,
        /// as Mac OS 8.5's Network Setup kept it: written as the database
        /// changes, and a change a program makes to it taken in.  (IPNetMonitor
        /// looks there for its module below IP before asking Network Setup;
        /// not finding it, it said the preferences were "in use".)
        @Test func tcpipPreferencesFileKeptWithTheDatabase() {
            setUp()
            let db = openDB()
            guard var res = legacyFile() else {
                Issue.record("no TCP/IP Preferences")
                return
            }
            func find(_ r: [Resource], _ type: String, _ id: Int16) -> Resource? { r.first { $0.type == type && $0.id == id } }
            #expect(find(res, "ccfg", 1)?.data == [0, 128])
            #expect(find(res, "cnam", 128)?.name == "Default" && find(res, "cnam", 128)?.data == [])
            #expect(find(res, "iitf", 128) != nil && find(res, "port", 128) != nil && find(res, "ulvl", 128) != nil)
            #expect(find(res, "wpos", 128)?.name == "Default window position" && find(res, "pnam", 128) == nil)
            #expect(find(res, "crpt", 128) == nil)
            // a module put below IP through Network Setup: in the file too
            let w = block(4)
            #expect(ot("OTCfgBeginAreaModifications", db.ref, db.area, w) == 0)
            let acc = prefs(db, entities(db, rd32(w), "otnc", "tcp4")[0], write: true)
            #expect(writePref(acc, "crpt", pstr("Proxym") + [0]) == 0)
            ot("OTCfgClosePrefs", acc)
            #expect(ot("OTCfgCommitAreaModifications", db.ref, db.area, rd32(w)) == 0)
            res = legacyFile() ?? []
            #expect(find(res, "crpt", 128)?.data == pstr("Proxym") + [0])
            // a program changing the file (OT 1's control panel, or a module's
            // installer without Network Setup): Network Setup has it next
            usleep(10_000)
            writeLegacy(res.map { $0.type == "crpt" ? ($0.type, $0.id, $0.name, pstr("Other")) : $0 })
            let db2 = openDB()
            #expect(readPref(activeTCP(db2), "crpt") == pstr("Other"))
            // ... and one it removes is removed
            usleep(10_000)
            writeLegacy((legacyFile() ?? []).filter { $0.type != "crpt" })
            let db3 = openDB()
            #expect(readPref(activeTCP(db3), "crpt") == nil)
            #expect(find(legacyFile() ?? [], "crpt", 128) == nil)
            // the host's addresses stay the host's whatever the file says
            #expect(readPref(activeTCP(db3), "iitf") == find(legacyFile() ?? [], "iitf", 128)?.data)
        }

        // ---- TCP/IP's MIB ----

        func be(_ b: [UInt8], _ at: Int) -> UInt32 {
            UInt32(b[at]) << 24 | UInt32(b[at + 1]) << 16 | UInt32(b[at + 2]) << 8 | UInt32(b[at + 3])
        }

        /// The MIB-II groups and tables a T_OPTMGMT_REQ (T_CURRENT, level
        /// MIB2_IP, name 0) gets from the stream, by level and name.
        func mib(_ s: UInt32) -> [UInt64: [UInt8]] {
            send(s, long(108) + long(16) + long(16) + long(0x80) + long(16) + long(0x104) + long(0) + long(0))
            var out: [UInt64: [UInt8]] = [:]
            for _ in 0..<64 {
                guard waiting(s) > 0 else {
                    Issue.record("no final T_OPTMGMT_ACK")
                    break
                }
                let c = strbuf(room: 64), d = strbuf(room: 8192)
                #expect(ot("OTStreamGetMessage", s, c, d, block(4)) == 0)
                let ctl = bytes(of: c) ?? []
                #expect(ctl.count == 32 && be(ctl, 0) == 131 && be(ctl, 12) == 0x20) // T_OPTMGMT_ACK, T_SUCCESS
                guard ctl.count == 32, be(ctl, 16) != 0 else { break }
                let data = bytes(of: d) ?? []
                #expect(data.count == Int(be(ctl, 16)))
                out[UInt64(be(ctl, 20)) << 32 | UInt64(be(ctl, 24)), default: []] += data
            }
            return out
        }

        /// The module MIB a kernel-level T_MIB_REQ (OpenTransportKernel.h)
        /// gets back in one T_MIB_ACK: its groups and tables, each with a
        /// TOption header (length, level, name, status) and padded to a long,
        /// concatenated.  Returned by level and name, as mib(_:) does.
        func moduleMIB(_ s: UInt32) -> [UInt64: [UInt8]] {
            send(s, long(81)) // T_MIB_REQ
            guard waiting(s) > 0 else {
                Issue.record("no T_MIB_ACK")
                return [:]
            }
            let c = strbuf(room: 64), d = strbuf(room: 16384)
            #expect(ot("OTStreamGetMessage", s, c, d, block(4)) == 0)
            let ctl = bytes(of: c) ?? []
            #expect(ctl.count == 12 && be(ctl, 0) == 82) // T_MIB_ACK
            guard ctl.count == 12 else { return [:] }
            let data = bytes(of: d) ?? []
            #expect(data.count == Int(be(ctl, 4)) && be(ctl, 8) == (data.isEmpty ? 0 : 12)) // MIB_length, MIB_offset
            var out: [UInt64: [UInt8]] = [:]
            var at = 0
            while at + 16 <= data.count {
                let len = Int(be(data, at)), level = be(data, at + 4), name = be(data, at + 8)
                at += 16
                guard at + len <= data.count else { break }
                out[UInt64(level) << 32 | UInt64(name), default: []] += Array(data[at..<at + len])
                at += (len + 3) & ~3
            }
            return out
        }

        func long(_ b: [UInt8]?, _ at: Int) -> UInt32 { b.map { be($0, at) } ?? 0 }

        /// IP's, ICMP's, TCP's and UDP's counters (ip with tcpm and udpm
        /// pushed, as IPNetMonitor's TCP Info asks them) count the run's
        /// traffic, and TCP's connection table has its connections; before,
        /// the request got T_ERROR_ACK TNOTSUPPORT.
        @Test func mibCountsTheRunsTraffic() {
            setUp()
            let s = open("ip")
            #expect(ot("OTStreamIoctl", s, 0x4102, cstr("tcpm")) == 0)
            #expect(ot("OTStreamIoctl", s, 0x4102, cstr("udpm")) == 0)
            let before = mib(s)
            let (ip, icmp, tcp, udp): (UInt64, UInt64, UInt64, UInt64) = (0x104 << 32, 0x105 << 32, 0x106 << 32, 0x107 << 32)
            #expect(before[ip]?.count == 32 * 4 && before[icmp]?.count == 33 * 4)
            #expect(before[tcp]?.count == 51 * 4 && before[udp]?.count == 4 * 4)
            #expect(long(before[tcp], 0x30) == 56 && long(before[ip], 0) == 2) // the connection entry's size; not a router

            // a connection to a listener here: 3000 bytes each way
            let lfd = socket(AF_INET, SOCK_STREAM, 0)
            defer { close(lfd) }
            var sa = sockaddr_in()
            sa.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
            sa.sin_family = sa_family_t(AF_INET)
            sa.sin_addr.s_addr = inet_addr("127.0.0.1")
            var slen = socklen_t(MemoryLayout<sockaddr_in>.size)
            withUnsafeMutablePointer(to: &sa) {
                $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                    _ = Darwin.bind(lfd, $0, slen)
                    _ = listen(lfd, 1)
                    _ = getsockname(lfd, $0, &slen)
                }
            }
            let port = UInt16(bigEndian: sa.sin_port)
            let e = block(4)
            let ep = ot("OTOpenEndpoint", ot("OTCreateConfiguration", cstr("tcp")), 0, 0, e)
            #expect(rd32(e) == 0 && ep != 0)
            ot("OTSetBlocking", ep)
            #expect(ot("OTBind", ep, 0, 0) == 0)
            let dns = block(260)
            let alen = ot("OTInitDNSAddress", dns, cstr("127.0.0.1:\(port)"))
            let call = block(40)
            wr32(call, alen); wr32(call + 4, alen); wr32(call + 8, dns)
            #expect(ot("OTConnect", ep, call, 0) == 0)
            let conn = retryingEINTR { accept(lfd, nil, nil) }
            #expect(conn >= 0)
            defer { close(conn) }
            let out = block(3000)
            #expect(ot("OTSnd", ep, out, 3000, 0) == 3000)
            let reply = [UInt8](repeating: 0x42, count: 3000)
            _ = reply.withUnsafeBytes { Darwin.send(conn, $0.baseAddress, 3000, 0) }
            let inb = block(4096), flags = block(4)
            var got: UInt32 = 0
            waitUntil(every: 10_000) {
                let n = ot("OTRcv", ep, inb, 4096, flags)
                if Int32(bitPattern: n) > 0 { got += n }
                return got >= 3000
            }
            #expect(got == 3000)
            let during = mib(s)
            #expect(long(during[tcp], 0x10) == long(before[tcp], 0x10) + 1) // tcpActiveOpens
            #expect(long(during[tcp], 0x20) >= 1)                           // tcpCurrEstab
            #expect(long(during[tcp], 0x3C) == long(before[tcp], 0x3C) + 3000) // tcpOutDataBytes
            #expect(long(during[tcp], 0x74) == long(before[tcp], 0x74) + 3000) // tcpInDataInorderBytes
            #expect(long(during[tcp], 0x24) >= long(before[tcp], 0x24) + 3)    // tcpInSegs: SYN-ACK, data
            #expect(long(during[ip], 0x08) > long(before[ip], 0x08))           // ipInReceives
            #expect(long(during[ip], 0x24) > long(before[ip], 0x24))           // ipOutRequests
            // the connection, established, in TCP's table
            let table = during[tcp | 13] ?? []
            let entries = stride(from: 0, to: table.count, by: 56).map { Array(table[$0..<$0 + 56]) }
            #expect(entries.contains { be($0, 16) == UInt32(port) && be($0, 0) == 5 && be($0, 12) == 0x7F00_0001 })
            // ip's tables: an address of its own (loopback at least), its interfaces' size
            #expect((during[ip | 20]?.count ?? 0) >= 96 && (during[ip | 20]?.count ?? 0) % 96 == 0)
            // an abort: a reset of an established connection
            #expect(ot("OTSndDisconnect", ep, 0) == 0)
            let after = mib(s)
            #expect(long(after[tcp], 0x1C) == long(during[tcp], 0x1C) + 1) // tcpEstabResets
            #expect(long(after[tcp], 0x34) == long(during[tcp], 0x34) + 1) // tcpOutRsts
            ot("OTCloseProvider", ep)
            ot("OTCloseProvider", s)
        }

        /// A kernel-level T_MIB_REQ on the same stream (ip with tcpm and udpm
        /// pushed) brings back the module MIB in one T_MIB_ACK: the same
        /// groups and tables as the T_OPTMGMT path, each with its option
        /// header, concatenated.  Before, T_MIB_REQ got T_ERROR_ACK.
        @Test func mibModuleRequestReturnsTheModuleMIB() {
            setUp()
            let s = open("ip")
            #expect(ot("OTStreamIoctl", s, 0x4102, cstr("tcpm")) == 0)
            #expect(ot("OTStreamIoctl", s, 0x4102, cstr("udpm")) == 0)
            let m = moduleMIB(s)
            let (ip, icmp, tcp, udp): (UInt64, UInt64, UInt64, UInt64) = (0x104 << 32, 0x105 << 32, 0x106 << 32, 0x107 << 32)
            #expect(m[ip]?.count == 32 * 4 && m[icmp]?.count == 33 * 4)
            #expect(m[tcp]?.count == 51 * 4 && m[udp]?.count == 4 * 4)
            #expect(long(m[tcp], 0x30) == 56 && long(m[ip], 0) == 2) // the connection entry's size; not a router
            // an interface address table (a loopback address at least), whole entries
            #expect((m[ip | 20]?.count ?? 0) >= 96 && (m[ip | 20]!.count) % 96 == 0)
            // the same TCP and UDP groups the T_OPTMGMT path returns (no traffic between)
            let o = mib(s)
            #expect(m[tcp] == o[tcp] && m[udp] == o[udp])
            ot("OTCloseProvider", s)
        }

        /// Raw IP ("rawip"): ICMP echo to this host and its reply, with the
        /// IP header as Open Transport gave it (IPNetMonitor's Ping; before,
        /// a TCP socket stood in and nothing came back), counted by ICMP.
        @Test func rawIPPingsThisHost() {
            setUp()
            let s = open("ip")
            let before = mib(s)
            let e = block(4)
            let ep = ot("OTOpenEndpoint", ot("OTCreateConfiguration", cstr("rawip")), 0, block(40), e)
            #expect(rd32(e) == 0 && ep != 0)
            guard ep != 0 else { return }
            ot("OTSetBlocking", ep)
            #expect(ot("OTBind", ep, 0, 0) == 0)
            var icmp: [UInt8] = [8, 0, 0, 0, 0x12, 0x34, 0, 1] + Array("blue box".utf8)
            icmp.replaceSubrange(2..<4, with: checksum(icmp))
            let addr = block(16), msg = block(icmp.count)
            wr16(addr, 2); wr16(addr + 2, 0); wr32(addr + 4, 0x7F00_0001)
            put(icmp, at: msg)
            let ud = block(36)
            wr32(ud, 16); wr32(ud + 4, 16); wr32(ud + 8, addr)
            wr32(ud + 28, UInt32(icmp.count)); wr32(ud + 32, msg)
            #expect(ot("OTSndUData", ep, ud) == 0)
            let rud = block(36), raddr = block(16), rbuf = block(256)
            wr32(rud, 16); wr32(rud + 8, raddr); wr32(rud + 24, 256); wr32(rud + 32, rbuf)
            var reply: [UInt8] = []
            waitUntil(every: 20_000) {
                if ot("OTRcvUData", ep, rud, block(4)) == 0 { reply = get(rbuf, Int(rd32(rud + 28))) }
                return !reply.isEmpty
            }
            #expect(reply.count == 20 + icmp.count)
            if reply.count == 20 + icmp.count {
                #expect(reply[0] == 0x45 && reply[9] == 1 && be(reply, 0) & 0xFFFF == UInt32(reply.count)) // its length, whole
                #expect(reply[20] == 0 && Array(reply[24..<26]) == [0x12, 0x34] && Array(reply[28...]) == Array(icmp[8...]))
                #expect(rd32(raddr + 4) == 0x7F00_0001)
            }
            let after = mib(s), icmpGroup: UInt64 = 0x105 << 32
            #expect(long(after[icmpGroup], 20 * 4) == long(before[icmpGroup], 20 * 4) + 1) // icmpOutEchos
            #expect(long(after[icmpGroup], 8 * 4) == long(before[icmpGroup], 8 * 4) + 1)   // icmpInEchoReps
            ot("OTCloseProvider", ep)
            ot("OTCloseProvider", s)
        }
    }
}

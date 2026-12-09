import CCore
#if canImport(Darwin)
import Darwin
#endif
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// Open Transport's STREAMS kernel (OTKernelLib): message blocks and
    /// queues, modules of a program's own pushed on raw streams and on
    /// endpoints, ioctls through them, flow control, linking, and the
    /// drivers below (DLPI, IP's reports).  The modules are a few PowerPC
    /// routines made here, registered as a library's GetOTInstallInfo would
    /// give them.
    @Suite(.serialized) struct OpenTransportKernel {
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

        func block(_ n: Int) -> UInt32 { tb_NewPtr(Int32(n), false, true) }

        func cstr(_ s: String) -> UInt32 {
            let bytes = Array(s.utf8)
            let p = block(bytes.count + 1)
            for (i, b) in bytes.enumerated() { wr8(p + UInt32(i), b) }
            return p
        }

        func cstring(at p: UInt32, max: Int = 256) -> String {
            var out = [UInt8]()
            var i: UInt32 = 0
            while rd8(p + i) != 0 && out.count < max { out.append(rd8(p + i)); i += 1 }
            return String(decoding: out, as: UTF8.self)
        }

        func open(_ name: String) -> UInt32 {
            let e = block(4)
            let s = ot("OTStreamOpen", cstr(name), 0, e)
            #expect(rd32(e) == 0 && s != 0, "\(name)")
            return s
        }

        func strbuf(_ bytes: [UInt8]? = nil, room: Int = 64) -> UInt32 {
            let sb = block(12), buf = block(max(room, bytes?.count ?? 0, 1))
            wr32(sb, UInt32(room))
            wr32(sb + 4, bytes.map { UInt32($0.count) } ?? 0xFFFF_FFFF)
            wr32(sb + 8, buf)
            for (i, b) in (bytes ?? []).enumerated() { wr8(buf + UInt32(i), b) }
            return sb
        }

        func bytes(of sb: UInt32) -> [UInt8]? {
            let len = Int32(bitPattern: rd32(sb + 4))
            return len < 0 ? nil : (0..<UInt32(len)).map { rd8(rd32(sb + 8) + $0) }
        }

        func long(_ v: UInt32) -> [UInt8] { [UInt8(v >> 24), UInt8((v >> 16) & 255), UInt8((v >> 8) & 255), UInt8(v & 255)] }

        let I_NREAD: UInt32 = 0x4101, I_PUSH: UInt32 = 0x4102, I_POP: UInt32 = 0x4103, I_LOOK: UInt32 = 0x4104
        let I_FLUSH: UInt32 = 0x4105, I_STR: UInt32 = 0x4108, I_FIND: UInt32 = 0x410B, I_LINK: UInt32 = 0x410C
        let I_UNLINK: UInt32 = 0x410D, I_LIST: UInt32 = 0x4116, I_CANPUT: UInt32 = 0x411A, I_RUN_QUEUES: UInt32 = 0x412D

        // ---- PowerPC routines ----

        /// A routine's transition vector (its code in a block of its own).
        func routine(_ words: [UInt32]) -> UInt32 {
            let code = block(words.count * 4), tv = block(8)
            for (i, w) in words.enumerated() { wr32(code + UInt32(i * 4), w) }
            wr32(tv, code)
            return tv
        }

        /// The transition vector of a call of the kernel's.
        func native(_ name: String) -> UInt32 {
            guard let fn = cfm_export_fn(name) else {
                Issue.record("\(name) is not exported")
                return 0
            }
            return cfm_native_tvector(fn, name)
        }

        /// Load r12 with an address (lis, ori).
        func load12(_ a: UInt32) -> [UInt32] { [0x3D80_0000 | (a >> 16), 0x618C_0000 | (a & 0xFFFF)] }

        /// Jump to a call of the kernel's with the arguments as they are (a tail call).
        func tail(_ name: String) -> [UInt32] { load12(native(name)) + [0x800C_0000, 0x7C09_03A6, 0x4E80_0420] }

        /// Call one and come back (bctrl).
        func call(_ name: String) -> [UInt32] { load12(native(name)) + [0x800C_0000, 0x7C09_03A6, 0x4E80_0421] }

        /// Add one to the word at a (r11, r10 used).
        func count(_ a: UInt32) -> [UInt32] {
            [0x3D60_0000 | (a >> 16), 0x616B_0000 | (a & 0xFFFF), 0x814B_0000, 0x394A_0001, 0x914B_0000]
        }

        /// Open and close routines that count their calls (and keep the read
        /// queue the open was given) and answer 0.
        func openClose(_ counters: UInt32) -> (UInt32, UInt32) {
            let opener = routine(count(counters) + [0x3D60_0000 | ((counters + 8) >> 16), 0x616B_0000 | ((counters + 8) & 0xFFFF),
                                                    0x906B_0000, 0x3860_0000, 0x4E80_0020])
            let closer = routine(count(counters + 4) + [0x3860_0000, 0x4E80_0020])
            return (opener, closer)
        }

        /// A module's (or driver's) install_info: the streamtab and its qinits.
        func module(_ name: String, rput: UInt32, wput: UInt32, wsrv: UInt32 = 0, open: UInt32, close: UInt32,
                    hiwat: UInt32 = 0x10000, lowat: UInt32 = 0x400, flags: UInt32 = 0x2,
                    muxr: UInt32 = 0, muxw: UInt32 = 0) -> UInt32 {
            let mi = block(24)
            wr16(mi, 9999); wr32(mi + 4, cstr(name)); wr32(mi + 12, 0xFFFF_FFFF); wr32(mi + 16, hiwat); wr32(mi + 20, lowat)
            let rinit = block(28), winit = block(28)
            wr32(rinit, rput); wr32(rinit + 8, open); wr32(rinit + 12, close); wr32(rinit + 20, mi)
            wr32(winit, wput); wr32(winit + 4, wsrv); wr32(winit + 20, mi)
            let st = block(16)
            wr32(st, rinit); wr32(st + 4, winit); wr32(st + 8, muxr); wr32(st + 12, muxw)
            let info = block(24)
            wr32(info, st); wr32(info + 4, flags); wr32(info + 8, 3)
            #expect(ot_kernel_register(name, info) >= 0)
            return info
        }

        /// The test's setting: the program and its PowerPC processor.
        func setUp() {
            launchTestApp()
            _ = initToolbox()
            #expect(cfm_ppc_cpu())
        }

        /// A write put routine that turns the first byte of a data message's
        /// letter case over (xor 0x20), then passes it on.
        func toggleWrite() -> UInt32 {
            routine([0x80A4_0014, 0x88C5_000D, 0x2C06_0000, 0x4082_0014,
                     0x80A4_000C, 0x88C5_0000, 0x68C6_0020, 0x98C5_0000] + tail("putnext"))
        }

        @Test func modulesPushedAndPopped() {
            setUp()
            let counters = block(16)
            let (opener, closer) = openClose(counters)
            _ = module("toggle", rput: routine(tail("putnext")), wput: toggleWrite(), open: opener, close: closer)
            let s = open("echo")
            #expect(ot("OTStreamIoctl", s, I_PUSH, cstr("toggle")) == 0)
            #expect(rd32(counters) == 1 && rd32(counters + 8) != 0) // opened, with its read queue
            let rq = rd32(counters + 8)
            #expect(rd16(rq + 48) & 1 == 1 && rd16(rq + 64 + 48) & 1 == 0) // QREADR on the read queue only
            let name = block(32)
            #expect(ot("OTStreamIoctl", s, I_LOOK, name) == 0 && cstring(at: name) == "toggle")
            #expect(ot("OTStreamIoctl", s, I_FIND, cstr("toggle")) == 1)
            // Down through the module, back up from echo: the first letter turned over.
            #expect(ot("OTStreamWrite", s, cstr("abc"), 3) == 3)
            let buf = block(8)
            #expect(ot("OTStreamRead", s, buf, 8) == 3 && cstring(at: buf, max: 3) == "Abc")
            // A protocol message (its first block M_PROTO) goes by untouched.
            #expect(ot("OTStreamPutMessage", s, strbuf([1, 2]), strbuf([0x61]), 0) == 0)
            let ctl = strbuf(), data = strbuf(), flags = block(4)
            #expect(ot("OTStreamGetMessage", s, ctl, data, flags) == 0)
            #expect(bytes(of: ctl) == [1, 2] && bytes(of: data) == [0x61])
            // Two of them, then popped: closed each time, and messages as they were.
            #expect(ot("OTStreamIoctl", s, I_PUSH, cstr("toggle")) == 0 && rd32(counters) == 2)
            #expect(ot("OTStreamWrite", s, cstr("abc"), 3) == 3)
            #expect(ot("OTStreamRead", s, buf, 8) == 3 && cstring(at: buf, max: 3) == "abc")
            #expect(ot("OTStreamIoctl", s, I_LIST, 0) == 3)
            #expect(ot("OTStreamIoctl", s, I_POP, 0) == 0 && ot("OTStreamIoctl", s, I_POP, 0) == 0)
            #expect(rd32(counters + 4) == 2)
            #expect(ot("OTStreamWrite", s, cstr("abc"), 3) == 3)
            #expect(ot("OTStreamRead", s, buf, 8) == 3 && cstring(at: buf, max: 3) == "abc")
            // Closing the stream closes what is still pushed.
            #expect(ot("OTStreamIoctl", s, I_PUSH, cstr("toggle")) == 0)
            #expect(ot("OTStreamClose", s) == 0 && rd32(counters + 4) == 3)
            // A module there is no library for can't be pushed.
            let t = open("echo")
            #expect(err(ot("OTStreamIoctl", t, I_PUSH, cstr("nothere"))) == -3221)
        }

        @Test func ioctlsThroughModules() {
            setUp()
            let counters = block(16)
            let (opener, closer) = openClose(counters)
            // A module that answers every ioctl itself: M_IOCACK with rval 7.
            let ackWrite = routine([0x80A4_0014, 0x88C5_000D, 0x2C06_000E, 0x4082_002C,
                                    0x38C0_0081, 0x98C5_000D, 0x80E4_000C, 0x3900_0007, 0x9107_0014]
                                   + tail("qreply") + tail("putnext"))
            _ = module("ack", rput: routine(tail("putnext")), wput: ackWrite, open: opener, close: closer)
            _ = module("pass", rput: routine(tail("putnext")), wput: routine(tail("putnext")), open: opener, close: closer)
            let s = open("nuls")
            let sio = block(16), data = block(16)
            wr32(sio, 0x7201); wr32(sio + 4, 0); wr32(sio + 8, 4); wr32(sio + 12, data)
            #expect(err(ot("OTStreamIoctl", s, I_STR, sio)) == -3221) // nothing there takes it
            #expect(ot("OTStreamIoctl", s, I_PUSH, cstr("ack")) == 0)
            #expect(ot("OTStreamIoctl", s, I_STR, sio) == 7 && rd32(sio + 8) == 4)
            // A transparent ioctl (one the head doesn't know) reaches it too.
            #expect(ot("OTStreamIoctl", s, 0x7202, 0x1234) == 7)
            // Through a module that passes them on, the driver answers: ip's
            // named parameters, and its report too long for the buffer the
            // first time (the length it needs) and then whole.
            let ip = open("ip")
            #expect(ot("OTStreamIoctl", ip, I_PUSH, cstr("pass")) == 0)
            let buf = block(4096)
            for (i, b) in "ip_def_ttl".utf8.enumerated() { wr8(buf + UInt32(i), b) }
            wr32(sio, 0x6300); wr32(sio + 8, 64); wr32(sio + 12, buf)
            let ttl = err(ot("OTStreamIoctl", ip, I_STR, sio))
            #expect(ttl == 0 && (Int(cstring(at: buf)) ?? 0) > 0, "\(ttl) \(cstring(at: buf))")
            for (i, b) in "ip_ipif_status\0".utf8.enumerated() { wr8(buf + UInt32(i), b) }
            wr32(sio + 8, 15)
            let need = ot("OTStreamIoctl", ip, I_STR, sio)
            #expect(need > 15 && need < 4096)
            wr32(sio + 8, need)
            #expect(ot("OTStreamIoctl", ip, I_STR, sio) == 0 && rd32(sio + 8) == need)
            #expect(cstring(at: buf).hasPrefix("IPIF"))
            let second = cstring(at: buf + UInt32(cstring(at: buf).utf8.count + 1))
            #expect(second.contains(" lo0 ") && second.hasSuffix("UP LOOPBACK RUNNING"))
            // tcp's parameters answer on ip once its module is pushed.
            for (i, b) in "tcp_mss_def\0".utf8.enumerated() { wr8(buf + UInt32(i), b) }
            wr32(sio + 8, 64)
            #expect(err(ot("OTStreamIoctl", ip, I_STR, sio)) == -3201)
            #expect(ot("OTStreamIoctl", ip, I_PUSH, cstr("tcpm")) == 0)
            let mss = err(ot("OTStreamIoctl", ip, I_STR, sio))
            #expect(mss == 0 && (Int(cstring(at: buf)) ?? 0) > 0, "\(mss) \(cstring(at: buf))")
        }

        @Test func flowControlAndServiceRoutines() {
            setUp()
            let counters = block(16)
            let (opener, closer) = openClose(counters)
            // The write side queues (putq) and its service routine passes
            // what is queued on (getq, putnext) when it runs.
            let srv = routine([0x7C08_02A6, 0x9001_0008, 0x9421_FFC0, 0x93E1_003C, 0x7C7F_1B78,
                               0x7FE3_FB78] + call("getq") + [0x2C03_0000, 0x4182_0024, 0x7C64_1B78, 0x7FE3_FB78]
                              + call("putnext") + [0x4BFF_FFC4,
                                                   0x83E1_003C, 0x3821_0040, 0x8001_0008, 0x7C08_03A6, 0x4E80_0020])
            _ = module("queue", rput: routine(tail("putnext")), wput: routine(tail("putq")), wsrv: srv,
                       open: opener, close: closer, hiwat: 8, lowat: 2)
            let s = open("echo")
            #expect(ot("OTStreamIoctl", s, I_PUSH, cstr("queue")) == 0)
            let wq = rd32(counters + 8) + 64
            // Running: the service routine passes each message on as it comes.
            #expect(ot("OTStreamWrite", s, cstr("hello"), 5) == 5)
            let n = block(4)
            #expect(ot("OTStreamIoctl", s, I_NREAD, n) == 1 && rd32(n) == 5)
            #expect(ot("OTStreamIoctl", s, I_FLUSH, 3) == 0)
            // Its service routine held off: the queue fills past its high water mark.
            ot("noenable", wq)
            #expect(ot("OTStreamWrite", s, cstr("hello"), 5) == 5)
            #expect(ot("OTStreamIoctl", s, I_CANPUT, 0) == 1 && ot("qsize", wq) == 1)
            #expect(ot("OTStreamWrite", s, cstr("world"), 5) == 5)
            #expect(ot("OTStreamIoctl", s, I_CANPUT, 0) == 0 && ot("qsize", wq) == 2)
            let fds = block(12)
            wr16(fds + 4, 0x04); wr32(fds + 8, s) // POLLOUT
            #expect(ot("OTStreamPoll", fds, 1, 0) == 0) // not writable while full
            #expect(ot("OTStreamIoctl", s, I_NREAD, n) == 0)
            // Enabled again, it drains when the queues run: both arrive, in order.
            ot("enableok", wq)
            ot("qenable", wq)
            #expect(ot("OTStreamIoctl", s, I_RUN_QUEUES, 0) == 0)
            #expect(ot("OTStreamIoctl", s, I_CANPUT, 0) == 1 && ot("qsize", wq) == 0)
            #expect(ot("OTStreamPoll", fds, 1, 0) == 1 && rd16(fds + 6) == 0x04)
            let buf = block(16)
            #expect(ot("OTStreamRead", s, buf, 16) == 10 && cstring(at: buf, max: 10) == "helloworld")
        }

        @Test func messageBlocks() {
            setUp()
            let a = ot("allocb", 8, 0), b = ot("allocb", 8, 0)
            #expect(a != 0 && b != 0)
            func fill(_ mp: UInt32, _ s: String) {
                let w = rd32(mp + 16)
                for (i, c) in s.utf8.enumerated() { wr8(w + UInt32(i), c) }
                wr32(mp + 16, w + UInt32(s.utf8.count))
            }
            fill(a, "abc"); fill(b, "defg")
            ot("linkb", a, b)
            #expect(rd32(a + 8) == b && ot("msgdsize", a) == 7)
            // A duplicate shares the data block; a copy doesn't.
            let d = ot("dupb", a), c = ot("copymsg", a)
            #expect(rd32(d + 20) == rd32(a + 20) && rd8(rd32(a + 20) + 12) == 2)
            #expect(c != 0 && rd32(c + 20) != rd32(a + 20) && ot("msgdsize", c) == 7)
            ot("freeb", d)
            #expect(rd8(rd32(a + 20) + 12) == 1)
            // Pulled up: one block with all seven bytes.
            #expect(ot("pullupmsg", c, 0xFFFF_FFFF) == 1 && rd32(c + 16) - rd32(c + 12) == 7 && rd32(c + 8) == 0)
            #expect(rd8(rd32(c + 12)) == 0x61 && rd8(rd32(c + 12) + 6) == 0x67)
            // Trimmed from each end.
            #expect(ot("adjmsg", c, 2) == 1 && ot("adjmsg", c, 0xFFFF_FFFF) == 1 && ot("msgdsize", c) == 4)
            #expect(ot("adjmsg", c, 9) == 0)
            #expect(ot("unlinkb", a) == b && rd32(a + 8) == 0)
            ot("linkb", a, b)
            #expect(ot("rmvb", a, b) == a && rd32(a + 8) == 0)
            #expect(ot("rmvb", a, b) == 0xFFFF_FFFF)
            // A queue keeps high-priority messages ahead of ordinary ones.
            let q = block(128)
            wr16(q + 48, 1); wr32(q + 36, 0x1000) // QREADR, hiwat
            let hi = ot("allocb", 1, 0)
            wr8(rd32(hi + 20) + 13, 0x86) // M_FLUSH
            #expect(ot("putq", q, a) == 1 && ot("putq", q, hi) == 1 && ot("qsize", q) == 2)
            #expect(ot("getq", q) == hi && ot("getq", q) == a && ot("getq", q) == 0)
            ot("freemsg", a); ot("freemsg", b); ot("freemsg", c); ot("freemsg", hi)
        }

        @Test func timersAndBufcalls() {
            setUp()
            let counters = block(16), seen = block(8)
            let (opener, closer) = openClose(counters)
            // The read side's put routine keeps the last message it was given.
            let keep = routine([0x3D60_0000 | (seen >> 16), 0x616B_0000 | (seen & 0xFFFF), 0x908B_0000,
                                0x3860_0000, 0x4E80_0020])
            _ = module("timer", rput: keep, wput: routine(tail("putnext")), open: opener, close: closer)
            let s = open("nuls")
            #expect(ot("OTStreamIoctl", s, I_PUSH, cstr("timer")) == 0)
            let rq = rd32(counters + 8)
            // Open Transport's forms: mi_timer_alloc(q, size), mi_timer(mp, msec)
            let mp = ot("mi_timer_alloc", rq, 4)
            #expect(mp != 0 && rd8(rd32(mp + 20) + 13) == 0x84) // M_PCSIG
            ot("mi_timer", mp, 0)
            ot_kernel_poll()
            #expect(rd32(seen) == mp && ot("mi_timer_valid", mp) == 1)
            // Stopped before it fires: nothing comes.
            wr32(seen, 0)
            ot("mi_timer", mp, 100_000)
            ot("mi_timer", mp, 0xFFFF_FFFF)
            ot_kernel_poll()
            #expect(rd32(seen) == 0)
            ot("mi_timer_free", mp)
            // A bufcall runs its routine at the next chance.
            let called = block(4)
            let id = ot("bufcall", 64, 0, routine(count(called) + [0x4E80_0020]), 0)
            #expect(id != 0)
            ot_kernel_poll()
            #expect(rd32(called) == 1)
            // mi_open_comm's data, on the list the module keeps.
            let head = block(4), q2 = block(128)
            wr16(q2 + 48, 1)
            let dev = block(4)
            #expect(ot("mi_open_comm", head, 12, q2, dev, 0, 2, 0) == 0) // CLONEOPEN
            #expect(rd32(q2 + 20) != 0 && rd32(q2 + 64 + 20) == rd32(q2 + 20) && rd32(head) == rd32(q2 + 20))
            #expect(rd32(dev) & 0x3FFFF == 1 && ot("mi_next_ptr", 0) == 0)
            #expect(ot("mi_close_comm", head, q2) == 0 && rd32(head) == 0 && rd32(q2 + 20) == 0)
        }

        @Test func linkingUnderIP() {
            setUp()
            let ip = open("ip"), lower = open("enet")
            let muxid = err(ot("OTStreamIoctl", ip, I_LINK, lower))
            #expect(muxid > 0)
            // Linked, the lower stream is the multiplexor's.
            #expect(err(ot("OTStreamWrite", lower, cstr("x"), 1)) == -3221)
            #expect(err(ot("OTStreamIoctl", ip, I_UNLINK, UInt32(muxid))) == 0)
            #expect(ot("OTStreamWrite", lower, cstr("x"), 1) == 1)
            // Only a multiplexing driver takes them.
            let echo = open("echo")
            #expect(err(ot("OTStreamIoctl", echo, I_LINK, lower)) == -3221)
        }

        @Test func linkDevicesAnswerDLPI() {
            setUp()
            let s = open("enet")
            let ctl = strbuf(room: 128), flags = block(4)
            // DL_INFO_REQ: an Ethernet, style 1, DLPI version 2.
            #expect(ot("OTStreamPutMessage", s, strbuf(long(0)), 0, 1) == 0)
            #expect(ot("OTStreamGetMessage", s, ctl, 0, flags) == 0)
            let ack = bytes(of: ctl) ?? []
            #expect(ack.count >= 76 && ack[3] == 0x03 && ack[19] == 0x04 && ack[63] == 0x02)
            // DL_BIND_REQ for frames of a type: bound, on the simulated segment
            // (OpenTransportNetworkTests has the rest).
            #expect(ot("OTStreamPutMessage", s, strbuf(long(1) + long(0x0800) + long(0) + long(2) + long(0) + long(0)), 0, 1) == 0)
            #expect(ot("OTStreamGetMessage", s, ctl, 0, flags) == 0)
            let bound = bytes(of: ctl) ?? []
            #expect(bound.count == 32 && bound[3] == 0x04 && bound[6] == 0x08 && bound[30] == 0x08)
            ot("OTStreamClose", s)
        }

        @Test func modulesOnEndpoints() {
            setUp()
            let counters = block(16), writes = block(4), reads = block(4)
            let (opener, closer) = openClose(counters)
            _ = module("spy", rput: routine(count(reads) + tail("putnext")), wput: routine(count(writes) + tail("putnext")),
                       open: opener, close: closer)
            // A configuration with the module above the transport.
            let e = block(4)
            let ep = ot("OTOpenEndpoint", ot("OTCreateConfiguration", cstr("spy,tcp")), 0, 0, e)
            #expect(ep != 0 && rd32(e) == 0 && rd32(counters) == 1)
            let name = block(32)
            #expect(ot("OTIoctl", ep, I_LOOK, name) == 0 && cstring(at: name) == "spy")
            // Binding sends T_BIND_REQ down through it and T_BIND_ACK up.
            #expect(ot("OTBind", ep, 0, 0) == 0)
            #expect(rd32(writes) == 1 && rd32(reads) == 1)
            // The transport's named parameters answer through the module.
            let sio = block(16), buf = block(64)
            for (i, b) in "tcp_mss_def\0".utf8.enumerated() { wr8(buf + UInt32(i), b) }
            wr32(sio, 0x6300); wr32(sio + 8, 64); wr32(sio + 12, buf)
            #expect(ot("OTIoctl", ep, I_STR, sio) == 0 && (Int(cstring(at: buf)) ?? 0) > 0)
            #expect(ot("OTIoctl", ep, I_POP, 0) == 0 && rd32(counters + 4) == 1)
            // And with no module there, from the endpoint's transport itself.
            for (i, b) in "tcp_mss_def\0".utf8.enumerated() { wr8(buf + UInt32(i), b) }
            wr32(sio + 8, 64)
            #expect(ot("OTIoctl", ep, I_STR, sio) == 0 && (Int(cstring(at: buf)) ?? 0) > 0)
            #expect(err(ot("OTIoctl", ep, I_LOOK, name)) == -3221)
            #expect(ot("OTIoctl", ep, I_PUSH, cstr("spy")) == 0 && rd32(counters) == 2)
            #expect(ot("OTCloseProvider", ep) == 0 && rd32(counters + 4) == 2)
            // Autopushed on every TCP endpoint opened after (OT AutoPush Support's library).
            #expect(ot("OTAPRegisterAutoPushOnTCP", cstr("spy")) == 0)
            #expect(err(ot("OTAPRegisterAutoPushOnTCP", cstr("spy"))) == -3216) // EEXIST
            #expect(err(ot("OTAPRegisterAutoPushOnTCP", cstr("nothere"))) == -3201) // ENOENT
            let ep2 = ot("OTOpenEndpoint", ot("OTCreateConfiguration", cstr("tcp")), 0, 0, e)
            #expect(ep2 != 0 && ot("OTIoctl", ep2, I_FIND, cstr("spy")) == 1)
            let udp = ot("OTOpenEndpoint", ot("OTCreateConfiguration", cstr("udp")), 0, 0, e)
            #expect(udp != 0 && ot("OTIoctl", udp, I_FIND, cstr("spy")) == 0)
            #expect(ot("OTAPUnregisterAutoPushOnTCP", cstr("spy")) == 0)
            ot("OTCloseProvider", ep2)
            ot("OTCloseProvider", udp)
        }

        @Test func endpointsOnAProgramsDriver() {
            setUp()
            let counters = block(16)
            let (opener, closer) = openClose(counters)
            // A driver that answers every ioctl (rval 7) and frees the rest.
            let ackWrite = routine([0x80A4_0014, 0x88C5_000D, 0x2C06_000E, 0x4082_002C,
                                    0x38C0_0081, 0x98C5_000D, 0x80E4_000C, 0x3900_0007, 0x9107_0014]
                                   + tail("qreply") + [0x7C83_2378] + tail("freemsg"))
            _ = module("ackdrv", rput: routine(tail("putnext")), wput: ackWrite, open: opener, close: closer, flags: 0x1)
            let e = block(4)
            let ep = ot("OTOpenEndpoint", ot("OTCreateConfiguration", cstr("ackdrv")), 0, 0, e)
            #expect(ep != 0 && rd32(e) == 0 && rd32(counters) == 1)
            #expect(ot("OTIoctl", ep, 0x7A00, 0) == 7)
            // A raw stream opens on it too.
            let s = open("ackdrv")
            #expect(rd32(counters) == 2 && ot("OTStreamIoctl", s, 0x7A01, 0) == 7)
            #expect(ot("OTStreamClose", s) == 0 && rd32(counters + 4) == 1)
            #expect(ot("OTCloseProvider", ep) == 0 && rd32(counters + 4) == 2)
        }
    }
}

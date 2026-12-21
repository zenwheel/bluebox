import CCore
#if canImport(Darwin)
import Darwin
#endif
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// IP's interfaces as the run has them: Mentat's socket ioctls ('j':
    /// IPNetRouter's for an interface's address, mask and flags, routes and
    /// ARP entries), the interface a program plumbs by pushing ip's module
    /// on a link stream, the loopback DLPI device ("loop") the run's IP
    /// answers ARP and ping on, and OTSessionWatcher's module watching the
    /// TCP traffic of another program's endpoint.  The host's interfaces are
    /// never changed.
    @Suite(.serialized) struct OpenTransportInterfaces {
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
            let p = tb_NewPtr(Int32(n), false, true)
            let q = p != 0 ? p : tb_NewPtr(Int32(n), true, true)
            #expect(q != 0, "no room for \(n) bytes")
            return q
        }
        func long(_ v: UInt32) -> [UInt8] { [UInt8(v >> 24), UInt8((v >> 16) & 255), UInt8((v >> 8) & 255), UInt8(v & 255)] }
        func short(_ v: UInt32) -> [UInt8] { [UInt8((v >> 8) & 255), UInt8(v & 255)] }
        func cstr(_ s: String) -> UInt32 {
            let bytes = Array(s.utf8)
            let p = block(bytes.count + 1)
            for (i, b) in bytes.enumerated() { wr8(p + UInt32(i), b) }
            wr8(p + UInt32(bytes.count), 0)
            return p
        }
        func put(_ bytes: [UInt8], at p: UInt32) { for (i, b) in bytes.enumerated() { wr8(p + UInt32(i), b) } }
        func get(_ p: UInt32, _ n: Int) -> [UInt8] { (0..<UInt32(n)).map { rd8(p + $0) } }
        func be(_ b: [UInt8], _ at: Int) -> UInt32 {
            at + 4 <= b.count ? UInt32(b[at]) << 24 | UInt32(b[at + 1]) << 16 | UInt32(b[at + 2]) << 8 | UInt32(b[at + 3]) : 0
        }
        func addr(_ s: String) -> UInt32 { UInt32(bigEndian: inet_addr(s)) }

        func setUp(prepare: (() -> Void)? = nil) {
            setenv("BLUEBOX_ENET_PORT", "\(19960 + getpid() % 400)", 1)
            launchTestApp(prepare: prepare)
            _ = initToolbox()
            #expect(cfm_ppc_cpu())
        }

        let I_PUSH: UInt32 = 0x4102, I_POP: UInt32 = 0x4103, I_STR: UInt32 = 0x4108, I_NREAD: UInt32 = 0x4101
        let SIOCADDRT: UInt32 = 0x6A0A, SIOCDELRT: UInt32 = 0x6A0B, SIOCSIFADDR: UInt32 = 0x6A0C
        let SIOCGIFADDR: UInt32 = 0x6A0D, SIOCSIFFLAGS: UInt32 = 0x6A10, SIOCGIFFLAGS: UInt32 = 0x6A11
        let SIOCGIFCONF: UInt32 = 0x6A14, SIOCSIFMTU: UInt32 = 0x6A15, SIOCGIFMTU: UInt32 = 0x6A16
        let SIOCGIFBRDADDR: UInt32 = 0x6A17, SIOCGIFNETMASK: UInt32 = 0x6A19, SIOCSIFNETMASK: UInt32 = 0x6A1A
        let SIOCSARP: UInt32 = 0x6A1E, SIOCGARP: UInt32 = 0x6A1F, SIOCDARP: UInt32 = 0x6A20, SIOCGIFNUM: UInt32 = 0x6A57
        let IFF_UP: UInt32 = 0x1, IFF_BROADCAST: UInt32 = 0x2, IFF_LOOPBACK: UInt32 = 0x8, IFF_RUNNING: UInt32 = 0x40

        func open(_ name: String) -> UInt32 {
            let e = block(4)
            let s = ot("OTStreamOpen", cstr(name), 0, e)
            #expect(rd32(e) == 0 && s != 0, "\(name)")
            return s
        }

        /// I_STR on a stream: the result, and the data with ic_len as it came back.
        func strioctl(_ s: UInt32, _ cmd: UInt32, _ data: [UInt8], room: Int = 0) -> (Int32, [UInt8]) {
            let buf = block(max(room, data.count, 1)), sio = block(16)
            put(data, at: buf)
            wr32(sio, cmd); wr32(sio + 4, 0); wr32(sio + 8, UInt32(max(room, data.count))); wr32(sio + 12, buf)
            let r = err(ot("OTStreamIoctl", s, I_STR, sio))
            let n = Int(Int32(bitPattern: rd32(sio + 8)))
            return (r, n > 0 ? get(buf, n) : [])
        }

        /// An ifreq: the name in 36 bytes, then a sockaddr or a short or long.
        func ifreq(_ name: String, addr: UInt32? = nil, word: UInt32? = nil, short flags: UInt32? = nil) -> [UInt8] {
            var r = Array(name.utf8) + [UInt8](repeating: 0, count: 36 - name.utf8.count)
            if let a = addr { r += short(2) + short(0) + long(a) + [UInt8](repeating: 0, count: 8) }
            else if let w = word { r += long(w) + [UInt8](repeating: 0, count: 12) }
            else if let f = flags { r += short(f) + [UInt8](repeating: 0, count: 14) }
            else { r += [UInt8](repeating: 0, count: 16) }
            return r
        }

        func flags(_ s: UInt32, _ name: String) -> UInt32? {
            let (r, b) = strioctl(s, SIOCGIFFLAGS, ifreq(name))
            return r == 0 && b.count >= 38 ? UInt32(b[36]) << 8 | UInt32(b[37]) : nil
        }

        func sockaddr(_ s: UInt32, _ cmd: UInt32, _ name: String) -> UInt32? {
            let (r, b) = strioctl(s, cmd, ifreq(name))
            return r == 0 ? be(b, 40) : nil
        }

        /// The interfaces' names, as SIOCGIFCONF gives them.
        func names(_ s: UInt32) -> [String] {
            let (r, b) = strioctl(s, SIOCGIFCONF, [UInt8](repeating: 0, count: 52 * 24), room: 52 * 24)
            #expect(r == 0 && b.count % 52 == 0)
            return stride(from: 0, to: b.count, by: 52).map {
                String(decoding: b[$0..<$0 + 36].prefix { $0 != 0 }, as: UTF8.self)
            }
        }

        /// One of ip's named-dispatch reports.
        func report(_ s: UInt32, _ name: String) -> String {
            let (r, b) = strioctl(s, 0x6300, Array(name.utf8) + [0], room: 16384)
            #expect(r == 0, "\(name)")
            return String(decoding: b.map { $0 == 0 ? 10 : $0 }, as: UTF8.self)
        }

        // ---- DLPI on a link stream ----

        func strbuf(_ bytes: [UInt8]? = nil, room: Int = 1600) -> UInt32 {
            let sb = block(12), buf = block(max(room, bytes?.count ?? 0, 1))
            wr32(sb, UInt32(room))
            wr32(sb + 4, bytes.map { UInt32($0.count) } ?? 0xFFFF_FFFF)
            wr32(sb + 8, buf)
            put(bytes ?? [], at: buf)
            return sb
        }
        func bytes(of sb: UInt32) -> [UInt8]? {
            let len = Int32(bitPattern: rd32(sb + 4))
            return len < 0 ? nil : get(rd32(sb + 8), Int(len))
        }
        func send(_ s: UInt32, _ ctl: [UInt8]?, _ data: [UInt8]? = nil) {
            #expect(ot("OTStreamPutMessage", s, ctl.map { strbuf($0) } ?? 0, data.map { strbuf($0) } ?? 0, 0) == 0)
        }
        func waiting(_ s: UInt32) -> UInt32 { ot("OTStreamIoctl", s, I_NREAD, block(4)) }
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

        func checksum(_ b: [UInt8]) -> [UInt8] {
            var s: UInt32 = 0
            for i in stride(from: 0, to: b.count - 1, by: 2) { s += UInt32(b[i]) << 8 | UInt32(b[i + 1]) }
            if b.count & 1 == 1 { s += UInt32(b[b.count - 1]) << 8 }
            while s >> 16 != 0 { s = (s & 0xFFFF) + (s >> 16) }
            return short(~s & 0xFFFF)
        }

        /// An ARP request for target from (mac, ip); the reply's sender's station, if one came.
        func arp(_ s: UInt32, from mac: [UInt8], _ ip: UInt32, for target: UInt32) -> [UInt8]? {
            let req = short(1) + short(0x0800) + [6, 4] + short(1) + mac + long(ip) + [UInt8](repeating: 0, count: 6) + long(target)
            send(s, unitdata([0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x08, 0x06]), req)
            while waiting(s) > 0 {
                let m = receive(s)
                if let d = m.data, d.count >= 28, d[7] == 2, be(d, 14) == target { return Array(d[8..<14]) }
            }
            return nil
        }

        /// An ICMP echo request to ip at mac; whether its reply came.
        func ping(_ s: UInt32, to mac: [UInt8], _ ip: UInt32, from me: UInt32) -> Bool {
            var icmp: [UInt8] = [8, 0, 0, 0, 0x12, 0x34, 0, 1] + Array("loopback".utf8)
            icmp.replaceSubrange(2..<4, with: checksum(icmp))
            var hdr: [UInt8] = [0x45, 0] + short(UInt32(20 + icmp.count)) + [0, 1, 0, 0, 64, 1, 0, 0] + long(me) + long(ip)
            hdr.replaceSubrange(10..<12, with: checksum(hdr))
            send(s, unitdata(mac + [0x08, 0x00]), hdr + icmp)
            while waiting(s) > 0 {
                let m = receive(s)
                if let d = m.data, d.count >= 28, d[9] == 1, d[20] == 0, be(d, 12) == ip { return true }
            }
            return false
        }

        // ---- The tests ----

        @Test func socketIoctlsOnIP() {
            setUp()
            let ip = open("ip")
            let all = names(ip)
            #expect(all.first == "lo0")
            let (rn, num) = strioctl(ip, SIOCGIFNUM, long(0))
            #expect(rn == 0 && be(num, 0) == UInt32(all.count))
            // The loopback: up, its address and mask.
            #expect(flags(ip, "lo0").map { $0 & (IFF_UP | IFF_LOOPBACK) } == IFF_UP | IFF_LOOPBACK)
            #expect(sockaddr(ip, SIOCGIFADDR, "lo0") == 0x7F00_0001)
            #expect(sockaddr(ip, SIOCGIFNETMASK, "lo0") == 0xFF00_0000)
            // Its MTU, set for the run.
            #expect(strioctl(ip, SIOCSIFMTU, ifreq("lo0", word: 1500)).0 == 0)
            let (rm, mtu) = strioctl(ip, SIOCGIFMTU, ifreq("lo0"))
            #expect(rm == 0 && be(mtu, 36) == 1500)
            #expect(strioctl(ip, SIOCSIFMTU, ifreq("lo0", word: 20)).0 == -3221)
            // An interface IP doesn't have: EINVAL (IPNetRouter plumbs one then).
            #expect(flags(ip, "enet9:3") == nil)
            #expect(strioctl(ip, SIOCGIFFLAGS, ifreq("enet9:3")).0 == -3221)
            // The same through a TCP endpoint, transparent (the argument the ifreq).
            let e = block(4)
            let ep = ot("OTOpenEndpoint", ot("OTCreateConfiguration", cstr("tcp")), 0, 0, e)
            #expect(rd32(e) == 0 && ep != 0)
            let req = block(52)
            put(ifreq("lo0"), at: req)
            #expect(ot("OTIoctl", ep, SIOCGIFFLAGS, req) == 0 && rd16(req + 36) & UInt16(IFF_LOOPBACK) != 0)
            ot("OTCloseProvider", ep)
            ot("OTStreamClose", ip)
        }

        @Test func theHostsInterfacesAreOnlyChangedForTheRun() {
            setUp()
            let ip = open("ip")
            guard let name = names(ip).first(where: { $0 != "lo0" }), let was = sockaddr(ip, SIOCGIFNETMASK, name) else {
                ot("OTStreamClose", ip)
                return // a host without an adapter TCP/IP is on
            }
            // The mask set: the run's IP has it, its report says so, the host's adapter doesn't.
            #expect(strioctl(ip, SIOCSIFNETMASK, ifreq(name, addr: 0xFFFF_FFF0)).0 == 0)
            #expect(sockaddr(ip, SIOCGIFNETMASK, name) == 0xFFFF_FFF0)
            #expect(report(ip, "ip_ipif_status").contains("255.255.255.240"))
            var hostMasks = [UInt32]()
            var list: UnsafeMutablePointer<ifaddrs>?
            if getifaddrs(&list) == 0 {
                var p = list
                while let i = p {
                    if let m = i.pointee.ifa_netmask, i.pointee.ifa_addr?.pointee.sa_family == sa_family_t(AF_INET) {
                        hostMasks.append(m.withMemoryRebound(to: sockaddr_in.self, capacity: 1) { UInt32(bigEndian: $0.pointee.sin_addr.s_addr) })
                    }
                    p = i.pointee.ifa_next
                }
                freeifaddrs(list)
            }
            #expect(hostMasks.contains(was))
            ot("OTStreamClose", ip)
        }

        @Test func anInterfacePlumbedOnTheLoopbackDevice() {
            setUp()
            let ip = open("ip")
            // ip's module pushed on a stream of the loopback device: an interface, down.
            let link = open("loop")
            #expect(ot("OTStreamIoctl", link, I_PUSH, cstr("ipm")) == 0)
            #expect(names(ip).contains("loop0"))
            #expect(flags(ip, "loop0").map { $0 & (IFF_UP | IFF_BROADCAST | IFF_RUNNING) } == IFF_BROADCAST | IFF_RUNNING)
            // Configured as IPNetRouter does it: flags, mask, address, then up.
            let me = addr("10.9.8.7"), peer = addr("10.9.8.1")
            #expect(strioctl(ip, SIOCSIFNETMASK, ifreq("loop0", addr: 0xFFFF_FF00)).0 == 0)
            #expect(strioctl(ip, SIOCSIFADDR, ifreq("loop0", addr: me)).0 == 0)
            #expect(sockaddr(ip, SIOCGIFADDR, "loop0") == me)
            #expect(sockaddr(ip, SIOCGIFBRDADDR, "loop0") == addr("10.9.8.255"))
            #expect(strioctl(ip, SIOCSIFFLAGS, ifreq("loop0", short: IFF_UP | IFF_BROADCAST)).0 == 0)
            #expect(flags(ip, "loop0").map { $0 & (IFF_UP | IFF_RUNNING) } == IFF_UP | IFF_RUNNING)
            let ipif = report(ip, "ip_ipif_status")
            #expect(ipif.contains("10.9.8.7") && ipif.contains("loop0"))
            #expect(report(ip, "ip_ire_status").contains("10.9.8.0"))
            // Another stream on the device: the run's IP answers ARP and ping for the address.
            let probe = open("loop")
            let station = bind(probe, 0x0806)
            #expect(station.count == 6)
            let mac = arp(probe, from: station, peer, for: me)
            #expect(mac == station) // the device's one station
            let pinger = open("loop")
            _ = bind(pinger, 0x0800)
            #expect(ping(pinger, to: mac ?? station, me, from: peer))
            // Down, it answers neither.
            #expect(strioctl(ip, SIOCSIFFLAGS, ifreq("loop0", short: IFF_BROADCAST)).0 == 0)
            #expect(arp(probe, from: station, peer, for: me) == nil)
            #expect(!ping(pinger, to: station, me, from: peer))
            // A second interface on the device has a name of its own.
            let link2 = open("loop")
            #expect(ot("OTStreamIoctl", link2, I_PUSH, cstr("ipm")) == 0)
            #expect(names(ip).contains("loop0:1"))
            // One no program has named yet takes the name a program first asks for on its device
            // (IPNetRouter's "loop0:5"); once named, it keeps it.
            #expect(flags(ip, "loop0:1") != nil)
            let link3 = open("loop")
            #expect(ot("OTStreamIoctl", link3, I_PUSH, cstr("ipm")) == 0)
            #expect(flags(ip, "enet9:5") == nil)
            #expect(flags(ip, "loop0:5") != nil)
            #expect(names(ip).contains("loop0:5") && !names(ip).contains("loop0:2"))
            #expect(flags(ip, "loop0:6") == nil)
            ot("OTStreamClose", link3)
            // Popped, or the stream closed: gone.
            #expect(ot("OTStreamIoctl", link2, I_POP, 0) == 0)
            #expect(!names(ip).contains("loop0:1"))
            ot("OTStreamClose", link)
            #expect(flags(ip, "loop0") == nil)
            for s in [link2, probe, pinger, ip] { ot("OTStreamClose", s) }
        }

        @Test func theLoopbackDeviceHearsItself() {
            setUp()
            let a = open("loop"), b = open("loop")
            send(a, long(0)) // DL_INFO_REQ: an Ethernet, style 2 (the loopback)
            let info = receive(a).ctl ?? []
            #expect(info.count >= 90 && info[3] == 0x03 && info[19] == 0x04)
            let station = bind(a, 0x88B5)
            _ = bind(b, 0x88B5)
            send(a, unitdata(station + [0x88, 0xB5]), Array("echo".utf8))
            // Both streams have it, the sender's too: it went nowhere else.
            #expect(receive(a).data.map { Array($0.prefix(4)) } == Array("echo".utf8))
            #expect(receive(b).data.map { Array($0.prefix(4)) } == Array("echo".utf8))
            // Counted both ways.
            send(a, long(0x34))
            let stats = receive(a).ctl ?? []
            #expect(stats.count == 56 && be(stats, 12) > 0 && be(stats, 12 + 24) > 0)
            for s in [a, b] { ot("OTStreamClose", s) }
        }

        @Test func routesAndARPEntries() {
            setUp()
            let ip = open("ip")
            let link = open("loop")
            #expect(ot("OTStreamIoctl", link, I_PUSH, cstr("ipm")) == 0)
            #expect(strioctl(ip, SIOCSIFADDR, ifreq("loop0", addr: addr("10.9.8.7"))).0 == 0)
            #expect(strioctl(ip, SIOCSIFNETMASK, ifreq("loop0", addr: 0xFFFF_FF00)).0 == 0)
            #expect(strioctl(ip, SIOCSIFFLAGS, ifreq("loop0", short: IFF_UP | IFF_BROADCAST)).0 == 0)
            // A route to a network through a gateway on the interface's (rtentry: Mentat's, the mask at 52).
            func rtentry(_ dst: String, _ gw: String, _ mask: UInt32, flags: UInt32) -> [UInt8] {
                var r = [UInt8](repeating: 0, count: 56)
                r.replaceSubrange(4..<12, with: short(2) + short(0) + long(addr(dst)))
                r.replaceSubrange(20..<28, with: short(2) + short(0) + long(addr(gw)))
                r.replaceSubrange(36..<38, with: short(flags))
                r.replaceSubrange(52..<56, with: long(mask))
                return r
            }
            let route = rtentry("192.168.77.0", "10.9.8.1", 0xFFFF_FF00, flags: 0x3)
            #expect(strioctl(ip, SIOCADDRT, route).0 == 0)
            #expect(strioctl(ip, SIOCADDRT, route).0 == -3216) // EEXIST
            let ire = report(ip, "ip_ire_status")
            #expect(ire.split(separator: "\n").contains { $0.contains("192.168.77.0") && $0.contains("10.9.8.1") })
            #expect(strioctl(ip, SIOCDELRT, route).0 == 0)
            #expect(!report(ip, "ip_ire_status").contains("192.168.77.0"))
            #expect(strioctl(ip, SIOCDELRT, route).0 == -3202) // ESRCH
            // A published ARP entry: kept, reported, and answered for on the interface's device.
            let mac: [UInt8] = [0x02, 0x42, 0x11, 0x22, 0x33, 0x44]
            var arpreq = short(2) + short(0) + long(addr("10.9.8.50")) + [UInt8](repeating: 0, count: 8)
            arpreq += short(0) + mac + [UInt8](repeating: 0, count: 8) + long(0x4 | 0x8)
            #expect(strioctl(ip, SIOCSARP, arpreq).0 == 0)
            let (rg, got) = strioctl(ip, SIOCGARP, Array(arpreq[0..<16]) + [UInt8](repeating: 0, count: 20))
            #expect(rg == 0 && got.count == 36 && Array(got[18..<24]) == mac && be(got, 32) & 0xC == 0xC)
            let arpd = open("arp")
            #expect(report(arpd, "arp_cache_report").contains("02:42:11:22:33:44"))
            ot("OTStreamClose", arpd)
            let probe = open("loop")
            let station = bind(probe, 0x0806)
            #expect(arp(probe, from: station, addr("10.9.8.1"), for: addr("10.9.8.50")) == mac)
            #expect(strioctl(ip, SIOCDARP, arpreq).0 == 0)
            #expect(strioctl(ip, SIOCGARP, arpreq).0 == -3205) // ENXIO
            #expect(arp(probe, from: station, addr("10.9.8.1"), for: addr("10.9.8.50")) == nil)
            for s in [probe, link, ip] { ot("OTStreamClose", s) }
        }

        @Test func tcpipPreferencesAreThereOnceOpenTransportStarts() {
            setUp {
                unlink(testSystemFolder + "/Preferences/Blue Box Network Setup")
                unlink(testSystemFolder + "/Preferences/TCP:IP Preferences")
                unlink(testSystemFolder + "/Preferences/._TCP:IP Preferences")
            }
            #expect(access(testSystemFolder + "/Preferences/TCP:IP Preferences", F_OK) != 0)
            // IPNetRouter 1.5.4 looks for it by type and creator as it starts.
            #expect(ot("InitOpenTransport") == 0)
            #expect(access(testSystemFolder + "/Preferences/TCP:IP Preferences", F_OK) == 0)
        }

        // ---- Forwarding between the run's interfaces ----

        var segmentPort: UInt16 { UInt16(19960 + getpid() % 400) }

        /// A socket on the simulated segment, as another run's.
        func segmentSocket() -> Int32 {
            let fd = socket(AF_INET, SOCK_DGRAM, 0)
            var one: Int32 = 1
            setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, socklen_t(MemoryLayout<Int32>.size))
            setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, socklen_t(MemoryLayout<Int32>.size))
            var sa = sockaddr_in()
            sa.sin_family = sa_family_t(AF_INET)
            sa.sin_port = segmentPort.bigEndian
            sa.sin_addr.s_addr = INADDR_ANY
            let bound = withUnsafePointer(to: &sa) {
                $0.withMemoryRebound(to: Darwin.sockaddr.self, capacity: 1) { Darwin.bind(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size)) }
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
            to.sin_port = segmentPort.bigEndian
            to.sin_addr.s_addr = inet_addr("239.192.76.86")
            let dgram: [UInt8] = Array("TEST".utf8) + [0] + frame + [UInt8](repeating: 0, count: max(0, 60 - frame.count))
            _ = withUnsafePointer(to: &to) {
                $0.withMemoryRebound(to: Darwin.sockaddr.self, capacity: 1) {
                    sendto(fd, dgram, dgram.count, 0, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
                }
            }
        }

        /// The first frame the other run hears that until likes (Blue Box polled meanwhile).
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

        @Test func datagramsAreForwardedBetweenInterfaces() {
            setUp()
            let fd = segmentSocket()
            defer { close(fd) }
            let ip = open("ip")
            // Two interfaces of the program's on the Ethernet port, on networks of their own.
            func plumb() -> (UInt32, String) {
                let before = Set(names(ip))
                let s = open("enet")
                #expect(ot("OTStreamIoctl", s, I_PUSH, cstr("ipm")) == 0)
                return (s, Set(names(ip)).subtracting(before).first ?? "")
            }
            let (sa, na) = plumb(), (sb, nb) = plumb()
            let ra = addr("192.0.2.1"), rb = addr("198.51.100.1")
            for (n, a) in [(na, ra), (nb, rb)] {
                #expect(strioctl(ip, SIOCSIFNETMASK, ifreq(n, addr: 0xFFFF_FF00)).0 == 0)
                #expect(strioctl(ip, SIOCSIFADDR, ifreq(n, addr: a)).0 == 0)
                #expect(strioctl(ip, SIOCSIFFLAGS, ifreq(n, short: IFF_UP | IFF_BROADCAST)).0 == 0)
            }
            // Two stations on the segment, one on each network.
            let macA: [UInt8] = [0x02, 0x42, 0xC0, 0, 2, 9], macB: [UInt8] = [0x02, 0x42, 0xC6, 0x33, 100, 9]
            let hostA = addr("192.0.2.9"), hostB = addr("198.51.100.9")
            let bcast: [UInt8] = [0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF]
            let arpA = short(1) + short(0x0800) + [6, 4] + short(1) + macA + long(hostA) + [0, 0, 0, 0, 0, 0] + long(ra)
            segmentSend(fd, bcast + macA + [0x08, 0x06] + arpA)
            let reply = segmentHear(fd) { $0.count >= 42 && $0[12] == 8 && $0[13] == 6 && $0[21] == 2 }
            guard let station = reply.map({ Array($0[22..<28]) }) else {
                Issue.record("no ARP reply for \(na)")
                return
            }
            func datagram(ttl: UInt8) -> [UInt8] {
                let payload = Array("forward me".utf8)
                var h: [UInt8] = [0x45, 0] + short(UInt32(28 + payload.count)) + [0, 7, 0, 0, ttl, 17, 0, 0] + long(hostA) + long(hostB)
                h.replaceSubrange(10..<12, with: checksum(h))
                return h + short(1234) + short(5678) + short(UInt32(8 + payload.count)) + short(0) + payload
            }
            func isIP(_ f: [UInt8]) -> Bool { f.count >= 34 && f[12] == 8 && f[13] == 0 }
            // Not a router: nothing goes on.
            #expect(strioctl(ip, 0x6301, Array("ip_forwarding".utf8) + [0] + Array("0".utf8) + [0]).0 == 0)
            segmentSend(fd, station + macA + [0x08, 0x00] + datagram(ttl: 64))
            #expect(segmentHear(fd, seconds: 0.3) { isIP($0) && be($0, 30) == hostB } == nil)
            // ip_forwarding set: IP asks for B's station, then sends it on with one less to live.
            #expect(strioctl(ip, 0x6301, Array("ip_forwarding".utf8) + [0] + Array("1".utf8) + [0]).0 == 0)
            segmentSend(fd, station + macA + [0x08, 0x00] + datagram(ttl: 64))
            let ask = segmentHear(fd) { $0.count >= 42 && $0[12] == 8 && $0[13] == 6 && $0[21] == 1 && self.be($0, 38) == hostB }
            #expect(ask.map { be($0, 28) } == rb && ask.map { Array($0[22..<28]) } == station)
            let arpB = short(1) + short(0x0800) + [6, 4] + short(2) + macB + long(hostB) + station + long(rb)
            segmentSend(fd, station + macB + [0x08, 0x06] + arpB)
            let fwd = segmentHear(fd) { isIP($0) && self.be($0, 30) == hostB }
            #expect(fwd.map { Array($0[0..<6]) } == macB && fwd.map { Array($0[6..<12]) } == station)
            #expect(fwd.map { $0[22] } == 63 && fwd.map { be($0, 26) } == hostA)
            #expect(fwd.map { checksum(Array($0[14..<34])) } == [0, 0])
            #expect(fwd.map { Array($0[42..<52]) } == Array("forward me".utf8))
            // B's station is in the ARP cache now.
            let arpd = open("arp")
            #expect(report(arpd, "arp_cache_report").contains("02:42:c6:33:64:09"))
            ot("OTStreamClose", arpd)
            // Its last hop: time exceeded, back to A from A's side's address.
            segmentSend(fd, station + macA + [0x08, 0x00] + datagram(ttl: 1))
            let icmp = segmentHear(fd) { isIP($0) && $0[23] == 1 && self.be($0, 30) == hostA }
            #expect(icmp.map { Array($0[0..<6]) } == macA && icmp.map { be($0, 26) } == ra)
            #expect(icmp.map { $0[34] } == 11 && icmp.map { be($0, 42 + 16) } == hostB)
            for s in [sa, sb, ip] { ot("OTStreamClose", s) }
        }

        // ---- Out through the host's sockets ----

        /// A socket of the test's own on 127.0.0.1 (a server on the host), and its port.
        func localServer(_ type: Int32) -> (Int32, UInt16) {
            let fd = socket(AF_INET, type, 0)
            var sa = sockaddr_in()
            sa.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
            sa.sin_family = sa_family_t(AF_INET)
            sa.sin_addr.s_addr = inet_addr("127.0.0.1")
            var slen = socklen_t(MemoryLayout<sockaddr_in>.size)
            withUnsafeMutablePointer(to: &sa) {
                $0.withMemoryRebound(to: Darwin.sockaddr.self, capacity: 1) {
                    _ = Darwin.bind(fd, $0, slen)
                    if type == SOCK_STREAM { _ = listen(fd, 4) }
                    _ = getsockname(fd, $0, &slen)
                }
            }
            _ = fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK)
            return (fd, UInt16(bigEndian: sa.sin_port))
        }

        /// What a host socket got (a while allowed, the run polled meanwhile), and who from.
        func hostHeard(_ fd: Int32, seconds: Double = 10) -> ([UInt8], sockaddr_in)? {
            var from = sockaddr_in()
            var flen = socklen_t(MemoryLayout<sockaddr_in>.size)
            var buf = [UInt8](repeating: 0, count: 2048)
            let deadline = Date().addingTimeInterval(seconds)
            repeat {
                opentransport_poll()
                let n = withUnsafeMutablePointer(to: &from) {
                    $0.withMemoryRebound(to: Darwin.sockaddr.self, capacity: 1) { recvfrom(fd, &buf, buf.count, 0, $0, &flen) }
                }
                if n >= 0 { return (Array(buf[0..<n]), from) }
                usleep(5000)
            } while Date() < deadline
            return nil
        }

        func answer(_ fd: Int32, _ text: String, to: sockaddr_in) {
            var to = to
            _ = withUnsafePointer(to: &to) {
                $0.withMemoryRebound(to: Darwin.sockaddr.self, capacity: 1) {
                    sendto(fd, text, text.utf8.count, 0, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
                }
            }
        }

        @Test func stationsReachTheHostThroughTheRun() {
            setUp()
            let ip = open("ip")
            // The run a router: an interface on the loopback device.
            let link = open("loop")
            #expect(ot("OTStreamIoctl", link, I_PUSH, cstr("ipm")) == 0)
            let router = addr("10.9.8.1"), me = addr("10.9.8.2"), localhost = addr("127.0.0.1")
            #expect(strioctl(ip, SIOCSIFNETMASK, ifreq("loop0", addr: 0xFFFF_FF00)).0 == 0)
            #expect(strioctl(ip, SIOCSIFADDR, ifreq("loop0", addr: router)).0 == 0)
            #expect(strioctl(ip, SIOCSIFFLAGS, ifreq("loop0", short: IFF_UP | IFF_BROADCAST)).0 == 0)
            // A station on it (a program speaking IP through DLPI), known to the run by its ARP request.
            let st = open("loop")
            let mac = bind(st, 0x0800)
            let arper = open("loop")
            _ = bind(arper, 0x0806)
            #expect(arp(arper, from: mac, me, for: router) == mac)
            // ARP's cache gives the host's interface the station address the run answers with on the port.
            // (The host's own neighbours on that interface follow with their
            // addresses: a container's gateway, once anything has used the
            // network.)
            let arpd = open("arp")
            let enet0 = report(arpd, "arp_cache_report").split(separator: "\n").filter { $0.hasPrefix("enet0 ") }
            if let own = enet0.first {
                #expect(own.contains(" 02:bb:"), "\(own)")
            }
            ot("OTStreamClose", arpd)

            func header(_ proto: UInt8, _ dst: UInt32, _ len: Int) -> [UInt8] {
                var h: [UInt8] = [0x45, 0] + short(UInt32(20 + len)) + [0, 9, 0, 0, 64, proto, 0, 0] + long(me) + long(dst)
                h.replaceSubrange(10..<12, with: checksum(h))
                return h
            }
            func pseudo(_ d: [UInt8]) -> [UInt8] { Array(d[12..<20]) + [0, d[9]] + short(UInt32(d.count - 20)) }
            func udp(_ dst: UInt32, _ dport: UInt16, from sport: UInt16, _ data: String) -> [UInt8] {
                var u = short(UInt32(sport)) + short(UInt32(dport)) + short(UInt32(8 + data.utf8.count)) + short(0)
                u += Array(data.utf8)
                let h = header(17, dst, u.count)
                u.replaceSubrange(6..<8, with: checksum(pseudo(h + u)))
                return h + u
            }
            func tcp(_ dport: UInt16, seq: UInt32, ack: UInt32, _ flags: UInt8, _ data: String = "") -> [UInt8] {
                var t = short(5000) + short(UInt32(dport)) + long(seq) + long(ack) + [0x50, flags] + short(8192)
                t += short(0) + short(0) + Array(data.utf8)
                let h = header(6, localhost, t.count)
                t.replaceSubrange(16..<18, with: checksum(pseudo(h + t)))
                return h + t
            }
            func out(_ d: [UInt8]) { send(st, unitdata(mac + [0x08, 0x00]), d) }
            /// The next datagram to the station that suits (the run polled meanwhile).
            func heard(_ proto: UInt8, _ suits: ([UInt8]) -> Bool = { _ in true }) -> [UInt8]? {
                var found: [UInt8]?
                waitUntil(every: 5000) {
                    opentransport_poll()
                    while waiting(st) > 0 {
                        if let d = receive(st).data, d.count >= 28, d[9] == proto, be(d, 16) == me, suits(d) {
                            found = d
                            return true
                        }
                    }
                    return false
                }
                return found
            }
            func payload(_ d: [UInt8]) -> String {
                let at = d[9] == 6 ? 20 + Int(d[32] >> 4) * 4 : 28
                let end = min(d.count, Int(be(d, 0) & 0xFFFF))
                return at <= end ? String(decoding: d[at..<end], as: UTF8.self) : ""
            }
            func valid(_ d: [UInt8]?) -> Bool {
                guard let d else { return false }
                let end = min(d.count, Int(be(d, 0) & 0xFFFF))
                let body = Array(d[20..<end])
                return checksum(Array(d[0..<20])) == [0, 0] && checksum(d[9] == 1 ? body : pseudo(Array(d[0..<end])) + body) == [0, 0]
            }

            // UDP to a server on the host's 127.0.0.1: not while the run isn't a router.
            let (ufd, uport) = localServer(SOCK_DGRAM)
            defer { close(ufd) }
            #expect(strioctl(ip, 0x6301, Array("ip_forwarding".utf8) + [0] + Array("0".utf8) + [0]).0 == 0)
            out(udp(localhost, uport, from: 4000, "not routed"))
            #expect(hostHeard(ufd, seconds: 0.2) == nil)
            #expect(strioctl(ip, 0x6301, Array("ip_forwarding".utf8) + [0] + Array("1".utf8) + [0]).0 == 0)
            out(udp(localhost, uport, from: 4000, "hello"))
            let first = hostHeard(ufd)
            #expect(first.map { $0.0 } == Array("hello".utf8))
            if let from = first?.1 { answer(ufd, "world", to: from) }
            let back = heard(17)
            #expect(back.map { be($0, 12) } == localhost && back.map { be($0, 20) } == UInt32(uport) << 16 | 4000)
            #expect(back.map { payload($0) } == "world" && back.map { $0[8] } == 63 && valid(back))
            // UDP to the router's own address: the host's services answer, from that address.
            out(udp(router, uport, from: 4001, "local"))
            let second = hostHeard(ufd)
            #expect(second.map { $0.0 } == Array("local".utf8))
            if let from = second?.1 { answer(ufd, "again", to: from) }
            let local = heard(17) { self.be($0, 20) & 0xFFFF == 4001 }
            #expect(local.map { be($0, 12) } == router && local.map { payload($0) } == "again" && valid(local))

            // An echo request to 127.0.0.1: the host's reply comes back.
            var icmp: [UInt8] = [8, 0, 0, 0, 0x42, 0x42, 0, 7] + Array("through".utf8)
            icmp.replaceSubrange(2..<4, with: checksum(icmp))
            out(header(1, localhost, icmp.count) + icmp)
            let echo = heard(1) { $0[20] == 0 }
            #expect(echo.map { Array($0[24..<28]) } == [0x42, 0x42, 0, 7] && echo.map { payload($0) } == "through")
            #expect(valid(echo))

            // TCP: the station's connection is the host's to the server.
            let (tfd, tport) = localServer(SOCK_STREAM)
            defer { close(tfd) }
            out(tcp(tport, seq: 1000, ack: 0, 0x02))
            let synack = heard(6) { $0[33] & 0x12 == 0x12 }
            #expect(synack.map { be($0, 28) } == 1001 && valid(synack))
            let iss = synack.map { be($0, 24) } ?? 0
            var conn: Int32 = -1
            waitUntil(every: 5000) {
                conn = retryingEINTR { accept(tfd, nil, nil) }
                return conn >= 0
            }
            #expect(conn >= 0)
            out(tcp(tport, seq: 1001, ack: iss &+ 1, 0x18, "ping"))
            #expect(heard(6) { self.be($0, 28) == 1005 } != nil)
            var buf = [UInt8](repeating: 0, count: 16)
            var n = -1
            waitUntil(every: 5000) {
                n = recv(conn, &buf, 16, 0)
                return n >= 0
            }
            #expect(n == 4 && Array(buf[0..<max(n, 0)]) == Array("ping".utf8))
            _ = Darwin.send(conn, "pong", 4, 0)
            let pong = heard(6) { payload($0) == "pong" }
            #expect(pong.map { be($0, 24) } == iss &+ 1 && valid(pong))
            out(tcp(tport, seq: 1005, ack: iss &+ 5, 0x10))
            // The server closes: a FIN to the station; the station's own FIN is acknowledged.
            close(conn)
            let fin = heard(6) { $0[33] & 0x01 != 0 }
            #expect(fin.map { be($0, 24) } == iss &+ 5)
            out(tcp(tport, seq: 1005, ack: iss &+ 6, 0x11))
            #expect(heard(6) { self.be($0, 28) == 1006 } != nil)
            // A port nothing listens on: reset.
            let (cfd, cport) = localServer(SOCK_STREAM)
            close(cfd)
            out(tcp(cport, seq: 77, ack: 0, 0x02))
            let rst = heard(6) { $0[33] & 0x04 != 0 }
            #expect(rst.map { be($0, 28) } == 78)
            for s in [st, arper, link, ip] { ot("OTStreamClose", s) }
        }

        // ---- OTSessionWatcher: a program's TCP watched by another's module ----

        /// A TCP connection of the test's (the other program) to a listener
        /// here: "hello" out, "world" back, then an orderly release.  The
        /// endpoint is opened after the caller set up what watches it.
        func talk() {
            let lfd = socket(AF_INET, SOCK_STREAM, 0)
            defer { close(lfd) }
            var sa = sockaddr_in()
            sa.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
            sa.sin_family = sa_family_t(AF_INET)
            sa.sin_addr.s_addr = inet_addr("127.0.0.1")
            var slen = socklen_t(MemoryLayout<sockaddr_in>.size)
            withUnsafeMutablePointer(to: &sa) {
                $0.withMemoryRebound(to: Darwin.sockaddr.self, capacity: 1) {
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
            #expect(ot("OTSnd", ep, cstr("hello"), 5, 0) == 5)
            var heard = [UInt8](repeating: 0, count: 16)
            #expect(retryingEINTR { recv(conn, &heard, 16, 0) } == 5)
            _ = Array("world".utf8).withUnsafeBytes { Darwin.send(conn, $0.baseAddress, 5, 0) }
            let inb = block(64), flags = block(4)
            var got: UInt32 = 0
            waitUntil(every: 10_000) {
                let n = ot("OTRcv", ep, inb + got, 64 - got, flags)
                if Int32(bitPattern: n) > 0 { got += n }
                return got >= 5
            }
            #expect(got == 5 && get(inb, 5) == Array("world".utf8))
            #expect(ot("OTSndOrderlyDisconnect", ep) == 0)
            ot("OTCloseProvider", ep)
        }

        @Test func modulesOnTCPSeeItsTraffic() {
            setUp()
            // A module of the program's that counts what goes each way, autopushed on TCP.
            let counters = block(16), writes = block(4), reads = block(4)
            func code(_ words: [UInt32]) -> UInt32 {
                let c = block(words.count * 4), tv = block(8)
                for (i, w) in words.enumerated() { wr32(c + UInt32(i * 4), w) }
                wr32(tv, c)
                return tv
            }
            func native(_ name: String) -> UInt32 { cfm_export_fn(name).map { cfm_native_tvector($0, name) } ?? 0 }
            func load12(_ a: UInt32) -> [UInt32] { [0x3D80_0000 | (a >> 16), 0x618C_0000 | (a & 0xFFFF)] }
            func tail(_ name: String) -> [UInt32] { load12(native(name)) + [0x800C_0000, 0x7C09_03A6, 0x4E80_0420] }
            func count(_ a: UInt32) -> [UInt32] { [0x3D60_0000 | (a >> 16), 0x616B_0000 | (a & 0xFFFF), 0x814B_0000, 0x394A_0001, 0x914B_0000] }
            let opener = code(count(counters) + [0x3860_0000, 0x4E80_0020]), closer = code(count(counters + 4) + [0x3860_0000, 0x4E80_0020])
            let mi = block(24)
            wr16(mi, 9998); wr32(mi + 4, cstr("tally")); wr32(mi + 12, 0xFFFF_FFFF); wr32(mi + 16, 0x10000); wr32(mi + 20, 0x400)
            let rinit = block(28), winit = block(28)
            wr32(rinit, code(count(reads) + tail("putnext"))); wr32(rinit + 8, opener); wr32(rinit + 12, closer); wr32(rinit + 20, mi)
            wr32(winit, code(count(writes) + tail("putnext"))); wr32(winit + 20, mi)
            let st = block(16), info = block(24)
            wr32(st, rinit); wr32(st + 4, winit)
            wr32(info, st); wr32(info + 4, 0x2); wr32(info + 8, 3)
            #expect(ot_kernel_register("tally", info) >= 0)
            #expect(ot("OTAPRegisterAutoPushOnTCP", cstr("tally")) == 0)
            talk()
            #expect(ot("OTAPUnregisterAutoPushOnTCP", cstr("tally")) == 0)
            // opened and closed with the endpoint; bind, connect, data and release down, their answers and data up
            #expect(rd32(counters) == 1 && rd32(counters + 4) == 1)
            #expect(rd32(writes) >= 4 && rd32(reads) >= 3)
        }

        /// OTSessionWatcher's own module (its 1.0.1 in the archive) when it is
        /// there: BLUEBOX_OTSW names the file, else the corpus's copy.
        static var sessionWatcherModule: String? {
            let env = ProcessInfo.processInfo.environment["BLUEBOX_OTSW"]
            let corpus = NSHomeDirectory() + "/VAM/corpus/shareware_apps_o.zip/shareware_apps_o.zip/shareware_apps_o/"
                + "OTSessionWatcher 1.0.1.sit \u{0192}/OTSessionWatcher 1.0.1/OTSessionWatcher Module"
            let path = env ?? corpus
            return FileManager.default.fileExists(atPath: path) ? path : nil
        }

        /// The watcher (a stream on "nuls" with the module pushed, made the
        /// watcher by its ioctl, as OTSessionWatcher's window does) gets a
        /// copy of what goes through the module on another program's TCP
        /// endpoint it is autopushed on: 'WTCR', the stream, its direction,
        /// then the copy.
        @Test(.enabled(if: sessionWatcherModule != nil)) func otSessionWatcherSeesAnotherProgramsTCP() {
            // the module in the Extensions folder, where its installer put it
            let ext = testSystemFolder + "/Extensions"
            defer {
                for name in ["OTSessionWatcher Module", "._OTSessionWatcher Module"] { unlink(ext + "/" + name) }
            }
            setUp {
                let src = Self.sessionWatcherModule!
                try? FileManager.default.createDirectory(atPath: ext, withIntermediateDirectories: true)
                for name in ["OTSessionWatcher Module", "._OTSessionWatcher Module"] {
                    let from = (src as NSString).deletingLastPathComponent + "/" + name
                    let to = ext + "/" + name
                    try? FileManager.default.removeItem(atPath: to)
                    if FileManager.default.fileExists(atPath: from) { try? FileManager.default.copyItem(atPath: from, toPath: to) }
                }
            }
            let watcher = open("nuls")
            #expect(ot("OTStreamIoctl", watcher, I_PUSH, cstr("OTSessionWatcher")) == 0)
            #expect(strioctl(watcher, 0x3600, []).0 >= 0)
            #expect(ot("OTAPRegisterAutoPushOnTCP", cstr("OTSessionWatcher")) == 0)
            talk()
            #expect(ot("OTAPUnregisterAutoPushOnTCP", cstr("OTSessionWatcher")) == 0)
            // 'WTCR', the watched stream, 1 for a message going down; then a copy of the message
            var seen = [(stream: UInt32, down: Bool, data: [UInt8])]()
            while waiting(watcher) > 0 {
                let m = receive(watcher)
                guard let c = m.ctl, c.count == 12, be(c, 0) == 0x5754_4352 else { continue }
                seen.append((be(c, 4), be(c, 8) != 0, m.data ?? []))
            }
            // The data each way (1.0.1 copies the data; 2.0 every message, the
            // primitive first, data as T_DATA_REQ or T_DATA_IND).
            func carries(_ d: [UInt8], _ text: String, _ prim: UInt32) -> Bool {
                d == Array(text.utf8) || (be(d, 0) == prim && d.count >= 13 && Array(d.suffix(5)) == Array(text.utf8))
            }
            #expect(seen.contains { $0.down && carries($0.data, "hello", 104) })
            #expect(seen.contains { !$0.down && carries($0.data, "world", 125) })
            #expect(Set(seen.map { $0.stream }).count == 1)
            if seen.count > 2 { // 2.0: the connection's primitives too
                let prims = seen.map { be($0.data, 0) }
                #expect(prims.contains(101) && prims.contains(102) && prims.contains(123) && prims.contains(109))
            }
            ot("OTStreamClose", watcher)
        }

        /// DLPI style 2 on the loopback device: the attach/detach state machine.
        @Test func aStyle2AttachOnTheLoopback() {
            setUp()
            // The loopback reports itself a style-2 provider (dl_provider_style
            // at 52), attached to its PPA when opened (dl_current_state at 24).
            let a = open("loop")
            func info(_ s: UInt32) -> [UInt8] { send(s, long(0)); return receive(s).ctl ?? [] }
            let i0 = info(a)
            #expect(i0.count >= 90 && i0[3] == 0x03) // DL_INFO_ACK
            #expect(be(i0, 52) == 0x0501) // DL_STYLE2
            #expect(be(i0, 24) == 0x00) // DL_UNBOUND (attached)
            /// A DLPI request and the error ack it draws (prim at 7, errno at 11).
            func errAck(_ s: UInt32, _ ctl: [UInt8]) -> (prim: UInt8, errno: UInt8)? {
                send(s, ctl)
                let r = receive(s).ctl ?? []
                return r.count == 16 && r[3] == 0x05 ? (r[7], r[11]) : nil
            }
            func okAck(_ s: UInt32, _ ctl: [UInt8]) -> Bool {
                send(s, ctl)
                let r = receive(s).ctl ?? []
                return r.count == 8 && r[3] == 0x06
            }
            // Attaching while already attached is out of state.
            #expect(errAck(a, long(0x0B) + long(0)).map { ($0.prim, $0.errno) } ?? (0, 0) == (0x0B, 0x03))
            // Detach to unattached; info now shows the unattached state, still style 2.
            #expect(okAck(a, long(0x0C)))
            let i1 = info(a)
            #expect(be(i1, 52) == 0x0501 && be(i1, 24) == 0x04) // DL_STYLE2, DL_UNATTACHED
            // Binding while unattached is out of state.
            send(a, long(0x01) + long(0x88B5) + long(0) + long(2) + long(0) + long(0))
            let bad = receive(a).ctl ?? []
            #expect(bad.count == 16 && bad[3] == 0x05 && bad[7] == 0x01 && bad[11] == 0x03)
            // Detaching again while unattached is out of state.
            #expect(errAck(a, long(0x0C)).map { ($0.prim, $0.errno) } ?? (0, 0) == (0x0C, 0x03))
            // The loopback has one PPA (0); another is a bad PPA.
            #expect(errAck(a, long(0x0B) + long(1)).map { ($0.prim, $0.errno) } ?? (0, 0) == (0x0B, 0x08))
            // Attach to PPA 0: back to unbound, and binding works again.
            #expect(okAck(a, long(0x0B) + long(0)))
            #expect(be(info(a), 24) == 0x00)
            #expect(bind(a, 0x88B5).count == 6)
            // A host adapter (opened by its base, no PPA) is style 1 and has no
            // unattached state to attach to or detach from.
            let e = open("enet")
            #expect(be(info(e), 52) == 0x0500) // DL_STYLE1
            #expect(errAck(e, long(0x0B) + long(0)).map { ($0.prim, $0.errno) } ?? (0, 0) == (0x0B, 0x03))
            #expect(errAck(e, long(0x0C)).map { ($0.prim, $0.errno) } ?? (0, 0) == (0x0C, 0x03))
            for s in [a, e] { ot("OTStreamClose", s) }
        }

        /// An interface plumbed on a loopback stream with no PPA selected
        /// (detached): it still takes a proper base name ("loop0"), not an
        /// empty one ("0", "0:1").
        @Test func anInterfacePlumbedWithNoPPASelected() {
            setUp()
            let ip = open("ip")
            let link = open("loop")
            send(link, long(0x0C)) // DL_DETACH_REQ: now unattached, no PPA/row selected
            #expect((receive(link).ctl ?? []).dropFirst(3).first == 0x06) // DL_OK_ACK
            #expect(ot("OTStreamIoctl", link, I_PUSH, cstr("ipm")) == 0)
            #expect(names(ip).contains("loop0"))
            #expect(!names(ip).contains("0") && !names(ip).contains("0:1"))
            // It is a working interface: address, mask and flags take and report.
            let me = addr("10.9.8.7")
            #expect(strioctl(ip, SIOCSIFNETMASK, ifreq("loop0", addr: 0xFFFF_FF00)).0 == 0)
            #expect(strioctl(ip, SIOCSIFADDR, ifreq("loop0", addr: me)).0 == 0)
            #expect(strioctl(ip, SIOCSIFFLAGS, ifreq("loop0", short: IFF_UP | IFF_BROADCAST)).0 == 0)
            #expect(flags(ip, "loop0").map { $0 & (IFF_UP | IFF_RUNNING) } == IFF_UP | IFF_RUNNING)
            #expect(report(ip, "ip_ipif_status").contains("10.9.8.7"))
            for s in [link, ip] { ot("OTStreamClose", s) }
        }
    }
}

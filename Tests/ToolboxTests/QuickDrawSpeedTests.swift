import CCore
import Foundation
import Testing
import Toolbox

/// M18's QuickDraw speed-ups each draw what the plain paths drew: the
/// vector loops against their C forms, kept colour tables and decoded
/// pictures against fresh ones, and an indexed picture's 8-bit path
/// against the 32-bit one it replaced.
extension BlueBox {
    @Suite(.serialized) struct QuickDrawSpeed {
        /// A small deterministic generator (the same numbers every run).
        struct Rand {
            var s: UInt64
            mutating func next() -> UInt64 {
                s = s &* 6364136223846793005 &+ 1442695040888963407
                return s >> 33
            }
            mutating func byte() -> UInt8 { UInt8(truncatingIfNeeded: next()) }
        }

        func rect(_ t: Int, _ l: Int, _ b: Int, _ r: Int) -> UInt32 {
            let p = tb_NewPtr(8, false, true)
            for (i, v) in [t, l, b, r].enumerated() { wr16(p + UInt32(i * 2), UInt16(truncatingIfNeeded: v)) }
            return p
        }

        func world(_ depth: Int16, _ w: Int, _ h: Int, _ ctab: UInt32 = 0) -> UInt32 {
            let gw = tb_NewPtr(4, false, true)
            #expect(tb_NewGWorld(gw, depth, rect(0, 0, h, w), ctab, 0, 0) == 0)
            _ = tb_LockPixels(tb_GetGWorldPixMap(rd32(gw)))
            return rd32(gw)
        }

        /// A world's pixels as bytes, row by row (its row padding left out).
        func pixels(_ port: UInt32, _ w: Int, _ h: Int, _ depth: Int) -> [UInt8] {
            let pm = rd32(tb_GetGWorldPixMap(port))
            let base = tb_GetPixBaseAddr(tb_GetGWorldPixMap(port)), rb = UInt32(rd16(pm + 4) & 0x3FFF)
            var out: [UInt8] = []
            for y in 0..<h { for x in 0..<(w * depth / 8) { out.append(rd8(base + UInt32(y) * rb + UInt32(x))) } }
            return out
        }

        func fill(_ port: UInt32, _ w: Int, _ h: Int, _ depth: Int, _ seed: UInt64) {
            let pm = rd32(tb_GetGWorldPixMap(port))
            let base = tb_GetPixBaseAddr(tb_GetGWorldPixMap(port)), rb = UInt32(rd16(pm + 4) & 0x3FFF)
            var r = Rand(s: seed)
            for y in 0..<h {
                for x in 0..<(w * depth / 8) {
                    // (A 32-bit pixel's high byte zero, as QuickDraw leaves it.)
                    wr8(base + UInt32(y) * rb + UInt32(x), depth == 32 && x % 4 == 0 ? 0 : r.byte())
                }
            }
        }

        func packBits(_ row: [UInt8]) -> [UInt8] {
            // Runs of three or more as repeats, the rest as literals.
            var out: [UInt8] = [], i = 0
            while i < row.count {
                var j = i
                while j < row.count && row[j] == row[i] && j - i < 128 { j += 1 }
                if j - i >= 3 {
                    out += [UInt8(truncatingIfNeeded: -(j - i - 1)), row[i]]
                    i = j
                    continue
                }
                var k = i
                while k < row.count && k - i < 128 && !(k + 2 < row.count && row[k] == row[k + 1] && row[k] == row[k + 2]) {
                    k += 1
                }
                out += [UInt8(k - i - 1)] + Array(row[i..<k])
                i = k
            }
            return out
        }

        /// A PackBitsRect picture of an 8-bit image w x h with its own
        /// colours, drawn with the given mode into dst.
        func indexedPicture(_ w: Int, _ h: Int, _ index: [UInt8], _ colours: [[UInt16]], mode: Int, dst: [Int]) -> [UInt8] {
            let pixmap = cat(be16(0x8000 | w), be16(0), be16(0), be16(h), be16(w), be16(0), be16(0), be32(0),
                             be32(0x0048_0000), be32(0x0048_0000), be16(0), be16(8), be16(1), be16(8),
                             be32(0), be32(0), be32(0))
            var ctab = cat(be32(0), be16(0), be16(colours.count - 1))
            for (i, c) in colours.enumerated() { ctab += cat(be16(i), be16(Int(c[0])), be16(Int(c[1])), be16(Int(c[2]))) }
            var rows: [UInt8] = []
            for y in 0..<h {
                let packed = packBits(Array(index[(y * w)..<(y * w + w)]))
                rows += [UInt8(packed.count)] + packed
            }
            if rows.count % 2 == 1 { rows.append(0) }
            var pic = cat(be16(0), be16(dst[0]), be16(dst[1]), be16(dst[2]), be16(dst[3]), be16(0x0011), be16(0x02FF),
                          be16(0x0C00), [UInt8](repeating: 0xFF, count: 4), [UInt8](repeating: 0, count: 20),
                          be16(0x0098), pixmap, ctab)
            pic += cat(be16(0), be16(0), be16(h), be16(w), be16(dst[0]), be16(dst[1]), be16(dst[2]), be16(dst[3]),
                       be16(mode), rows, be16(0x00FF))
            return pic
        }

        func handle(_ bytes: [UInt8]) -> UInt32 {
            let h = tb_NewHandle(Int32(bytes.count), false, false)
            for (i, b) in bytes.enumerated() { wr8(rd32(h) + UInt32(i), b) }
            return h
        }

        /// Every vector form this processor has (NEON; SSE2, SSSE3, AVX2),
        /// the C loops' own (QD_SIMD_C) first.
        static let levels = (0..<Int32(QD_SIMD_COUNT)).filter { qd_simd_has($0) }

        /// body with each form in turn, then the one chosen before.
        func eachLevel(_ body: (String) -> Void) {
            let was = qd_simd_level()
            defer { _ = qd_simd_force(was) }
            for l in Self.levels {
                _ = qd_simd_force(l)
                body(String(cString: qd_simd_name(l)))
            }
        }

        @Test func byteTablesMatchTheLoop() {
            var r = Rand(s: 7)
            var lut = [UInt8](repeating: 0, count: 256)
            for i in 0..<256 { lut[i] = r.byte() }
            eachLevel { name in
                for n in [0, 1, 15, 16, 17, 31, 32, 33, 63, 64, 65, 95, 100, 257, 1000] {
                    var a = (0..<n).map { _ in r.byte() }
                    if n == 1000 { for i in 0..<256 { a[i] = UInt8(i) } } // every index
                    var b = a
                    qd_map_bytes(&a, n, lut)
                    qd_map_bytes_c(&b, n, lut)
                    #expect(a == b, "\(name): \(n) bytes")
                }
            }
        }

        /// The screen's rows as RGBA and rows of raw pixels to and from
        /// memory: each form against the C loops, at lengths that leave
        /// every remainder, from every alignment.
        @Test func rowLoopsMatchTheLoops() {
            var r = Rand(s: 9)
            var clut = [UInt8](repeating: 0, count: 256 * 3)
            for i in clut.indices { clut[i] = r.byte() }
            // A video output table (gamma, a fade) or none.
            let gamma = (0..<(3 * 256)).map { _ in r.byte() }
            let sizes = [0, 1, 3, 4, 5, 7, 8, 9, 15, 16, 17, 31, 32, 33, 47, 63, 64, 65, 100, 640]
            /// The C loops' way: the pixels converted, then each channel
            /// through the output table.
            func throughLut(_ px: inout [UInt8], _ lut: [UInt8]?) {
                guard let lut else { return }
                for i in stride(from: 0, to: px.count, by: 4) {
                    for k in 0..<3 { px[i + k] = lut[k * 256 + Int(px[i + k])] }
                }
            }
            eachLevel { name in
                for n in sizes {
                    for skew in 0..<4 {
                        let src = (0..<(n * 4 + skew)).map { _ in r.byte() }
                        let words = (0..<n).map { _ in UInt32(truncatingIfNeeded: r.next() << 8 ^ r.next()) }
                        src.withUnsafeBufferPointer { sb in
                            let p = sb.baseAddress! + skew
                            var a = [UInt8](repeating: 0, count: n * 4), b = a
                            qd_xrgb_to_rgba(p, &a, n)
                            qd_xrgb_to_rgba_c(p, &b, n)
                            #expect(a == b, "\(name): xRGB, \(n) pixels")
                            for lut in [nil, gamma] {
                                var t5 = [UInt8](repeating: 0, count: 3 * 32)
                                var tab = [UInt32](repeating: 0, count: 256)
                                func withLut(_ body: (OpaquePointer?) -> Void) {
                                    if let lut { lut.withUnsafeBytes { body(OpaquePointer($0.baseAddress!)) } } else { body(nil) }
                                }
                                withLut { l in
                                    t5.withUnsafeMutableBytes { qd_x1555_tables(UnsafePointer(l), UnsafeMutablePointer(OpaquePointer($0.baseAddress!))) }
                                    clut.withUnsafeBytes { qd_index_rgba_table(UnsafePointer(OpaquePointer($0.baseAddress!)), UnsafePointer(l), &tab) }
                                }
                                t5.withUnsafeBytes { qd_x1555_to_rgba(p, &a, n, UnsafePointer(OpaquePointer($0.baseAddress!))) }
                                qd_x1555_to_rgba_c(p, &b, n)
                                throughLut(&b, lut)
                                #expect(a == b, "\(name): x1555, \(n) pixels, \(lut == nil ? "no" : "a") table")
                                qd_index_to_rgba(p, &a, n, tab)
                                clut.withUnsafeBytes { qd_index_to_rgba_c(p, &b, n, UnsafePointer(OpaquePointer($0.baseAddress!))) }
                                throughLut(&b, lut)
                                #expect(a == b, "\(name): indexed, \(n) pixels, \(lut == nil ? "no" : "a") table")
                            }
                            for depth: Int32 in [8, 16, 32] {
                                var va = [UInt32](repeating: 0, count: n), vb = va
                                qd_unpack_row(p, &va, n, depth)
                                qd_unpack_row_c(p, &vb, n, depth)
                                #expect(va == vb, "\(name): \(n) pixels from \(depth) bits")
                                var ba = [UInt8](repeating: 0, count: n * 4 + 4), bb = ba
                                ba.withUnsafeMutableBufferPointer { qd_pack_row(words, $0.baseAddress! + skew, n, depth) }
                                bb.withUnsafeMutableBufferPointer { qd_pack_row_c(words, $0.baseAddress! + skew, n, depth) }
                                #expect(ba == bb, "\(name): \(n) pixels to \(depth) bits")
                            }
                        }
                    }
                }
            }
        }

        /// The video output's table and the dimmed screen: folded into the
        /// tables the screen's rows are looked up in, or over RGBA in one
        /// pass, in each form, against the C loops' way (converted, through
        /// the output table, then dimmed), at every remainder and alignment.
        @Test func outputTablesAndDimmingMatchTheLoops() {
            var r = Rand(s: 11)
            var clut = [UInt8](repeating: 0, count: 256 * 3)
            for i in clut.indices { clut[i] = r.byte() }
            let gamma = (0..<(3 * 256)).map { _ in r.byte() }
            let sizes = [0, 1, 3, 4, 5, 7, 8, 9, 15, 16, 17, 31, 32, 33, 63, 64, 65, 100, 255, 256, 257, 300, 640]
            func throughLut(_ px: inout [UInt8], _ lut: [UInt8]?) {
                guard let lut else { return }
                for i in stride(from: 0, to: px.count, by: 4) {
                    for k in 0..<3 { px[i + k] = lut[k * 256 + Int(px[i + k])] }
                }
            }
            func withLut(_ lut: [UInt8]?, _ body: (OpaquePointer?) -> Void) {
                if let lut { lut.withUnsafeBytes { body(OpaquePointer($0.baseAddress!)) } } else { body(nil) }
            }
            eachLevel { name in
                for n in sizes {
                    for skew in 0..<4 {
                        let src = (0..<(n * 4 + skew)).map { _ in r.byte() }
                        src.withUnsafeBufferPointer { sb in
                            let p = sb.baseAddress! + skew
                            // Dimmed alone, alpha kept.
                            for bright: Int32 in [0, 1, 100, 177, 254] {
                                var a = Array(sb[skew...]), b = a
                                qd_rgba_dim(&a, n, bright)
                                qd_rgba_dim_c(&b, n, bright)
                                #expect(a == b, "\(name): \(n) pixels dimmed to \(bright)")
                            }
                            for lut in [nil, gamma] {
                                for bright: Int32 in [255, 100, 0] {
                                    let what = "\(name): \(n) pixels, \(lut == nil ? "no" : "a") table, brightness \(bright)"
                                    var ot = [UInt8](repeating: 0, count: 3 * 256)
                                    withLut(lut) { l in
                                        ot.withUnsafeMutableBytes { ob in
                                            let t = qd_output_tables(UnsafePointer(l), bright,UnsafeMutablePointer(OpaquePointer(ob.baseAddress!)))
                                            #expect((t == nil) == (lut == nil && bright == 255), "\(what)")
                                            guard let t else { return }
                                            // The C loops' way, a pass at a time.
                                            func reference(_ px: inout [UInt8]) {
                                                throughLut(&px, lut)
                                                if bright != 255 { qd_rgba_dim_c(&px, n, bright) }
                                            }
                                            var a = [UInt8](repeating: 0, count: n * 4), b = a
                                            qd_xrgb_lut_to_rgba(p, &a, n, t)
                                            qd_xrgb_to_rgba_c(p, &b, n)
                                            reference(&b)
                                            #expect(a == b, "\(what): xRGB through the tables")
                                            a = Array(sb[skew...])
                                            b = a
                                            qd_rgba_lut(&a, n, t)
                                            reference(&b)
                                            #expect(a == b, "\(what): RGBA through the tables")
                                            var t5 = [UInt8](repeating: 0, count: 3 * 32)
                                            var tab = [UInt32](repeating: 0, count: 256)
                                            t5.withUnsafeMutableBytes { qd_x1555_tables(t, UnsafeMutablePointer(OpaquePointer($0.baseAddress!))) }
                                            clut.withUnsafeBytes { qd_index_rgba_table(UnsafePointer(OpaquePointer($0.baseAddress!)), t, &tab) }
                                            t5.withUnsafeBytes { qd_x1555_to_rgba(p, &a, n, UnsafePointer(OpaquePointer($0.baseAddress!))) }
                                            qd_x1555_to_rgba_c(p, &b, n)
                                            reference(&b)
                                            #expect(a == b, "\(what): x1555")
                                            qd_index_to_rgba(p, &a, n, tab)
                                            clut.withUnsafeBytes { qd_index_to_rgba_c(p, &b, n, UnsafePointer(OpaquePointer($0.baseAddress!))) }
                                            reference(&b)
                                            #expect(a == b, "\(what): indexed")
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        /// BLUEBOX_QD_SIMD_BENCH=1: each loop's time a pixel in each form,
        /// over a 1024-pixel row in the cache (printed; nothing checked).
        @Test func loopTimings() {
            guard ProcessInfo.processInfo.environment["BLUEBOX_QD_SIMD_BENCH"] == "1" else { return }
            let n = 1024, reps = 20000
            var r = Rand(s: 3)
            var src = (0..<(n * 4)).map { _ in r.byte() }
            let words = (0..<n).map { _ in UInt32(truncatingIfNeeded: r.next()) }
            var lut = (0..<256).map { _ in r.byte() }
            let clut = (0..<(256 * 3)).map { _ in r.byte() }
            var tab = [UInt32](repeating: 0, count: 256)
            var out = [UInt8](repeating: 0, count: n * 4)
            var v = [UInt32](repeating: 0, count: n)
            func time(_ body: () -> Void) -> Double {
                var best = Double.infinity
                for _ in 0..<3 {
                    let t = DispatchTime.now().uptimeNanoseconds
                    for _ in 0..<reps { body() }
                    best = min(best, Double(DispatchTime.now().uptimeNanoseconds - t) / Double(reps * n))
                }
                return best
            }
            var t5 = [UInt8](repeating: 0, count: 3 * 32)
            t5.withUnsafeMutableBytes { qd_x1555_tables(nil, UnsafeMutablePointer(OpaquePointer($0.baseAddress!))) }
            // A gamma table with the screen dimmed, as one table a channel.
            let gamma = (0..<(3 * 256)).map { _ in r.byte() }
            var ot = [UInt8](repeating: 0, count: 3 * 256)
            gamma.withUnsafeBytes { g in
                ot.withUnsafeMutableBytes {
                    _ = qd_output_tables(UnsafePointer(OpaquePointer(g.baseAddress!)), 100,
                                         UnsafeMutablePointer(OpaquePointer($0.baseAddress!)))
                }
            }
            func withTables(_ body: (OpaquePointer) -> Void) { ot.withUnsafeBytes { body(OpaquePointer($0.baseAddress!)) } }
            src.withUnsafeMutableBufferPointer { sp in
                clut.withUnsafeBytes { c in
                    qd_index_rgba_table(UnsafePointer(OpaquePointer(c.baseAddress!)), nil, &tab)
                    let p = sp.baseAddress!
                    let loops: [(String, () -> Void)] = [
                        ("map bytes", { qd_map_bytes(p, n, &lut) }),
                        ("xRGB->RGBA", { qd_xrgb_to_rgba(p, &out, n) }),
                        ("x1555->RGBA", { t5.withUnsafeBytes { qd_x1555_to_rgba(p, &out, n, UnsafePointer(OpaquePointer($0.baseAddress!))) } }),
                        ("index->RGBA", { qd_index_to_rgba(p, &out, n, tab) }),
                        ("xRGB+table", { withTables { qd_xrgb_lut_to_rgba(p, &out, n, UnsafePointer($0)) } }),
                        ("RGBA table", { withTables { qd_rgba_lut(&out, n, UnsafePointer($0)) } }),
                        ("RGBA dim", { qd_rgba_dim(&out, n, 100) }),
                        ("pack 8", { qd_pack_row(words, &out, n, 8) }),
                        ("pack 16", { qd_pack_row(words, &out, n, 16) }),
                        ("pack 32", { qd_pack_row(words, &out, n, 32) }),
                        ("unpack 8", { qd_unpack_row(p, &v, n, 8) }),
                        ("unpack 16", { qd_unpack_row(p, &v, n, 16) }),
                        ("unpack 32", { qd_unpack_row(p, &v, n, 32) }),
                    ]
                    for (name, body) in loops {
                        var line = name.padding(toLength: 12, withPad: " ", startingAt: 0)
                        var c = 0.0
                        eachLevel { level in
                            let ns = time(body)
                            if level == "c" { c = ns }
                            line += String(format: "  %@ %.3f ns (%.1fx)", level, ns, c / ns)
                        }
                        print("qdsimd " + line)
                    }
                }
            }
        }

        /// Asked of several tables in turn, the nearest colour is what a
        /// search of each table gives, and black is black's own question
        /// (the darkest colours share its key): the answers don't depend on
        /// what was asked before.
        @Test func nearestColoursDontDependOnWhatCameBefore() {
            launchTestApp()
            _ = initToolbox()
            var r = Rand(s: 11)
            func table(_ n: Int, blackLast: Bool) -> UInt32 {
                let h = tb_NewHandle(Int32(8 + n * 8), false, true)
                let t = rd32(h)
                wr32(t, UInt32(r.next() & 0xFFFF) + 1000)
                wr16(t + 6, UInt16(n - 1))
                for i in 0..<n {
                    wr16(t + 8 + UInt32(i * 8), UInt16(i))
                    for c in 0..<3 {
                        let v: UInt16 = blackLast && i == n - 1 ? 0 : UInt16(truncatingIfNeeded: r.next())
                        wr16(t + 8 + UInt32(i * 8 + 2 + c * 2), v)
                    }
                }
                return h
            }
            let tables = [table(256, blackLast: true), table(256, blackLast: false), table(16, blackLast: true)]
            let depths: [Int32] = [8, 8, 4]
            func nearest(_ depth: Int32, _ ct: UInt32, _ q: [UInt16]) -> UInt32 {
                let n = 1 << Int(depth)
                var colours: [[UInt16]] = []
                for v in 0..<n {
                    var c: [UInt16] = [0, 0, 0]
                    qd_px_rgb(depth, ct, UInt32(v), &c)
                    colours.append(c)
                }
                func dist(_ a: [UInt16], _ b: [UInt16]) -> Int {
                    let dr = Int(a[0] >> 8) - Int(b[0] >> 8), dg = Int(a[1] >> 8) - Int(b[1] >> 8)
                    let db = Int(a[2] >> 8) - Int(b[2] >> 8)
                    return dr * dr * 3 + dg * dg * 4 + db * db * 2
                }
                if q == [0, 0, 0] && dist(colours[n - 1], q) == 0 { return UInt32(n - 1) }
                var best = 0, bestD = Int.max
                for v in 0..<n {
                    let d = dist(colours[v], q)
                    if d < bestD { bestD = d; best = v }
                }
                return UInt32(best)
            }
            var queries: [[UInt16]] = [[0x00FF, 0, 0], [0, 0, 0], [0, 0x0080, 0], [0, 0, 0]]
            for _ in 0..<300 {
                queries.append((0..<3).map { _ in UInt16(truncatingIfNeeded: r.next()) })
            }
            for (k, q) in queries.enumerated() {
                for i in [k % 3, (k + 1) % 3, (k + 2) % 3] {
                    var c = q
                    #expect(qd_rgb_px(depths[i], tables[i], &c) == nearest(depths[i], tables[i], q), "\(q) in table \(i)")
                }
            }
            // A table changed in place, its seed kept, is a different table
            // once another was asked between.
            let t = rd32(tables[0])
            for c in 0..<3 { wr16(t + 8 + 5 * 8 + 2 + UInt32(c * 2), 0x1234) }
            var q: [UInt16] = [0x1234, 0x1234, 0x1234]
            _ = qd_rgb_px(8, tables[1], &q)
            #expect(qd_rgb_px(8, tables[0], &q) == 5)
        }

        /// An indexed picture goes through CopyBits at 8 bits by a table of
        /// its colours: every mode, scaled or not, into 8 and 32 bits, it
        /// draws what CopyBits draws from the same image at 32 bits.
        @Test func indexedPicturesDrawAsAtThirtyTwoBits() {
            launchTestApp()
            _ = initToolbox()
            let screen = tb_NewPtr(4, false, true), dev = tb_NewPtr(4, false, true)
            tb_GetGWorld(screen, dev)
            let w = 40, h = 6
            var r = Rand(s: 3)
            var colours: [[UInt16]] = []
            for _ in 0..<256 { colours.append((0..<3).map { _ in UInt16(truncatingIfNeeded: r.next()) }) }
            colours[0] = [0xFFFF, 0xFFFF, 0xFFFF]
            var index = [UInt8](repeating: 0, count: w * h)
            for i in 0..<(w * h) { index[i] = i % 7 < 3 ? UInt8(i / 7 % 256) : r.byte() % 24 }
            // The same image at 32 bits: each colour's top byte, as the
            // picture's decoding has it.
            let src32 = world(32, w, h)
            let spm = rd32(tb_GetGWorldPixMap(src32))
            let sbase = tb_GetPixBaseAddr(tb_GetGWorldPixMap(src32)), srb = UInt32(rd16(spm + 4) & 0x3FFF)
            for y in 0..<h {
                for x in 0..<w {
                    let c = colours[Int(index[y * w + x])]
                    wr32(sbase + UInt32(y) * srb + UInt32(x * 4),
                         UInt32(c[0] >> 8) << 16 | UInt32(c[1] >> 8) << 8 | UInt32(c[2] >> 8))
                }
            }
            let modes = [0, 1, 2, 3, 4, 5, 6, 7, 32, 33, 34, 35, 36, 37, 38, 39]
            for depth in [8, 32] {
                for dst in [[0, 0, h, w], [1, 3, 4, 23], [0, 0, h * 2, w + 9]] {
                    for mode in modes {
                        let dw = w + 10, dh = h * 2 + 1
                        let a = world(Int16(depth), dw, dh), b = world(Int16(depth), dw, dh)
                        fill(a, dw, dh, depth, UInt64(mode))
                        fill(b, dw, dh, depth, UInt64(mode))
                        tb_SetGWorld(a, 0)
                        let pic = handle(indexedPicture(w, h, index, colours, mode: mode, dst: dst))
                        tb_DrawPicture(pic, rect(dst[0], dst[1], dst[2], dst[3]))
                        tb_SetGWorld(b, 0)
                        tb_CopyBits(rd32(tb_GetGWorldPixMap(src32)), rd32(tb_GetGWorldPixMap(b)), rect(0, 0, h, w),
                                    rect(dst[0], dst[1], dst[2], dst[3]), Int16(mode), 0)
                        let pa = pixels(a, dw, dh, depth), pb = pixels(b, dw, dh, depth)
                        let differ = pa.indices.filter { pa[$0] != pb[$0] }
                        #expect(differ.isEmpty, "mode \(mode) at \(depth) bits into \(dst): \(differ.count) bytes differ, first at \(differ.first ?? -1)")
                        tb_SetGWorld(rd32(screen), rd32(dev))
                        tb_DisposeHandle(pic)
                        tb_DisposeGWorld(a)
                        tb_DisposeGWorld(b)
                    }
                }
            }
            tb_DisposeGWorld(src32)
        }

        /// A picture drawn again is decoded again only when its bytes
        /// changed: the same bytes elsewhere draw the same, and a pixel
        /// changed in place draws changed.
        @Test func keptPicturesFollowTheirBytes() {
            launchTestApp()
            _ = initToolbox()
            let screen = tb_NewPtr(4, false, true), dev = tb_NewPtr(4, false, true)
            tb_GetGWorld(screen, dev)
            let w = 16, h = 3
            let colours: [[UInt16]] = [[0xFFFF, 0xFFFF, 0xFFFF], [0xFFFF, 0, 0], [0, 0xFFFF, 0], [0, 0, 0xFFFF]]
            let index = (0..<(w * h)).map { UInt8($0 % 3 + 1) }
            let bytes = indexedPicture(w, h, index, colours, mode: 0, dst: [0, 0, h, w])
            let gw = world(32, w, h)
            tb_SetGWorld(gw, 0)
            let pic = handle(bytes)
            tb_DrawPicture(pic, rect(0, 0, h, w))
            let first = pixels(gw, w, h, 32)
            #expect(first[1...3] == [0xFF, 0, 0])
            fill(gw, w, h, 32, 1)
            tb_DrawPicture(pic, rect(0, 0, h, w))
            #expect(pixels(gw, w, h, 32) == first)
            fill(gw, w, h, 32, 2)
            let other = handle(bytes)
            tb_DrawPicture(other, rect(0, 0, h, w))
            #expect(pixels(gw, w, h, 32) == first)
            // The first row's first pixel (a literal: the rows have no runs)
            // made colour 3, in place.
            let rowsAt = bytes.count - 2 - (h * (1 + w + 1))
            #expect(rd8(rd32(pic) + UInt32(rowsAt)) == UInt8(w + 1)) // the row's count
            wr8(rd32(pic) + UInt32(rowsAt + 2), 3)
            tb_DrawPicture(pic, rect(0, 0, h, w))
            let changed = pixels(gw, w, h, 32)
            #expect(changed[1...3] == [0, 0, 0xFF])
            #expect(changed[4...] == first[4...])
            tb_SetGWorld(rd32(screen), rd32(dev))
            tb_DisposeGWorld(gw)
        }
        func rowBytes(_ port: UInt32) -> UInt32 { UInt32(rd16(rd32(tb_GetGWorldPixMap(port)) + 4) & 0x3FFF) }
        func base(_ port: UInt32) -> UInt32 { tb_GetPixBaseAddr(tb_GetGWorldPixMap(port)) }

        /// A pixel pattern fills by runs laid out from its rows: every
        /// pixel the pattern's at its place in the port, at 8, 16 and 32
        /// bits, a pattern of 5 x 3 started mid-row.
        @Test func pixelPatternsTileTheirColours() {
            launchTestApp()
            _ = initToolbox()
            let screen = tb_NewPtr(4, false, true), dev = tb_NewPtr(4, false, true)
            tb_GetGWorld(screen, dev)
            // Colours the standard 8-bit table has, so every depth holds them.
            let levels: [UInt16] = [0, 0x3333, 0x6666, 0x9999, 0xCCCC, 0xFFFF]
            var r = Rand(s: 5)
            var colours: [[UInt16]] = []
            for _ in 0..<15 { colours.append((0..<3).map { _ in levels[Int(r.next() % 6)] }) }
            let pp = tb_NewPixPat()
            let pm = rd32(rd32(rd32(pp) + 2)), data = rd32(rd32(pp) + 6)
            wr16(pm + 4, 0x8000 | 20)
            for (i, v) in [0, 0, 3, 5].enumerated() { wr16(pm + 6 + UInt32(i * 2), UInt16(v)) }
            wr16(pm + 30, 32) // pixelSize
            tb_SetHandleSize(data, 60)
            for i in 0..<15 {
                let c = colours[i]
                wr32(rd32(data) + UInt32(i * 4), UInt32(c[0] >> 8) << 16 | UInt32(c[1] >> 8) << 8 | UInt32(c[2] >> 8))
            }
            wr16(rd32(pp), 1) // patType: a full-colour pattern
            for depth in [8, 16, 32] {
                let w = 40, h = 12
                let gw = world(Int16(depth), w, h)
                fill(gw, w, h, depth, 9)
                let before = pixels(gw, w, h, depth)
                tb_SetGWorld(gw, 0)
                tb_FillCRect(rect(1, 3, 11, 37), pp)
                let after = pixels(gw, w, h, depth)
                let bytes = depth / 8
                var wrong = 0
                for y in 0..<h {
                    for x in 0..<w {
                        let at = (y * w + x) * bytes
                        let got = Array(after[at..<(at + bytes)])
                        if y < 1 || y >= 11 || x < 3 || x >= 37 {
                            if got != Array(before[at..<(at + bytes)]) { wrong += 1 }
                            continue
                        }
                        var c = colours[(y % 3) * 5 + x % 5]
                        let v = qd_rgb_px(Int32(depth), depth == 8 ? rd32(rd32(tb_GetGWorldPixMap(gw)) + 42) : 0, &c)
                        let want: [UInt8] = depth == 8 ? [UInt8(v)]
                            : depth == 16 ? [UInt8(v >> 8), UInt8(v & 0xFF)]
                            : [0, UInt8((v >> 16) & 0xFF), UInt8((v >> 8) & 0xFF), UInt8(v & 0xFF)]
                        if got != want { wrong += 1 }
                    }
                }
                #expect(wrong == 0, "\(wrong) pixels wrong at \(depth) bits")
                tb_SetGWorld(rd32(screen), rd32(dev))
                tb_DisposeGWorld(gw)
            }
            tb_DisposePixPat(pp)
        }

        /// A black-and-white pattern fills by runs in every pattern mode,
        /// each pixel what the mode makes of the pattern's bit and the pixel
        /// there.
        @Test(arguments: levels) func patternFillsInEveryMode(level: Int32) {
            let was = qd_simd_force(level)
            defer { _ = qd_simd_force(was) }
            launchTestApp()
            _ = initToolbox()
            let screen = tb_NewPtr(4, false, true), dev = tb_NewPtr(4, false, true)
            tb_GetGWorld(screen, dev)
            let pat = tb_NewPtr(8, false, true)
            let bits: [UInt8] = [0x81, 0x42, 0x24, 0x18, 0xF0, 0x0F, 0xAA, 0x55]
            for i in 0..<8 { wr8(pat + UInt32(i), bits[i]) }
            for depth in [2, 4, 8, 16, 32] {
                for mode in 8..<16 {
                    let w = 300, h = 10
                    let gw = world(Int16(depth), w, h)
                    fill(gw, w, h, depth, UInt64(mode))
                    tb_SetGWorld(gw, 0)
                    let pm = rd32(tb_GetGWorldPixMap(gw)), ct = rd32(pm + 42)
                    func px(_ c: [UInt16]) -> UInt32 { var c = c; return qd_rgb_px(Int32(depth), ct, &c) }
                    let fg = px([0, 0, 0]), bk = px([0xFFFF, 0xFFFF, 0xFFFF])
                    let inv: UInt32 = depth == 32 ? 0xFF_FFFF : (1 << UInt32(depth)) - 1
                    func get(_ x: Int, _ y: Int) -> UInt32 {
                        let row = base(gw) + UInt32(y) * rowBytes(gw)
                        switch depth {
                        case 32: return rd32(row + UInt32(x * 4)) & 0xFF_FFFF
                        case 16: return UInt32(rd16(row + UInt32(x * 2)))
                        default:
                            let bit = x * depth
                            return UInt32(rd8(row + UInt32(bit >> 3)) >> UInt8(8 - depth - (bit & 7))) & inv
                        }
                    }
                    var want: [[UInt32]] = []
                    for y in 0..<h {
                        var line: [UInt32] = []
                        for x in 0..<w {
                            let d = get(x, y)
                            guard y >= 1 && y < 9 && x >= 2 && x < 290 else { line.append(d); continue }
                            var s = (bits[y & 7] >> UInt8(7 - (x & 7))) & 1 != 0
                            if mode & 4 != 0 { s = !s }
                            switch mode & 3 {
                            case 0: line.append(s ? fg : bk)
                            case 1: line.append(s ? fg : d)
                            case 2: line.append(s ? d ^ inv : d)
                            default: line.append(s ? bk : d)
                            }
                        }
                        want.append(line)
                    }
                    tb_PenPat(pat)
                    tb_PenMode(Int16(mode))
                    tb_PaintRect(rect(1, 2, 9, 290))
                    tb_PenNormal()
                    var wrong = 0
                    for y in 0..<h { for x in 0..<w where get(x, y) != want[y][x] { wrong += 1 } }
                    #expect(wrong == 0, "\(wrong) pixels wrong in mode \(mode) at \(depth) bits")
                    tb_SetGWorld(rd32(screen), rd32(dev))
                    tb_DisposeGWorld(gw)
                }
            }
        }

        /// CopyBits' runs draw what its pixel-at-a-time path draws: the same
        /// copies, every mode, from 1, 8, 16 and 32 bits into 8 and 32,
        /// scaled and not, once from pixels apart (by runs) and once from
        /// the same pixels in the destination's own memory, in rows the
        /// copy leaves alone (a pixel at a time).
        @Test(arguments: levels) func copiesByRunsMatchPixelByPixel(level: Int32) {
            let was = qd_simd_force(level)
            defer { _ = qd_simd_force(was) }
            launchTestApp()
            _ = initToolbox()
            let screen = tb_NewPtr(4, false, true), dev = tb_NewPtr(4, false, true)
            tb_GetGWorld(screen, dev)
            let sw = 24, sh = 5
            let modes = [0, 1, 2, 3, 4, 5, 6, 7, 32, 33, 34, 35, 36, 37, 38, 39]
            for sdepth in [1, 8, 16, 32] {
                let srb = (sw * sdepth / 8 + 1) & ~1
                for depth in [8, 32] {
                    for dst in [[0, 0, sh, sw], [1, 3, 4, 20], [0, 1, sh * 2, sw + 7]] {
                        for mode in modes {
                            let w = 40, h = 24
                            let a = world(Int16(depth), w, h), b = world(Int16(depth), w, h)
                            fill(a, w, h, depth, UInt64(mode + sdepth))
                            fill(b, w, h, depth, UInt64(mode + sdepth))
                            // The source in b's rows 16 on, and the same bytes apart.
                            let inB = base(b) + 16 * rowBytes(b)
                            let apart = tb_NewPtr(Int32(srb * sh), false, true)
                            for y in 0..<sh {
                                for x in 0..<srb {
                                    wr8(apart + UInt32(y * srb + x), rd8(inB + UInt32(y) * rowBytes(b) + UInt32(x)))
                                }
                            }
                            func source(_ addr: UInt32, _ rb: Int) -> UInt32 {
                                let pm = tb_NewPixMap()
                                let p = rd32(pm)
                                wr32(p, addr)
                                wr16(p + 4, UInt16(0x8000 | rb))
                                for (i, v) in [0, 0, sh, sw].enumerated() { wr16(p + 6 + UInt32(i * 2), UInt16(v)) }
                                wr16(p + 30, UInt16(sdepth))
                                if sdepth >= 16 {
                                    wr16(p + 28, 16)
                                    wr16(p + 32, 3)
                                    wr16(p + 34, sdepth == 32 ? 8 : 5)
                                } else {
                                    wr16(p + 32, 1)
                                    wr16(p + 34, UInt16(sdepth))
                                }
                                return pm
                            }
                            let pa = source(apart, srb), pb = source(inB, Int(rowBytes(b)))
                            tb_SetGWorld(a, 0)
                            tb_CopyBits(rd32(pa), rd32(tb_GetGWorldPixMap(a)), rect(0, 0, sh, sw),
                                        rect(dst[0], dst[1], dst[2], dst[3]), Int16(mode), 0)
                            tb_SetGWorld(b, 0)
                            tb_CopyBits(rd32(pb), rd32(tb_GetGWorldPixMap(b)), rect(0, 0, sh, sw),
                                        rect(dst[0], dst[1], dst[2], dst[3]), Int16(mode), 0)
                            let xa = pixels(a, w, 16, depth), xb = pixels(b, w, 16, depth)
                            let differ = xa.indices.filter { xa[$0] != xb[$0] }
                            #expect(differ.isEmpty, "mode \(mode), \(sdepth) bits into \(depth) at \(dst): \(differ.count) bytes differ")
                            tb_SetGWorld(rd32(screen), rd32(dev))
                            tb_DisposePixMap(pa)
                            tb_DisposePixMap(pb)
                            tb_DisposePtr(apart)
                            tb_DisposeGWorld(a)
                            tb_DisposeGWorld(b)
                        }
                    }
                }
            }
        }
    }
}

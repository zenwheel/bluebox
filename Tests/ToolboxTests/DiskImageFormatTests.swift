import CCore
import ForkStore
import Foundation
import Testing
#if canImport(Compression)
import Compression
#endif

// Encoders for the disk image codecs, written only for these tests: each
// makes a valid stream for its decoder (not necessarily the best one).

/// Bits written from the top of each byte down.
struct MSBBits {
    var bytes: [UInt8] = []
    var n = 0
    mutating func put(_ v: UInt32, _ count: Int) {
        for i in stride(from: count - 1, through: 0, by: -1) {
            if n % 8 == 0 { bytes.append(0) }
            if (v >> UInt32(i)) & 1 != 0 { bytes[n / 8] |= UInt8(0x80 >> (n % 8)) }
            n += 1
        }
    }
}

/// The longest earlier match for data[at...] within `window` bytes back.
func longestMatch(_ data: [UInt8], _ at: Int, window: Int, maxLength: Int) -> (dist: Int, len: Int) {
    var best = (0, 0)
    let limit = min(maxLength, data.count - at)
    guard limit >= 3, at > 0 else { return best }
    for d in 1...min(window, at) {
        var l = 0
        while l < limit && data[at - d + l] == data[at + l] { l += 1 }
        if l > best.1 { best = (d, l) }
        if l == limit { break }
    }
    return best
}

/// KenCode (NDIF chunk type 0x80), the inverse of kencode_decompress.
func kenEncode(_ data: [UInt8]) -> [UInt8] {
    var b = MSBBits()
    var afterMatch = true
    func unary(_ k: Int) {
        for _ in 0..<k { b.put(1, 1) }
        if k < 10 { b.put(0, 1) }
    }
    func length(_ n: Int) { // the coded value: a match's length less 2 or 3, 0 for literals
        switch n {
        case 0...1: unary(0); b.put(UInt32(n), 1)
        case 2: unary(1); b.put(0, 1)
        case 3...4: unary(1); b.put(1, 1); b.put(UInt32(n - 3), 1)
        case 5...6: unary(2); b.put(0, 1); b.put(UInt32(n - 5), 1)
        case 7...10: unary(2); b.put(1, 1); b.put(UInt32(n - 7), 2)
        default:
            let base = [11, 19, 27, 59, 123, 251, 507, 1019], bits = [3, 3, 5, 6, 7, 8, 9, 10]
            let k = base.lastIndex { $0 <= n }!
            unary(k + 3)
            b.put(UInt32(n - base[k]), bits[k])
        }
    }
    func literalCount(_ c: Int) {
        switch c {
        case 1: b.put(0, 1)
        case 2, 3: b.put(1, 1); b.put(UInt32(c - 2), 2)
        case 4...7: b.put(1, 1); b.put(2, 2); b.put(UInt32(c - 4), 2)
        case 8...15: b.put(1, 1); b.put(3, 2); b.put(UInt32(c - 8), 4)
        case 16...31: b.put(1, 1); b.put(3, 2); b.put(UInt32(8 + (c - 16) / 4), 4); b.put(UInt32((c - 16) % 4), 2)
        default: b.put(1, 1); b.put(3, 2); b.put(UInt32(12 + (c - 32) / 8), 4); b.put(UInt32((c - 32) % 8), 3)
        }
    }
    func tier(_ done: Int) -> Int {
        let near = [10, 20, 40, 80, 160, 0x2A0, 1000]
        if let t = near.firstIndex(where: { done <= $0 }) { return t }
        let far = [(0xA80, 0x800), (0x1500, 0x1000), (0x2A00, 0x2000), (0x5400, 0x4000), (0xA800, 0x8000),
                   (0x11170, 0x10000), (0x2A000, 0x20000)]
        if let t = far.firstIndex(where: { done <= $0.0 || 0x2800 <= $0.1 }) { return t + 7 }
        return 14
    }
    // The bits a distance takes at `done`, or nil if it can't be coded there.
    func distance(_ d: Int, _ done: Int) -> [(UInt32, Int)]? {
        let t = tier(done)
        if d <= 1 << t { return [(0, 1), (UInt32(d - 1), t)] }
        if d <= 5 << t { return [(2, 2), (UInt32(d - (1 << t) - 1), t + 2)] }
        let base = 5 << t + 1, v = d - base
        var n = 0
        var lim = base + 1
        if done <= lim { n = 1 } else {
            lim += 2
            if done <= lim { n = 2 } else {
                var step = 4
                for k in 3...(t + 4) {
                    lim += step
                    if (lim == 0x680 ? 0x66C : lim) >= done || k == t + 4 { n = k; break }
                    step <<= 1
                }
            }
        }
        return v < 1 << n ? [(3, 2), (UInt32(v), n)] : nil
    }
    var i = 0, pending: [UInt8] = []
    // Literals go in runs of up to 63; a shorter run must end the chunk or
    // come just before a match.
    func run(_ bytes: ArraySlice<UInt8>) {
        if afterMatch { length(0) }
        literalCount(bytes.count)
        for byte in bytes { b.put(UInt32(byte), 8) }
        afterMatch = bytes.count >= 63
    }
    while i < data.count {
        let m = longestMatch(data, i, window: 300, maxLength: 1500)
        if m.len >= 3, let bits = distance(m.dist, i) {
            if !pending.isEmpty { run(pending[...]) }
            pending = []
            length(m.len - (afterMatch ? 2 : 3))
            afterMatch = true
            for (v, n) in bits { b.put(v, n) }
            i += m.len
        } else {
            pending.append(data[i])
            i += 1
            if pending.count == 63 { run(pending[...]); pending = [] }
        }
    }
    if !pending.isEmpty { run(pending[...]) }
    return b.bytes
}

/// DART's fast compression (NDIF 0x81): runs of 16-bit words.
func dartRLEEncode(_ data: [UInt8]) -> [UInt8] {
    precondition(data.count % 2 == 0)
    let words = stride(from: 0, to: data.count, by: 2).map { (data[$0], data[$0 + 1]) }
    var out: [UInt8] = []
    var i = 0
    while i < words.count {
        var run = 1
        while i + run < words.count && words[i + run] == words[i] && run < 32767 { run += 1 }
        if run >= 3 {
            out += be16(-run & 0xFFFF) + [words[i].0, words[i].1]
            i += run
            continue
        }
        var lit = 0
        while i + lit < words.count && lit < 32767 {
            if i + lit + 2 < words.count && words[i + lit] == words[i + lit + 1] && words[i + lit] == words[i + lit + 2] {
                break
            }
            lit += 1
        }
        out += be16(lit)
        for w in words[i..<(i + lit)] { out += [w.0, w.1] }
        i += lit
    }
    return out
}

/// DART's best compression (NDIF 0x82): Okumura's LZHUF, with the tree
/// the decoder keeps.
func lzhufEncode(_ data: [UInt8]) -> [UInt8] {
    let N = 4096, F = 60, nChar = 256 - 2 + F, T = nChar * 2 - 1, R = T - 1
    var freq = [Int](repeating: 0, count: T + 1), prnt = [Int](repeating: 0, count: T + nChar)
    var son = [Int](repeating: 0, count: T)
    for i in 0..<nChar { freq[i] = 1; son[i] = i + T; prnt[i + T] = i }
    var i = 0, j = nChar
    while j <= R { freq[j] = freq[i] + freq[i + 1]; son[j] = i; prnt[i] = j; prnt[i + 1] = j; i += 2; j += 1 }
    freq[T] = 0xFFFF
    prnt[R] = 0
    func reconst() {
        var j = 0
        for i in 0..<T where son[i] >= T { freq[j] = (freq[i] + 1) / 2; son[j] = son[i]; j += 1 }
        var i = 0
        j = nChar
        while j < T {
            let f = freq[i] + freq[i + 1]
            freq[j] = f
            var k = j - 1
            while k > 0 && f < freq[k] { k -= 1 }
            if f >= freq[k] { k += 1 }
            freq.insert(f, at: k); freq.remove(at: j + 1)
            son.insert(i, at: k); son.remove(at: j + 1)
            i += 2; j += 1
        }
        for i in 0..<T {
            let k = son[i]
            if k >= T { prnt[k] = i } else { prnt[k] = i; prnt[k + 1] = i }
        }
    }
    func update(_ ch: Int) {
        if freq[R] == 0x8000 { reconst() }
        var c = prnt[ch + T]
        repeat {
            freq[c] += 1
            let k = freq[c]
            var l = c + 1
            if k > freq[l] {
                l += 1
                while k > freq[l] { l += 1 }
                l -= 1
                freq[c] = freq[l]; freq[l] = k
                let i = son[c]; prnt[i] = l; if i < T { prnt[i + 1] = l }
                let j = son[l]; son[l] = i
                prnt[j] = c; if j < T { prnt[j + 1] = c }
                son[c] = j
                c = l
            }
            c = prnt[c]
        } while c != 0
    }
    var b = MSBBits()
    func encodeChar(_ c: Int) {
        var bits: [UInt32] = []
        var k = prnt[c + T]
        repeat { bits.append(UInt32(k & 1)); k = prnt[k] } while k != R
        for bit in bits.reversed() { b.put(bit, 1) }
        update(c)
    }
    // The position codes, from the decoder's table of the first byte.
    var dCode = [Int](repeating: 0, count: 256), dLen = [Int](repeating: 0, count: 256)
    for i in 0..<256 {
        switch i {
        case ..<32: dCode[i] = 0; dLen[i] = 3
        case ..<80: dCode[i] = (i - 32) / 16 + 1; dLen[i] = 4
        case ..<144: dCode[i] = (i - 80) / 8 + 4; dLen[i] = 5
        case ..<192: dCode[i] = (i - 144) / 4 + 12; dLen[i] = 6
        case ..<240: dCode[i] = (i - 192) / 2 + 24; dLen[i] = 7
        default: dCode[i] = i - 192; dLen[i] = 8
        }
    }
    func encodePosition(_ p: Int) {
        let first = dCode.firstIndex(of: p >> 6)!
        let len = dLen[first]
        b.put(UInt32(first >> (8 - len)), len)
        b.put(UInt32(p & 0x3F), 6)
    }
    var at = 0
    while at < data.count {
        let m = longestMatch(data, at, window: min(N - F, 400), maxLength: F)
        if m.len >= 3 {
            encodeChar(m.len + 253)
            encodePosition(m.dist - 1)
            at += m.len
        } else {
            encodeChar(Int(data[at]))
            at += 1
        }
    }
    return b.bytes
}

/// ADC with literal runs only.
func adcEncode(_ data: [UInt8]) -> [UInt8] {
    stride(from: 0, to: data.count, by: 128).flatMap { i -> [UInt8] in
        let run = data[i..<min(i + 128, data.count)]
        return [UInt8(0x80 | (run.count - 1))] + run
    }
}

/// A zlib stream of stored blocks.
func zlibStore(_ data: [UInt8]) -> [UInt8] {
    var out: [UInt8] = [0x78, 0x01]
    var i = 0
    repeat {
        let n = min(65535, data.count - i)
        let last = i + n == data.count
        out += [last ? 1 : 0, UInt8(n & 0xFF), UInt8(n >> 8), UInt8(~n & 0xFF), UInt8((~n >> 8) & 0xFF)]
        out += data[i..<(i + n)]
        i += n
    } while i < data.count
    var a: UInt32 = 1, b2: UInt32 = 0
    for c in data { a = (a + UInt32(c)) % 65521; b2 = (b2 + a) % 65521 }
    return out + be32(b2 << 16 | a)
}

/// A system library's function, for the compressors these tests use.
func systemFunction<T>(_ names: [String], _ symbol: String, as: T.Type) -> T? {
    for name in names {
        if let h = dlopen(name, RTLD_NOW), let f = dlsym(h, symbol) { return unsafeBitCast(f, to: T.self) }
    }
    return nil
}

func bzip2Compress(_ data: [UInt8]) -> [UInt8]? {
    typealias Fn = @convention(c) (UnsafeMutablePointer<CChar>?, UnsafeMutablePointer<UInt32>?,
                                   UnsafeMutablePointer<CChar>?, UInt32, Int32, Int32, Int32) -> Int32
    guard let f = systemFunction(["libbz2.so.1.0", "libbz2.so.1", "/usr/lib/libbz2.1.0.dylib"],
                                 "BZ2_bzBuffToBuffCompress", as: Fn.self) else { return nil }
    var out = [CChar](repeating: 0, count: data.count + data.count / 100 + 600)
    var n = UInt32(out.count)
    var src = data.map { CChar(bitPattern: $0) }
    guard f(&out, &n, &src, UInt32(src.count), 9, 0, 0) == 0 else { return nil }
    return out[0..<Int(n)].map { UInt8(bitPattern: $0) }
}

func xzCompress(_ data: [UInt8]) -> [UInt8]? {
    typealias Fn = @convention(c) (UInt32, Int32, OpaquePointer?, UnsafePointer<UInt8>?, Int,
                                   UnsafeMutablePointer<UInt8>?, UnsafeMutablePointer<Int>?, Int) -> Int32
    guard let f = systemFunction(["liblzma.so.5", "/usr/lib/liblzma.5.dylib", "liblzma.dylib"],
                                 "lzma_easy_buffer_encode", as: Fn.self) else { return nil }
    var out = [UInt8](repeating: 0, count: data.count + 1024)
    var pos = 0
    // check 1: CRC32, as hdiutil's ULMO streams have
    guard f(6, 1, nil, data, data.count, &out, &pos, out.count) == 0 else { return nil }
    return Array(out[0..<pos])
}

func lzfseCompress(_ data: [UInt8]) -> [UInt8]? {
    #if canImport(Compression)
    var out = [UInt8](repeating: 0, count: data.count + 4096)
    let n = compression_encode_buffer(&out, out.count, data, data.count, nil, COMPRESSION_LZFSE)
    return n > 0 ? Array(out[0..<n]) : nil
    #else
    typealias Fn = @convention(c) (UnsafeMutablePointer<UInt8>?, Int, UnsafePointer<UInt8>?, Int,
                                   UnsafeMutableRawPointer?) -> Int
    guard let f = systemFunction(["liblzfse.so.1", "liblzfse.so"], "lzfse_encode_buffer", as: Fn.self) else { return nil }
    var out = [UInt8](repeating: 0, count: data.count + 4096)
    let n = f(&out, out.count, data, data.count, nil)
    return n > 0 ? Array(out[0..<n]) : nil
    #endif
}

func be64(_ v: UInt64) -> [UInt8] { be32(UInt32(v >> 32)) + be32(UInt32(v & 0xFFFF_FFFF)) }

/// A volume to put in images: files of text, repeats and noise.
func sampleVolume(_ size: Int = 800 * 1024) -> [UInt8] {
    var noise: [UInt8] = []
    var x: UInt32 = 12345
    for _ in 0..<5000 { x = x &* 1_103_515_245 &+ 12345; noise.append(UInt8(x >> 24)) }
    let text = Array(String(repeating: "Blue Box reads every kind of disk image. ", count: 300).utf8)
    let files = [HFSTestFile(id: 16, name: "Read Me", data: text),
                 HFSTestFile(id: 17, name: "Noise", type: "BINA", creator: "????", data: noise),
                 HFSTestFile(id: 18, name: "Program", type: "APPL", creator: "TEST",
                             rsrc: buildFork([TestResource(type: "CODE", id: 0, data: Array(noise[0..<700]) + Array(text[0..<900]))]))]
    return buildHFS(name: "Test Disk", size: size, files: files)!
}

/// What diskimage_decode makes of a file's forks.
func decodeImage(data: [UInt8], rsrc: [UInt8] = [], type: String = "\0\0\0\0", creator: String = "\0\0\0\0")
    -> (kind: disk_kind, volume: [UInt8]?, error: String) {
    var d = data, r = rsrc
    return d.withUnsafeMutableBufferPointer { db in
        r.withUnsafeMutableBufferPointer { rb in
            var f = mac_file()
            f.data = db.baseAddress
            f.data_len = db.count
            f.rsrc = rb.baseAddress
            f.rsrc_len = rb.count
            f.has_finder_info = true
            withUnsafeMutableBytes(of: &f.finder_info) { fi in
                for (k, c) in Array((type + creator).utf8).prefix(8).enumerated() { fi[k] = c }
            }
            let kind = diskimage_detect(&f)
            var vol: UnsafeMutablePointer<UInt8>?
            var len = 0
            var err = [CChar](repeating: 0, count: 256)
            guard diskimage_decode(&f, &vol, &len, &err, err.count), let vol else {
                return (kind, nil, String(decoding: err.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }, as: UTF8.self))
            }
            defer { bb_free(vol) }
            return (kind, Array(UnsafeBufferPointer(start: vol, count: len)), "")
        }
    }
}

/// The files of a decoded volume, by name, for comparing with the original's.
func volumeFiles(_ v: [UInt8]?) -> [String: [UInt8]] {
    guard let v, let entries = readHFS(v) else { return [:] }
    var out: [String: [UInt8]] = [:]
    for e in entries where !e.entry.is_dir { out[e.name] = e.data + [0xFF] + e.rsrc }
    return out
}

/// An NDIF image: a data fork of chunks and its 'bcem' chunk table.
func ndifImage(_ disk: [UInt8], chunkSectors: Int, extra: [TestResource] = [], encrypted: Bool = false,
               coder: (Int, [UInt8]) -> (UInt8, [UInt8])) -> (data: [UInt8], rsrc: [UInt8]) {
    var data: [UInt8] = [], table: [UInt8] = []
    let sectors = disk.count / 512
    for (n, start) in stride(from: 0, to: sectors, by: chunkSectors).enumerated() {
        let chunk = Array(disk[(start * 512)..<min(disk.count, (start + chunkSectors) * 512)])
        let (type, stored) = coder(n, chunk)
        table += be32(UInt32(start) << 8 | UInt32(type)) + be32(UInt32(data.count)) + be32(UInt32(stored.count))
        data += stored
    }
    table += be32(UInt32(sectors) << 8 | 0xFF) + be32(UInt32(data.count)) + be32(0)
    var bcem = [UInt8](repeating: 0, count: 0x80)
    bcem[1] = 11
    let name = Array("Test Disk".utf8)
    bcem[4] = UInt8(name.count)
    for (i, c) in name.enumerated() { bcem[5 + i] = c }
    bcem.replaceSubrange(0x44..<0x48, with: be32(UInt32(sectors)))
    bcem.replaceSubrange(0x7C..<0x80, with: be32(UInt32(table.count / 12)))
    if encrypted { bcem[0x77] = 1 }
    return (data, buildFork([TestResource(type: "bcem", id: 128, name: "Test Disk", data: bcem + table)] + extra))
}

/// A UDIF image: chunks of the disk, its 'mish' tables in a plist (or in
/// a resource fork kept in the data fork), and the 'koly' trailer.
func udifImage(_ disk: [UInt8], chunkSectors: Int, inResourceFork: Bool = false,
               coder: (Int, [UInt8]) -> (UInt32, [UInt8])) -> [UInt8] {
    var data: [UInt8] = [], chunks: [UInt8] = []
    let sectors = disk.count / 512
    var count = 0
    func entry(_ type: UInt32, _ sector: Int, _ n: Int, _ off: Int, _ len: Int) {
        chunks += be32(type) + be32(0) + be64(UInt64(sector)) + be64(UInt64(n)) + be64(UInt64(off)) + be64(UInt64(len))
        count += 1
    }
    entry(0x7FFF_FFFE, 0, 0, 0, 0) // a comment
    for (n, start) in stride(from: 0, to: sectors, by: chunkSectors).enumerated() {
        let chunk = Array(disk[(start * 512)..<min(disk.count, (start + chunkSectors) * 512)])
        let (type, stored) = coder(n, chunk)
        entry(type, start, chunk.count / 512, data.count, stored.count)
        data += stored
    }
    entry(0xFFFF_FFFF, sectors, 0, data.count, 0)
    var mish = Array("mish".utf8) + be32(1) + be64(0) + be64(UInt64(sectors)) + be64(0) + be32(0) + be32(0)
    mish += [UInt8](repeating: 0, count: 24 + 136) + be32(UInt32(count)) + chunks
    var koly = [UInt8](repeating: 0, count: 512)
    func put(_ at: Int, _ b: [UInt8]) { koly.replaceSubrange(at..<(at + b.count), with: b) }
    put(0, Array("koly".utf8) + be32(4) + be32(512) + be32(1))
    put(32, be64(UInt64(data.count)))
    put(56, be32(1) + be32(1))
    if inResourceFork {
        let fork = buildFork([TestResource(type: "blkx", id: 0, name: "whole disk", data: mish)])
        put(40, be64(UInt64(data.count)) + be64(UInt64(fork.count)))
        data += fork
    } else {
        let b64 = Data(mish).base64EncodedString(options: .lineLength64Characters)
        let plist = """
            <?xml version="1.0" encoding="UTF-8"?>
            <plist version="1.0"><dict><key>resource-fork</key><dict><key>blkx</key><array><dict>
            <key>Attributes</key><string>0x0050</string><key>Data</key><data>
            \(b64)
            </data><key>ID</key><string>0</string><key>Name</key><string>whole disk (Apple_HFS : 0)</string>
            </dict></array><key>plst</key><array><dict><key>Data</key><data>AAAA</data></dict></array></dict></dict></plist>
            """
        put(216, be64(UInt64(data.count)) + be64(UInt64(plist.utf8.count)))
        data += Array(plist.utf8)
    }
    put(492, be64(UInt64(sectors)))
    return data + koly
}

/// A DART image of an 800K disk: its header, then each 20K block (with
/// its tags, zero here) stored by `comp` (0 fast, 1 best, 2 none).
func dartImage(_ disk: [UInt8], comp: UInt8, rawBlocks: Set<Int> = []) -> [UInt8] {
    let kb = disk.count / 1024
    var header: [UInt8] = [comp, 1] + be16(kb)
    var body: [UInt8] = []
    let blocks = kb / 20
    var lengths: [Int] = []
    for i in 0..<blocks {
        let block = Array(disk[(i * 20480)..<((i + 1) * 20480)]) + [UInt8](repeating: 0, count: 480)
        if rawBlocks.contains(i) {
            lengths.append(0xFFFF)
            body += block
            continue
        }
        let stored = comp == 0 ? dartRLEEncode(block) : comp == 1 ? lzhufEncode(block) : block
        lengths.append(comp == 0 ? stored.count / 2 : stored.count)
        body += stored
    }
    let slots = kb * 2 > 1600 ? 72 : 40
    for i in 0..<slots { header += be16(i < lengths.count ? lengths[i] : 0) }
    return header + body
}

/// A partition map (driver descriptor, map, the volume's partition) before a volume.
func partitioned(_ volume: [UInt8]) -> [UInt8] {
    var ddm = [UInt8](repeating: 0, count: 512)
    ddm.replaceSubrange(0..<8, with: Array("ER".utf8) + be16(512) + be32(UInt32(64 + volume.count / 512)))
    func part(_ type: String, _ start: Int, _ n: Int) -> [UInt8] {
        var p = [UInt8](repeating: 0, count: 512)
        p.replaceSubrange(0..<16, with: Array("PM".utf8) + [0, 0] + be32(2) + be32(UInt32(start)) + be32(UInt32(n)))
        p.replaceSubrange(48..<(48 + type.utf8.count), with: Array(type.utf8))
        return p
    }
    let map = part("Apple_partition_map", 1, 63) + part("Apple_HFS", 64, volume.count / 512)
    return ddm + map + [UInt8](repeating: 0, count: (64 - 3) * 512) + volume
}

extension BlueBox {
    /// Disk images in every compression Blue Box decodes, made here.
    @Suite struct DiskImageFormats {
        let volume = sampleVolume()
        var files: [String: [UInt8]] { volumeFiles(volume) }

        @Test func kenCodeRoundTrips() {
            var noise: [UInt8] = []
            var x: UInt32 = 7
            for _ in 0..<3000 { x = x &* 69069 &+ 1; noise.append(UInt8(x >> 24) & 0x0F) }
            for sample in [Array(volume[0..<16384]), Array(volume[1024..<(1024 + 16384)]), noise,
                           [UInt8](repeating: 0, count: 16384), Array("a".utf8), Array("abcabcabcabcabcx".utf8)] {
                let coded = kenEncode(sample)
                var out = [UInt8](repeating: 0, count: sample.count)
                #expect(kencode_decompress(coded, coded.count, &out, out.count) == sample.count)
                #expect(out == sample)
            }
        }

        @Test func dartCodecsRoundTrip() {
            let block = Array(volume[0..<20480]) + [UInt8](repeating: 0, count: 480)
            var out = [UInt8](repeating: 0, count: block.count)
            let rle = dartRLEEncode(block)
            #expect(dart_rle_decompress(rle, rle.count, &out, out.count) == block.count)
            #expect(out == block)
            let lzh = lzhufEncode(block)
            out = [UInt8](repeating: 0, count: block.count)
            #expect(dart_lzh_decompress(lzh, lzh.count, &out, out.count) == block.count)
            #expect(out == block)
        }

        @Test func ndifChunksOfEveryKind() {
            let image = ndifImage(volume, chunkSectors: 40) { n, chunk in
                if chunk.allSatisfy({ $0 == 0 }) { return (0x00, []) }
                switch n % 5 {
                case 0: return (0x02, chunk)
                case 1: return (0x80, kenEncode(chunk))
                case 2: return (0x83, adcEncode(chunk))
                case 3: return (0x81, dartRLEEncode(chunk + [UInt8](repeating: 0, count: 480)))
                default: return (0x82, lzhufEncode(chunk + [UInt8](repeating: 0, count: 480)))
                }
            }
            let r = decodeImage(data: image.data, rsrc: image.rsrc, type: "rohd", creator: "ddsk")
            #expect(r.kind == DISK_NDIF)
            #expect(r.volume == volume, "\(r.error)")
            // A self-mounting image: the same, as an application's forks.
            let smi = decodeImage(data: image.data, rsrc: image.rsrc, type: "APPL", creator: "oneb")
            #expect(smi.kind == DISK_NDIF && smi.volume == volume)
            // ShrinkWrap 3's own chunks, damaged, are named, not mistaken.
            let sw = ndifImage(volume, chunkSectors: 128) { _, c in (0xF0, c) }
            #expect(decodeImage(data: sw.data, rsrc: sw.rsrc).error.contains("StuffIt V2"))
        }

        @Test func udifChunksOfEveryKind() throws {
            var coders: [(UInt32, ([UInt8]) -> [UInt8]?)] = [
                (1, { $0 }), (0x8000_0004, adcEncode), (0x8000_0005, zlibStore),
                (0x8000_0006, bzip2Compress), (0x8000_0007, lzfseCompress), (0x8000_0008, xzCompress)]
            coders = coders.filter { $0.1([1, 2, 3]) != nil } // the system's compressors where it has them
            #expect(coders.count >= 3)
            for disk in [volume, partitioned(volume)] {
                for inResourceFork in [false, true] {
                    let image = udifImage(disk, chunkSectors: 64, inResourceFork: inResourceFork) { n, chunk in
                        if chunk.allSatisfy({ $0 == 0 }) { return (n % 2 == 0 ? 0 : 2, []) }
                        let (type, code) = coders[n % coders.count]
                        return (type, code(chunk)!)
                    }
                    let r = decodeImage(data: image)
                    #expect(r.kind == DISK_UDIF)
                    #expect(r.volume == volume, "\(r.error)")
                }
            }
            // A segment of a set says so.
            var seg = udifImage(volume, chunkSectors: 64) { _, c in (1, c) }
            seg.replaceSubrange((seg.count - 512 + 60)..<(seg.count - 512 + 64), with: be32(3))
            #expect(decodeImage(data: seg).error.contains("segment"))
        }

        @Test func dartInEachCompression() {
            for comp: UInt8 in [0, 1, 2] {
                let image = dartImage(volume, comp: comp, rawBlocks: [3, 17])
                let r = decodeImage(data: image)
                #expect(r.kind == DISK_DART)
                #expect(r.volume == volume, "\(r.error)")
                #expect(diskimage_dart_header(image, 148, UInt64(image.count), false))
                // Not a DART image when the lengths don't add up.
                #expect(!diskimage_dart_header(image, 148, UInt64(image.count + 4096), false))
            }
            #expect(volumeFiles(decodeImage(data: dartImage(volume, comp: 1)).volume) == files)

            // A fast-compressed 1440K DART image whose header happens to
            // pass for a Disk Copy 4.2 one (blocks 30 and 31 of two words
            // make its "data size", block 39 of 256 its "private" 0x0100)
            // is still taken for what it is.
            var x: UInt32 = 99
            var disk = (0..<(1440 * 1024)).map { _ -> UInt8 in x = x &* 1_664_525 &+ 1_013_904_223; return UInt8(x >> 24) }
            for b in [30, 31, 39] { disk.replaceSubrange((b * 20480)..<((b + 1) * 20480), with: [UInt8](repeating: 0, count: 20480)) }
            for w in 0..<253 { disk[39 * 20480 + 2 * w] = UInt8(w & 0xFF) | 1; disk[39 * 20480 + 2 * w + 1] = UInt8(w >> 8) | 0x10 }
            let tricky = dartImage(disk, comp: 0)
            #expect(tricky[82] == 1 && tricky[83] == 0 && tricky[64..<68] == [0, 2, 0, 2])
            let r = decodeImage(data: tricky)
            #expect(r.kind == DISK_DART && r.volume?.count == disk.count)
        }

        /// A volume behind a partition map, a GUID partition table, or a
        /// header that isn't a known one is still found.
        @Test func volumesWhereverTheyAre() {
            var gpt = [UInt8](repeating: 0, count: 34 * 512)
            gpt.replaceSubrange(512..<520, with: Array("EFI PART".utf8))
            func le(_ v: UInt64, _ n: Int) -> [UInt8] { (0..<n).map { UInt8((v >> (8 * UInt64($0))) & 0xFF) } }
            gpt.replaceSubrange((512 + 72)..<(512 + 88), with: le(2, 8) + le(4, 4) + le(128, 4))
            let guid: [UInt8] = [0x00, 0x53, 0x46, 0x48, 0x00, 0x00, 0xAA, 0x11, 0xAA, 0x11, 0x00, 0x30, 0x65, 0x43, 0xEC, 0xAC]
            gpt.replaceSubrange(1024..<1040, with: guid)
            gpt.replaceSubrange(1056..<1072, with: le(34, 8) + le(UInt64(34 + volume.count / 512 - 1), 8))
            for disk in [partitioned(volume), gpt + volume, [UInt8](repeating: 0, count: 128) + volume] {
                var off = 0, len = 0
                #expect(diskimage_locate_raw(disk, disk.count, &off, &len))
                #expect(Array(disk[off..<(off + len)]) == volume)
            }
            // A DART image whose blocks are stored is not taken for a bare volume.
            let stored = dartImage(volume, comp: 2)
            var off = 0, len = 0
            #expect(!diskimage_plain_volume(stored, stored.count, &off, &len))
        }

        /// A catalog with a damaged leaf node (a floppy's bad sector) still
        /// lists the files of its sound leaves.
        @Test func damagedCatalogNodeIsSkipped() throws {
            let files = (0..<120).map { HFSTestFile(id: UInt32(16 + $0), name: "File \($0)", data: [UInt8($0)]) }
            var image = try #require(buildHFS(name: "Damaged", size: 800 * 1024, files: files))
            let mdb = 1024
            func u16(_ o: Int) -> Int { Int(image[o]) << 8 | Int(image[o + 1]) }
            let blockSize = u16(mdb + 20) << 16 | u16(mdb + 22), first = u16(mdb + 28)
            let catalog = first * 512 + u16(mdb + 150) * blockSize
            let firstLeaf = u16(catalog + 14 + 10) << 16 | u16(catalog + 14 + 12)
            #expect(firstLeaf != 0)
            // The first leaf's record offsets made nonsense.
            let leaf = catalog + firstLeaf * 512
            for i in 0..<8 { image[leaf + 512 - 2 - 2 * i] = 0xEE }
            let listed = try #require(readHFS(image))
            #expect(listed.count > 20 && listed.count < 121)
        }

        /// Random and damaged input never reads or writes out of bounds,
        /// in every decompressor and in the image parsers.
        @Test func damagedDataIsSafe() {
            var x: UInt64 = 0x9E37_79B9_7F4A_7C15
            func rnd() -> UInt32 { x ^= x << 13; x ^= x >> 7; x ^= x << 17; return UInt32(truncatingIfNeeded: x) }
            let chunk = Array(volume[1024..<(1024 + 20480)]) + [UInt8](repeating: 0, count: 480)
            let streams = [kenEncode(Array(chunk[0..<16384])), dartRLEEncode(chunk), lzhufEncode(chunk), adcEncode(chunk),
                           zlibStore(chunk)]
            let codecs: [(UnsafePointer<UInt8>?, Int, UnsafeMutablePointer<UInt8>?, Int) -> Int] = [
                kencode_decompress, dart_rle_decompress, dart_lzh_decompress, adc_decompress, zlib_decompress,
                bzip2_decompress, lzma_decompress, lzfse_decompress]
            var out = [UInt8](repeating: 0, count: 20960)
            for round in 0..<300 {
                for (c, codec) in codecs.enumerated() {
                    var input = streams[c % streams.count]
                    if round % 3 == 0 {
                        input = (0..<Int(rnd() % 4000)).map { _ in UInt8(truncatingIfNeeded: rnd()) }
                    } else {
                        for _ in 0..<(1 + Int(rnd() % 8)) where !input.isEmpty {
                            input[Int(rnd()) % input.count] = UInt8(truncatingIfNeeded: rnd())
                        }
                        if round % 3 == 2 { input = Array(input.prefix(Int(rnd()) % (input.count + 1))) }
                    }
                    let room = Int(rnd() % 20961)
                    let n = codec(input, input.count, &out, room)
                    #expect(n <= room)
                }
            }
            // The containers' tables, damaged.
            let ndif = ndifImage(volume, chunkSectors: 40) { n, c in n % 2 == 0 ? (0x80, kenEncode(c)) : (0x83, adcEncode(c)) }
            let udif = udifImage(volume, chunkSectors: 64) { _, c in (0x8000_0005, zlibStore(c)) }
            let dart = dartImage(volume, comp: 0)
            for _ in 0..<150 {
                var r = ndif.rsrc, d = ndif.data, u = udif, a = dart
                for _ in 0..<4 {
                    r[r.count - 1 - Int(rnd()) % 400] = UInt8(truncatingIfNeeded: rnd())
                    d[Int(rnd()) % d.count] = UInt8(truncatingIfNeeded: rnd())
                    u[u.count - 1 - Int(rnd()) % 2000] = UInt8(truncatingIfNeeded: rnd())
                    a[Int(rnd()) % 148] = UInt8(truncatingIfNeeded: rnd())
                }
                _ = decodeImage(data: d, rsrc: r)
                _ = decodeImage(data: u)
                _ = decodeImage(data: Array(u.prefix(Int(rnd()) % u.count)) + u.suffix(512))
                _ = decodeImage(data: a, type: "DMdf", creator: "DART")
            }
        }
    }
}

import CCore
import ForkStore
import Foundation
import Testing

// The rarer disk images: ShrinkWrap 3's own NDIF chunks (StuffIt V2 and
// LZS), Disk Copy 5's compressed images, images in parts, and the Lisa's
// disks.  Every stream and image is made here.

/// Bits written from the bottom of each byte up.
struct LSBBits {
    var bytes: [UInt8] = []
    var n = 0
    mutating func put(_ v: UInt32, _ count: Int) {
        for i in 0..<count {
            if n % 8 == 0 { bytes.append(0) }
            if (v >> UInt32(i)) & 1 != 0 { bytes[n / 8] |= UInt8(1 << (n % 8)) }
            n += 1
        }
    }
    /// A Huffman code, its first bit first.
    mutating func code(_ c: UInt32, _ len: Int) {
        for i in stride(from: len - 1, through: 0, by: -1) { put((c >> UInt32(i)) & 1, 1) }
    }
}

/// A token of an LZ stream: a byte, or a copy from `back` bytes before.
enum LZToken { case literal(UInt8), copy(back: Int, length: Int) }

/// What tokens make.
func lzApply(_ tokens: [LZToken]) -> [UInt8] {
    var out: [UInt8] = []
    for t in tokens {
        switch t {
        case .literal(let c): out.append(c)
        case .copy(let back, let length): for _ in 0..<length { out.append(out[out.count - back]) }
        }
    }
    return out
}

/// A StuffIt V2 block (ShrinkWrap's NDIF chunk type 0xF0) of tokens drawn
/// from a few symbols, each code a different length, so the canonical
/// codes don't depend on the order the decoder sorts equal lengths in:
/// 'a' 1 bit, 'b' 2, a 4-byte copy 3, 'c' 4, a 5-byte copy 5; copies from
/// 1 byte back (1 bit) or 4 to 7 (2 bits and 2 more).
func sitV2Block(_ tokens: [LZToken]) -> [UInt8] {
    func lengths(_ lens: [Int]) -> [UInt8] {
        // Written plain: 3 bits a length, its value less 1; 6 a zero.
        var b = LSBBits()
        for l in lens { b.put(l == 0 ? 6 : UInt32(l - 1), 3) }
        return [0x03] + b.bytes
    }
    var lit = [Int](repeating: 0, count: 276), dist = [Int](repeating: 0, count: 16)
    lit[97] = 1; lit[98] = 2; lit[256] = 3; lit[99] = 4; lit[257] = 5
    dist[0] = 1; dist[2] = 2
    func code(_ len: Int) -> UInt32 { (1 << UInt32(len)) - 2 } // len-1 ones, then a zero
    var b = LSBBits()
    for t in tokens {
        switch t {
        case .literal(let c): b.code(code(lit[Int(c)]), lit[Int(c)])
        case .copy(let back, let length):
            let s = 256 + length - 4
            b.code(code(lit[s]), lit[s])
            if back == 1 {
                b.code(code(dist[0]), dist[0])
            } else {
                b.code(code(dist[2]), dist[2])
                b.put(UInt32(back - 4), 2)
            }
        }
    }
    let body = lengths(lit) + lengths(dist) + b.bytes
    let out = lzApply(tokens).count
    func le32(_ v: Int) -> [UInt8] { (0..<4).map { UInt8((v >> (8 * $0)) & 0xFF) } }
    return le32(16 + body.count) + le32(out) + [UInt8](repeating: 0, count: 8) + body
}

/// Tokens for sitV2Block, making about n bytes.
func sitV2Tokens(_ n: Int, seed: UInt32) -> [LZToken] {
    var x = seed, made = 0
    var tokens: [LZToken] = []
    while made < n {
        x = x &* 1_103_515_245 &+ 12345
        let r = Int(x >> 16) % 10
        if r < 6 || made < 8 {
            tokens.append(.literal([97, 98, 99][r % 3]))
            made += 1
        } else {
            tokens.append(.copy(back: r == 9 ? 1 : 4 + Int(x >> 8) % 4, length: r % 2 == 0 ? 4 : 5))
            made += r % 2 == 0 ? 4 : 5
        }
    }
    return tokens
}

/// Stac LZS (ShrinkWrap's NDIF chunk type 0xE0), greedy, its matches
/// within window bytes; one end marker.
func lzsEncode(_ data: [UInt8], window: Int = 255) -> [UInt8] {
    var b = MSBBits()
    var i = 0
    while i < data.count {
        let m = longestMatch(data, i, window: min(window, 2047), maxLength: 60)
        if m.len < 3 {
            b.put(UInt32(data[i]), 9) // 0 and the byte
            i += 1
            continue
        }
        b.put(1, 1)
        if m.dist < 128 { b.put(1, 1); b.put(UInt32(m.dist), 7) } else { b.put(0, 1); b.put(UInt32(m.dist), 11) }
        switch m.len {
        case 2...4: b.put(UInt32(m.len - 2), 2)
        case 5...7: b.put(0xC | UInt32(m.len - 5), 4)
        default:
            b.put(0xF, 4)
            var rest = m.len - 8
            while rest >= 15 { b.put(15, 4); rest -= 15 }
            b.put(UInt32(rest), 4)
        }
        i += m.len
    }
    b.put(0x180, 9) // 1, 1 and offset 0: the end
    return b.bytes
}

/// Disk Copy 5's compressed image of a volume: counts of bytes stored and
/// runs, alternately (a count a byte, 0x80 and 15 bits, or 0xFF and 32).
func dc5Image(_ volume: [UInt8], name: String = "Test Disk") -> [UInt8] {
    func count(_ n: Int) -> [UInt8] {
        n < 0x80 ? [UInt8(n)] : n < 0x7F00 ? [0x80 | UInt8(n >> 8), UInt8(n & 0xFF)] : [0xFF] + be32(UInt32(n))
    }
    var stream: [UInt8] = []
    var i = 0
    while i < volume.count {
        // Bytes up to the next run of 8 or more.
        var j = i
        var run = 0
        while j < volume.count {
            run = 1
            while j + run < volume.count && volume[j + run] == volume[j] { run += 1 }
            if run >= 8 { break }
            j += run
            run = 0
        }
        stream += count(j - i) + volume[i..<j]
        if j >= volume.count { break }
        stream += count(run) + [volume[j]]
        i = j + run
    }
    var head = [UInt8](repeating: 0, count: 84)
    head[0] = UInt8(name.utf8.count)
    head.replaceSubrange(1..<(1 + name.utf8.count), with: Array(name.utf8))
    head.replaceSubrange(64..<68, with: be32(UInt32(volume.count)))
    head[80] = 1
    head[81] = 0x22
    head[82] = 1
    head[83] = 1
    let tags = be32(4)
    return head + be32(UInt32(stream.count + 4)) + stream + [0xF0, 0x78, 0x3C, 0x1E] + tags
}

/// A Lisa volume of 400K (Lisa Office System 3's file system): its MDDF at
/// block 28, the s-records at 30, the catalog's root at 68 (an index node
/// over the one leaf at 32), files' leaders and data after.
struct LisaTestFile {
    var id: UInt16
    var parent: UInt16 = 0
    var name: String
    var data: [UInt8] = []
    var dir = false
    var runs = 0 // 0: one run of blocks; else this many, a block apart
}

func lisaVolume(_ files: [LisaTestFile], name: String = "Lisa Disk") -> [UInt8] {
    let base = 28
    var disk = [UInt8](repeating: 0, count: 800 * 512)
    func put(_ page: Int, _ at: Int, _ b: [UInt8]) {
        let o = (base + page) * 512 + at
        disk.replaceSubrange(o..<(o + b.count), with: b)
    }
    put(0, 0, be16(0x11))
    put(0, 0x0C, [UInt8(name.utf8.count)] + Array(name.utf8))
    put(0, 0x6C, be32(UInt32(base)))
    put(0, 0x78, be32(800))
    put(0, 0x7C, be16(0x214) + be16(0x200))
    put(0, 0x94, be32(2))
    put(0, 0x9A, be16(1))
    put(0, 0x114, be16(0x80))
    put(0, 0x12E, be32(40))
    // The root: an index node whose one record leads to the leaf.
    put(40, 0, be32(4))
    put(40, 0x7F2, be16(0) + be16(1) + be32(0xFFFF_FFFF) + be32(0xFFFF_FFFF))
    put(40, 0x7FE, [1])
    var page = 60
    var records: [[UInt8]] = []
    for f in files {
        var rec = [UInt8](repeating: 0, count: 64)
        rec[0] = 0x24
        rec.replaceSubrange(1..<3, with: be16(Int(f.parent)))
        rec.replaceSubrange(3..<(3 + f.name.utf8.count), with: Array(f.name.utf8))
        rec[0x24] = f.dir ? 1 : 3
        rec.replaceSubrange(0x26..<0x28, with: be16(Int(f.id)))
        rec.replaceSubrange(0x2C..<0x30, with: be32(0x9CE6_13F2))
        rec.replaceSubrange(0x30..<0x34, with: be32(UInt32(f.data.count)))
        records.append(rec)
        if f.dir { continue }
        // The leader, then the data in runs.
        let leader = page
        page += 1
        put(2, Int(f.id) * 14, be32(UInt32(leader)) + be32(0) + be32(UInt32(f.data.count)))
        put(leader, 0, [UInt8(f.name.utf8.count)] + Array(f.name.utf8))
        let blocks = (f.data.count + 511) / 512
        let runs = f.runs == 0 ? (blocks > 0 ? 1 : 0) : f.runs
        var map: [UInt8] = []
        var done = 0
        for r in 0..<runs where done < blocks {
            let n = r == runs - 1 || f.runs == 0 ? blocks - done : 1
            let chunk = Array(f.data[(done * 512)..<min(f.data.count, (done + n) * 512)])
            put(page, 0, chunk)
            if map.count < 60 { map += be32(UInt32(page)) + be16(n) }
            page += n + 1
            done += n
        }
        put(leader, 0x80, be32(UInt32(blocks)) + be16(max(0, runs - 1)) + be16(runs) + map)
    }
    // The leaf: records, their offsets from the node's end down.
    var at = 0
    for (r, rec) in records.enumerated() {
        put(4, at, rec)
        put(4, 0x7F2 - 2 * r, be16(at))
        at += rec.count
    }
    put(4, 0x7F4, be16(records.count) + be32(0xFFFF_FFFF) + be32(0xFFFF_FFFF))
    put(4, 0x7FE, [0])
    return disk
}

/// A file with both forks and a type, as appledouble_write makes it.
func writeMacFile(_ path: String, data: [UInt8], rsrc: [UInt8] = [], type: String = "????", creator: String = "????") {
    var d = data, r = rsrc
    d.withUnsafeMutableBufferPointer { db in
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
            var err = [CChar](repeating: 0, count: 256)
            _ = appledouble_write(path, &f, &err, err.count)
        }
    }
}

/// A segmented image read from one of its parts: joined and decoded, or
/// what went wrong.
func readSegmented(_ path: String) -> (join: Int32, volume: [UInt8]?, error: String) {
    var f = mac_file()
    var err = [CChar](repeating: 0, count: 256)
    guard appledouble_read(path, &f, &err, err.count) else { return (-9, nil, "unreadable") }
    defer { mac_file_free(&f) }
    let msg = { String(decoding: err.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }, as: UTF8.self) }
    let j = diskimage_join_segments(path, &f, &err, err.count)
    guard j == 1 else { return (j, nil, msg()) }
    var vol: UnsafeMutablePointer<UInt8>?
    var len = 0
    guard diskimage_decode(&f, &vol, &len, &err, err.count), let vol else { return (j, nil, msg()) }
    defer { bb_free(vol) }
    return (j, Array(UnsafeBufferPointer(start: vol, count: len)), "")
}

extension BlueBox {
    @Suite struct RareDiskImages {
        let volume = sampleVolume()

        @Test func stuffItV2Blocks() {
            for seed: UInt32 in [1, 2, 3] {
                let first = sitV2Tokens(3000, seed: seed), second = sitV2Tokens(5000, seed: seed + 10)
                let want = lzApply(first) + lzApply(second)
                let stream = sitV2Block(first) + sitV2Block(second)
                var out = [UInt8](repeating: 0, count: want.count)
                #expect(sitv2_decompress(stream, stream.count, &out, out.count) == want.count)
                #expect(out == want)
                // Too little room, or a block cut short: an error, not a guess.
                var small = [UInt8](repeating: 0, count: want.count - 1)
                #expect(sitv2_decompress(stream, stream.count, &small, small.count) < 0)
                let cut = Array(stream.prefix(stream.count - 40))
                #expect(sitv2_decompress(cut, cut.count, &out, out.count) != want.count)
            }
        }

        @Test func lzsStreams() {
            let samples = [Array(volume[1024..<(1024 + 8192)]), Array("abcabcabcabcabcabcabcabcabcabc!".utf8),
                           [UInt8](repeating: 7, count: 300), Array(volume[0..<512]) + Array(volume[0..<512])]
            for sample in samples {
                let coded = lzsEncode(sample, window: 1100)
                var out = [UInt8](repeating: 0, count: sample.count)
                #expect(lzs_decompress(coded, coded.count, &out, out.count) == sample.count)
                #expect(out == sample)
            }
        }

        @Test func shrinkWrapChunksInNDIF() {
            // LZS chunks of the sample volume, stored and zero ones between.
            let image = ndifImage(volume, chunkSectors: 40) { n, chunk in
                if chunk.allSatisfy({ $0 == 0 }) { return (0x00, []) }
                return n % 2 == 0 ? (0xE0, lzsEncode(chunk)) : (0x02, chunk)
            }
            let r = decodeImage(data: image.data, rsrc: image.rsrc, type: "rohd", creator: "ddsk")
            #expect(r.kind == DISK_NDIF)
            #expect(r.volume == volume, "\(r.error)")
            // A disk of StuffIt V2 chunks of 16K, each two blocks.
            var parts: [([LZToken], [LZToken])] = []
            var disk: [UInt8] = []
            for k in 0..<4 {
                let a = sitV2Tokens(8000, seed: UInt32(40 + k))
                var b = sitV2Tokens(8000, seed: UInt32(80 + k))
                b += [LZToken](repeating: .literal(97), count: 16384 - lzApply(a).count - lzApply(b).count)
                parts.append((a, b))
                disk += lzApply(a) + lzApply(b)
            }
            #expect(disk.count == 4 * 16384)
            let sw = ndifImage(disk, chunkSectors: 32) { n, _ in
                (0xF0, sitV2Block(parts[n].0) + sitV2Block(parts[n].1))
            }
            let s = decodeImage(data: sw.data, rsrc: sw.rsrc, type: "APPL", creator: "oneb")
            #expect(s.volume == disk, "\(s.error)")
            // A chunk type no one knows is named.
            let odd = ndifImage(volume, chunkSectors: 128) { _, c in (0xA7, c) }
            #expect(decodeImage(data: odd.data, rsrc: odd.rsrc).error.contains("0xA7"))
            // An encrypted image says so.
            let enc = ndifImage(volume, chunkSectors: 128, encrypted: true) { _, c in (0x02, c) }
            #expect(decodeImage(data: enc.data, rsrc: enc.rsrc).error.contains("encrypted"))
        }

        @Test func diskCopy5Images() {
            var vol = volume
            // A long run (the 32-bit count) and a long stretch of stored bytes.
            vol.replaceSubrange(100_000..<140_000, with: [UInt8](repeating: 0xE5, count: 40000))
            var x: UInt32 = 5
            for i in 200_000..<240_000 { x = x &* 69069 &+ 1; vol[i] = UInt8(x >> 24) }
            let image = dc5Image(vol)
            let r = decodeImage(data: image, type: "dCmp", creator: "dCpy")
            #expect(r.kind == DISK_DC5)
            #expect(r.volume == vol, "\(r.error)")
            // Found by its header too, and not taken for a bare volume.
            #expect(decodeImage(data: image).kind == DISK_DC5)
            var off = 0, len = 0
            #expect(!diskimage_plain_volume(image, image.count, &off, &len))
            // Cut short: an error.
            #expect(decodeImage(data: Array(image.prefix(image.count / 2))).volume == nil)
        }

        @Test func segmentedUDIF() throws {
            let dir = tempDir().path
            let image = udifImage(volume, chunkSectors: 64) { n, c in
                c.allSatisfy { $0 == 0 } ? (2, []) : n % 2 == 0 ? (0x8000_0005, zlibStore(c)) : (1, c)
            }
            // The data in three pieces, each part with its own trailer; the
            // first keeps the tables.
            let koly = Array(image.suffix(512))
            func u64(_ a: [UInt8], _ o: Int) -> Int { a[o..<(o + 8)].reduce(0) { $0 << 8 | Int($1) } }
            let dataLen = u64(koly, 32), xmlLen = u64(koly, 224)
            let data = Array(image[0..<dataLen]), xml = Array(image[dataLen..<(dataLen + xmlLen)])
            let cuts = [0, dataLen / 3, 2 * dataLen / 3, dataLen]
            let id: [UInt8] = (0..<16).map { UInt8(0x40 + $0) }
            for p in 0..<3 {
                var k = koly
                func put(_ at: Int, _ b: [UInt8]) { k.replaceSubrange(at..<(at + b.count), with: b) }
                let piece = Array(data[cuts[p]..<cuts[p + 1]])
                put(16, be64(UInt64(cuts[p])) + be64(0) + be64(UInt64(piece.count)))
                put(56, be32(UInt32(p + 1)) + be32(3) + id)
                put(216, be64(p == 0 ? UInt64(piece.count) : 0) + be64(p == 0 ? UInt64(xmlLen) : 0))
                let name = p == 0 ? "Set.dmg" : String(format: "Set.%03d.dmgpart", p + 1)
                try Data(piece + (p == 0 ? xml : []) + k).write(to: URL(fileURLWithPath: dir + "/" + name))
            }
            // Another set's part beside them is not taken for one of these.
            var other = koly
            other.replaceSubrange(56..<80, with: be32(2) + be32(3) + [UInt8](repeating: 9, count: 16))
            try Data(other).write(to: URL(fileURLWithPath: dir + "/Other.002.dmgpart"))

            let r = readSegmented(dir + "/Set.dmg")
            #expect(r.join == 1)
            #expect(r.volume == volume, "\(r.error)")
            // A later part names the first.
            let later = readSegmented(dir + "/Set.003.dmgpart")
            #expect(later.join == 2 && later.error.contains("Set.dmg"))
            // The parts, in order, from the path alone.
            var paths: UnsafeMutablePointer<UnsafeMutablePointer<CChar>?>?
            var num: UInt32 = 0, count: UInt32 = 0
            var err = [CChar](repeating: 0, count: 256)
            #expect(diskimage_segment_paths(dir + "/Set.002.dmgpart", &paths, &num, &count, &err, err.count) == 1)
            if let paths {
                let names = (0..<Int(count)).map { (String(cString: paths[$0]!) as NSString).lastPathComponent }
                #expect(names == ["Set.dmg", "Set.002.dmgpart", "Set.003.dmgpart"] && num == 2)
                diskimage_segments_free(paths, count)
            }
            // A part missing: named.
            try FileManager.default.removeItem(atPath: dir + "/Set.003.dmgpart")
            let missing = readSegmented(dir + "/Set.dmg")
            #expect(missing.join == -1 && missing.error.contains("part 3 missing"), "\(missing.error)")
        }

        @Test func segmentedNDIF() {
            let dir = tempDir().path
            let image = ndifImage(volume, chunkSectors: 40) { n, c in
                c.allSatisfy { $0 == 0 } ? (0x00, []) : n % 2 == 0 ? (0x83, adcEncode(c)) : (0x02, c)
            }
            let id: [UInt8] = (0..<16).map { UInt8(0x90 + $0) }
            func bcm(_ num: Int) -> TestResource {
                TestResource(type: "bcm#", id: 128, data: be16(num) + be16(3) + id + be32(0))
            }
            // The image's own resources and the first piece; the others
            // as Disk Copy writes them, type 'dseg', names its own.
            let first = image.data.count / 2, second = image.data.count * 3 / 4
            let whole = ndifImage(volume, chunkSectors: 40, extra: [bcm(1)]) { n, c in
                c.allSatisfy { $0 == 0 } ? (0x00, []) : n % 2 == 0 ? (0x83, adcEncode(c)) : (0x02, c)
            }
            #expect(whole.data == image.data)
            writeMacFile(dir + "/Disk.img", data: Array(image.data[0..<first]),
                         rsrc: whole.rsrc, type: "rohd", creator: "ddsk")
            writeMacFile(dir + "/Disk.img.2", data: Array(image.data[first..<second]),
                         rsrc: buildFork([bcm(2)]), type: "dseg", creator: "ddsk")
            writeMacFile(dir + "/Third piece", data: Array(image.data[second...]),
                         rsrc: buildFork([bcm(3)]), type: "dseg", creator: "ddsk")
            let r = readSegmented(dir + "/Disk.img")
            #expect(r.join == 1)
            #expect(r.volume == volume, "\(r.error)")
            #expect(readSegmented(dir + "/Third piece").error.contains("Disk.img"))
            try? FileManager.default.removeItem(atPath: dir + "/Disk.img.2")
            try? FileManager.default.removeItem(atPath: dir + "/._Disk.img.2")
            #expect(readSegmented(dir + "/Disk.img").error.contains("part 2 missing"))
        }

        @Test func lisaVolumes() throws {
            let text = Array(String(repeating: "LisaWrite document. ", count: 90).utf8)
            let big = (0..<(12 * 512)).map { UInt8(truncatingIfNeeded: $0 * 7) }
            let disk = lisaVolume([
                LisaTestFile(id: 5, name: "{T1}Letter", data: text),
                LisaTestFile(id: 6, name: "Folder", dir: true),
                LisaTestFile(id: 7, parent: 6, name: "Inside", data: Array(text[0..<700]), runs: 3),
                LisaTestFile(id: 8, name: "Empty"),
                LisaTestFile(id: 9, name: "Long", data: big, runs: 12),
            ])
            var name = [CChar](repeating: 0, count: 33)
            #expect(lisafs_volume(disk, disk.count, &name))
            #expect(String(cString: name) == "Lisa Disk")
            var entries: UnsafeMutablePointer<lisa_entry>?
            var count = 0
            var err = [CChar](repeating: 0, count: 256)
            #expect(lisafs_list(disk, disk.count, &entries, &count, &err, err.count))
            let list = try #require(entries)
            defer { lisafs_free(list, count) }
            var got: [String: (lisa_entry, [UInt8])] = [:]
            for e in UnsafeBufferPointer(start: list, count: count) {
                let n = withUnsafeBytes(of: e.name) { String(decoding: $0.prefix { $0 != 0 }, as: UTF8.self) }
                got[n] = (e, e.dir || e.size == 0 ? [] : Array(UnsafeBufferPointer(start: e.data, count: Int(e.size))))
            }
            #expect(got.count == 5)
            #expect(got["{T1}Letter"]?.1 == text)
            #expect(got["Folder"]?.0.dir == true)
            #expect(got["Inside"]?.1 == Array(text[0..<700]) && got["Inside"]?.0.parent == 6)
            #expect(got["Empty"]?.0.size == 0)
            // Ten runs are all a leader holds: the rest needs the tags.
            let long = try #require(got["Long"])
            #expect(long.0.partial && Array(long.1[0..<(10 * 512)]) == Array(big[0..<(10 * 512)]))
            // An HFS volume is no Lisa one.
            #expect(!lisafs_volume(volume, volume.count, &name))
        }

        /// Damaged streams and images never read or write out of bounds.
        @Test func damagedDataIsSafe() {
            var x: UInt64 = 0x2545_F491_4F6C_DD1D
            func rnd() -> UInt32 { x ^= x << 13; x ^= x >> 7; x ^= x << 17; return UInt32(truncatingIfNeeded: x) }
            let tokens = sitV2Tokens(6000, seed: 9)
            let streams = [sitV2Block(tokens), lzsEncode(Array(volume[1024..<9216])),
                           Array(dc5Image(Array(volume[0..<20480])).dropFirst(88))]
            let codecs: [(UnsafePointer<UInt8>?, Int, UnsafeMutablePointer<UInt8>?, Int) -> Int] = [
                sitv2_decompress, lzs_decompress, dc5_decompress]
            var out = [UInt8](repeating: 0, count: 20480)
            for round in 0..<400 {
                for (c, codec) in codecs.enumerated() {
                    var input = streams[c]
                    if round % 3 == 0 {
                        input = (0..<Int(rnd() % 3000)).map { _ in UInt8(truncatingIfNeeded: rnd()) }
                    } else {
                        for _ in 0..<(1 + Int(rnd() % 8)) where !input.isEmpty {
                            input[Int(rnd()) % input.count] = UInt8(truncatingIfNeeded: rnd())
                        }
                        if round % 3 == 2 { input = Array(input.prefix(Int(rnd()) % (input.count + 1))) }
                    }
                    let room = Int(rnd() % 20481)
                    #expect(codec(input, input.count, &out, room) <= room)
                }
            }
            let lisa = lisaVolume([LisaTestFile(id: 5, name: "A", data: Array(volume[0..<3000])),
                                   LisaTestFile(id: 6, name: "B", data: Array(volume[0..<9000]), runs: 4)])
            for _ in 0..<300 {
                var d = lisa
                for _ in 0..<6 {
                    // The MDDF, s-records, catalog and leaders: blocks 28 to 100.
                    d[28 * 512 + Int(rnd()) % (72 * 512)] = UInt8(truncatingIfNeeded: rnd())
                }
                var entries: UnsafeMutablePointer<lisa_entry>?
                var count = 0
                var err = [CChar](repeating: 0, count: 256)
                if lisafs_list(d, d.count, &entries, &count, &err, err.count) { lisafs_free(entries, count) }
                _ = decodeImage(data: dc5Image(Array(d[0..<40960])).enumerated().map { i, b in
                    i > 84 && rnd() % 500 == 0 ? UInt8(truncatingIfNeeded: rnd()) : b
                })
            }
        }
    }
}

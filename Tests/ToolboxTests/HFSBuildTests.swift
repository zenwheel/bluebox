import CCore
import ForkStore
import Foundation
import Testing
import Toolbox

/// A synthetic HFS volume (ForkStore's hfs_build): files and folders by ID.
struct HFSTestFile {
    var id: UInt32
    var parent: UInt32 = 2
    var dir = false
    var name: String
    var type = "TEXT", creator = "ttxt"
    var data: [UInt8] = []
    var rsrc: [UInt8] = []
}

func buildHFS(name: String, size: Int, files: [HFSTestFile], blockSize: UInt32 = 0) -> [UInt8]? {
    var entries = [hfs_build_entry](repeating: hfs_build_entry(), count: files.count)
    var buffers: [UnsafeMutablePointer<UInt8>] = []
    defer { buffers.forEach { $0.deallocate() } }
    func copy(_ b: [UInt8]) -> UnsafePointer<UInt8>? {
        guard !b.isEmpty else { return nil }
        let p = UnsafeMutablePointer<UInt8>.allocate(capacity: b.count)
        p.initialize(from: b, count: b.count)
        buffers.append(p)
        return UnsafePointer(p)
    }
    for (i, f) in files.enumerated() {
        entries[i].cnid = f.id
        entries[i].parent = f.parent
        entries[i].is_dir = f.dir
        withUnsafeMutableBytes(of: &entries[i].name) { n in
            let b = Array(f.name.utf8)
            n[0] = UInt8(b.count)
            for (k, c) in b.enumerated() { n[1 + k] = c }
        }
        if !f.dir {
            withUnsafeMutableBytes(of: &entries[i].finder_info) { fi in
                for (k, c) in Array((f.type + f.creator).utf8).enumerated() { fi[k] = c }
            }
        }
        entries[i].data = copy(f.data)
        entries[i].data_len = UInt32(f.data.count)
        entries[i].rsrc = copy(f.rsrc)
        entries[i].rsrc_len = UInt32(f.rsrc.count)
        entries[i].create_date = 0xB000_0000
        entries[i].modify_date = 0xB000_0001
    }
    var p = hfs_build_params()
    withUnsafeMutableBytes(of: &p.name) { n in
        let b = Array(name.utf8)
        n[0] = UInt8(b.count)
        for (k, c) in b.enumerated() { n[1 + k] = c }
    }
    p.size = UInt32(size)
    p.block_size = blockSize
    p.create_date = 0xB000_0000
    p.modify_date = 0xB000_0000
    var out: UnsafeMutablePointer<UInt8>?
    var err = [CChar](repeating: 0, count: 256)
    guard hfs_build(&p, entries, entries.count, &out, &err, err.count), let out else { return nil }
    defer { bb_free(out) }
    return Array(UnsafeBufferPointer(start: out, count: size))
}

/// Every entry of a volume held in host memory, with both forks' bytes.
func readHFS(_ image: [UInt8]) -> [(entry: hfs_entry, name: String, data: [UInt8], rsrc: [UInt8])]? {
    var bytes = image
    return bytes.withUnsafeMutableBufferPointer { buf -> [(hfs_entry, String, [UInt8], [UInt8])]? in
        var err = [CChar](repeating: 0, count: 256)
        guard let v = hfs_open(buf.baseAddress, buf.count, &err, err.count) else { return nil }
        defer { hfs_close(v) }
        var list: UnsafeMutablePointer<hfs_entry>?
        var n = 0
        guard hfs_list(v, &list, &n, &err, err.count), let list else { return nil }
        defer { bb_free(list) }
        var out: [(hfs_entry, String, [UInt8], [UInt8])] = []
        for i in 0..<n {
            var e = list[i]
            let name = withUnsafeBytes(of: &e.name) { String(decoding: $0[1..<(1 + Int($0[0]))], as: UTF8.self) }
            var data: [UInt8] = [], rsrc: [UInt8] = []
            if !e.is_dir {
                for fork in [false, true] {
                    var p: UnsafeMutablePointer<UInt8>?
                    var len = 0
                    guard hfs_read_fork(v, &e, fork, &p, &len, &err, err.count) else { return nil }
                    let bytes = Array(UnsafeBufferPointer(start: p, count: len))
                    bb_free(p)
                    if fork { rsrc = bytes } else { data = bytes }
                }
            }
            out.append((e, name, data, rsrc))
        }
        return out
    }
}

extension BlueBox {
    /// HFS volumes written by ForkStore and read back by its reader.
    @Suite struct HFSBuild {
        @Test func manyFilesMakeAnIndexedCatalog() throws {
            var files: [HFSTestFile] = [HFSTestFile(id: 16, dir: true, name: "Sub")]
            for i in 0..<400 {
                files.append(HFSTestFile(id: UInt32(17 + i), parent: i % 3 == 0 ? 16 : 2, name: "File \(i)",
                                         data: Array(repeating: UInt8(i & 0xFF), count: i * 7),
                                         rsrc: i % 5 == 0 ? [UInt8(i & 0xFF), 9] : []))
            }
            let image = try #require(buildHFS(name: "Big", size: 4 * 1024 * 1024, files: files))
            // The catalog's tree has index nodes above its leaves.
            let mdb = Array(image[1024..<1536])
            func be16(_ p: Int) -> Int { Int(mdb[p]) << 8 | Int(mdb[p + 1]) }
            func be32(_ a: [UInt8], _ p: Int) -> Int { Int(a[p]) << 24 | Int(a[p + 1]) << 16 | Int(a[p + 2]) << 8 | Int(a[p + 3]) }
            let catStart = be16(28) * 512 + be16(150) * be32(mdb, 20)
            #expect(be16(0) == 0x4244)
            let depth = Int(image[catStart + 14]) << 8 | Int(image[catStart + 15])
            #expect(depth >= 2)
            #expect(be32(mdb, 84) == 400 && be32(mdb, 88) == 1) // files, folders
            let back = try #require(readHFS(image))
            #expect(back.count == 402) // with the root
            for i in 0..<400 {
                let f = back.first { $0.name == "File \(i)" }
                #expect(f?.data == Array(repeating: UInt8(i & 0xFF), count: i * 7))
                #expect(f?.entry.parent == (i % 3 == 0 ? 16 : 2))
            }
            // The alternate master directory block matches.
            #expect(Array(image[(image.count - 1024)..<(image.count - 512)]) == mdb)
        }

        /// Accented names take HFS's own catalog order (the Macintosh
        /// collating sequence a real Mac's File Manager returns entries in):
        /// an accented letter sorts right after its base letter, not past Z
        /// as its plain upper-cased MacRoman byte value would put it.
        @Test func accentedNamesSortInHFSCatalogOrder() throws {
            // MacRoman bodies: Ä=0x80, Å=0x81, Ñ=0x84, Ü=0x86.
            let names: [[UInt8]] = [
                Array("Apple".utf8),
                [0x80, 0x72, 0x67, 0x65, 0x72], // "Ärger"
                [0x81, 0x6C, 0x61, 0x6E, 0x64], // "Åland"
                Array("Banana".utf8),
                Array("Noel".utf8),
                [0x84, 0x61, 0x6E, 0x64, 0x75], // "Ñandu"
                Array("Umlaut".utf8),
                [0x86, 0x62, 0x65, 0x72], // "Über"
                Array("Zebra".utf8),
            ]
            // names[] is already the order a real Mac keeps: A, Ä, Å, B, ...,
            // N, Ñ, ..., U, Ü, Z.  Feed the build a scrambled order.
            let scrambled = [8, 3, 5, 0, 7, 2, 6, 1, 4]
            var entries = [hfs_build_entry](repeating: hfs_build_entry(), count: names.count)
            for (i, k) in scrambled.enumerated() {
                entries[i].cnid = UInt32(16 + i)
                entries[i].parent = 2
                withUnsafeMutableBytes(of: &entries[i].name) { n in
                    n[0] = UInt8(names[k].count)
                    for (j, c) in names[k].enumerated() { n[1 + j] = c }
                }
            }
            var p = hfs_build_params()
            withUnsafeMutableBytes(of: &p.name) { n in
                let b = Array("Accents".utf8)
                n[0] = UInt8(b.count)
                for (j, c) in b.enumerated() { n[1 + j] = c }
            }
            p.size = 512 * 1024
            p.create_date = 0xB000_0000
            p.modify_date = 0xB000_0000
            var out: UnsafeMutablePointer<UInt8>?
            var err = [CChar](repeating: 0, count: 256)
            try #require(hfs_build(&p, entries, entries.count, &out, &err, err.count))
            let built = try #require(out)
            defer { bb_free(built) }
            var image = Array(UnsafeBufferPointer(start: built, count: 512 * 1024))
            // Read the catalog back: HFS stores names in MacRoman, so the
            // raw Pascal bodies come out in the leaves' order.
            let got: [[UInt8]] = image.withUnsafeMutableBufferPointer { buf in
                var err = [CChar](repeating: 0, count: 256)
                guard let v = hfs_open(buf.baseAddress, buf.count, &err, err.count) else { return [] }
                defer { hfs_close(v) }
                var list: UnsafeMutablePointer<hfs_entry>?
                var n = 0
                guard hfs_list(v, &list, &n, &err, err.count), let list else { return [] }
                defer { bb_free(list) }
                var out: [[UInt8]] = []
                for i in 0..<n where list[i].cnid != 2 {
                    var e = list[i]
                    out.append(withUnsafeBytes(of: &e.name) { Array($0[1..<(1 + Int($0[0]))]) })
                }
                return out
            }
            #expect(got == names)
        }

        /// A catalog that goes on in the extents overflow file (a CD's,
        /// Bolo's): its later leaves are read from there.
        @Test func aCatalogContinuedInTheOverflowFileIsRead() throws {
            var files: [HFSTestFile] = []
            for i in 0..<300 { files.append(HFSTestFile(id: UInt32(16 + i), name: "Entry \(i)", data: [UInt8(i & 0xFF)])) }
            var image = try #require(buildHFS(name: "Split", size: 4 * 1024 * 1024, files: files, blockSize: 512))
            func be16(_ p: Int) -> Int { Int(image[p]) << 8 | Int(image[p + 1]) }
            func put16(_ p: Int, _ v: Int) { image[p] = UInt8(v >> 8 & 0xFF); image[p + 1] = UInt8(v & 0xFF) }
            func put32(_ p: Int, _ v: Int) { put16(p, v >> 16); put16(p + 2, v & 0xFFFF) }
            let first = be16(1024 + 28) * 512
            let catStart = be16(1024 + 150), catBlocks = be16(1024 + 152)
            let extStart = be16(1024 + 134)
            #expect(be16(1024 + 154) == 0 && catBlocks >= 8)
            // Move the catalog's second half near the end of the volume.
            let keep = catBlocks / 2, moved = catBlocks - keep
            let to = be16(1024 + 18) - moved - 8
            let from = first + (catStart + keep) * 512
            image.replaceSubrange((first + to * 512)..<(first + (to + moved) * 512), with: image[from..<(from + moved * 512)])
            image.replaceSubrange(from..<(from + moved * 512), with: [UInt8](repeating: 0, count: moved * 512))
            put16(1024 + 152, keep)
            // The extents tree: one leaf (node 1), its record for file 4 from block `keep`.
            let ext = first + extStart * 512
            put16(ext + 14, 1); put32(ext + 16, 1); put32(ext + 20, 1); put32(ext + 24, 1); put32(ext + 28, 1)
            let leaf = ext + 512
            image.replaceSubrange(leaf..<(leaf + 512), with: [UInt8](repeating: 0, count: 512))
            image[leaf + 8] = 0xFF; image[leaf + 9] = 1; put16(leaf + 10, 1)
            image[leaf + 14] = 7; image[leaf + 15] = 0; put32(leaf + 16, 4); put16(leaf + 20, keep)
            put16(leaf + 22, to); put16(leaf + 24, moved)
            put16(leaf + 510, 14); put16(leaf + 508, 34)
            let back = try #require(readHFS(image))
            #expect(back.count == 301)
            #expect(back.first { $0.name == "Entry 299" }?.data == [UInt8(299 & 0xFF)])
        }

        /// A partition map whose driver descriptor block is zeroed (CD7
        /// 4.0's) still has its HFS partition found.
        @Test func aPartitionMapWithoutADriverDescriptorIsRead() throws {
            let vol = try #require(buildHFS(name: "Part", size: 512 * 1024, files: [HFSTestFile(id: 16, name: "A")]))
            var disk = [UInt8](repeating: 0, count: 8 * 512 + vol.count)
            func put(_ p: Int, _ s: String) { for (k, c) in s.utf8.enumerated() { disk[p + k] = c } }
            func put32(_ p: Int, _ v: Int) { for k in 0..<4 { disk[p + k] = UInt8(v >> (24 - 8 * k) & 0xFF) } }
            for (i, (start, count, type)) in [(1, 2, "Apple_partition_map"), (8, vol.count / 512, "Apple_HFS")].enumerated() {
                let e = 512 * (i + 1)
                put(e, "PM"); put32(e + 4, 2); put32(e + 8, start); put32(e + 12, count); put(e + 48, type)
            }
            disk.replaceSubrange((8 * 512)..<disk.count, with: vol)
            var off = 0, len = 0
            #expect(disk.withUnsafeBufferPointer { diskimage_locate_raw($0.baseAddress, $0.count, &off, &len) })
            #expect(off == 8 * 512 && len == vol.count)
        }

        @Test func filesThatDontFitAreRefused() {
            let big = HFSTestFile(id: 16, name: "Huge", data: [UInt8](repeating: 1, count: 500 * 1024))
            #expect(buildHFS(name: "Small", size: 400 * 1024, files: [big]) == nil)
        }

        /// An MFS disk (the 400K disks'): a flat directory and a block map.
        @Test func mfsVolumesAreRead() throws {
            var d = [UInt8](repeating: 0, count: 400 * 1024)
            func put16(_ at: Int, _ v: Int) { d[at] = UInt8(v >> 8 & 0xFF); d[at + 1] = UInt8(v & 0xFF) }
            func put32(_ at: Int, _ v: UInt32) { for k in 0..<4 { d[at + k] = UInt8(v >> (24 - 8 * UInt32(k)) & 0xFF) } }
            let m = 1024
            put16(m, 0xD2D7)
            put16(m + 12, 1)      // files
            put16(m + 14, 4)      // directory at sector 4
            put16(m + 16, 12)     // 12 sectors long
            put16(m + 18, 391)    // allocation blocks
            put32(m + 20, 1024)   // of 1K
            put16(m + 28, 16)     // from sector 16
            put32(m + 30, 2)
            let name = Array("Old File".utf8)
            d[m + 36] = 6
            for (i, c) in Array("MFS 1K".utf8).enumerated() { d[m + 37 + i] = c }
            // The map: block 2 links to 3, 3 is the last (12-bit entries from block 2).
            d[m + 64] = 0x00; d[m + 65] = 0x30; d[m + 66] = 0x01
            // The directory entry: in use, FInfo, file 1, data from block 2, 1500 bytes.
            let e = 4 * 512
            d[e] = 0x80
            for (i, c) in Array("TEXTMACA".utf8).enumerated() { d[e + 2 + i] = c }
            put32(e + 18, 1)
            put16(e + 22, 2)
            put32(e + 24, 1500)
            put32(e + 28, 2048)
            d[e + 50] = UInt8(name.count)
            for (i, c) in name.enumerated() { d[e + 51 + i] = c }
            for i in 0..<1500 { d[16 * 512 + i] = UInt8(i % 251) }
            let back = try #require(readHFS(d))
            #expect(back.count == 2)
            let f = try #require(back.first { $0.name == "Old File" })
            #expect(f.data == (0..<1500).map { UInt8($0 % 251) })
            #expect(f.entry.parent == 2)
            // A sector dump of it is a raw disk image (Blue Chip's Baron.dsk)
            var off = 0, len = 0
            #expect(d.withUnsafeBufferPointer { diskimage_locate_raw($0.baseAddress, $0.count, &off, &len) })
            #expect(off == 0 && len == d.count)
        }
    }
}

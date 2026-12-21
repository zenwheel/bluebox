import CCore
import Foundation
import ForkStore
import Testing

struct ForkStoreTests {
    @Test func appleDoubleRoundTrip() throws {
        let dir = tempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        let path = dir.appendingPathComponent("Doc").path

        var data: [UInt8] = Array("hello\rworld".utf8)
        var rsrc = buildFork([TestResource(type: "STR ", id: 128, name: "greeting", data: [3, 0x61, 0x62, 0x63])])
        var f = mac_file()
        data.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = $0.count }
        rsrc.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
        withUnsafeMutableBytes(of: &f.finder_info) { fi in
            for (i, b) in cat(be32(fourCC("TEXT")), be32(fourCC("ttxt"))).enumerated() { fi[i] = b }
        }
        f.create_date = 3_000_000_000
        f.modify_date = 3_000_000_100
        var err = [CChar](repeating: 0, count: 256)
        #expect(appledouble_write(path, &f, &err, err.count))
        #expect(FileManager.default.fileExists(atPath: dir.appendingPathComponent("._Doc").path))

        var back = mac_file()
        #expect(appledouble_read(path, &back, &err, err.count))
        defer { mac_file_free(&back) }
        #expect(Array(UnsafeBufferPointer(start: back.data, count: back.data_len)) == data)
        #expect(Array(UnsafeBufferPointer(start: back.rsrc, count: back.rsrc_len)) == rsrc)
        #expect(mac_file_type(&back) == fourCC("TEXT"))
        #expect(mac_file_creator(&back) == fourCC("ttxt"))
        #expect(back.create_date == 3_000_000_000)
        #expect(back.modify_date == 3_000_000_100)
    }

    @Test func missingSidecarMeansEmptyResourceFork() throws {
        let dir = tempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        let path = dir.appendingPathComponent("plain.txt").path
        try Data("abc".utf8).write(to: URL(fileURLWithPath: path))
        var f = mac_file()
        var err = [CChar](repeating: 0, count: 256)
        #expect(appledouble_read(path, &f, &err, err.count))
        defer { mac_file_free(&f) }
        #expect(f.data_len == 3)
        #expect(f.rsrc_len == 0)
    }

    #if os(macOS)
    #if canImport(Darwin) // macOS's own forks (extended attributes, ..namedfork; hdiutil)
    /// No sidecar: the file's own Finder info and resource fork, as macOS
    /// keeps them for Finder copies and file sharing.
    @Test func nativeForksWithoutASidecar() throws {
        let dir = tempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        let path = dir.appendingPathComponent("Tune").path
        try Data("data".utf8).write(to: URL(fileURLWithPath: path))
        let info = cat(be32(fourCC("MooV")), be32(fourCC("TVOD"))) + [UInt8](repeating: 0, count: 24)
        let rsrc = Array("resource fork".utf8)
        #expect(setxattr(path, "com.apple.FinderInfo", info, info.count, 0, 0) == 0)
        #expect(setxattr(path, "com.apple.ResourceFork", rsrc, rsrc.count, 0, 0) == 0)
        var f = mac_file()
        var err = [CChar](repeating: 0, count: 256)
        #expect(appledouble_read(path, &f, &err, err.count))
        defer { mac_file_free(&f) }
        #expect(f.has_finder_info && mac_file_type(&f) == fourCC("MooV"))
        #expect(Array(UnsafeBufferPointer(start: f.rsrc, count: f.rsrc_len)) == rsrc)
        #expect(appledouble_has_native(path))
    }
    #endif
    #endif

    #if os(Linux)
    /// No sidecar on Linux: a Mac's Finder info and resource fork as
    /// extended attributes in the user namespace, where a copy that keeps
    /// them (rsync -X from a Mac) puts them.  Read, listed and summarized as
    /// macOS's own are; a file system without user attributes skips it.
    @Test func linuxUserXattrsWithoutASidecar() throws {
        let dir = tempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        let path = dir.appendingPathComponent("Clashing Rocks").path
        try Data("data".utf8).write(to: URL(fileURLWithPath: path))
        let info = cat(be32(fourCC("MV93")), be32(fourCC("MD93"))) + [UInt8](repeating: 0, count: 24)
        let rsrc = buildFork([TestResource(type: "CODE", id: 0, name: nil, data: [UInt8](repeating: 0x4E, count: 1500)), // ext4 keeps a block of attributes
                              TestResource(type: "STR ", id: 128, name: "hi", data: [2, 0x68, 0x69])])
        // Glibc's module leaves out sys/xattr.h: the call found by name.
        typealias SetXattr = @convention(c) (UnsafePointer<CChar>, UnsafePointer<CChar>, UnsafeRawPointer, Int, Int32) -> Int32
        let sym = try #require(dlsym(dlopen(nil, RTLD_NOW), "setxattr"))
        let setxattr = unsafeBitCast(sym, to: SetXattr.self)
        guard setxattr(path, "user.com.apple.FinderInfo", info, info.count, 0) == 0 else { return }
        #expect(setxattr(path, "user.com.apple.ResourceFork", rsrc, rsrc.count, 0) == 0)
        var f = mac_file()
        var err = [CChar](repeating: 0, count: 256)
        #expect(appledouble_read(path, &f, &err, err.count))
        defer { mac_file_free(&f) }
        #expect(f.has_finder_info && mac_file_type(&f) == fourCC("MV93") && mac_file_creator(&f) == fourCC("MD93"))
        #expect(Array(UnsafeBufferPointer(start: f.rsrc, count: f.rsrc_len)) == rsrc)
        #expect(appledouble_has_native(path))
        var s = mac_file_summary()
        #expect(appledouble_read_summary(path, true, &s))
        defer { mac_file_summary_free(&s) }
        #expect(s.has_finder_info && s.rsrc_ok && s.rsrc_len == rsrc.count)
        #expect(Array(UnsafeBufferPointer(start: s.types, count: s.ntypes)) == [fourCC("CODE"), fourCC("STR ")])
    }
    #endif

    /// Listing a library reads a file's summary: the Finder info and the
    /// types in its resource map, not the forks (a CD's worth of them).
    @Test func summaryHasTheFinderInfoAndResourceTypes() throws {
        let dir = tempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        let path = dir.appendingPathComponent("App").path
        // Past the first bytes read, so the map is read where it lies.
        var rsrc = buildFork([TestResource(type: "CODE", id: 0, name: nil, data: [UInt8](repeating: 0x4E, count: 9000)),
                              TestResource(type: "CODE", id: 1, name: nil, data: [0x4E, 0x75]),
                              TestResource(type: "STR ", id: 128, name: "hi", data: [2, 0x68, 0x69])])
        var data = [UInt8](repeating: 7, count: 100)
        var f = mac_file()
        data.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = $0.count }
        rsrc.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
        withUnsafeMutableBytes(of: &f.finder_info) { fi in
            for (i, b) in cat(be32(fourCC("APPL")), be32(fourCC("Test"))).enumerated() { fi[i] = b }
        }
        var err = [CChar](repeating: 0, count: 256)
        #expect(appledouble_write(path, &f, &err, err.count))

        var s = mac_file_summary()
        #expect(appledouble_read_summary(path, true, &s))
        defer { mac_file_summary_free(&s) }
        let info = withUnsafeBytes(of: s.finder_info) { Array($0.prefix(8)) }
        #expect(s.has_finder_info && info == cat(be32(fourCC("APPL")), be32(fourCC("Test"))))
        #expect(s.rsrc_ok && s.rsrc_len == rsrc.count)
        #expect(Array(UnsafeBufferPointer(start: s.types, count: s.ntypes)) == [fourCC("CODE"), fourCC("STR ")])

        // No sidecar (as the folder's listing says): the file's own, here none.
        var plain = mac_file_summary()
        #expect(appledouble_read_summary(path, false, &plain))
        #expect(!plain.has_finder_info && plain.rsrc_len == 0 && plain.ntypes == 0 && plain.rsrc_ok)
        mac_file_summary_free(&plain)
    }

    /// What appledouble_read refuses, the summary refuses; a damaged map
    /// is a fork without resources.
    @Test func summaryOfDamagedSidecarsAndForks() throws {
        let dir = tempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        let bad = dir.appendingPathComponent("Bad").path
        try Data("data".utf8).write(to: URL(fileURLWithPath: bad))
        try Data("not AppleDouble at all, not at all".utf8).write(to: URL(fileURLWithPath: dir.appendingPathComponent("._Bad").path))
        var s = mac_file_summary()
        var f = mac_file()
        var err = [CChar](repeating: 0, count: 256)
        #expect(!appledouble_read(bad, &f, &err, err.count))
        #expect(!appledouble_read_summary(bad, true, &s))

        // A map running past the fork's end.
        let path = dir.appendingPathComponent("Broken").path
        var rsrc = buildFork([TestResource(type: "CODE", id: 0, name: nil, data: [0, 1, 2, 3])])
        rsrc[15] &+= 40 // the map's length
        var none: [UInt8] = []
        none.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = 0 }
        rsrc.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
        #expect(appledouble_write(path, &f, &err, err.count))
        var idx = rsrc_index()
        #expect(!rsrc_parse(rsrc, rsrc.count, &idx, &err, err.count))
        #expect(appledouble_read_summary(path, true, &s))
        #expect(!s.rsrc_ok && s.ntypes == 0)
        mac_file_summary_free(&s)
    }

    /// A Disk Copy 6 image whose data fork begins like a bare volume (its
    /// first chunk stored as it is) is still taken for what it is.
    @Test func ndifImagesAreKnownByTheirChunkMap() throws {
        let dir = tempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        let path = dir.appendingPathComponent("Disk.img").path
        var data = [UInt8](repeating: 0, count: 2048)
        data[1024] = 0x42; data[1025] = 0x44                       // 'BD' at 1024
        var rsrc = buildFork([TestResource(type: "bcem", id: 128, name: "Disk", data: [UInt8](repeating: 0, count: 0x80))])
        var f = mac_file()
        data.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = $0.count }
        rsrc.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
        var err = [CChar](repeating: 0, count: 256)
        #expect(appledouble_write(path, &f, &err, err.count))
        #expect(diskimage_is_ndif(path))
        let plain = dir.appendingPathComponent("Plain.img").path
        try Data(data).write(to: URL(fileURLWithPath: plain))
        #expect(!diskimage_is_ndif(plain))
    }

    @Test func macBinaryII() throws {
        let data: [UInt8] = [1, 2, 3]
        let rsrc: [UInt8] = buildFork([TestResource(type: "abcd", id: 1, data: [9])])
        var h = [UInt8](repeating: 0, count: 128)
        let name = Array("Test App".utf8)
        h[1] = UInt8(name.count)
        for (i, b) in name.enumerated() { h[2 + i] = b }
        for (i, b) in cat(be32(fourCC("APPL")), be32(fourCC("TEST"))).enumerated() { h[65 + i] = b }
        for (i, b) in be32(UInt32(data.count)).enumerated() { h[83 + i] = b }
        for (i, b) in be32(UInt32(rsrc.count)).enumerated() { h[87 + i] = b }
        h[122] = 129
        h[123] = 129
        var crc: UInt16 = 0
        for b in h[0..<124] {
            crc ^= UInt16(b) << 8
            for _ in 0..<8 { crc = (crc & 0x8000) != 0 ? (crc << 1) ^ 0x1021 : crc << 1 }
        }
        h[124] = UInt8(crc >> 8)
        h[125] = UInt8(crc & 0xFF)
        let pad = { (n: Int) in [UInt8](repeating: 0, count: (128 - n % 128) % 128) }
        var file = cat(h, data, pad(data.count), rsrc, pad(rsrc.count))

        #expect(macbinary_detect(&file, file.count))
        var f = mac_file()
        var err = [CChar](repeating: 0, count: 256)
        #expect(macbinary_parse(&file, file.count, &f, &err, err.count))
        defer { mac_file_free(&f) }
        #expect(Array(UnsafeBufferPointer(start: f.data, count: f.data_len)) == data)
        #expect(Array(UnsafeBufferPointer(start: f.rsrc, count: f.rsrc_len)) == rsrc)
        #expect(mac_file_type(&f) == fourCC("APPL"))
    }

    @Test func macBinaryEncodeRoundTrips() {
        // A classic file (name, both forks, type/creator, flags and dates)
        // encoded as MacBinary III parses back to the same, as the drag-out
        // on Linux writes it (gtkbrowser.c).
        var data: [UInt8] = [10, 20, 30, 40, 50]
        var rsrc: [UInt8] = buildFork([TestResource(type: "STR ", id: 1, data: [0x41, 0x42])])
        var out: [UInt8] = []
        data.withUnsafeMutableBufferPointer { d in
            rsrc.withUnsafeMutableBufferPointer { r in
                var mf = mac_file()
                mf.data = d.baseAddress
                mf.data_len = d.count
                mf.rsrc = r.baseAddress
                mf.rsrc_len = r.count
                mf.has_finder_info = true
                withUnsafeMutableBytes(of: &mf.name) { $0.copyBytes(from: Array("Report".utf8)) }
                withUnsafeMutableBytes(of: &mf.finder_info) { raw in
                    for (i, b) in cat(be32(fourCC("TEXT")), be32(fourCC("ttxt"))).enumerated() { raw[i] = b }
                }
                mf.create_date = 0x1234_5678
                mf.modify_date = 0x1234_9ABC
                var len = 0
                guard let buf = macbinary_encode(&mf, &len) else { return }
                out = Array(UnsafeBufferPointer(start: buf, count: len))
                bb_host_free(buf)
            }
        }
        #expect(!out.isEmpty)
        #expect(macbinary_detect(&out, out.count))
        var f = mac_file()
        var err = [CChar](repeating: 0, count: 256)
        #expect(macbinary_parse(&out, out.count, &f, &err, err.count))
        defer { mac_file_free(&f) }
        #expect(Array(UnsafeBufferPointer(start: f.data, count: f.data_len)) == data)
        #expect(Array(UnsafeBufferPointer(start: f.rsrc, count: f.rsrc_len)) == rsrc)
        #expect(mac_file_type(&f) == fourCC("TEXT"))
        #expect(mac_file_creator(&f) == fourCC("ttxt"))
        #expect(f.create_date == 0x1234_5678 && f.modify_date == 0x1234_9ABC)
        #expect(withUnsafeBytes(of: f.name) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) } == "Report")
    }

    @Test func resourceForkParse() throws {
        var fork = buildFork([
            TestResource(type: "STR ", id: 1, name: "one", attrs: 0x20, data: [1, 0x41]),
            TestResource(type: "CODE", id: 0, data: [0, 0, 0, 0x20]),
            TestResource(type: "STR ", id: -2, data: []),
        ])
        var idx = rsrc_index()
        var err = [CChar](repeating: 0, count: 256)
        #expect(rsrc_parse(&fork, fork.count, &idx, &err, err.count))
        defer { rsrc_index_free(&idx) }
        #expect(idx.count == 3)
        let entries = (0..<idx.count).map { idx.entries[$0] }
        #expect(entries.filter { $0.type == fourCC("STR ") }.map(\.id).sorted() == [-2, 1])
        let one = entries.first { $0.id == 1 }!
        #expect(one.attrs == 0x20)
        #expect(one.data_len == 2)
    }

    @Test func truncatedForkIsRejected() {
        var fork = buildFork([TestResource(type: "STR ", id: 1, data: [1, 2, 3])])
        fork.removeLast(10)
        var idx = rsrc_index()
        var err = [CChar](repeating: 0, count: 256)
        #expect(!rsrc_parse(&fork, fork.count, &idx, &err, err.count))
    }

    @Test func dcmp0Codes() throws {
        // literal(4), fixed table[0] (00 00), stored literal "XY", back-reference
        // to it, repeat 'A' x3, end.  Odd decompressed size drops the last byte.
        let body = cat([0x02], Array("ABCD".utf8), [0x4B], [0x11], Array("XY".utf8), [0x23],
                       [0xFE, 0x02, 0x41, 0x02], [0xFF])
        let expected = cat(Array("ABCD".utf8), [0, 0], Array("XYXY".utf8), Array("AAA".utf8))
        var res = dcmp0Resource(decompressedSize: expected.count, body: body)
        #expect(rsrc_is_compressed(&res, res.count))
        #expect(rsrc_decompressed_size(&res, res.count) == UInt32(expected.count))
        var out: UnsafeMutablePointer<UInt8>?
        var outLen = 0
        var err = [CChar](repeating: 0, count: 256)
        #expect(rsrc_decompress(&res, res.count, &out, &outLen, &err, err.count))
        defer { bb_free(out) }
        #expect(Array(UnsafeBufferPointer(start: out, count: outLen)) == expected)
    }

    @Test func dcmp0JumpTable() throws {
        // Literal first address (00 00), then FE 00: segment 1, one more entry at 0x0010.
        let body = cat([0x01, 0x00, 0x00], [0xFE, 0x00, 0x01, 0x01, 0x10], [0xFF])
        let entry = { (addr: Int) -> [UInt8] in cat(be16(addr), [0x3F, 0x3C, 0x00, 0x01, 0xA9, 0xF0]) }
        let expected = cat(entry(0), entry(0x10))
        var res = dcmp0Resource(decompressedSize: expected.count, body: body)
        var out: UnsafeMutablePointer<UInt8>?
        var outLen = 0
        var err = [CChar](repeating: 0, count: 256)
        #expect(rsrc_decompress(&res, res.count, &out, &outLen, &err, err.count))
        defer { bb_free(out) }
        #expect(Array(UnsafeBufferPointer(start: out, count: outLen)) == expected)
    }

    @Test func dcmp2DefaultTableUntagged() throws {
        // Untagged, default table: each byte indexes a 2-byte entry.
        // Entries 0..2 are 00 00, 00 08, 4E BA.
        var res = cat([0xA8, 0x9F, 0x65, 0x72], be16(0x12), be16(0x0901), be32(6),
                      be16(2), [0, 0, 0, 0], [0, 1, 2])
        var out: UnsafeMutablePointer<UInt8>?
        var outLen = 0
        var err = [CChar](repeating: 0, count: 256)
        #expect(rsrc_decompress(&res, res.count, &out, &outLen, &err, err.count))
        defer { bb_free(out) }
        #expect(Array(UnsafeBufferPointer(start: out, count: outLen)) == [0, 0, 0, 8, 0x4E, 0xBA])
    }

    /// Decompresses `res`, nil if it is refused.
    func decompressed(_ res: [UInt8]) -> [UInt8]? {
        var res = res
        var out: UnsafeMutablePointer<UInt8>?
        var outLen = 0
        var err = [CChar](repeating: 0, count: 256)
        guard rsrc_decompress(&res, res.count, &out, &outLen, &err, err.count) else { return nil }
        defer { bb_free(out) }
        return Array(UnsafeBufferPointer(start: out, count: outLen))
    }

    func words(_ w: [Int]) -> [UInt8] { w.flatMap { be16($0) } }

    @Test func dcmp0EntryVectors() {
        // FE 01: BSR.W to one routine (8 bytes further back each time), then
        // JMP d16(A5).  Step 0: each A5 offset is given (0x2122 as a
        // two-byte varint, E1 22); step 8: they follow on.
        let given = cat([0xFE, 0x01, 0x16, 0x00, 0x02, 0x22, 0x6A, 0xE1, 0x22], [0xFF])
        let givenOut = words([0x6100, 0x0016, 0x4EED, 0x0022, 0x6100, 0x000E, 0x4EED, 0x006A,
                              0x6100, 0x0006, 0x4EED, 0x2122])
        #expect(decompressed(dcmp0Resource(decompressedSize: givenOut.count, body: given)) == givenOut)
        let stepped = cat([0xFE, 0x01, 0x0E, 0x08, 0x01, 0x2A], [0xFF])
        let steppedOut = words([0x6100, 0x000E, 0x4EED, 0x002A, 0x6100, 0x0006, 0x4EED, 0x0032])
        #expect(decompressed(dcmp0Resource(decompressedSize: steppedOut.count, body: stepped)) == steppedOut)
    }

    @Test func dcmp0VarintDeltaWordsLongLiteralsAndUnknownKinds() {
        // FE 05: words with variable-length deltas (+0x200, then -3 as BF FD).
        let deltas = cat([0xFE, 0x05, 0xD0, 0x00, 0x02, 0xC2, 0x00, 0xBF, 0xFD], [0xFF])
        #expect(decompressed(dcmp0Resource(decompressedSize: 6, body: deltas)) == words([0x1000, 0x1200, 0x11FD]))
        // 00 takes a variable-length word count: C0 80 is 128 words.
        let bytes = (0..<256).map { UInt8($0) }
        #expect(decompressed(dcmp0Resource(decompressedSize: 256, body: cat([0x00, 0xC0, 0x80], bytes, [0xFF]))) == bytes)
        // An extended kind Apple's decompressor doesn't know is passed over.
        #expect(decompressed(dcmp0Resource(decompressedSize: 2, body: [0xFE, 0x07, 0x4B, 0xFF])) == [0, 0])
    }

    @Test func dcmp0RunsIntoTheExpansionBuffer() {
        // Eight words of 0x1234 for a 10-byte resource: six bytes over, which
        // a header with an expansion buffer of 8 (byte 13) allows and one of
        // 4 doesn't.
        let body: [UInt8] = [0xFE, 0x03, 0xD2, 0x34, 0x07, 0xFF]
        func res(_ expansion: UInt8) -> [UInt8] {
            var r = dcmp0Resource(decompressedSize: 10, body: body)
            r[13] = expansion
            return r
        }
        #expect(decompressed(res(8)) == words([0x1234, 0x1234, 0x1234, 0x1234, 0x1234]))
        #expect(decompressed(res(4)) == nil)
    }

    @Test func dcmp1LongBackReferencesAndExtendedCodes() {
        func dcmp1Resource(_ size: Int, _ body: [UInt8]) -> [UInt8] {
            cat([0xA8, 0x9F, 0x65, 0x72], be16(0x12), be16(0x0801), be32(UInt32(size)),
                [0x00, 0x00], be16(1), be16(0), body)
        }
        // 0x1B1 one-byte stored literals, then D3 00 (literal 0x1B0), D4 01 00
        // (0xB0 + 0x100, the same) and D2 05 (literal 0xB5).
        let lits = (0...0x1B0).map { UInt8($0 & 0xFF) }
        let refs = cat(lits.flatMap { [0x10, $0] }, [0xD3, 0x00, 0xD4, 0x01, 0x00, 0xD2, 0x05], [0xFF])
        #expect(decompressed(dcmp1Resource(lits.count + 3, refs)) == cat(lits, [0xB0, 0xB0, 0xB5]))
        // D0 takes a variable-length byte count (C0 90: 144); FE 01 as in dcmp 0.
        let bytes = (0..<144).map { UInt8($0) }
        let body = cat([0xD0, 0xC0, 0x90], bytes, [0xFE, 0x01, 0x0E, 0x08, 0x01, 0x2A], [0xFF])
        let expected = cat(bytes, words([0x6100, 0x000E, 0x4EED, 0x002A, 0x6100, 0x0006, 0x4EED, 0x0032]))
        #expect(decompressed(dcmp1Resource(expected.count, body)) == expected)
    }

    @Test func dcmp2TaggedLastGroupAndOddByte() {
        // Tagged, default table, three words and an odd byte: the tag's
        // bits past the third are not looked at, so 77 is the last byte,
        // not a table index.
        let res = cat([0xA8, 0x9F, 0x65, 0x72], be16(0x12), be16(0x0901), be32(7),
                      be16(2), [0, 0, 0, 0x02], [0xA8, 0x02, 0xAB, 0xCD, 0x01, 0x77])
        #expect(decompressed(res) == [0x4E, 0xBA, 0xAB, 0xCD, 0x00, 0x08, 0x77])
    }

    /// A type 9 header for dcmp `id`, header length word `hdrLen`, then `body`.
    func dcmp9Resource(id: Int, hdrLen: Int = 0x12, size: Int, body: [UInt8]) -> [UInt8] {
        cat([0xA8, 0x9F, 0x65, 0x72], be16(hdrLen), be16(0x0901), be32(UInt32(size)), be16(id), [0, 0, 0, 0], body)
    }

    func bitString(_ bits: String) -> [UInt8] {
        let digits = bits.filter { $0 == "0" || $0 == "1" }
        var out = [UInt8]()
        var i = digits.startIndex
        while i < digits.endIndex {
            let j = digits.index(i, offsetBy: 8, limitedBy: digits.endIndex) ?? digits.endIndex
            var chunk = String(digits[i..<j])
            while chunk.count < 8 { chunk += "0" }
            out.append(UInt8(chunk, radix: 2)!)
            i = j
        }
        return out
    }

    @Test func dcmp3LiteralsAndMatches() throws {
        // A literal, a match (min length 3 after a short literal run), a run of
        // 3 literals, a match through the mid distance form, and a match
        // through the position-sized tail form.
        let bits = """
            0 0  0 01000001
            0 0  0
            0 0  1 01  01100010 01100011 01100100
            1 0 0  1 0 10
            0 1  1 1 0
            """
        var res = dcmp9Resource(id: 3, size: 15, body: bitString(bits))
        #expect(rsrc_is_compressed(&res, res.count))
        var out: UnsafeMutablePointer<UInt8>?
        var outLen = 0
        var err = [CChar](repeating: 0, count: 256)
        #expect(rsrc_decompress(&res, res.count, &out, &outLen, &err, err.count))
        defer { bb_free(out) }
        #expect(Array(UnsafeBufferPointer(start: out, count: outLen)) == Array("AAAAbcdAbcdAAAA".utf8))
    }

    @Test func dcmp3TruncatedAndOverlongStreamsAreRejected() {
        var out: UnsafeMutablePointer<UInt8>?
        var outLen = 0
        var err = [CChar](repeating: 0, count: 256)
        // Wants 15 bytes, has one literal.
        var short = dcmp9Resource(id: 3, size: 15, body: bitString("0 0 0 01000001"))
        #expect(!rsrc_decompress(&short, short.count, &out, &outLen, &err, err.count))
        // A match reaching back before the start of the output.
        var back = dcmp9Resource(id: 3, size: 6, body: bitString("0 0 0 01000001  0 0  1 1 0 0000"))
        #expect(!rsrc_decompress(&back, back.count, &out, &outLen, &err, err.count))
    }

    @Test func compressedHeaderLengthWordMayBeZero() {
        // Some compressors (with their own dcmp ids) left the header length 0.
        var res = dcmp9Resource(id: 2, hdrLen: 0, size: 6, body: [0, 1, 2])
        #expect(rsrc_is_compressed(&res, res.count))
        var out: UnsafeMutablePointer<UInt8>?
        var outLen = 0
        var err = [CChar](repeating: 0, count: 256)
        #expect(rsrc_decompress(&res, res.count, &out, &outLen, &err, err.count))
        defer { bb_free(out) }
        #expect(Array(UnsafeBufferPointer(start: out, count: outLen)) == [0, 0, 0, 8, 0x4E, 0xBA])
    }

    @Test func corruptCompressedDataIsRejected() {
        var res = dcmp0Resource(decompressedSize: 100, body: [0x02, 0x41])
        var out: UnsafeMutablePointer<UInt8>?
        var outLen = 0
        var err = [CChar](repeating: 0, count: 256)
        #expect(!rsrc_decompress(&res, res.count, &out, &outLen, &err, err.count))
    }

    @Test func dcmp0EndMarkerBeforeDeclaredSizeIsRejected() {
        // A dcmp 0 stream that reaches its end marker (0xFF) having produced
        // fewer bytes than the header declares is damaged, not short-and-
        // zero-padded: a sound 'CODE' 0 fills its jump table to exactly the
        // declared size.  This is how the Resource Manager flags a bit-rotten
        // System 7 compressed resource (a disk-image copy with bad sectors)
        // rather than feed the program a half-built jump table.
        var res = dcmp0Resource(decompressedSize: 100,
                                body: cat([0x02], Array("ABCD".utf8), [0xFF]))
        var out: UnsafeMutablePointer<UInt8>?
        var outLen = 0
        var err = [CChar](repeating: 0, count: 256)
        #expect(!rsrc_decompress(&res, res.count, &out, &outLen, &err, err.count))
    }

    @Test func adcLiteralsAndBackReferences() {
        // literal "abc"; two-byte code: copy 6 from distance 3; three-byte code:
        // copy 5 from distance 1 (overlapping run of the last byte).
        let input: [UInt8] = [0x82, 0x61, 0x62, 0x63,  // literal, 3 bytes
                              0x0C, 0x02,              // len ((0x0C>>2)&0xF)+3 = 6, dist 2+1 = 3
                              0x41, 0x00, 0x00]        // len (1)+4 = 5, dist 0+1 = 1
        var out = [UInt8](repeating: 0, count: 64)
        let n = adc_decompress(input, input.count, &out, out.count)
        #expect(n == 14)
        #expect(Array(out[0..<14]) == Array("abcabcabcccccc".utf8))
    }

    @Test func adcRejectsReferencesBeforeTheStart() {
        let input: [UInt8] = [0x0C, 0x05]
        var out = [UInt8](repeating: 0, count: 16)
        #expect(adc_decompress(input, input.count, &out, out.count) == -1)
    }

    #if os(macOS)
    #if canImport(Darwin) // macOS's own forks (extended attributes, ..namedfork; hdiutil)
    /// An HFS+ volume made by macOS (hdiutil) read by our own reader: a
    /// file's data and resource forks and Finder info, a folder, and a name
    /// macOS stores decomposed ("Café") coming out as one MacRoman é.
    @Test func hfsPlusVolume() throws {
        let dir = tempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        let src = dir.appendingPathComponent("src")
        let folder = src.appendingPathComponent("Folder")
        try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        let file = folder.appendingPathComponent("Café")
        try Data("data fork".utf8).write(to: file)
        try Data("resource fork".utf8).write(to: URL(fileURLWithPath: file.path + "/..namedfork/rsrc"))
        var info = [UInt8](repeating: 0, count: 32)
        info.replaceSubrange(0..<8, with: Array("TEXTttxt".utf8))
        #expect(setxattr(file.path, "com.apple.FinderInfo", info, 32, 0, 0) == 0)
        let image = dir.appendingPathComponent("vol.cdr").path
        let p = Process()
        p.executableURL = URL(fileURLWithPath: "/usr/bin/hdiutil")
        p.arguments = ["create", "-quiet", "-fs", "HFS+", "-layout", "NONE", "-volname", "Plus", "-format", "UDTO",
                       "-srcfolder", src.path, image]
        try p.run()
        p.waitUntilExit()
        guard p.terminationStatus == 0 else { return } // no hdiutil here: nothing to test
        var bytes = [UInt8](try Data(contentsOf: URL(fileURLWithPath: image)))
        var err = [CChar](repeating: 0, count: 256)
        let v = try #require(bytes.withUnsafeMutableBufferPointer { hfs_open($0.baseAddress, $0.count, &err, err.count) })
        defer { hfs_close(v) }
        var entries: UnsafeMutablePointer<hfs_entry>?
        var count = 0
        #expect(hfs_list(v, &entries, &count, &err, err.count))
        defer { bb_free(entries) }
        let all = Array(UnsafeBufferPointer(start: entries, count: count))
        func name(_ e: hfs_entry) -> [UInt8] {
            var e = e
            return withUnsafeBytes(of: &e.name) { Array($0[1..<(1 + Int($0[0]))]) }
        }
        let volName = hfs_volume_name(v)!
        #expect(Array(UnsafeBufferPointer(start: volName + 1, count: Int(volName[0]))) == Array("Plus".utf8))
        let dirEntry = try #require(all.first { $0.is_dir && name($0) == Array("Folder".utf8) })
        let cafe: [UInt8] = Array("Caf".utf8) + [0x8E] // é in MacRoman
        var fileEntry = try #require(all.first { !$0.is_dir && name($0) == cafe })
        #expect(fileEntry.parent == dirEntry.cnid)
        let type = withUnsafeBytes(of: &fileEntry.finder_info) { Array($0[0..<8]) }
        #expect(type == Array("TEXTttxt".utf8))
        var data: UnsafeMutablePointer<UInt8>?, rsrc: UnsafeMutablePointer<UInt8>?
        var dlen = 0, rlen = 0
        #expect(hfs_read_fork(v, &fileEntry, false, &data, &dlen, &err, err.count))
        #expect(hfs_read_fork(v, &fileEntry, true, &rsrc, &rlen, &err, err.count))
        defer { bb_free(data); bb_free(rsrc) }
        #expect(Array(UnsafeBufferPointer(start: data, count: dlen)) == Array("data fork".utf8))
        #expect(Array(UnsafeBufferPointer(start: rsrc, count: rlen)) == Array("resource fork".utf8))
    }
    #endif
    #endif
}

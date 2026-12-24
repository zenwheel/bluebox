// Recovering encrypted archives and disk images (Decrypt.swift, and
// ForkStore's MD5/RC4 and the ShrinkWrap NDIF key search).
//
// The archive formats (StuffIt, Compact Pro) are recovered through unar, and
// no encrypted sample is in the corpus, so those tests cover the format
// detection, the AES refusal and the candidate generator.  ShrinkWrap's
// 40-bit RC4 is tested end to end against a synthetic encrypted image built
// here with ForkStore's own HFS writer, which also exercises the parallel key
// search.

import CCore
import ForkStore
import Foundation
import Testing
@testable import BlueBoxShell

// MARK: - MD5 and RC4 against the published vectors

@Suite struct CryptoPrimitives {
    func md5Hex(_ s: String) -> String {
        var msg = Array(s.utf8)
        var digest = [UInt8](repeating: 0, count: 16)
        md5(&msg, msg.count, &digest)
        return digest.map { String(format: "%02x", $0) }.joined()
    }

    @Test func md5RFC1321Vectors() {
        #expect(md5Hex("") == "d41d8cd98f00b204e9800998ecf8427e")
        #expect(md5Hex("abc") == "900150983cd24fb0d6963f7d28e17f72")
        #expect(md5Hex("message digest") == "f96b697d7cb7938d525a2f31aaf161d0")
        #expect(md5Hex("abcdefghijklmnopqrstuvwxyz") == "c3fcd3d76192e4007dfb496cca67e13b")
    }

    @Test func md5SpansBlockBoundary() {
        // 80 digits: the message + padding + length run to two 64-byte blocks
        // (the RFC 1321 "80-digit" test vector).
        let s = String(repeating: "1234567890", count: 8)
        #expect(md5Hex(s) == "57edf4a22be3c955ac49da2e2107b67a")
    }

    /// RC4 keystream over zeroes is the keystream itself; checked against the
    /// classic "Key"/"Secret" test vectors.
    func rc4Hex(key: [UInt8], _ data: [UInt8]) -> String {
        var st = rc4_state()
        var k = key
        rc4_init(&st, &k, k.count)
        var d = data
        rc4_crypt(&st, &d, d.count)
        return d.map { String(format: "%02x", $0) }.joined()
    }

    @Test func rc4TestVectors() {
        // Key "Key", plaintext "Plaintext" -> BBF316E8D940AF0AD3
        #expect(rc4Hex(key: Array("Key".utf8), Array("Plaintext".utf8)) == "bbf316e8d940af0ad3")
        // Key "Wiki", plaintext "pedia" -> 1021BF0420
        #expect(rc4Hex(key: Array("Wiki".utf8), Array("pedia".utf8)) == "1021bf0420")
    }

    @Test func the40BitKeyIsTheFirstFiveMD5Bytes() {
        var key = [UInt8](repeating: 0, count: 5)
        diskimage_ndif_key("swordfish", &key)
        var msg = Array("swordfish".utf8)
        var digest = [UInt8](repeating: 0, count: 16)
        md5(&msg, msg.count, &digest)
        #expect(Array(key) == Array(digest.prefix(5)))
    }
}

// MARK: - A synthetic encrypted ShrinkWrap (NDIF) image

/// Build a tiny HFS volume, then wrap it as a one-chunk NDIF image whose data
/// is RC4-encrypted with `key` and whose 'bcem' resource marks it encrypted.
/// Returns the resource fork and the (encrypted) data fork.
func encryptedNDIF(key: [UInt8]) -> (data: [UInt8], rsrc: [UInt8], plain: [UInt8])? {
    // An empty 800K HFS volume.
    var params = hfs_build_params()
    withUnsafeMutableBytes(of: &params.name) { raw in
        let n = Array("Secret".utf8)
        raw[0] = UInt8(n.count)
        for (i, b) in n.enumerated() { raw[i + 1] = b }
    }
    params.size = 800 * 1024
    var out: UnsafeMutablePointer<UInt8>?
    var err = [CChar](repeating: 0, count: 256)
    guard hfs_build(&params, nil, 0, &out, &err, err.count), let out else { return nil }
    defer { bb_free(out) }
    let plain = Array(UnsafeBufferPointer(start: out, count: 800 * 1024))

    // RC4-encrypt the whole volume (one stored chunk, keystream from zero).
    var data = plain
    var st = rc4_state()
    var k = key
    rc4_init(&st, &k, k.count)
    rc4_crypt(&st, &data, data.count)

    // A 'bcem' resource: sectors at 0x44, the encrypted flag at 0x74, the
    // chunk count at 0x7C, then one stored chunk covering the volume.
    var bcem = [UInt8](repeating: 0, count: 0x8C)
    let sectors = UInt32(plain.count / 512)
    func put32(_ at: Int, _ v: UInt32) { for i in 0..<4 { bcem[at + i] = UInt8(v >> (24 - 8 * i) & 0xFF) } }
    put32(0x44, sectors)
    put32(0x74, 1)                     // encrypted
    put32(0x7C, 1)                     // one chunk
    put32(0x80, 0x02)                  // start 0, type 0x02 (stored)
    put32(0x84, 0)                     // offset 0 in the data fork
    put32(0x88, UInt32(data.count))    // its compressed length
    var rsrc: UnsafeMutablePointer<UInt8>?
    var rlen = 0
    let built = bcem.withUnsafeBufferPointer { buf -> Bool in
        var spec = rsrc_spec(type: 0x6263656D, id: 128, name: nil, attrs: 0, data: buf.baseAddress,
                             len: UInt32(bcem.count), name_len: 0)
        return rsrc_build(&spec, 1, &rsrc, &rlen)
    }
    guard built, let rsrc else { return nil }
    defer { bb_free(rsrc) }
    return (data, Array(UnsafeBufferPointer(start: rsrc, count: rlen)), plain)
}

/// Run a closure with a mac_file pointing at the given forks.
func withMacFile<T>(data: [UInt8], rsrc: [UInt8], _ body: (inout mac_file) -> T) -> T {
    var d = data, r = rsrc
    return d.withUnsafeMutableBufferPointer { db in
        r.withUnsafeMutableBufferPointer { rb in
            var f = mac_file()
            f.data = db.baseAddress
            f.data_len = db.count
            f.rsrc = rb.baseAddress
            f.rsrc_len = rb.count
            return body(&f)
        }
    }
}

@Suite struct ShrinkWrapImage {
    @Test func aPasswordDerivedKeyDecryptsTheImage() throws {
        // The key an actual password gives, used both to encrypt and decrypt.
        var key = [UInt8](repeating: 0, count: 5)
        diskimage_ndif_key("dolphin", &key)
        let img = try #require(encryptedNDIF(key: Array(key)))
        withMacFile(data: img.data, rsrc: img.rsrc) { f in
            #expect(diskimage_ndif_encrypted(&f))
            var vol: UnsafeMutablePointer<UInt8>?
            var vlen = 0
            var err = [CChar](repeating: 0, count: 256)
            var k = Array(key)
            #expect(diskimage_decode_key(&f, &k, &vol, &vlen, &err, err.count))
            defer { bb_free(vol) }
            let got = Array(UnsafeBufferPointer(start: vol, count: vlen))
            // The decoded volume is the original (its first 0x600 bytes, the
            // boot blocks and MDB, are enough to be sure).
            #expect(Array(got.prefix(0x600)) == Array(img.plain.prefix(0x600)))
            // It opens as an HFS volume.
            let hv = hfs_open(vol, vlen, &err, err.count)
            #expect(hv != nil)
            if let hv { hfs_close(hv) }
        }
    }

    @Test func theWrongPasswordFails() throws {
        var key = [UInt8](repeating: 0, count: 5)
        diskimage_ndif_key("dolphin", &key)
        let img = try #require(encryptedNDIF(key: Array(key)))
        withMacFile(data: img.data, rsrc: img.rsrc) { f in
            var vol: UnsafeMutablePointer<UInt8>?
            var vlen = 0
            var err = [CChar](repeating: 0, count: 256)
            var wrong = [UInt8](repeating: 0, count: 5)
            diskimage_ndif_key("whale", &wrong)
            #expect(!diskimage_decode_key(&f, &wrong, &vol, &vlen, &err, err.count))
            #expect(vol == nil)
        }
    }

    @Test func theKeySearchFindsAKeyInRange() throws {
        // A low-valued key so a tiny bounded search reaches it: counter 7 ->
        // key bytes {7,0,0,0,0} (little-endian).
        let key: [UInt8] = [7, 0, 0, 0, 0]
        let img = try #require(encryptedNDIF(key: key))
        withMacFile(data: img.data, rsrc: img.rsrc) { f in
            var params = diskimage_brute()
            params.max_keys = 1024 // far below 2^40: the test must not run the whole space
            params.threads = 2
            var found = [UInt8](repeating: 0, count: 5)
            var vol: UnsafeMutablePointer<UInt8>?
            var vlen = 0
            var err = [CChar](repeating: 0, count: 256)
            let r = diskimage_bruteforce_ndif(&f, &params, &found, &vol, &vlen, &err, err.count)
            defer { bb_free(vol) }
            #expect(r == 1)
            #expect(Array(found) == key)
            #expect(vlen == img.plain.count)
        }
    }

    @Test func theKeySearchScansPastCheapFilterFalsePositives() throws {
        // A key well into the space, found across several threads: the search
        // must scan the whole span, so a cheap-filter false positive (which a
        // weak filter would hit before this counter) does not stop it short.
        let counter: UInt64 = 40_000
        var key = [UInt8](repeating: 0, count: 5)
        for i in 0..<5 { key[i] = UInt8(counter >> (8 * UInt64(i)) & 0xFF) }
        let img = try #require(encryptedNDIF(key: key))
        withMacFile(data: img.data, rsrc: img.rsrc) { f in
            var params = diskimage_brute()
            params.max_keys = 200_000
            params.threads = 4
            var found = [UInt8](repeating: 0, count: 5)
            var vol: UnsafeMutablePointer<UInt8>?
            var vlen = 0
            var err = [CChar](repeating: 0, count: 256)
            let r = diskimage_bruteforce_ndif(&f, &params, &found, &vol, &vlen, &err, err.count)
            defer { bb_free(vol) }
            #expect(r == 1)
            #expect(Array(found) == key)
        }
    }

    @Test func theGPUFilterMatchesWhenAvailable() throws {
        // Where a GPU is present, its cheap filter must flag the real key and
        // nothing when it is out of range (the end-to-end search tests above
        // already run on the GPU here, since it is chosen automatically).
        guard diskcrypt_gpu_available() else { return } // no GPU: the CPU path covers it
        let counter: UInt64 = 12345
        var key = [UInt8](repeating: 0, count: 5)
        for i in 0..<5 { key[i] = UInt8(counter >> (8 * UInt64(i)) & 0xFF) }
        let img = try #require(encryptedNDIF(key: key))
        // One stored chunk at volume 0: the MDB probe is the keystream at 0x400.
        var probe = Array(img.data[0x400..<(0x400 + 0x30)])
        var out = [UInt8](repeating: 0, count: 16 * 5)
        let hit = diskcrypt_gpu_search(&probe, 0x30, 0x400, 0, 20000, &out, 16)
        #expect(hit >= 1)
        #expect(Array(out[0..<5]) == key)
        let miss = diskcrypt_gpu_search(&probe, 0x30, 0x400, 20000, 20000, &out, 16)
        #expect(miss == 0)
    }

    @Test func theKeySearchStopsAtItsBound() throws {
        // A key outside the bound is not found (0 returned, not a false hit).
        let key: [UInt8] = [200, 0, 0, 0, 0] // counter 200
        let img = try #require(encryptedNDIF(key: key))
        withMacFile(data: img.data, rsrc: img.rsrc) { f in
            var params = diskimage_brute()
            params.max_keys = 32 // stops well before counter 200
            params.threads = 1
            var found = [UInt8](repeating: 0, count: 5)
            var vol: UnsafeMutablePointer<UInt8>?
            var vlen = 0
            var err = [CChar](repeating: 0, count: 256)
            let r = diskimage_bruteforce_ndif(&f, &params, &found, &vol, &vlen, &err, err.count)
            defer { bb_free(vol) }
            #expect(r == 0)
            #expect(vol == nil)
        }
    }
}

// MARK: - Archive format detection and the candidate generator

@Suite struct ArchiveEncryption {
    @Test func stuffItXIsDetectedAndNeverSearched() {
        // The .sitx magic alone, so AES is refused even without lsar.
        let dir = NSTemporaryDirectory() + "bb-sitx-\(UUID().uuidString)"
        try? FileManager.default.createDirectory(atPath: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(atPath: dir) }
        let path = dir + "/Archive.sitx"
        var bytes = Array("StuffIt!".utf8) + [0xA1, 0x0A]
        bytes += [UInt8](repeating: 0, count: 64)
        _ = FileManager.default.createFile(atPath: path, contents: Data(bytes))
        #expect(archiveEncryption(path) == .stuffItX)
        #expect(!EncryptedKind.stuffItX.searchable)
    }

    @Test func weakKindsAreSearchable() {
        #expect(EncryptedKind.compactPro.searchable)
        #expect(EncryptedKind.stuffItClassic.searchable)
        #expect(EncryptedKind.ndifImage.searchable)
        #expect(!EncryptedKind.none.searchable)
    }

    @Test func candidatesAreCommonFirstThenPinsThenShort() {
        let c = passwordCandidates(limit: 200)
        #expect(c.count == 200)
        #expect(c.first == "password")
        #expect(c.contains("42"))       // a numeric PIN, after the dictionary
        #expect(c.contains("letmein"))  // a dictionary word
        // No duplicates.
        #expect(Set(c).count == c.count)
        // A larger bound reaches short lowercase strings.
        let big = passwordCandidates(limit: 2_000_000)
        #expect(big.contains("abcd"))
    }

    // MARK: - A synthetic Compact Pro archive, verified natively

    /// Build a one-member Compact Pro archive the way compactpro.c reads it:
    /// an encrypted member whose resource fork is stored literally (RLE as
    /// identity) and whose data fork is a short run, CRC-32 over the expanded
    /// forks, the stored bytes RC4'd by the password.  `encrypted: false`
    /// leaves the member in the clear; `lzh: true` marks the forks as LZH
    /// (which the native reader does not model).
    func compactProArchive(password: String, encrypted: Bool = true, lzh: Bool = false) -> [UInt8] {
        func be16(_ v: Int) -> [UInt8] { [UInt8(v >> 8 & 0xFF), UInt8(v & 0xFF)] }
        func be32(_ v: UInt32) -> [UInt8] { (0..<4).map { UInt8(v >> (24 - 8 * UInt32($0)) & 0xFF) } }

        let rsrcExp = Array("Hello, Compact Pro!".utf8)   // no 0x81 byte: RLE is identity
        let dataExp = [UInt8](repeating: 0x41, count: 5)
        let rsrcComp = rsrcExp
        let dataComp: [UInt8] = [0x41, 0x81, 0x05]        // a run: 0x41 repeated to five

        var crc = CPT_CRC_INIT
        crc = rsrcExp.withUnsafeBufferPointer { cpt_crc32(crc, $0.baseAddress, $0.count) }
        crc = dataExp.withUnsafeBufferPointer { cpt_crc32(crc, $0.baseAddress, $0.count) }

        var payload = rsrcComp + dataComp
        if encrypted {
            var st = rc4_state()
            var key = Array(password.utf8)
            rc4_init(&st, &key, key.count)
            payload.withUnsafeMutableBufferPointer { rc4_crypt(&st, $0.baseAddress, $0.count) }
        }

        let filepos = 8                                   // right after the header
        var flags = 0
        if encrypted { flags |= 1 }
        if lzh { flags |= 2 | 4 }
        var rec: [UInt8] = [1]                            // volume
        rec += be32(UInt32(filepos))                      // filepos
        rec += Array("TEXTttxt".utf8)                     // type, creator
        rec += be32(0) + be32(0)                          // ctime, mtime
        rec += be16(0)                                    // Finder flags
        rec += be32(crc)                                  // CRC-32 over the expanded forks
        rec += be16(flags)
        rec += be32(UInt32(rsrcExp.count)) + be32(UInt32(dataExp.count))
        rec += be32(UInt32(rsrcComp.count)) + be32(UInt32(dataComp.count))

        let name = Array("File".utf8)
        let entry: [UInt8] = [UInt8(name.count)] + name + rec
        var catalog: [UInt8] = be32(0)                    // catalog CRC (the reader doesn't recheck it)
        catalog += be16(1)                                // one entry
        catalog += [0]                                    // no comment
        catalog += entry

        let catalogOffset = filepos + payload.count
        var bytes: [UInt8] = [1, 1, 0x5A, 0x5A] + be32(UInt32(catalogOffset))
        bytes += payload
        bytes += catalog
        return bytes
    }

    func verifyCPT(_ bytes: [UInt8], _ password: String) -> Int32 {
        bytes.withUnsafeBufferPointer { cpt_verify_password($0.baseAddress, $0.count, password) }
    }

    @Test func compactProCRC32MatchesTheJAMCRCVector() {
        // CRC-32/JAMCRC check value for "123456789".
        let msg = Array("123456789".utf8)
        let c = msg.withUnsafeBufferPointer { cpt_crc32(CPT_CRC_INIT, $0.baseAddress, $0.count) }
        #expect(c == 0x340B_C6D9)
    }

    @Test func compactProCatalogIsRead() {
        let bytes = compactProArchive(password: "letmein")
        var info = cpt_info()
        let ok = bytes.withUnsafeBufferPointer { cpt_parse($0.baseAddress, $0.count, &info) }
        #expect(ok && info.is_compactpro && info.entries == 1 && info.encrypted == 1)
    }

    @Test func compactProVerifiesOnlyTheRightPassword() {
        let bytes = compactProArchive(password: "letmein")
        #expect(verifyCPT(bytes, "letmein") == 1)   // the archive's own CRC checks out
        #expect(verifyCPT(bytes, "wrong") == 0)
        #expect(verifyCPT(bytes, "") == 0)
    }

    @Test func compactProWithNoEncryptedMemberCantBeTested() {
        let bytes = compactProArchive(password: "letmein", encrypted: false)
        #expect(verifyCPT(bytes, "letmein") == -1) // nothing encrypted to check against
    }

    @Test func compactProLZHMemberCantBeVerified() {
        // Encrypted but LZH-coded: the native reader can't expand it, so it
        // reports "can't tell" rather than a false result.
        let bytes = compactProArchive(password: "letmein", lzh: true)
        #expect(verifyCPT(bytes, "letmein") == -1)
    }

    @Test func compactProIsDetectedAsEncryptedFromAFile() {
        // lsar never flags Compact Pro encryption; the native reader does.
        let dir = NSTemporaryDirectory() + "bb-cpt-\(UUID().uuidString)"
        try? FileManager.default.createDirectory(atPath: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(atPath: dir) }
        let path = dir + "/Archive.cpt"
        _ = FileManager.default.createFile(atPath: path, contents: Data(compactProArchive(password: "letmein")))
        #expect(encryptedKind(path) == .compactPro)
        #expect(EncryptedKind.compactPro.searchable)
    }

    @Test func compactProBruteForceFindsThePasswordInProcess() {
        // The whole search runs without spawning a tool: the verifier is the
        // native in-process one.
        let bytes = compactProArchive(password: "letmein")
        var opts = IngestOptions()
        opts.bruteForce = true
        opts.quiet = true
        opts.bruteTries = 5000
        let found = searchArchivePassword("/x.cpt", kind: .compactPro, options: opts,
                                          verify: { _, pw in self.verifyCPT(bytes, pw) == 1 })
        #expect(found == "letmein")
    }

    // MARK: - A genuine Compact Pro archive from the corpus

    /// CISProcs.cpt, a 572-byte Compact Pro archive shipped with White Knight
    /// (base64 of the real file, unmodified).  Its catalog holds two file
    /// members, neither encrypted: the first is RLE-coded (a 229-byte data
    /// fork, here stored literally, CRC-32 0xF4E9D45A over the expanded data),
    /// the second LZH-coded.  No encrypted Compact Pro archive exists in the
    /// corpus, so this real file exercises the catalog reader directly and the
    /// verifier's RLE+CRC path after the member is re-keyed below.
    static let realCPT = """
    AQEl5wAAAbYXExcKAFUUjAIEQVReTQkANgwSBQAAAA8WAFgUqgIQQVREUCAwODIzLTMzNTY2NwkAMQvgBQAAABQEAEld6AkAKwfQ
    CQAAAAMEAAYARgwAShQeAgZSRVRVUk4NAFUUjAIHVUtDTlNeTQoAShQeAgRIb3N0CwBVFIwCBUNJU15NCABKFB4CAklEEQBVFIwC
    C3lvdXIsYWNjdF5NCgBKFB4CBHdvcmQPAFUUjAIJeW91ci5wd15NCABVFIwCAl5QDABKFB4CBlJFVFVSThAAVRSMAgpTRVQgMTY6
    OF5NCABVFIwCAl5NPQAAAAAAAAQAAAAAAAAAAABAAAAAAAB3cGdlBldgYAAABHZkcHV3VVVQRkYABwAAYAcGcAAAAAAFcGdoBggL
    AAIDJEQ1AAAAAFACEgLdxrKlYV+s5xlXnhCk+F0r433YXVj57GkJV4Zx1bddnjZZstt9IZyxu3y9qzpHXqhlihCPxywzrlEyvrO+
    +GdMgTjSdeVMTUcvnfjxFWw376f3Ymd9zxe7gSv/0/3Xw++nTspvvp1/FO+X73BtB/PN+w4zGVbu2uTYQAAAucd9IQACABJDb21w
    dVNlcnZl0URQLlBST0MBAAAACFJSQ1BXSzExo61jD6OtYxEAAPTp1FoAAAAAAAAAAADlAAAAAAAAAOURQ29tcHVTZXJ2ZdFEUC5U
    WFQBAAAA7VRFWFQ/Pz8/o4lsrKOtYwgAAI/QjuUABAAAAAAAAAD3AAAAAAAAAMk=
    """

    func realArchiveBytes() -> [UInt8] {
        [UInt8](Data(base64Encoded: Self.realCPT, options: .ignoreUnknownCharacters)!)
    }

    @Test func realCompactProCatalogIsRead() {
        // The reader walks a genuine catalog: two file members, neither flagged
        // encrypted (the second's LZH bit must not be read as encryption).
        let bytes = realArchiveBytes()
        #expect(bytes.count == 572)
        var info = cpt_info()
        let ok = bytes.withUnsafeBufferPointer { cpt_parse($0.baseAddress, $0.count, &info) }
        #expect(ok && info.is_compactpro)
        #expect(info.entries == 2 && info.encrypted == 0)
    }

    @Test func realCompactProHasNothingToBruteForce() {
        // On a real unencrypted archive the verifier reports "can't tell" (-1)
        // for every candidate, so --brute-force stops instead of guessing
        // forever or, worse, claiming a password works.
        let bytes = realArchiveBytes()
        #expect(verifyCPT(bytes, "password") == -1)
        #expect(verifyCPT(bytes, "letmein") == -1)
        #expect(verifyCPT(bytes, "") == -1)
    }

    @Test func realCompactProMemberVerifiesAfterReKey() {
        // Compact Pro's cipher is unpublished and no encrypted sample survives,
        // so take the genuine RLE member and re-key it the way Blue Box models
        // the cipher (RC4 over the stored bytes): set its encryption bit and
        // RC4-encrypt its data fork with a known password, leaving its stored
        // CRC untouched.  The verifier must then RLE-expand the real 229-byte
        // fork and reproduce the archive's own CRC-32 for the right password.
        //
        // Offsets into the genuine catalog (see realCompactProCatalogIsRead):
        // the first file record's flags are a big-endian 16-bit field whose low
        // byte is at 492; its stored data fork is bytes 8..<237.
        let flagsLowByte = 492
        let dataRange = 8..<237
        let password = "swordfish"

        var enc = realArchiveBytes()
        enc[flagsLowByte] |= 1 // mark the member encrypted
        enc.withUnsafeMutableBufferPointer { buf in
            var st = rc4_state()
            var key = Array(password.utf8)
            rc4_init(&st, &key, key.count)
            rc4_crypt(&st, buf.baseAddress! + dataRange.lowerBound, dataRange.count)
        }

        #expect(verifyCPT(enc, password) == 1)   // decrypt + RLE + CRC checks out
        #expect(verifyCPT(enc, "wrong") == 0)     // a member was tested, none matched
        #expect(verifyCPT(enc, "") == 0)          // the empty key never matches
    }

    /// The search returns the password a (stubbed) verifier accepts, and stops
    /// without one when none matches, respecting cancellation.
    @Test func searchFindsAStubbedPassword() {
        var opts = IngestOptions()
        opts.bruteForce = true
        opts.quiet = true
        opts.bruteTries = 5000
        let found = searchArchivePassword("/x.cpt", kind: .compactPro, options: opts,
                                          verify: { _, pw in pw == "letmein" })
        #expect(found == "letmein")
        let miss = searchArchivePassword("/x.cpt", kind: .compactPro, options: opts,
                                         verify: { _, _ in false })
        #expect(miss == nil)
        // A sound cipher is never searched.
        #expect(searchArchivePassword("/x.sitx", kind: .stuffItX, options: opts, verify: { _, _ in true }) == nil)
    }
}

// Passwords and password recovery for importing encrypted archives and disk
// images.
//
// StuffIt archives go through `unar`, which takes a password with -p;
// Compact Pro is read and verified natively in ForkStore (compactpro.c),
// since no build of unar can open its encryption; disk images (ShrinkWrap's
// 40-bit RC4 NDIF) are decrypted in ForkStore (diskimage.c).  A password is
// given with --password, asked for at
// a terminal, or — only with --brute-force, and only for the genuinely weak
// formats — searched for.  Sound ciphers (StuffIt X's AES) are never searched;
// they are refused with a message so a forgotten password there is a dead end
// by design, not a false promise.

import CCore
import ForkStore
import Foundation

/// How a password reaches an import.
struct IngestOptions {
    /// The password to try (--password, or one typed at the prompt).
    var password: String?
    /// --brute-force: search a forgotten password/key for the weak formats.
    var bruteForce = false
    /// How many candidates/keys a search may try before giving up (0: the
    /// built-in bound; a disk image's whole 2^40 key space is the exception,
    /// which runs until found or cancelled).
    var bruteTries = 0
    /// Whether a prompt may be shown (a terminal, and not a headless run).
    var interactive = false
    /// Quiet: no progress on stderr (tests).
    var quiet = false
}

/// An encrypted input's kind, which decides how (and whether) a forgotten
/// password can be recovered.
enum EncryptedKind: Equatable {
    case none
    /// Compact Pro: verified in process against the archive's own CRC-32
    /// (ForkStore's compactpro.c), so a dictionary and short brute force run
    /// without a tool per guess.  lsar can neither flag its encryption nor
    /// test a password, so this is the only path that recognises it.
    case compactPro
    /// Classic StuffIt (1–4.x) or StuffIt 5: weak-to-marginal; a dictionary
    /// and short brute force, verified through unar.
    case stuffItClassic
    /// StuffIt X (.sitx): AES with a real key-derivation function.  Sound;
    /// never searched.
    case stuffItX
    /// A ShrinkWrap NDIF disk image: 40-bit RC4, a direct key search.
    case ndifImage

    /// Whether --brute-force may search this kind.
    var searchable: Bool {
        switch self {
        case .compactPro, .stuffItClassic, .ndifImage: return true
        case .none, .stuffItX: return false
        }
    }
}

// MARK: - Detecting encryption

/// The kind of encryption a file uses, if any (so the importer can ask for a
/// password up front and know whether a search is even possible).
func encryptedKind(_ path: String) -> EncryptedKind {
    switch classify(path) {
    case .diskImage:
        return imageIsEncrypted(path) ? .ndifImage : .none
    case .archive, .macBinary, .appleDouble:
        return archiveEncryption(path)
    case .plain:
        return .none
    }
}

/// A ShrinkWrap NDIF image whose 'bcem' marks it encrypted.
func imageIsEncrypted(_ path: String) -> Bool {
    var f = mac_file()
    var err = [CChar](repeating: 0, count: 256)
    guard appledouble_read(path, &f, &err, err.count) else { return false }
    defer { mac_file_free(&f) }
    return diskimage_ndif_encrypted(&f)
}

/// Whether an archive is encrypted, and its format (read from lsar's listing;
/// the StuffIt X magic is checked directly so AES is refused even when lsar is
/// absent).
func archiveEncryption(_ path: String) -> EncryptedKind {
    // StuffIt X (.sitx): "StuffIt!" then 0xA1 0x0A.  AES — never searched.
    let head = readArchiveHead(path, 8)
    if head.count == 8, head.elementsEqual(Array("StuffIt!".utf8)) { return .stuffItX }
    // Compact Pro: lsar reads the format name but never flags the
    // encryption (XADMaster has "bit 0 means encryption" as a TODO), so
    // Blue Box reads the catalog itself to tell an encrypted one.
    if let data = fullArchiveData(path) {
        var info = cpt_info()
        let isCPT = data.withUnsafeBufferPointer { cpt_parse($0.baseAddress, $0.count, &info) }
        if isCPT, info.is_compactpro { return info.encrypted > 0 ? .compactPro : .none }
    }
    guard let info = lsarListing(path, password: nil) else { return .none }
    guard info.encrypted else { return .none }
    switch info.format.lowercased() {
    case let f where f.contains("compact pro"): return .compactPro
    case let f where f.contains("stuffit x"): return .stuffItX
    case let f where f.contains("stuffit"): return .stuffItClassic
    default:
        // Unknown but encrypted: treat as a classic weak archive for the
        // password prompt; a search still only runs for the known-weak kinds.
        return .stuffItClassic
    }
}

/// An archive file's first bytes, reaching through a "._" AppleDouble pair or
/// MacBinary wrapper to the data fork unar reads.
func readArchiveHead(_ path: String, _ n: Int) -> [UInt8] {
    var f = mac_file()
    var err = [CChar](repeating: 0, count: 256)
    if appledouble_read(path, &f, &err, err.count), f.data_len > 0 {
        defer { mac_file_free(&f) }
        return Array(UnsafeBufferPointer(start: f.data, count: min(f.data_len, n)))
    }
    mac_file_free(&f)
    return readPrefixPublic(path, n)
}

private func readPrefixPublic(_ path: String, _ n: Int) -> [UInt8] {
    guard let h = FileHandle(forReadingAtPath: path) else { return [] }
    defer { try? h.close() }
    return Array((try? h.read(upToCount: n)) ?? Data())
}

/// The whole data fork unar would read (through a "._" AppleDouble pair or
/// MacBinary wrapper), for the native Compact Pro reader.  nil when it can't
/// be read.
func fullArchiveData(_ path: String) -> [UInt8]? {
    var f = mac_file()
    var err = [CChar](repeating: 0, count: 256)
    if appledouble_read(path, &f, &err, err.count), f.data_len > 0 {
        defer { mac_file_free(&f) }
        return Array(UnsafeBufferPointer(start: f.data, count: f.data_len))
    }
    mac_file_free(&f)
    guard let data = FileManager.default.contents(atPath: path) else { return nil }
    return Array(data)
}

// MARK: - lsar (listing and verifying a password)

struct LsarListing {
    var format: String
    var encrypted: Bool
}

/// lsar's JSON for an archive (with a password to try, if given): its format,
/// and whether any member is encrypted.  nil when lsar is absent or fails to
/// read the archive at all.
func lsarListing(_ archive: String, password: String?) -> LsarListing? {
    guard let unar = findUnar() else { return nil }
    let lsar = (unar as NSString).deletingLastPathComponent + "/lsar"
    guard FileManager.default.isExecutableFile(atPath: lsar) else { return nil }
    let p = Process()
    p.executableURL = URL(fileURLWithPath: lsar)
    var args = ["-j"]
    if let password { args += ["-p", password] }
    args.append(archive)
    p.arguments = args
    let out = Pipe()
    p.standardOutput = out
    p.standardError = FileHandle.nullDevice
    p.standardInput = FileHandle.nullDevice
    guard (try? p.run()) != nil else { return nil }
    let data = out.fileHandleForReading.readToEndRetrying()
    p.waitUntilExit()
    guard let json = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else { return nil }
    let format = (json["lsarFormatName"] as? String) ?? ""
    var encrypted = false
    if let entries = json["lsarContents"] as? [[String: Any]] {
        encrypted = entries.contains { ($0["XADIsEncrypted"] as? NSNumber)?.intValue == 1 }
    }
    return LsarListing(format: format, encrypted: encrypted)
}

/// Whether a password opens an archive: lsar tests its files with the
/// password and succeeds only when it is right (the format's checksum or
/// verify byte rejects a wrong one).
func passwordOpens(_ archive: String, _ password: String) -> Bool {
    guard let unar = findUnar() else { return false }
    let lsar = (unar as NSString).deletingLastPathComponent + "/lsar"
    guard FileManager.default.isExecutableFile(atPath: lsar) else { return false }
    let p = Process()
    p.executableURL = URL(fileURLWithPath: lsar)
    p.arguments = ["-t", "-p", password, archive]
    p.standardOutput = FileHandle.nullDevice
    p.standardError = FileHandle.nullDevice
    p.standardInput = FileHandle.nullDevice
    guard (try? p.run()) != nil else { return false }
    p.waitUntilExit()
    return p.terminationStatus == 0
}

// MARK: - A password prompt

/// Ask for a password at the terminal (no echo), or nil when stdin is not a
/// terminal.  An empty line means "continue without it".
func promptPassword(_ prompt: String) -> String? {
    guard isatty(0) != 0 else { return nil }
    eprint(prompt)
    guard let c = getpass("") else { return nil }
    return String(cString: c)
}

/// Work out the password for an encrypted source before importing it: use
/// --password if given, else (with --brute-force) search a weak archive's
/// password, else ask at the terminal.  A ShrinkWrap image's own 40-bit key
/// search runs later, during extraction.  Mutates options.password and writes
/// any note to stderr.
func resolveTopLevelPassword(_ source: String, options: inout IngestOptions) {
    // Nothing to resolve unless a prompt or a search is possible: skip the
    // encryption probe (an lsar listing) on routine non-interactive imports.
    guard options.password == nil, options.interactive || options.bruteForce else { return }
    let kind = encryptedKind(source)
    guard kind != .none else { return }
    let name = (source as NSString).lastPathComponent
    if kind == .stuffItX && options.bruteForce {
        eprint("note: \(name) is StuffIt X (AES); brute force is refused for sound encryption — use --password\n")
    }
    if options.bruteForce && kind.searchable && kind != .ndifImage {
        // Compact Pro is tested in process against the archive's own CRC
        // (lsar cannot test its encryption); other archives go through unar.
        var verify = passwordOpens
        if kind == .compactPro {
            guard let data = fullArchiveData(source) else {
                eprint("note: \(name) could not be read for a Compact Pro password search\n")
                return
            }
            // Can we check this archive at all? (Its only encrypted members
            // may use the LZH coding the native reader does not model.)
            let probe = data.withUnsafeBufferPointer {
                cpt_verify_password($0.baseAddress, $0.count, "\u{01}\u{02}\u{03}bluebox-probe")
            }
            if probe < 0 {
                eprint("note: \(name)'s Compact Pro encryption can't be verified in process (its members use LZH coding); use --password\n")
                return
            }
            verify = { _, candidate in
                data.withUnsafeBufferPointer {
                    cpt_verify_password($0.baseAddress, $0.count, candidate) == 1
                }
            }
        }
        if let pw = searchArchivePassword(source, kind: kind, options: options, verify: verify) {
            options.password = pw
            eprint("note: brute force found the password for \(name)\n")
            return
        }
        eprint("note: brute force did not find \(name)'s password within the bound\n")
    }
    // The image's key search runs during extraction; don't also prompt.
    if kind == .ndifImage && options.bruteForce { return }
    if options.interactive, let pw = promptPassword("password for \(name) (leave blank to skip): "), !pw.isEmpty {
        options.password = pw
    }
}

// MARK: - Archive password search (Compact Pro, classic StuffIt)

/// Candidate passwords for a short, opt-in search: a small dictionary of the
/// passwords people actually used, then numeric PINs and short lowercase
/// strings, up to `tries` candidates (0: a few thousand).
func passwordCandidates(limit: Int) -> [String] {
    let cap = limit > 0 ? limit : 40_000
    var out: [String] = []
    var seen = Set<String>()
    func add(_ s: String) {
        if out.count < cap, seen.insert(s).inserted { out.append(s) }
    }
    for w in commonPasswords { add(w) }
    // Numeric PINs, up to six digits.
    var n = 0
    while n < 1_000_000 && out.count < cap { add(String(n)); n += 1 }
    // Short lowercase, up to four letters.
    let letters = Array("abcdefghijklmnopqrstuvwxyz")
    func lowercase(_ length: Int) {
        var idx = [Int](repeating: 0, count: length)
        while out.count < cap {
            add(String(idx.map { letters[$0] }))
            var i = length - 1
            while i >= 0 { idx[i] += 1; if idx[i] < 26 { break }; idx[i] = 0; i -= 1 }
            if i < 0 { break }
        }
    }
    for len in 1...4 where out.count < cap { lowercase(len) }
    return out
}

/// A handful of passwords that turn up again and again, tried first.
let commonPasswords: [String] = [
    "password", "secret", "letmein", "123456", "12345678", "qwerty", "abc123", "test", "admin", "root",
    "mac", "apple", "macintosh", "open", "sesame", "shareware", "demo", "trial", "master", "money",
    "stuffit", "aladdin", "compact", "archive", "backup", "private", "personal", "temp", "guest", "user",
]

/// Search for an encrypted archive's password with --brute-force.  Returns the
/// password when one of the candidates opens it, or nil when the bound was
/// reached, the search was cancelled, or the format is not searchable.
/// `verify` opens the archive with a candidate (lsar by default; a test may
/// inject its own).
func searchArchivePassword(_ archive: String, kind: EncryptedKind, options: IngestOptions,
                           verify: (String, String) -> Bool = passwordOpens,
                           cancelled: () -> Bool = { false }) -> String? {
    guard kind.searchable, kind != .ndifImage else { return nil }
    let candidates = passwordCandidates(limit: options.bruteTries)
    let total = candidates.count
    var tried = 0
    var last = Date.distantPast
    // Ctrl-C stops the search (the whole process would otherwise just die).
    archiveCancel = false
    let previous = signal(SIGINT) { _ in archiveCancel = true }
    defer { signal(SIGINT, previous) }
    for c in candidates {
        if archiveCancel || cancelled() { break }
        if verify(archive, c) {
            if !options.quiet && tried > 0 { eprint("\r\u{1B}[K") }
            return c
        }
        tried += 1
        if !options.quiet, Date().timeIntervalSince(last) > 1 {
            eprint("\rbrute force: \(tried)/\(total) passwords tried…")
            last = Date()
        }
    }
    if !options.quiet && tried > 0 { eprint("\r\u{1B}[K") }
    return nil
}

/// Set by the SIGINT handler during an archive password search.
nonisolated(unsafe) private var archiveCancel = false

// MARK: - Disk image key search (ShrinkWrap 40-bit RC4)

/// Shared with the SIGINT handler: the C flag a running key search watches.
nonisolated(unsafe) private var ndifCancel: UnsafeMutablePointer<sig_atomic_t>?
/// Progress of a running key search (keys tried, for the throttled report).
nonisolated(unsafe) private var ndifProgress: UInt64 = 0
nonisolated(unsafe) private var ndifProgressLast = Date.distantPast
nonisolated(unsafe) private var ndifProgressStart = Date.distantPast
nonisolated(unsafe) private var ndifProgressQuiet = false

/// Search an encrypted NDIF image's 40-bit RC4 key.  Heavy (2^40), so it runs
/// on every processor, shows progress, and stops on Ctrl-C.  Returns the
/// decoded volume (malloc'd, the caller frees) and the key, or nil.
func searchNDIFKey(_ f: inout mac_file, options: IngestOptions) -> (vol: UnsafeMutablePointer<UInt8>, len: Int)? {
    let flag = UnsafeMutablePointer<sig_atomic_t>.allocate(capacity: 1)
    flag.pointee = 0
    defer { flag.deallocate() }
    ndifCancel = flag
    ndifProgress = 0
    ndifProgressStart = Date()
    ndifProgressLast = Date.distantPast
    ndifProgressQuiet = options.quiet
    let previous = signal(SIGINT) { _ in ndifCancel?.pointee = 1 }
    defer { signal(SIGINT, previous); ndifCancel = nil }

    if !options.quiet {
        let how = diskcrypt_gpu_available() ? "GPU" : "CPU"
        eprint("searching the image's 40-bit key on the \(how) (2^40 keys; press Ctrl-C to stop)…\n")
    }
    var params = diskimage_brute()
    params.cancel = flag
    params.max_keys = UInt64(options.bruteTries) // 0: the whole space
    params.threads = 0
    params.progress = { _, tried in
        // Each thread reports its own count; sum is approximated by the max
        // seen scaled by threads is overkill — just show elapsed and rate.
        ndifProgress &+= tried
        let now = Date()
        if !ndifProgressQuiet, now.timeIntervalSince(ndifProgressLast) > 2 {
            let secs = now.timeIntervalSince(ndifProgressStart)
            eprint(String(format: "\r  %.0f million keys, %.0fs elapsed…", Double(ndifProgress) / 1e6, secs))
            ndifProgressLast = now
        }
    }
    var key = [UInt8](repeating: 0, count: 5)
    var vol: UnsafeMutablePointer<UInt8>?
    var vlen = 0
    var err = [CChar](repeating: 0, count: 256)
    let r = diskimage_bruteforce_ndif(&f, &params, &key, &vol, &vlen, &err, err.count)
    if !options.quiet { eprint("\r\u{1B}[K") }
    if r == 1, let vol {
        if !options.quiet {
            let hex = key.map { String(format: "%02x", $0) }.joined()
            eprint("found the 40-bit key (\(hex)) in \(Int(Date().timeIntervalSince(ndifProgressStart)))s\n")
        }
        return (vol, vlen)
    }
    return nil
}

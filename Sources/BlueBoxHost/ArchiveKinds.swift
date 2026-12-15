// Telling archives from other Mac files: what bluebox import expands.

import Foundation

private let stuffItSignatures: Set<String> = ["SIT!", "ST46", "ST50", "ST60", "ST65", "STin", "STi2", "STi3", "STi4"]
private let archiveTypes: Set<String> = ["SIT!", "SITD", "SIT5", "SITX", "PACT", "BnHq"]
private let archiveCreators: Set<String> = ["SIT!", "SITx", "CPCT", "aust", "BnHq", "ArcF"]
/// (gzip, bzip2 and tar too: what a download site wraps an image or an
/// archive in, which unar takes off as it does the rest.)
public let archiveExtensions: Set<String> = ["sit", "sea", "cpt", "hqx", "zip", "gz", "tgz", "bz2", "tbz", "tar"]

private func isZip(_ b: [UInt8]) -> Bool { b.starts(with: [0x50, 0x4B, 0x03, 0x04]) }

/// Archive formats recognisable from the data fork alone.
public func looksLikeArchiveData(_ b: [UInt8]) -> Bool {
    if b.count >= 14 {
        let sig = String(decoding: b[0..<4], as: UTF8.self)
        if stuffItSignatures.contains(sig) && String(decoding: b[10..<14], as: UTF8.self) == "rLau" { return true }
    }
    if b.starts(with: Array("StuffIt (c)1997".utf8)) { return true }
    if isZip(b) { return true }
    let text = String(decoding: b, as: UTF8.self)
    return text.contains("(This file must be converted with BinHex")
}

private let diskImageTypes: Set<String> = ["dImg", "rohd", "dCpy", "ddsk", "hdsk", "DMdf", "dCmp", "dseg"] // DMdf: DART's; dCmp: Disk Copy 5's compressed; dseg: a later part of a Disk Copy 6 image
private let diskImageCreators: Set<String> = ["dCpy", "ddsk", "hdsk"]
private let programTypes: Set<String> = ["APPL", "appe", "APPC", "APPD", "cdev", "INIT", "dfil"]

/// gzip or bzip2 data: a host file compressed whole (a disk image or an
/// archive as a web site serves it), which unar takes off.  Only for host
/// files: a classic program's own data may well be compressed.
public func looksCompressed(_ b: [UInt8]) -> Bool {
    if b.starts(with: [0x1F, 0x8B, 0x08]) { return true }
    return b.count >= 10 && b.starts(with: Array("BZh".utf8)) && (0x31...0x39).contains(b[3])
        && b[4..<10].elementsEqual([0x31, 0x41, 0x59, 0x26, 0x53, 0x59])
}

/// Whether a Mac file is a disk image by its type and creator: an image's
/// type, or the creator of a program that makes them (Disk Copy's, DART's)
/// on anything but a program, since Disk Copy itself is 'APPL' 'ddsk'.
public func isMacDiskImage(type: UInt32, creator: UInt32) -> Bool {
    let t = fourCCText(type), c = fourCCText(creator)
    if diskImageTypes.contains(t) { return true }
    return diskImageCreators.contains(c) && !programTypes.contains(t)
}

/// Whether a Mac file (its type, creator, name and the start of its data
/// fork) is an archive to expand.
public func isMacArchive(type: UInt32, creator: UInt32, name: String, data: [UInt8]) -> Bool {
    let t = fourCCText(type), c = fourCCText(creator)
    // A Java application (JBindery's, 'jtUA' and the like) keeps its classes
    // as a zip in its data fork: an application to run, not to expand.
    if t == "APPL" && isZip(data) && !archiveCreators.contains(c) { return false }
    if looksLikeArchiveData(data) { return true }
    // Types alone are not enough: Word settings files, for one, are 'SITD'.
    if archiveTypes.contains(t) && archiveCreators.contains(c) { return true }
    if t == "APPL" && (c == "aust" || c == "EXTR") { return true } // self-extracting archives
    // An application with nothing in its data fork holds no archive to
    // extract, whatever its name: DD Expand™.sea is DiskDoubler's own
    // program, "select all not .sit or .sea" an AppleScript applet.
    if t == "APPL" && data.isEmpty { return false }
    let ext = (name as NSString).pathExtension.lowercased()
    return archiveExtensions.contains(ext)
}

import CCore
import CPU68K
import CPUPPC
import Foundation
import Testing
import Toolbox

/// The chosen profiles (an earlier test's, kept in the test System Folder)
/// taken away and forgotten, so a test starts from Blue Box's own sRGB and
/// gray.
func forgetColorSyncPrefs() {
    let prefs = URL(fileURLWithPath: testSystemFolder).appendingPathComponent("Preferences")
    try? FileManager.default.removeItem(at: prefs.appendingPathComponent("ColorSync Preferences"))
    try? FileManager.default.removeItem(at: prefs.appendingPathComponent("._ColorSync Preferences"))
    colorsync_reset()
}

extension BlueBox {
    /// The ColorSync Manager: profiles and their elements, Blue Box's own
    /// profiles in the ColorSync Profiles folder, color worlds matching
    /// colors and bitmaps, searches, flattening and the conversions.
    @Suite struct ColorSync {
        nonisolated(unsafe) static var names: [String] = []
        nonisolated(unsafe) static var flattened: [UInt8] = []

        func sig(_ p: UInt32) -> String { String(decoding: svcBytes(p, 4), as: UTF8.self) }

        /// A call's result, through its last argument.
        func profile(_ name: String, _ args: UInt32...) -> UInt32 {
            let out = svcPtr(4)
            #expect(svcCallArray(name, args + [out]) == 0, "\(name)")
            return rd32(out)
        }

        /// A call's result, through its first argument.
        func made(_ name: String, _ args: UInt32...) -> UInt32 {
            let out = svcPtr(4)
            #expect(svcCallArray(name, [out] + args) == 0, "\(name)")
            return rd32(out)
        }

        func description(_ prof: UInt32) -> String {
            let name = svcPtr(256), code = svcPtr(2)
            #expect(svcCall("CMGetScriptProfileDescription", prof, name, code) == 0)
            return pstring(at: name)
        }

        /// RGB colors (CMColor, eight bytes each) in guest memory.
        func colors(_ rgb: [(Int, Int, Int)]) -> UInt32 {
            let p = svcPtr(8 * rgb.count)
            for (i, c) in rgb.enumerated() {
                wr16(p + UInt32(8 * i), UInt16(c.0))
                wr16(p + UInt32(8 * i + 2), UInt16(c.1))
                wr16(p + UInt32(8 * i + 4), UInt16(c.2))
            }
            return p
        }

        /// The system profile with its tone curves made straight (gamma 1),
        /// or its primaries drawn halfway to gray: a profile of another
        /// display, in memory.
        func variant(linear: Bool = false, muted: Bool = false) -> UInt32 {
            let sys = profile("CMGetSystemProfile")
            let copy = svcPtr(4)
            #expect(svcCall("CMCopyProfile", copy, 0, sys) == 0)
            let p = rd32(copy)
            if linear {
                let curve = cat(Array("curv".utf8), be32(0), be32(1), be16(0x100), be16(0))
                let data = svcPtr(curve.count)
                for (i, b) in curve.enumerated() { wr8(data + UInt32(i), b) }
                for tag in ["rTRC", "gTRC", "bTRC"] {
                    #expect(svcCall("CMSetProfileElement", p, fourCC(tag), UInt32(curve.count), data) == 0)
                }
            }
            if muted {
                let cols = ["rXYZ", "gXYZ", "bXYZ"].map { tag -> [Int32] in
                    let buf = svcPtr(20), size = svcPtr(4)
                    wr32(size, 20)
                    #expect(svcCall("CMGetProfileElement", p, fourCC(tag), size, buf) == 0)
                    return (0..<3).map { Int32(bitPattern: rd32(buf + 8 + UInt32(4 * $0))) }
                }
                for (i, tag) in ["rXYZ", "gXYZ", "bXYZ"].enumerated() {
                    let buf = svcPtr(20)
                    wr32(buf, fourCC("XYZ "))
                    for k in 0..<3 {
                        let others = cols.indices.filter { $0 != i }.map { cols[$0][k] }.reduce(0, +)
                        wr32(buf + 8 + UInt32(4 * k), UInt32(bitPattern: cols[i][k] / 2 + others / 4))
                    }
                    #expect(svcCall("CMSetProfileElement", p, fourCC(tag), 20, buf) == 0)
                }
            }
            svcCall("CMCloseProfile", sys)
            return p
        }

        @Test func systemProfileAndItsElements() {
            forgetColorSyncPrefs()
            defer { forgetColorSyncPrefs() } // it chooses an input default below
            launchTestApp()
            var version: UInt32 = 0
            #expect(tb_Gestalt(Int32(bitPattern: fourCC("cmtc")), &version) == 0 && version == 0x0250)
            let sys = profile("CMGetSystemProfile")
            #expect(description(sys) == "sRGB Profile")
            let header = svcPtr(128)
            #expect(svcCall("CMGetProfileHeader", sys, header) == 0)
            #expect(sig(header + 12) == "mntr" && sig(header + 16) == "RGB " && sig(header + 20) == "XYZ ")
            #expect(sig(header + 36) == "acsp")
            let count = svcPtr(4), found = svcPtr(1)
            #expect(svcCall("CMCountProfileElements", sys, count) == 0 && rd32(count) == 9)
            #expect(svcCall("CMProfileElementExists", sys, fourCC("gTRC"), found) == 0 && rd8(found) == 1)
            #expect(svcCall("CMProfileElementExists", sys, fourCC("A2B0"), found) == 0 && rd8(found) == 0)
            let tag = svcPtr(4), size = svcPtr(4), refs = svcPtr(1)
            #expect(svcCall("CMGetIndProfileElementInfo", sys, 7, tag, size, refs) == 0)
            #expect(sig(tag) == "rTRC" && rd32(size) == 12 + 2 * 1024 && rd8(refs) == 1)
            #expect(svcStatus(svcCall("CMGetIndProfileElementInfo", sys, 10, tag, size, refs)) == -4201)
            // An element, whole and in part
            wr32(size, 0)
            #expect(svcCall("CMGetProfileElement", sys, fourCC("wtpt"), size, 0) == 0 && rd32(size) == 20)
            let part = svcPtr(8)
            wr32(size, 4)
            #expect(svcCall("CMGetPartialProfileElement", sys, fourCC("wtpt"), 8, size, part) == 0)
            #expect(rd32(part) == 0x0000_F351) // D65's X, 0.9505
            #expect(svcStatus(svcCall("CMGetProfileElement", sys, fourCC("zzzz"), size, 0)) == -4200)
            // Where it is: the ColorSync Profiles folder, which FindFolder knows
            let loc = svcPtr(72)
            #expect(svcCall("CMGetProfileLocation", sys, loc) == 0 && rd16(loc) == 1)
            #expect(pstring(at: loc + 2 + 6) == "sRGB Profile")
            let vref = svcPtr(2), dir = svcPtr(4)
            #expect(svcCall("CMGetColorSyncFolderSpec", 0xFFFF_8000, 1, vref, dir) == 0)
            #expect(rd32(loc + 2 + 2) == rd32(dir))
            #expect(tb_FindFolder(-32768, Int32(bitPattern: fourCC("prof")), 1, vref, dir) == 0 && rd32(loc + 4) == rd32(dir))
            let valid = svcPtr(1), notFound = svcPtr(1)
            #expect(svcCall("CMValidateProfile", sys, valid, notFound) == 0 && rd8(valid) == 1 && rd8(notFound) == 0)
            #expect(svcCall("CMCloneProfileRef", sys) == 0)
            #expect(svcCall("CMGetProfileRefCount", sys, count) == 0 && rd32(count) == 2)
            #expect(svcCall("CMCloseProfile", sys) == 0 && svcCall("CMCloseProfile", sys) == 0)
            #expect(svcStatus(svcCall("CMCloseProfile", sys)) == -50)
            // The defaults by space, by use and by display
            let gray = profile("CMGetDefaultProfileBySpace", fourCC("GRAY"))
            #expect(description(gray) == "Generic Gray Profile")
            #expect(svcStatus(svcCall("CMGetDefaultProfileBySpace", fourCC("CMYK"), svcPtr(4))) == -176)
            #expect(description(profile("CMGetDefaultProfileByUse", fourCC("dply"))) == "sRGB Profile")
            #expect(description(profile("CMGetProfileByAVID", 1)) == "sRGB Profile")
            #expect(svcStatus(svcCall("CMSetDefaultProfileBySpace", fourCC("RGB "), gray)) == -4209)
            #expect(svcCall("CMSetDefaultProfileByUse", fourCC("inpt"), gray) == 0)
            #expect(description(profile("CMGetDefaultProfileByUse", fourCC("inpt"))) == "Generic Gray Profile")
        }

        @Test func editingAProfileInMemory() {
            launchTestApp()
            let p = made("CMNewProfile", 0)
            let modified = svcPtr(1)
            #expect(svcCall("CMProfileModified", p, modified) == 0 && rd8(modified) == 1)
            let ascii = svcPtr(16)
            for (i, b) in "Test".utf8.enumerated() { wr8(ascii + UInt32(i), b) }
            #expect(svcCall("CMSetProfileDescriptions", p, ascii, 5, svcPStr("Test Mac"), 0, 0, 0) == 0)
            #expect(description(p) == "Test Mac")
            let aCount = svcPtr(4), aName = svcPtr(32)
            wr32(aCount, 32)
            #expect(svcCall("CMGetProfileDescriptions", p, aName, aCount, 0, 0, 0, 0) == 0 && rd32(aCount) == 5)
            #expect(String(decoding: svcBytes(aName, 4), as: UTF8.self) == "Test")
            // Elements added, shared, changed in part, removed
            let data = svcPtr(12)
            for i in 0..<12 { wr8(data + UInt32(i), UInt8(i)) }
            #expect(svcCall("CMSetProfileElement", p, fourCC("abcd"), 12, data) == 0)
            #expect(svcCall("CMSetProfileElementReference", p, fourCC("efgh"), fourCC("abcd")) == 0)
            let count = svcPtr(4), tag = svcPtr(4), size = svcPtr(4), refs = svcPtr(1)
            #expect(svcCall("CMCountProfileElements", p, count) == 0 && rd32(count) == 3)
            #expect(svcCall("CMGetIndProfileElementInfo", p, 3, tag, size, refs) == 0 && sig(tag) == "efgh" && rd8(refs) == 1)
            let two = svcPtr(2)
            wr16(two, 0xBEEF)
            #expect(svcCall("CMSetPartialProfileElement", p, fourCC("abcd"), 10, 2, two) == 0)
            #expect(svcStatus(svcCall("CMSetPartialProfileElement", p, fourCC("abcd"), 11, 2, two)) == -50)
            let back = svcPtr(12)
            wr32(size, 12)
            #expect(svcCall("CMGetProfileElement", p, fourCC("efgh"), size, back) == 0 && rd16(back + 10) == 0xBEEF)
            #expect(svcCall("CMSetProfileElementSize", p, fourCC("abcd"), 16) == 0)
            wr32(size, 0)
            #expect(svcCall("CMGetProfileElement", p, fourCC("abcd"), size, 0) == 0 && rd32(size) == 16)
            #expect(svcCall("CMRemoveProfileElement", p, fourCC("efgh")) == 0)
            #expect(svcStatus(svcCall("CMRemoveProfileElement", p, fourCC("efgh"))) == -4200)
            #expect(svcCall("CMCountProfileElements", p, count) == 0 && rd32(count) == 2)
            // The header's size follows the bytes
            let header = svcPtr(128)
            #expect(svcCall("CMGetProfileHeader", p, header) == 0)
            let total = rd32(header)
            wr32(header + 12, fourCC("spac"))
            #expect(svcCall("CMSetProfileHeader", p, header) == 0)
            #expect(svcCall("CMGetProfileHeader", p, header) == 0 && sig(header + 12) == "spac" && rd32(header) == total)
            // Copied to a handle, opened from it; updated in it
            let h = tb_NewHandle(0, false, false)
            let loc = svcPtr(72)
            wr16(loc, 2)
            wr32(loc + 2, h)
            let copy = svcPtr(4)
            #expect(svcCall("CMCopyProfile", copy, loc, p) == 0 && UInt32(tb_GetHandleSize(h)) == total)
            let q = made("CMOpenProfile", loc)
            #expect(description(q) == "Test Mac")
            #expect(svcCall("CMRemoveProfileElement", rd32(copy), fourCC("abcd")) == 0)
            #expect(svcCall("CMUpdateProfile", rd32(copy)) == 0 && UInt32(tb_GetHandleSize(h)) < total)
            #expect(svcCall("CMProfileModified", rd32(copy), modified) == 0 && rd8(modified) == 0)
            // A file that is no profile
            let spec = svcPtr(70)
            _ = tb_FSMakeFSSpec(0, 0, svcPStr("Plain"), spec)
            #expect(tb_FSpCreate(spec, Int32(bitPattern: fourCC("ttxt")), Int32(bitPattern: fourCC("TEXT")), 0) == 0)
            let fileLoc = svcPtr(72)
            wr16(fileLoc, 1)
            for i in 0..<70 { wr8(fileLoc + 2 + UInt32(i), rd8(spec + UInt32(i))) }
            #expect(svcStatus(svcCall("CMOpenProfile", svcPtr(4), fileLoc)) == -43)
            // Saved to a file, and opened from it
            #expect(svcCall("CMCopyProfile", copy, fileLoc, p) == 0)
            #expect(description(made("CMOpenProfile", fileLoc)) == "Test Mac")
        }

        @Test func worldsMatchColors() {
            launchTestApp()
            let sys = profile("CMGetSystemProfile")
            // A profile and itself: nothing changes
            let same = made("NCWNewColorWorld", sys, sys)
            let c = colors([(0x1234, 0x8000, 0xFFFF)])
            #expect(svcCall("CWMatchColors", same, c, 1) == 0)
            #expect(rd16(c) == 0x1234 && rd16(c + 2) == 0x8000 && rd16(c + 4) == 0xFFFF)
            svcCall("CWDisposeColorWorld", same)
            // Straight curves to sRGB's: half is sRGB's 0.735
            let linear = variant(linear: true)
            let w = made("NCWNewColorWorld", linear, 0)
            let mid = colors([(0x8000, 0x8000, 0x8000), (0, 0, 0), (0xFFFF, 0xFFFF, 0xFFFF)])
            #expect(svcCall("CWMatchColors", w, mid, 3) == 0)
            for k in 0..<3 { #expect(abs(Int(rd16(mid + UInt32(2 * k))) - 48195) < 64) }
            #expect(rd16(mid + 8) < 64 && rd16(mid + 16) > 0xFFFF - 64)
            // And back
            let back = made("NCWNewColorWorld", sys, linear)
            #expect(svcCall("CWMatchColors", back, mid, 1) == 0 && abs(Int(rd16(mid)) - 0x8000) < 64)
            let info = svcPtr(20)
            #expect(svcCall("CMGetCWInfo", w, info) == 0 && rd32(info) == 1 && sig(info + 4) == "appl")
            // RGB to gray: sRGB's white and black and middle
            let gray = profile("CMGetDefaultProfileBySpace", fourCC("GRAY"))
            let g = made("NCWNewColorWorld", sys, gray)
            let three = colors([(0xFFFF, 0xFFFF, 0xFFFF), (0, 0, 0), (0x8080, 0x8080, 0x8080)])
            #expect(svcCall("CWMatchColors", g, three, 3) == 0)
            #expect(rd16(three) > 0xFFFF - 64 && rd16(three + 8) < 64 && abs(Int(rd16(three + 16)) - 32530) < 200)
            // Out of a smaller gamut: sRGB's red is, its gray isn't
            let muted = variant(muted: true)
            let check = made("NCWNewColorWorld", sys, muted)
            let two = colors([(0x8000, 0x8000, 0x8000), (0xFFFF, 0, 0)])
            let result = svcPtr(4)
            #expect(svcCall("CWCheckColors", check, two, 2, result) == 0 && rd32(result) == 0x4000_0000)
            // A device link made of the world, and used alone
            let set = svcPtr(12)
            wr16(set, 0)
            wr16(set + 2, 2)
            wr32(set + 4, linear)
            wr32(set + 8, sys)
            let link = made("CWNewLinkProfile", 0, set)
            let header = svcPtr(128)
            #expect(svcCall("CMGetProfileHeader", link, header) == 0 && sig(header + 12) == "link")
            let lw = made("NCWNewColorWorld", link, 0)
            let one = colors([(0x8000, 0x8000, 0x8000)])
            #expect(svcCall("CWMatchColors", lw, one, 1) == 0 && abs(Int(rd16(one)) - 48195) < 400)
            let concat = made("CWConcatColorWorld", set)
            #expect(svcCall("CWMatchColors", concat, one, 0) == 0)
        }

        @Test func worldsMatchBitmaps() {
            launchTestApp()
            let linear = variant(linear: true)
            let w = made("NCWNewColorWorld", linear, 0)
            // RGB, 24 bits: in place
            let image = svcPtr(8)
            for (i, b) in ([0x80, 0x80, 0x80, 0xFF, 0x00, 0x00] as [UInt8]).enumerated() { wr8(image + UInt32(i), b) }
            let bitmap = svcPtr(32)
            wr32(bitmap, image)
            wr32(bitmap + 4, 2)
            wr32(bitmap + 8, 1)
            wr32(bitmap + 12, 8)
            wr32(bitmap + 16, 24)
            wr32(bitmap + 20, 0x2101) // cmRGB24Space
            #expect(svcCall("CWMatchBitmap", w, bitmap, 0, 0, 0) == 0)
            #expect(abs(Int(rd8(image)) - 188) <= 1 && rd8(image + 3) == 255 && rd8(image + 4) == 0)
            // To another bitmap: xRGB 32 bits to gray 8 bits through a gray world
            let sys = profile("CMGetSystemProfile")
            let gray = profile("CMGetDefaultProfileBySpace", fourCC("GRAY"))
            let g = made("NCWNewColorWorld", sys, gray)
            let src = svcPtr(8), dst = svcPtr(4)
            for (i, b) in ([0, 0xFF, 0xFF, 0xFF, 0, 0, 0, 0] as [UInt8]).enumerated() { wr8(src + UInt32(i), b) }
            let sb = svcPtr(32), db = svcPtr(32)
            for (b, image, rb, size, space) in [(sb, src, 8, 32, 0x0801), (db, dst, 2, 8, 0x280A)] as [(UInt32, UInt32, UInt32, UInt32, UInt32)] {
                wr32(b, image)
                wr32(b + 4, 2)
                wr32(b + 8, 1)
                wr32(b + 12, rb)
                wr32(b + 16, size)
                wr32(b + 20, space)
            }
            #expect(svcCall("CWMatchBitmap", g, sb, 0, 0, db) == 0)
            #expect(rd8(dst) == 255 && rd8(dst + 1) == 0)
            // A gray bitmap can't go through an RGB world in place
            #expect(svcStatus(svcCall("CWMatchBitmap", w, db, 0, 0, 0)) == -4210)
            // Gamut, a bit a pixel
            let muted = variant(muted: true)
            let check = made("NCWNewColorWorld", sys, muted)
            for (i, b) in ([0x80, 0x80, 0x80, 0xFF, 0x00, 0x00] as [UInt8]).enumerated() { wr8(image + UInt32(i), b) }
            let bits = svcPtr(4), rbm = svcPtr(32)
            wr32(rbm, bits)
            wr32(rbm + 4, 2)
            wr32(rbm + 8, 1)
            wr32(rbm + 12, 4)
            wr32(rbm + 16, 1)
            wr32(rbm + 20, 0x0B0C) // cmGamutResult1Space
            #expect(svcCall("CWCheckBitmap", check, bitmap, 0, 0, rbm) == 0 && rd8(bits) == 0x40)
        }

        static let iterate: native_fn = { c, _ in
            guard let c else { return }
            let ret = cpu_pop32(c)
            _ = cpu_pop32(c)
            let data = cpu_pop32(c)
            ColorSync.names.append(pstring(at: data + 134))
            wr16(c.pointee.a.7, 0)
            cpu_push32(c, ret)
        }

        static let flatten: native_fn = { c, _ in
            guard let c else { return }
            let ret = cpu_pop32(c)
            _ = cpu_pop32(c)
            let data = cpu_pop32(c), size = cpu_pop32(c), command = cpu_pop32(c)
            switch command {
            case 4: ColorSync.flattened += (0..<Int(rd32(size))).map { rd8(data + UInt32($0)) }
            case 3: // read: what was written, in pieces of at most the size asked
                let n = min(Int(rd32(size)), ColorSync.flattened.count)
                for i in 0..<n { wr8(data + UInt32(i), ColorSync.flattened[i]) }
                ColorSync.flattened.removeFirst(n)
                wr32(size, UInt32(n))
            default: break
            }
            wr16(c.pointee.a.7, 0)
            cpu_push32(c, ret)
        }

        @Test func searchingIteratingAndFlattening() {
            launchTestApp()
            let seed = svcPtr(4), count = svcPtr(4)
            #expect(svcCall("CMIterateColorSyncFolder", 0, seed, count, 0) == 0 && rd32(count) == 2 && rd32(seed) != 0)
            Self.names = []
            let proc = svcUPP68k(Self.iterate, "CSIterate", 0x3E0)
            #expect(svcCall("CMIterateColorSyncFolder", proc, 0, count, 0) == 0)
            #expect(Set(Self.names) == ["sRGB Profile", "Generic Gray Profile"])
            // A search by space
            let rec = svcPtr(44)
            wr32(rec + 8, fourCC("GRAY"))
            wr32(rec + 36, 0x04) // cmMatchDataColorSpace
            let search = svcPtr(4)
            #expect(svcCall("CMNewProfileSearch", rec, 0, count, search) == 0 && rd32(count) == 1)
            let found = svcPtr(4)
            #expect(svcCall("CMSearchGetIndProfile", rd32(search), 1, found) == 0)
            #expect(description(rd32(found)) == "Generic Gray Profile")
            #expect(svcStatus(svcCall("CMSearchGetIndProfile", rd32(search), 2, found)) == -4201)
            svcCall("CMDisposeProfileSearch", rd32(search))
            // By an identifier
            let sys = profile("CMGetSystemProfile")
            let size = svcPtr(4)
            #expect(svcCall("CMCreateProfileIdentifier", sys, 0, size) == 0 && rd32(size) == 144 + 13)
            let ident = svcPtr(Int(rd32(size)))
            #expect(svcCall("CMCreateProfileIdentifier", sys, ident, size) == 0)
            #expect(svcCall("CMProfileIdentifierFolderSearch", ident, count, search) == 0 && rd32(count) == 1)
            let list = svcPtr(8), matched = svcPtr(8)
            wr32(list, sys)
            wr32(list + 4, rd32(found))
            wr32(count, 2)
            #expect(svcCall("CMProfileIdentifierListSearch", ident, list, 2, count, matched) == 0 && rd32(count) == 1)
            #expect(rd32(matched) == sys)
            // Flattened and back, to a file
            Self.flattened = []
            let fproc = svcUPP68k(Self.flatten, "CSFlatten", 0x3FE0)
            #expect(svcCall("CMFlattenProfile", sys, 0, fproc, 0, svcPtr(1)) == 0 && Self.flattened.count > 2048)
            let spec = svcPtr(70)
            #expect(svcCall("CMUnflattenProfile", spec, fproc, 0, svcPtr(1)) == 0 && Self.flattened.isEmpty)
            let loc = svcPtr(72)
            wr16(loc, 1)
            for i in 0..<70 { wr8(loc + 2 + UInt32(i), rd8(spec + UInt32(i))) }
            #expect(description(made("CMOpenProfile", loc)) == "sRGB Profile")
            // The PostScript of its color space
            Self.flattened = []
            #expect(svcCall("CMGetPS2ColorSpace", sys, 0, fproc, 0, svcPtr(1)) == 0)
            #expect(String(decoding: Self.flattened, as: UTF8.self).hasPrefix("[/CIEBasedABC"))
        }

        @Test func conversions() {
            bootMachine()
            // D50's white is L* 100, a* and b* 0
            let xyz = svcPtr(8), lab = svcPtr(8)
            wr16(xyz, 0x7B6A) // 0.9642 in 1.15
            wr16(xyz + 2, 0x8000)
            wr16(xyz + 4, 0x6996) // 0.8249
            #expect(svcCall("CMConvertXYZToLab", xyz, 0, lab, 1) == 0)
            #expect(rd16(lab) > 0xFFF0 && abs(Int(rd16(lab + 2)) - 0x8000) < 32 && abs(Int(rd16(lab + 4)) - 0x8000) < 32)
            #expect(svcCall("CMConvertLabToXYZ", lab, 0, xyz, 1) == 0 && abs(Int(rd16(xyz + 2)) - 0x8000) < 8)
            // HSV and back
            let rgb = colors([(0xFFFF, 0x8000, 0)]), hsv = svcPtr(8)
            #expect(svcCall("CMConvertRGBToHSV", rgb, hsv, 1) == 0)
            #expect(abs(Int(rd16(hsv)) - 65535 / 12) < 16 && rd16(hsv + 2) == 0xFFFF && rd16(hsv + 4) == 0xFFFF)
            #expect(svcCall("CMConvertHSVToRGB", hsv, rgb, 1) == 0 && abs(Int(rd16(rgb + 2)) - 0x8000) < 16)
            let gray = svcPtr(8)
            #expect(svcCall("CMConvertRGBToGray", colors([(0xFFFF, 0xFFFF, 0xFFFF)]), gray, 1) == 0 && rd16(gray) == 0xFFFF)
            // Fixed XYZ: 1.0 is 0x8000 and 0x10000
            let fixed = svcPtr(12)
            #expect(svcCall("CMConvertXYZToFixedXYZ", xyz, fixed, 1) == 0 && abs(Int(rd32(fixed + 4)) - 0x10000) < 16)
        }

        func qdRect(_ t: Int, _ l: Int, _ b: Int, _ r: Int) -> UInt32 {
            let p = svcPtr(8)
            for (i, v) in [t, l, b, r].enumerated() { wr16(p + UInt32(i * 2), UInt16(truncatingIfNeeded: v)) }
            return p
        }

        func qdColor(_ r: Int, _ g: Int, _ b: Int) -> UInt32 {
            let p = svcPtr(6)
            wr16(p, UInt16(r)); wr16(p + 2, UInt16(g)); wr16(p + 4, UInt16(b))
            return p
        }

        /// A pixel's red, 0..255, of the current port.
        func red(_ h: Int16, _ v: Int16) -> Int {
            let c = svcPtr(6)
            tb_GetCPixel(h, v, c)
            return Int(rd16(c) >> 8)
        }

        /// The things a program draws: a painted gray, a pixel, an 8-bit
        /// and a 32-bit image copied in, text.
        func drawScene(_ gray8: UInt32, _ gray32: UInt32) {
            tb_RGBForeColor(qdColor(0x8080, 0x8080, 0x8080))
            tb_PaintRect(qdRect(0, 0, 10, 10))
            tb_SetCPixel(12, 1, qdColor(0x8080, 0x4040, 0xC0C0))
            let bits = rd32(tb_GetGWorldPixMap(currentPort()))
            tb_CopyBits(gray8, bits, qdRect(0, 0, 4, 4), qdRect(10, 0, 14, 4), 0, 0)
            tb_CopyBits(gray32, bits, qdRect(0, 0, 4, 4), qdRect(10, 10, 14, 14), 0, 0)
            tb_RGBForeColor(qdColor(0x2000, 0x6000, 0xA000))
            tb_MoveTo(2, 28)
            tb_DrawString(svcPStr("Matched"))
        }

        func currentPort() -> UInt32 {
            let port = svcPtr(4), dev = svcPtr(4)
            tb_GetGWorld(port, dev)
            return rd32(port)
        }

        /// A world's pixels, its rows' used bytes.
        func pixels(_ port: UInt32) -> [UInt8] {
            let pm = rd32(tb_GetGWorldPixMap(port))
            let base = tb_GetPixBaseAddr(tb_GetGWorldPixMap(port)), rb = UInt32(rd16(pm + 4) & 0x3FFF)
            var out: [UInt8] = []
            for y in 0..<32 { out += svcBytes(base + UInt32(y) * rb, 4 * 48) }
            return out
        }

        /// A gray image of each depth to copy in.
        func grayImages() -> (UInt32, UInt32) {
            var made: [UInt32] = []
            for depth in [8, 32] as [Int16] {
                let gw = svcPtr(4)
                #expect(tb_NewGWorld(gw, depth, qdRect(0, 0, 4, 4), 0, 0, 0) == 0)
                let saved = currentPort()
                tb_SetGWorld(rd32(gw), 0)
                #expect(tb_LockPixels(tb_GetGWorldPixMap(rd32(gw))) != 0)
                tb_RGBForeColor(qdColor(0x8080, 0x8080, 0x8080))
                tb_PaintRect(qdRect(0, 0, 4, 4))
                tb_SetGWorld(saved, 0)
                made.append(rd32(tb_GetGWorldPixMap(rd32(gw))))
            }
            return (made[0], made[1])
        }

        /// QuickDraw drawing between NCMBeginMatching and CMEndMatching is
        /// matched: from the system profile to itself it is byte for byte
        /// what it is unmatched; from straight tone curves to sRGB a half
        /// gray comes out sRGB's 188, painted, set, copied or as text.
        @Test func quickDrawDrawingIsMatched() {
            launchTestApp()
            _ = initToolbox()
            let screen = svcPtr(4), dev = svcPtr(4)
            tb_GetGWorld(screen, dev)
            let (gray8, gray32) = grayImages()
            let gw = svcPtr(4)
            #expect(tb_NewGWorld(gw, 32, qdRect(0, 0, 32, 48), 0, 0, 0) == 0)
            let port = rd32(gw)
            tb_SetGWorld(port, 0)
            #expect(tb_LockPixels(tb_GetGWorldPixMap(port)) != 0)
            tb_EraseRect(qdRect(0, 0, 32, 48))
            drawScene(gray8, gray32)
            let plain = pixels(port)
            #expect(red(5, 5) == 0x80 && red(11, 11) == 0x80)
            let indexed = red(1, 11) // the 8-bit image's gray, its table's nearest
            func srgb(_ v: Int) -> Int {
                let x = Double(v) / 255
                return Int((x <= 0.0031308 ? x * 12.92 : 1.055 * pow(x, 1 / 2.4) - 0.055) * 255 + 0.5)
            }
            // The system profile both ends, given or by default: the same bytes
            let sys = profile("CMGetSystemProfile")
            for (src, dst) in [(sys, sys), (0, 0), (sys, 0)] as [(UInt32, UInt32)] {
                tb_ForeColor(33)
                tb_EraseRect(qdRect(0, 0, 32, 48))
                let ref = svcPtr(4)
                #expect(svcCall("NCMBeginMatching", src, dst, ref) == 0 && rd32(ref) != 0)
                tb_EraseRect(qdRect(0, 0, 32, 48))
                drawScene(gray8, gray32)
                svcCall("CMEndMatching", rd32(ref))
                #expect(pixels(port) == plain)
            }
            // Straight curves to sRGB's
            let linear = variant(linear: true)
            let ref = svcPtr(4)
            #expect(svcCall("NCMBeginMatching", linear, 0, ref) == 0)
            tb_EraseRect(qdRect(0, 0, 32, 48))
            drawScene(gray8, gray32)
            for (h, v) in [(5, 5), (11, 11)] as [(Int16, Int16)] { #expect(abs(red(h, v) - 188) <= 1) }
            #expect(abs(red(1, 11) - srgb(indexed)) <= 1)
            #expect(abs(red(12, 1) - 188) <= 1)
            #expect(red(40, 2) == 0xFF) // the background: white stays white
            #expect(pixels(port) != plain)
            // Another port isn't matched
            let other = svcPtr(4)
            #expect(tb_NewGWorld(other, 32, qdRect(0, 0, 4, 4), 0, 0, 0) == 0)
            tb_SetGWorld(rd32(other), 0)
            #expect(tb_LockPixels(tb_GetGWorldPixMap(rd32(other))) != 0)
            tb_RGBForeColor(qdColor(0x8080, 0x8080, 0x8080))
            tb_PaintRect(qdRect(0, 0, 4, 4))
            #expect(red(1, 1) == 0x80)
            tb_SetGWorld(port, 0)
            svcCall("CMEndMatching", rd32(ref))
            tb_EraseRect(qdRect(0, 0, 32, 48))
            drawScene(gray8, gray32)
            #expect(pixels(port) == plain)
            // ColorSync 1.0's, with the profiles in handles
            let h = svcPtr(4)
            let lh = tb_NewHandle(0, false, false)
            let loc = svcPtr(72)
            wr16(loc, 2)
            wr32(loc + 2, lh)
            #expect(svcCall("CMCopyProfile", h, loc, linear) == 0)
            #expect(svcCall("CMBeginMatching", lh, 0, ref) == 0)
            tb_RGBForeColor(qdColor(0x8080, 0x8080, 0x8080))
            tb_PaintRect(qdRect(0, 0, 10, 10))
            #expect(abs(red(5, 5) - 188) <= 1)
            svcCall("CMEndMatching", rd32(ref))
            tb_SetGWorld(rd32(screen), rd32(dev))
        }

        /// Pictures carry their profiles in cmComment comments
        /// (NCMUseProfileComment), end them with cmEndProfile and turn
        /// matching off and on (CMEnableMatchingComment): DrawMatchedPicture
        /// heeds them, DrawPicture alone doesn't, and in a matching session
        /// it does.
        @Test func picturesCarryTheirProfiles() {
            launchTestApp()
            _ = initToolbox()
            let screen = svcPtr(4), dev = svcPtr(4)
            tb_GetGWorld(screen, dev)
            let gw = svcPtr(4)
            #expect(tb_NewGWorld(gw, 32, qdRect(0, 0, 32, 48), 0, 0, 0) == 0)
            let port = rd32(gw)
            tb_SetGWorld(port, 0)
            #expect(tb_LockPixels(tb_GetGWorldPixMap(port)) != 0)
            let linear = variant(linear: true)
            let frame = qdRect(0, 0, 32, 48)
            let pic = tb_OpenPicture(frame)
            tb_RGBForeColor(qdColor(0x8080, 0x8080, 0x8080))
            tb_PaintRect(qdRect(0, 0, 4, 4))                      // before any profile
            #expect(svcCall("NCMUseProfileComment", linear, 0) == 0)
            tb_PaintRect(qdRect(0, 10, 4, 14))                    // the linear profile's
            svcCall("CMEnableMatchingComment", 0)
            tb_PaintRect(qdRect(0, 20, 4, 24))                    // matching off
            svcCall("CMEnableMatchingComment", 1)
            tb_PaintRect(qdRect(0, 30, 4, 34))                    // on again
            tb_PicComment(221, 0, 0)                              // cmEndProfile
            tb_PaintRect(qdRect(0, 40, 4, 44))                    // the system profile's again
            tb_ClosePicture()
            func reds() -> [Int] { [1, 11, 21, 31, 41].map { red(Int16($0), 1) } }
            tb_EraseRect(frame)
            tb_DrawPicture(pic, frame)
            #expect(reds() == [0x80, 0x80, 0x80, 0x80, 0x80])
            tb_EraseRect(frame)
            svcCall("NCMDrawMatchedPicture", pic, 0, frame)
            var r = reds()
            #expect(r[0] == 0x80 && abs(r[1] - 188) <= 1 && r[2] == 0x80 && abs(r[3] - 188) <= 1 && r[4] == 0x80, "\(r)")
            // In a session (system to system), DrawPicture heeds them too
            let ref = svcPtr(4)
            #expect(svcCall("NCMBeginMatching", 0, 0, ref) == 0)
            tb_EraseRect(frame)
            tb_DrawPicture(pic, frame)
            r = reds()
            #expect(r[0] == 0x80 && abs(r[1] - 188) <= 1 && r[2] == 0x80 && r[4] == 0x80, "\(r)")
            // and the picture's profile ends with it
            tb_PaintRect(qdRect(10, 0, 14, 4))
            #expect(red(1, 11) == 0x80)
            svcCall("CMEndMatching", rd32(ref))
            // Unmatched again
            tb_EraseRect(frame)
            tb_DrawPicture(pic, frame)
            #expect(reds() == [0x80, 0x80, 0x80, 0x80, 0x80])
            tb_SetGWorld(rd32(screen), rd32(dev))
        }

        /// An ICC 4 profile of the tags given, in a pointer, opened.
        func icc4(_ cls: String, _ space: String, _ pcs: String, _ tags: [(String, [UInt8])]) -> UInt32 {
            var body: [UInt8] = []
            var table: [UInt8] = be32(UInt32(tags.count))
            let start = 128 + 4 + 12 * tags.count
            for (sig, data) in tags {
                while body.count % 4 != 0 { body.append(0) }
                table += Array(sig.utf8) + be32(UInt32(start + body.count)) + be32(UInt32(data.count))
                body += data
            }
            var header = [UInt8](repeating: 0, count: 128)
            let total = 128 + table.count + body.count
            header.replaceSubrange(0..<4, with: be32(UInt32(total)))
            header.replaceSubrange(8..<12, with: be32(0x0420_0000))
            header.replaceSubrange(12..<16, with: Array(cls.utf8))
            header.replaceSubrange(16..<20, with: Array(space.utf8))
            header.replaceSubrange(20..<24, with: Array(pcs.utf8))
            header.replaceSubrange(36..<40, with: Array("acsp".utf8))
            header.replaceSubrange(68..<80, with: be32(0xF6D6) + be32(0x10000) + be32(0xD32D))
            let bytes = header + table + body
            let p = svcPtr(bytes.count)
            for (i, b) in bytes.enumerated() { wr8(p + UInt32(i), b) }
            let loc = svcPtr(72)
            wr16(loc, 3) // cmPtrBasedProfile
            wr32(loc + 2, p)
            return made("CMOpenProfile", loc)
        }

        func fixed(_ v: Double) -> [UInt8] { be32(UInt32(bitPattern: Int32((v * 65536).rounded()))) }
        func para(_ type: Int, _ params: [Double]) -> [UInt8] {
            cat(Array("para".utf8), be32(0), be16(type), be16(0), params.flatMap { fixed($0) })
        }
        let identity = cat(Array("curv".utf8), be32(0), be32(0))

        /// A lutAtoB or lutBtoA tag: its elements in the order of the
        /// offsets (B curves, matrix, M curves, CLUT, A curves), nil for
        /// one left out.
        func mab(_ sig: String, _ inputs: Int, _ outputs: Int, _ parts: [[UInt8]?]) -> [UInt8] {
            var data: [UInt8] = []
            var offsets: [UInt32] = []
            for part in parts {
                guard let part else { offsets.append(0); continue }
                while data.count % 4 != 0 { data.append(0) }
                offsets.append(UInt32(32 + data.count))
                data += part
            }
            return cat(Array(sig.utf8), be32(0), [UInt8(inputs), UInt8(outputs), 0, 0], offsets.flatMap { be32($0) }, data)
        }

        /// Curves, each padded to four bytes.
        func curves(_ c: [[UInt8]]) -> [UInt8] {
            c.flatMap { $0 + [UInt8](repeating: 0, count: (4 - $0.count % 4) % 4) }
        }

        /// A big-endian float32, an XYZ tag of three of them, and the D50
        /// white point ColorSync connects through.
        func f32(_ v: Double) -> [UInt8] { be32(Float(v).bitPattern) }
        func xyzTag(_ x: Double, _ y: Double, _ z: Double) -> [UInt8] {
            cat(Array("XYZ ".utf8), be32(0), fixed(x), fixed(y), fixed(z))
        }
        let d50 = [0.9642, 1.0, 0.8249]

        /// A multiProcessElements piece: a segmented curve of one formula
        /// segment ('curf'/'parf'), a curve set, a float matrix, and the
        /// 'mpet' wrapper of a list of pieces.
        func curf(_ ftype: Int, _ params: [Double]) -> [UInt8] {
            cat(Array("curf".utf8), be32(0), be16(1), be16(0),
                Array("parf".utf8), be32(0), be16(ftype), be16(0), params.flatMap { f32($0) })
        }
        func cvst(_ n: Int, _ c: [UInt8]) -> [UInt8] {
            var body: [UInt8] = []
            for _ in 0..<n {
                body += c
                while body.count % 4 != 0 { body.append(0) }
            }
            return cat(Array("cvst".utf8), be32(0), be16(n), be16(n), body)
        }
        func matf(_ inc: Int, _ outc: Int, _ mat: [Double], _ off: [Double]) -> [UInt8] {
            cat(Array("matf".utf8), be32(0), be16(inc), be16(outc), (mat + off).flatMap { f32($0) })
        }
        func mpet(_ inc: Int, _ outc: Int, _ elems: [[UInt8]]) -> [UInt8] {
            var body: [UInt8] = [], table: [UInt8] = []
            let start = 16 + 8 * elems.count
            for e in elems {
                while body.count % 4 != 0 { body.append(0) }
                table += be32(UInt32(start + body.count)) + be32(UInt32(e.count))
                body += e
            }
            return cat(Array("mpet".utf8), be32(0), be16(inc), be16(outc), be32(UInt32(elems.count)), table, body)
        }

        /// ICC 4's lutAtoB and lutBtoA tables: a display profile of
        /// parametric A curves, a matrix and B curves (no CLUT) matches as
        /// the matrix and tone curve form does; a gray profile with an L*a*b*
        /// connection space goes through its CLUTs, one way and back.
        @Test func icc4Tables() {
            launchTestApp()
            let sys = profile("CMGetSystemProfile")
            // sRGB's D50 matrix, scaled for the tables' XYZ encoding (1.0 is 32768/65535)
            let m = [0.4360747, 0.3850649, 0.1430804, 0.2225045, 0.7168786, 0.0606169, 0.0139322, 0.0971045, 0.7141733]
            let k = 32768.0 / 65535
            let det = m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) + m[2] * (m[3] * m[7] - m[4] * m[6])
            let inv = [
                (m[4] * m[8] - m[5] * m[7]), (m[2] * m[7] - m[1] * m[8]), (m[1] * m[5] - m[2] * m[4]),
                (m[5] * m[6] - m[3] * m[8]), (m[0] * m[8] - m[2] * m[6]), (m[2] * m[3] - m[0] * m[5]),
                (m[3] * m[7] - m[4] * m[6]), (m[1] * m[6] - m[0] * m[7]), (m[0] * m[4] - m[1] * m[3]),
            ].map { $0 / det }
            let ones = curves([identity, identity, identity])
            // Straight A curves (gamma 1, as 'para' type 0): sRGB's half gray
            // comes out of the matrix as the linear variant's does
            let straight = curves(Array(repeating: para(0, [1.0]), count: 3))
            let a2b = mab("mAB ", 3, 3, [ones, (m.map { $0 * k } + [0, 0, 0]).flatMap { fixed($0) }, ones, nil, straight])
            let b2a = mab("mBA ", 3, 3, [ones, (inv.map { $0 / k } + [0, 0, 0]).flatMap { fixed($0) }, ones, nil, straight])
            let v4 = icc4("mntr", "RGB ", "XYZ ", [("A2B0", a2b), ("B2A0", b2a)])
            let w = made("NCWNewColorWorld", v4, sys)
            let mid = colors([(0x8000, 0x8000, 0x8000), (0, 0, 0), (0xFFFF, 0xFFFF, 0xFFFF)])
            #expect(svcCall("CWMatchColors", w, mid, 3) == 0)
            for c in 0..<3 { #expect(abs(Int(rd16(mid + UInt32(2 * c))) - 48195) < 128) }
            #expect(rd16(mid + 8) < 128 && rd16(mid + 16) > 0xFFFF - 128)
            let back = made("NCWNewColorWorld", sys, v4)
            #expect(svcCall("CWMatchColors", back, mid, 1) == 0 && abs(Int(rd16(mid)) - 0x8000) < 128)
            // sRGB's own curve as 'para' type 3, matched to the system profile: as it was
            let srgbCurve = para(3, [2.4, 1 / 1.055, 0.055 / 1.055, 1 / 12.92, 0.04045])
            let sa2b = mab("mAB ", 3, 3, [ones, (m.map { $0 * k } + [0, 0, 0]).flatMap { fixed($0) }, ones, nil,
                                          curves(Array(repeating: srgbCurve, count: 3))])
            let like = icc4("mntr", "RGB ", "XYZ ", [("A2B0", sa2b)])
            let same = made("NCWNewColorWorld", like, sys)
            let three = colors([(0x2000, 0x8000, 0xE000)])
            #expect(svcCall("CWMatchColors", same, three, 1) == 0)
            #expect(abs(Int(rd16(three)) - 0x2000) < 160 && abs(Int(rd16(three + 2)) - 0x8000) < 160 && abs(Int(rd16(three + 4)) - 0xE000) < 160)
            // Gray to L*a*b* through a 2-point CLUT: L* 0 to 100, a* and b* 0
            let clut1 = cat([2] + [UInt8](repeating: 0, count: 15), [2, 0, 0, 0], be16(0), be16(0x8080), be16(0x8080),
                            be16(0xFFFF), be16(0x8080), be16(0x8080))
            let gA2B = mab("mAB ", 1, 3, [ones, nil, nil, clut1, curves([identity])])
            // and back: L* alone, over a 2x2x2 grid of one byte
            var grid: [UInt8] = []
            for l in 0..<2 { for _ in 0..<4 { grid.append(l == 0 ? 0 : 255) } }
            let clut3 = cat([2, 2, 2] + [UInt8](repeating: 0, count: 13), [1, 0, 0, 0], grid)
            let gB2A = mab("mBA ", 3, 1, [ones, nil, nil, clut3, curves([identity])])
            let gray = icc4("mntr", "GRAY", "Lab ", [("A2B0", gA2B), ("B2A0", gB2A)])
            let g = made("NCWNewColorWorld", gray, sys)
            let half = colors([(0x8000, 0, 0)])
            #expect(svcCall("CWMatchColors", g, half, 1) == 0)
            // L* 50 is Y 0.184, sRGB's 0.466
            for c in 0..<3 { #expect(abs(Int(rd16(half + UInt32(2 * c))) - 30560) < 200, "\(rd16(half + UInt32(2 * c)))") }
            let toGray = made("NCWNewColorWorld", sys, gray)
            #expect(svcCall("CWMatchColors", toGray, half, 1) == 0 && abs(Int(rd16(half)) - 0x8000) < 200, "\(rd16(half))")
        }

        /// CMConvertProfile2to1 makes a ColorSync 1.0 profile (CMProfile)
        /// of a display profile: its own white, the primaries under it,
        /// the responses and the name; 1.0 profiles in handles match, in
        /// sessions and in pictures' cmBeginProfile comments.
        @Test func colorSync1Profiles() {
            launchTestApp()
            _ = initToolbox()
            let sys = profile("CMGetSystemProfile")
            let out = svcPtr(4)
            #expect(svcCall("CMConvertProfile2to1", sys, out) == 0)
            let h = rd32(out), p = rd32(h)
            #expect(rd32(p) == UInt32(tb_GetHandleSize(h)) && rd32(p + 8) == 0x0100)
            #expect(sig(p + 4) == "appl" && sig(p + 12) == "RGB " && sig(p + 16) == "mntr")
            #expect(abs(Int(rd16(p + 52)) - 31145) < 8 && rd16(p + 54) == 0x8000) // D65's X and Y
            // sRGB's red under D65: X 0.4124, Y 0.2126
            #expect(abs(Int(rd16(p + 64)) - 13513) < 40 && abs(Int(rd16(p + 66)) - 6966) < 40)
            #expect(rd16(p + 100) == 0 && rd16(p + 102) == 256 && rd16(p + 108) == 0)
            let name = rd32(p + 36)
            #expect(pstring(at: p + name + 2) == "sRGB Profile" && rd32(p + 40) == rd32(p))
            // Gray converts; a device link (tables) doesn't
            let gray = profile("CMGetDefaultProfileBySpace", fourCC("GRAY"))
            #expect(svcCall("CMConvertProfile2to1", gray, out) == 0 && rd16(rd32(rd32(out)) + 100) == 256)
            let linear = variant(linear: true)
            let set = svcPtr(12)
            wr16(set, 0)
            wr16(set + 2, 2)
            wr32(set + 4, linear)
            wr32(set + 8, sys)
            let link = made("CWNewLinkProfile", 0, set)
            #expect(svcStatus(svcCall("CMConvertProfile2to1", link, out)) == -171)
            // The straight-curved display as a 1.0 profile matches as it did
            #expect(svcCall("CMConvertProfile2to1", linear, out) == 0)
            let v1 = rd32(out)
            let screen = svcPtr(4), dev = svcPtr(4)
            tb_GetGWorld(screen, dev)
            let gw = svcPtr(4)
            #expect(tb_NewGWorld(gw, 32, qdRect(0, 0, 20, 20), 0, 0, 0) == 0)
            tb_SetGWorld(rd32(gw), 0)
            #expect(tb_LockPixels(tb_GetGWorldPixMap(rd32(gw))) != 0)
            let ref = svcPtr(4)
            #expect(svcCall("CMBeginMatching", v1, 0, ref) == 0)
            tb_RGBForeColor(qdColor(0x8080, 0x8080, 0x8080))
            tb_PaintRect(qdRect(0, 0, 4, 4))
            #expect(abs(red(1, 1) - 188) <= 2)
            svcCall("CMEndMatching", rd32(ref))
            // and in a picture, as 1.0's cmBeginProfile comment
            let frame = qdRect(0, 0, 20, 20)
            let pic = tb_OpenPicture(frame)
            #expect(svcCall("CMUseProfileComment", v1) == 0)
            tb_PaintRect(qdRect(0, 0, 4, 4))
            tb_ClosePicture()
            tb_EraseRect(frame)
            svcCall("CMDrawMatchedPicture", pic, 0, frame)
            #expect(abs(red(1, 1) - 188) <= 2)
            tb_SetGWorld(rd32(screen), rd32(dev))
        }

        /// A ColorSync 1.0 profile (CMProfile) opened as itself: its header
        /// is the 1.0 CMHeader and its four elements (chromaticities, the
        /// response, the name, custom data) read with the 1.0 element tags.
        /// It can't be modified, and matches as the ICC profile it amounts to.
        @Test func colorSync1ProfileOpened() {
            launchTestApp()
            let sys = profile("CMGetSystemProfile")
            let out = svcPtr(4)
            #expect(svcCall("CMConvertProfile2to1", sys, out) == 0)
            let h = rd32(out) // a handle of ColorSync 1.0 bytes
            let loc = svcPtr(72)
            wr16(loc, 2) // cmHandleBasedProfile
            wr32(loc + 2, h)
            let p = made("CMOpenProfile", loc)
            #expect(p != 0)
            // The 1.0 header: version 0x0100, the space at 12, the class at 16.
            let header = svcPtr(128)
            #expect(svcCall("CMGetProfileHeader", p, header) == 0)
            #expect(rd32(header + 8) == 0x0100 && sig(header + 12) == "RGB " && sig(header + 16) == "mntr")
            // Chromaticities, the response and the name are there; no custom data.
            let count = svcPtr(4)
            #expect(svcCall("CMCountProfileElements", p, count) == 0 && rd32(count) == 3)
            let found = svcPtr(1)
            for tag in ["chrm", "trc ", "name"] {
                #expect(svcCall("CMProfileElementExists", p, fourCC(tag), found) == 0 && rd8(found) == 1, "\(tag)")
            }
            #expect(svcCall("CMProfileElementExists", p, fourCC("cust"), found) == 0 && rd8(found) == 0)
            // Chromaticities: the 36-byte primaries block.
            let size = svcPtr(4), buf = svcPtr(1600)
            wr32(size, 1600)
            #expect(svcCall("CMGetProfileElement", p, fourCC("chrm"), size, buf) == 0 && rd32(size) == 36)
            // The response: nine counts then the data (0, 256, 256, 256, ...).
            wr32(size, 1600)
            #expect(svcCall("CMGetProfileElement", p, fourCC("trc "), size, buf) == 0)
            #expect(rd32(size) == UInt32(18 + 2 * (256 * 3)) && rd16(buf) == 0 && rd16(buf + 2) == 256)
            // The name: a CMIString (script word, then a Pascal string).
            wr32(size, 1600)
            #expect(svcCall("CMGetProfileElement", p, fourCC("name"), size, buf) == 0 && pstring(at: buf + 2) == "sRGB Profile")
            // A part of an element, from an offset.
            wr32(size, 2)
            #expect(svcCall("CMGetPartialProfileElement", p, fourCC("trc "), 2, size, buf) == 0 && rd16(buf) == 256)
            // Indexed access walks the present elements in order.
            let itag = svcPtr(4)
            #expect(svcCall("CMGetIndProfileElementInfo", p, 1, itag, size, 0) == 0 && sig(itag) == "chrm")
            #expect(svcCall("CMGetIndProfileElementInfo", p, 3, itag, size, 0) == 0 && sig(itag) == "name")
            #expect(svcStatus(svcCall("CMGetIndProfileElementInfo", p, 4, itag, size, 0)) == -4201)
            // A 1.0 profile can't be modified (cmCantCopyModifiedV1Profile).
            #expect(svcStatus(svcCall("CMSetProfileElement", p, fourCC("trc "), 2, buf)) == -4215)
            #expect(svcStatus(svcCall("CMRemoveProfileElement", p, fourCC("chrm"))) == -4215)
            #expect(svcStatus(svcCall("CMSetProfileHeader", p, header)) == -4215)
            // It validates, and matches as the sRGB display profile it is.
            let valid = svcPtr(1)
            #expect(svcCall("CMValidateProfile", p, valid, svcPtr(1)) == 0 && rd8(valid) == 1)
            let w = made("NCWNewColorWorld", p, sys)
            let c = colors([(0x8000, 0x4000, 0xC000)])
            #expect(svcCall("CWMatchColors", w, c, 1) == 0)
            #expect(abs(Int(rd16(c)) - 0x8000) < 600 && abs(Int(rd16(c + 2)) - 0x4000) < 600 && abs(Int(rd16(c + 4)) - 0xC000) < 600)
            svcCall("CWDisposeColorWorld", w)
            #expect(svcCall("CMCloseProfile", p) == 0)
        }

        /// ICC 4's multiProcessElement tables (the 'mpet' type under the
        /// DToB/BToD tags): a display profile of a curve set and a float
        /// matrix matches as its matrix-and-curve form does.
        @Test func multiProcessElements() {
            launchTestApp()
            let sys = profile("CMGetSystemProfile")
            let m = [0.4360747, 0.3850649, 0.1430804, 0.2225045, 0.7168786, 0.0606169, 0.0139322, 0.0971045, 0.7141733]
            let det = m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) + m[2] * (m[3] * m[7] - m[4] * m[6])
            let inv = [
                (m[4] * m[8] - m[5] * m[7]), (m[2] * m[7] - m[1] * m[8]), (m[1] * m[5] - m[2] * m[4]),
                (m[5] * m[6] - m[3] * m[8]), (m[0] * m[8] - m[2] * m[6]), (m[2] * m[3] - m[0] * m[5]),
                (m[3] * m[7] - m[4] * m[6]), (m[1] * m[6] - m[0] * m[7]), (m[0] * m[4] - m[1] * m[3]),
            ].map { $0 / det }
            // Linear curves (gamma 1, a one-segment parametric curve) and the
            // D50 matrix; the connection XYZ is a float as it is, unscaled.
            let lin = curf(0, [1, 1, 0, 0])
            let d2b = mpet(3, 3, [cvst(3, lin), matf(3, 3, m, [0, 0, 0])])
            let b2d = mpet(3, 3, [matf(3, 3, inv, [0, 0, 0]), cvst(3, lin)])
            let v = icc4("mntr", "RGB ", "XYZ ", [("D2B0", d2b), ("B2D0", b2d)])
            let w = made("NCWNewColorWorld", v, sys)
            let mid = colors([(0x8000, 0x8000, 0x8000), (0, 0, 0), (0xFFFF, 0xFFFF, 0xFFFF)])
            #expect(svcCall("CWMatchColors", w, mid, 3) == 0)
            for c in 0..<3 { #expect(abs(Int(rd16(mid + UInt32(2 * c))) - 48195) < 300, "\(rd16(mid + UInt32(2 * c)))") }
            #expect(rd16(mid + 8) < 300 && rd16(mid + 16) > 0xFFFF - 300)
            let back = made("NCWNewColorWorld", sys, v)
            #expect(svcCall("CWMatchColors", back, mid, 1) == 0 && abs(Int(rd16(mid)) - 0x8000) < 300)
        }

        /// Absolute colorimetric scales each end's colors to its media white:
        /// matching to a profile whose white differs tints a neutral, where
        /// relative colorimetric (which maps white to white) leaves it alone.
        @Test func absoluteColorimetric() {
            launchTestApp()
            let m = [0.4360747, 0.3850649, 0.1430804, 0.2225045, 0.7168786, 0.0606169, 0.0139322, 0.0971045, 0.7141733]
            func matrixProfile(_ wx: Double, _ wy: Double, _ wz: Double) -> UInt32 {
                icc4("mntr", "RGB ", "XYZ ", [
                    ("rXYZ", xyzTag(m[0], m[3], m[6])), ("gXYZ", xyzTag(m[1], m[4], m[7])),
                    ("bXYZ", xyzTag(m[2], m[5], m[8])),
                    ("rTRC", identity), ("gTRC", identity), ("bTRC", identity),
                    ("wtpt", xyzTag(wx, wy, wz)),
                ])
            }
            func setIntent(_ p: UInt32, _ intent: UInt32) {
                let hp = svcPtr(128)
                #expect(svcCall("CMGetProfileHeader", p, hp) == 0)
                wr32(hp + 64, intent)
                #expect(svcCall("CMSetProfileHeader", p, hp) == 0)
            }
            let a = matrixProfile(d50[0], d50[1], d50[2])         // white D50
            let same = matrixProfile(d50[0], d50[1], d50[2])      // the same white
            let warm = matrixProfile(d50[0] * 0.8, d50[1], d50[2]) // less X in the white
            // Relative colorimetric: the white is ignored, so a neutral passes through.
            setIntent(a, 1)
            let rel = colors([(0x8000, 0x8000, 0x8000)])
            #expect(svcCall("CWMatchColors", made("NCWNewColorWorld", a, warm), rel, 1) == 0)
            for k in 0..<3 { #expect(abs(Int(rd16(rel + UInt32(2 * k))) - 0x8000) < 400, "\(rd16(rel + UInt32(2 * k)))") }
            // Absolute colorimetric to the warmer white shifts the neutral's red.
            setIntent(a, 3)
            let abs3 = colors([(0x8000, 0x8000, 0x8000)])
            #expect(svcCall("CWMatchColors", made("NCWNewColorWorld", a, warm), abs3, 1) == 0)
            #expect(abs(Int(rd16(abs3)) - 0x8000) > 2000, "\(rd16(abs3))")
            // With matching white points the scaling cancels: a neutral again.
            let eq = colors([(0x8000, 0x8000, 0x8000)])
            #expect(svcCall("CWMatchColors", made("NCWNewColorWorld", a, same), eq, 1) == 0)
            for k in 0..<3 { #expect(abs(Int(rd16(eq + UInt32(2 * k))) - 0x8000) < 400, "\(rd16(eq + UInt32(2 * k)))") }
        }

        /// 68k programs call _CMDispatch, the selector in D0's low word.
        /// A TIFF of 2 by 1 RGB pixels, 8 bits a sample, uncompressed.
        func smallTIFF() -> [UInt8] {
            func e(_ tag: Int, _ type: Int, _ count: Int, _ value: UInt32) -> [UInt8] {
                be16(tag) + be16(type) + be32(UInt32(count)) + be32(value)
            }
            let entries = 9, ifdEnd = 8 + 2 + 12 * entries + 4
            let bpsAt = UInt32(ifdEnd), dataAt = UInt32(ifdEnd + 6)
            var b: [UInt8] = Array("MM".utf8) + be16(42) + be32(8) + be16(entries)
            b += e(256, 3, 1, 2 << 16) + e(257, 3, 1, 1 << 16) + e(258, 3, 3, bpsAt) + e(259, 3, 1, 1 << 16)
            b += e(262, 3, 1, 2 << 16) + e(273, 4, 1, dataAt) + e(277, 3, 1, 3 << 16) + e(278, 3, 1, 1 << 16)
            b += e(279, 4, 1, 6) + be32(0)
            b += be16(8) + be16(8) + be16(8) + [255, 0, 0, 0, 0, 255]
            return b
        }

        /// A JPEG's segments without a decodable scan: SOI, JFIF, a frame of three components, the scan's header, EOI.
        func shellJPEG() -> [UInt8] {
            var b: [UInt8] = [0xFF, 0xD8]
            b += [0xFF, 0xE0, 0, 16] + Array("JFIF".utf8) + [0, 1, 1, 0, 0, 1, 0, 1, 0, 0]
            b += [0xFF, 0xC0, 0, 17, 8, 0, 1, 0, 2, 3, 1, 0x11, 0, 2, 0x11, 1, 3, 0x11, 1]
            b += [0xFF, 0xDA, 0, 12, 3, 1, 0, 2, 0x11, 3, 0x11, 0, 63, 0, 0x12, 0x34]
            b += [0xFF, 0xD9]
            return b
        }

        /// The image calls: profiles embedded in TIFF and JPEG files, taken
        /// out, read back; a TIFF matched to gray.
        @Test func imagesCarryProfiles() throws {
            let dir = launchTestApp()
            let tif = dir.appendingPathComponent("In.tif"), jpg = dir.appendingPathComponent("In.jpg")
            try Data(smallTIFF()).write(to: tif)
            try Data(shellJPEG()).write(to: jpg)
            let tspec = svcPtr(Int(FSSpec_SIZEOF)), jspec = svcPtr(Int(FSSpec_SIZEOF)), out = svcPtr(Int(FSSpec_SIZEOF))
            fm_spec_for_path(tif.path, tspec)
            fm_spec_for_path(jpg.path, jspec)
            let space = svcPtr(4), count = svcPtr(4)
            #expect(svcCall("CMValidImage", tspec) == 0 && svcCall("CMValidImage", jspec) == 0)
            #expect(svcCall("CMGetImageSpace", tspec, space) == 0 && sig(space) == "RGB ")
            #expect(svcCall("CMGetImageSpace", jspec, space) == 0 && sig(space) == "RGB ")
            #expect(svcCall("CMCountImageProfiles", tspec, count) == 0 && rd32(count) == 0)
            let sys = profile("CMGetSystemProfile")
            let gray = profile("CMGetDefaultProfileBySpace", fourCC("GRAY"))
            // Embedded in place, then read back whole.
            for spec in [tspec, jspec] {
                #expect(svcCall("CMEmbedImage", spec, 0, 0, sys) == 0)
                #expect(svcCall("CMCountImageProfiles", spec, count) == 0 && rd32(count) == 1)
                let got = profile("CMGetIndImageProfile", spec, 1)
                #expect(description(got) == "sRGB Profile")
                #expect(svcStatus(svcCall("CMGetIndImageProfile", spec, 2, svcPtr(4))) == -4201) // cmIndexRangeErr
                // A gray profile doesn't fit an RGB image.
                #expect(svcStatus(svcCall("CMEmbedImage", spec, 0, 0, gray)) == -4222)
            }
            // The TIFF is still a TIFF its readers can use: the same pixels after the new IFD.
            #expect(svcCall("CMGetImageSpace", tspec, space) == 0 && sig(space) == "RGB ")
            // Taken out into another file, which then has none; that file isn't replaced unasked.
            gmemcpy(out, tspec, 6)
            guestPString("Out.tif", at: out + 6)
            #expect(svcCall("CMUnembedImage", tspec, out, 0) == 0)
            #expect(svcCall("CMCountImageProfiles", out, count) == 0 && rd32(count) == 0)
            #expect(svcCall("CMCountImageProfiles", tspec, count) == 0 && rd32(count) == 1)
            #expect(svcStatus(svcCall("CMUnembedImage", tspec, out, 0)) == -48)
            #expect(svcCall("CMSetIndImageProfile", out, 0, 0, 1, sys) == 0)
            #expect(svcCall("CMCountImageProfiles", out, count) == 0 && rd32(count) == 1)
            // Matched to gray: a gray TIFF with the gray profile in it; sRGB's red is lighter than its blue.
            gmemcpy(out, tspec, 6)
            guestPString("Gray.tif", at: out + 6)
            #expect(svcCall("CMMatchImage", tspec, out, 0, 0, 0, 0, gray) == 0)
            #expect(svcCall("CMGetImageSpace", out, space) == 0 && sig(space) == "GRAY")
            let got = profile("CMGetIndImageProfile", out, 1)
            #expect(description(got) == "Generic Gray Profile")
            let bytes = [UInt8](try Data(contentsOf: dir.appendingPathComponent("Gray.tif")))
            let red = Int(bytes[bytes.count - 2]), blue = Int(bytes[bytes.count - 1])
            #expect(red > blue && blue > 0 && red < 255)
            #expect(svcCall("CMValidImage", svcPtr(Int(FSSpec_SIZEOF))) != 0)
        }

        /// The system profile and the defaults a program (or the control
        /// panel) chooses are kept in "ColorSync Preferences" in the
        /// System Folder and are there the next run.
        @Test func chosenProfilesPersistAcrossRuns() {
            forgetColorSyncPrefs()
            defer { forgetColorSyncPrefs() } // don't leave them for later tests
            launchTestApp()
            // The Generic Gray profile: a file in the ColorSync Profiles folder.
            let gray = profile("CMGetDefaultProfileBySpace", fourCC("GRAY"))
            #expect(description(gray) == "Generic Gray Profile")
            let loc = svcPtr(72)
            #expect(svcCall("CMGetProfileLocation", gray, loc) == 0 && rd16(loc) == 1)
            // Choose it as the system profile and the output default.
            #expect(svcCall("CMSetSystemProfile", loc + 2) == 0)
            #expect(svcCall("CMSetDefaultProfileByUse", fourCC("outp"), gray) == 0)
            #expect(svcCall("CMCloseProfile", gray) == 0)
            // A restart forgets the in-memory choices; they come back from
            // the Preferences file, which the test System Folder still has.
            colorsync_reset()
            #expect(description(profile("CMGetSystemProfile")) == "Generic Gray Profile")
            #expect(description(profile("CMGetProfileByAVID", 1)) == "Generic Gray Profile")
            #expect(description(profile("CMGetDefaultProfileByUse", fourCC("outp"))) == "Generic Gray Profile")
            // A space with no choice still falls back to Blue Box's own.
            #expect(description(profile("CMGetDefaultProfileBySpace", fourCC("RGB "))) == "sRGB Profile")
        }

        @Test func fromA68kProgram() {
            launchTestApp()
            let version = svcPtr(4)
            #expect(run68k([
                0x598F, 0x2F3C, UInt16(version >> 16), UInt16(version & 0xFFFF), // SUBQ.L #4,SP; MOVE.L #version,-(SP)
                0x203C, 0x0004, 0x0066, 0xABEE, 0x2E1F,                           // MOVE.L #$40066,D0; _CMDispatch; MOVE.L (SP)+,D7
                0xA9F4,
            ]) == "ExitToShell")
            #expect(g_cpu!.pointee.d.7 == 0 && rd32(version) == 0x0250)
            let out = svcPtr(4)
            #expect(run68k([
                0x598F, 0x2F3C, UInt16(out >> 16), UInt16(out & 0xFFFF), // CMGetSystemProfile(&out)
                0x203C, 0x0004, 0x0018, 0xABEE, 0x2E1F, 0xA9F4,
            ]) == "ExitToShell")
            #expect(g_cpu!.pointee.d.7 == 0 && description(rd32(out)) == "sRGB Profile")
        }
    }
}

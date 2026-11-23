import CCore
import CPU68K
import CPUPPC
import Foundation
import Testing
import Toolbox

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

        /// 68k programs call _CMDispatch, the selector in D0's low word.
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

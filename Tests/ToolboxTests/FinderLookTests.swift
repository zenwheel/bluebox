import CCore
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// How Mac OS 8's Finder looks: its icons (the System file's families,
    /// drawn shaded, and the open transform) and its icons' names (the
    /// views font, applFont in its defaults, which it takes by name).
    @Suite struct FinderLook {
        func rect(_ t: Int, _ l: Int, _ b: Int, _ r: Int) -> UInt32 {
            let p = tb_NewPtr(8, false, true)
            for (i, v) in [t, l, b, r].enumerated() { wr16(p + UInt32(i * 2), UInt16(bitPattern: Int16(v))) }
            return p
        }

        func os(_ s: String) -> Int32 { Int32(bitPattern: fourCC(s)) }

        /// A 32-bit GWorld, current, filled white.
        func gworld(_ w: Int = 64, _ h: Int = 64) {
            _ = initToolbox()
            let gw = tb_NewPtr(4, false, true)
            #expect(tb_NewGWorld(gw, 32, rect(0, 0, h, w), 0, 0, 0) == 0)
            tb_SetGWorld(rd32(gw), 0)
            _ = tb_LockPixels(tb_GetGWorldPixMap(rd32(gw)))
            tb_EraseRect(rect(0, 0, h, w))
        }

        func pixel(_ h: Int, _ v: Int) -> (UInt16, UInt16, UInt16) {
            let c = tb_NewPtr(6, false, true)
            tb_GetCPixel(Int16(h), Int16(v), c)
            return (rd16(c), rd16(c + 2), rd16(c + 4))
        }

        func plotSystemIcon(_ type: String, transform: Int16 = 0) {
            let out = tb_NewPtr(4, false, true)
            #expect(tb_GetIconRef(0, os("macs"), os(type), out) == 0)
            #expect(tb_PlotIconRef(rect(0, 0, 32, 32), 0, transform, 0, rd32(out)) == 0)
        }

        /// The folder is drawn shaded, as Mac OS 8's was: a black outline,
        /// a white edge inside it at the top left, the lavender face and a
        /// darker edge at the bottom right (it had been a flat outline).
        @Test func theFolderIsShaded() {
            launchTestApp()
            gworld()
            plotSystemIcon("fldr")
            let white: (UInt16, UInt16, UInt16) = (0xFFFF, 0xFFFF, 0xFFFF)
            #expect(pixel(1, 15) == (0, 0, 0))                  // outline
            #expect(pixel(2, 15) == white)                      // lit edge
            #expect(pixel(15, 15) == (0xCCCC, 0xCCCC, 0xFFFF))  // face
            #expect(pixel(30, 15) == (0x9999, 0x9999, 0xFFFF))  // shaded edge
            #expect(pixel(25, 3) == white)                      // not drawn above the body
            #expect(pixel(5, 6) == (0, 0, 0))                   // the tab's top
        }

        /// The special folders have their pictures, and folder kinds with
        /// no icon of the system's are folders, not documents.
        @Test func specialFoldersAreBadged() {
            launchTestApp()
            let folder = tb_NewPtr(4, false, true), fonts = tb_NewPtr(4, false, true)
            #expect(tb_GetIconRef(0, os("macs"), os("fldr"), folder) == 0)
            #expect(tb_GetIconRef(0, os("macs"), os("font"), fonts) == 0)
            #expect(rd32(folder) != rd32(fonts))
            #expect(iconservices_knows_type(UInt32(0x7072_66C4)))  // 'prfƒ', Preferences
            #expect(!iconservices_knows_type(UInt32(0x6E65_74C4)))  // 'netƒ': a plain folder
            // Mac OS 8's others have pictures of their own: Help, Scripts,
            // Scripting Additions, Contextual Menu Items, Control Strip
            // Modules, Application Support, Printer Descriptions, Launcher
            // Items and the disabled folders, each different
            let kinds: [UInt32] = [0xC468_6C70, 0x7363_72C4, 0xC473_6372, fourCC("cmnu"), 0x7364_76C4, fourCC("asup"),
                                   fourCC("ppdf"), fourCC("laun"), fourCC("extD"), fourCC("ctrD"), fourCC("macD"),
                                   fourCC("strD"), fourCC("shdD"), fourCC("extn"), fourCC("ctrl"), fourCC("fldr")]
            var refs = Set<UInt32>()
            for k in kinds {
                let r = tb_NewPtr(4, false, true)
                #expect(tb_GetIconRef(0, os("macs"), Int32(bitPattern: k), r) == 0)
                refs.insert(rd32(r))
            }
            #expect(refs.count == kinds.count)
            // Mac OS 8.1's Finder's own kinds, as Icon Services' types
            #expect(iconservices_finder_kind_icon(0x6170_73C4) == fourCC("asup"))  // 'apsƒ'
            #expect(iconservices_finder_kind_icon(0x7363_72C4) == 0xC473_6372)     // its 'scrƒ': Scripting Additions
            #expect(iconservices_finder_kind_icon(0x6465_78C4) == fourCC("extD"))  // 'dexƒ'
            #expect(iconservices_finder_kind_icon(0x6E65_74C4) == 0)               // 'netƒ'
        }

        /// An open icon (a disk or folder whose window is open) is its
        /// shape in a black and white dot pattern, outlined; it had been a
        /// flat grey slab.
        @Test func anOpenIconIsPatterned() {
            launchTestApp()
            gworld()
            plotSystemIcon("fldr", transform: 3)
            #expect(pixel(1, 15) == (0, 0, 0))
            let a = pixel(15, 15), b = pixel(16, 15)
            #expect(Set([a.0, b.0]) == Set([0, 0xFFFF]))
            #expect(a.0 == a.1 && a.1 == a.2)
            #expect(pixel(25, 3) == (0xFFFF, 0xFFFF, 0xFFFF))
        }

        /// Mac OS 9.1's Finder asks GetIconRefFromFolder for every folder
        /// and leaves the special folders' badges to Icon Services (8.1's
        /// works out the kind itself): the System Folder is the System
        /// Folder's icon, Control Panels and Preferences theirs, and any
        /// other folder the plain one.  It had been the plain one for all.
        @Test func specialFoldersFromIconServices() {
            launchTestApp()
            func found(_ type: String) -> (Int16, Int32) {
                let vp = tb_NewPtr(8, false, true)
                #expect(tb_FindFolder(-1, os(type), 1, vp, vp + 2) == 0)
                return (Int16(bitPattern: rd16(vp)), Int32(bitPattern: rd32(vp + 2)))
            }
            func fromFolder(_ f: (Int16, Int32)) -> UInt32 {
                let out = tb_NewPtr(4, false, true)
                #expect(tb_GetIconRefFromFolder(f.0, 0, f.1, 0, 0, out) == 0)
                return rd32(out)
            }
            func system(_ type: String) -> UInt32 { system(os(type)) }
            func system(_ type: Int32) -> UInt32 {
                let out = tb_NewPtr(4, false, true)
                #expect(tb_GetIconRef(0, os("macs"), type, out) == 0)
                return rd32(out)
            }
            let sys = found("macs")
            #expect(fromFolder(sys) == system("macs"))
            #expect(fromFolder(found("ctrl")) == system("ctrl"))
            #expect(fromFolder(found("pref")) == system(Int32(bitPattern: 0x7072_66C4)))  // 'prfƒ'
            #expect(fromFolder(found("font")) == system("font"))
            #expect(fromFolder(found("extD")) == system("extD"))  // Extensions (Disabled)
            #expect(fromFolder(found("laun")) == system("laun"))  // Launcher Items
            #expect(fromFolder(found("sdev")) == system(Int32(bitPattern: 0x7364_76C4)))  // 'sdvƒ'
            #expect(fromFolder(found("asup")) == system("asup"))
            #expect(system("macs") != system("fldr"))
            // a folder of the user's own in the System Folder: plain
            let spec = tb_NewPtr(80, false, true), name = tb_NewPtr(64, false, true), id = tb_NewPtr(4, false, true)
            guestPString("Plain Folder", at: name)
            var host = [CChar](repeating: 0, count: 1024)
            #expect(fm_host_path(sys.0, sys.1, name, true, &host, host.count))
            let path = String(cString: host)
            try? FileManager.default.removeItem(atPath: path)
            fm_volume_changed()
            defer { try? FileManager.default.removeItem(atPath: path) }
            _ = tb_FSMakeFSSpec(sys.0, sys.1, name, spec)
            #expect(tb_FSpDirCreate(spec, 0, id) == 0)
            #expect(fromFolder((sys.0, Int32(bitPattern: rd32(id)))) == system("fldr"))
            // FindFolder with nothing made: the standard folder types
            #expect(fm_standard_folder_type(sys.0, sys.1) == fourCC("macs"))
            #expect(fm_standard_folder_type(sys.0, 2) == 0)
        }

        /// Plain host text keeps where the Finder put it, without a sidecar:
        /// in the catalog by its path.  It was lost with the sidecar, and
        /// Mac OS 8.1's Finder placed a desktop file again each time it
        /// looked, drawing it at (-1, -1) under the menu bar meanwhile.
        @Test func hostTextKeepsItsPlace() {
            launchTestApp()
            let vp = tb_NewPtr(8, false, true)
            #expect(tb_FindFolder(-1, os("desk"), 1, vp, vp + 2) == 0)
            let vref = Int16(bitPattern: rd16(vp)), dir = Int32(bitPattern: rd32(vp + 2))
            let spec = tb_NewPtr(80, false, true), name = tb_NewPtr(64, false, true)
            guestPString("Placed.txt", at: name)
            var host = [CChar](repeating: 0, count: 1024)
            #expect(fm_host_path(vref, dir, name, true, &host, host.count))
            let path = String(cString: host), side = (path as NSString).deletingLastPathComponent + "/._Placed.txt"
            try? "text".write(toFile: path, atomically: true, encoding: .utf8)
            fm_volume_changed()
            defer {
                _ = tb_FSMakeFSSpec(vref, dir, name, spec)
                _ = tb_FSpDelete(spec)
            }
            _ = tb_FSMakeFSSpec(vref, dir, name, spec)
            let fi = tb_NewPtr(16, false, true)
            #expect(tb_FSpGetFInfo(spec, fi) == 0)
            #expect(rd32(fi) == fourCC("TEXT") && rd16(fi + 8) == 0 && rd32(fi + 10) == 0)
            wr16(fi + 8, 0x0100)       // has been inited
            wr16(fi + 10, 92)          // v
            wr16(fi + 12, 960)         // h
            #expect(tb_FSpSetFInfo(spec, fi) == 0)
            #expect(!FileManager.default.fileExists(atPath: side))
            let back = tb_NewPtr(16, false, true)
            #expect(tb_FSpGetFInfo(spec, back) == 0)
            #expect(rd32(back) == fourCC("TEXT") && rd16(back + 8) == 0x0100)
            #expect(rd16(back + 10) == 92 && rd16(back + 12) == 960)
            // renamed, it keeps it; deleted, it is forgotten
            let movedName = tb_NewPtr(64, false, true)
            guestPString("Moved.txt", at: movedName)
            #expect(tb_FSpRename(spec, movedName) == 0)
            let moved = tb_NewPtr(80, false, true)
            _ = tb_FSMakeFSSpec(vref, dir, movedName, moved)
            #expect(tb_FSpGetFInfo(moved, back) == 0 && rd16(back + 12) == 960)
            #expect(tb_FSpDelete(moved) == 0)
            try? "again".write(toFile: path, atomically: true, encoding: .utf8)
            fm_volume_changed()
            #expect(tb_FSpGetFInfo(spec, back) == 0 && rd32(back + 10) == 0)
        }

        /// DMDrawDesktopRegion inside an update leaves the window's visRgn
        /// as BeginUpdate made it.  It recomputed every window's visRgn, so
        /// Mac OS 9.1's Finder, which draws the desktop under an icon in
        /// its desktop window's update, then painted a selected disk's
        /// label box outside the update (only the icon had changed) and
        /// skipped its name: a black box with no name.
        @Test func desktopDrawnInAnUpdateKeepsTheUpdatesVisRgn() {
            launchTestApp()
            _ = initToolbox()
            let title = tb_NewPtr(256, false, true)
            guestPString("Desk", at: title)
            let w = tb_NewCWindow(0, rect(60, 60, 260, 360), title, 1, 0, 0xFFFF_FFFF, 0, 0)
            tb_SetPort(w)
            tb_BeginUpdate(w)
            tb_EndUpdate(w)
            tb_InvalRect(rect(10, 10, 20, 20))
            tb_BeginUpdate(w)
            let vis = rd32(w + 24)  // visRgn
            func bbox() -> [Int16] { (0..<4).map { Int16(bitPattern: rd16(rd32(vis) + 2 + UInt32($0 * 2))) } }
            #expect(bbox() == [10, 10, 20, 20])
            let area = tb_NewRgn()
            tb_RectRgn(area, rect(70, 70, 80, 80))
            tb_DMDrawDesktopRegion(area)
            #expect(bbox() == [10, 10, 20, 20])
            tb_EndUpdate(w)
            #expect(bbox() != [10, 10, 20, 20])
            tb_DisposeWindow(w)
        }

        /// The dark pixels of a string drawn at the pen, as rows.
        func drawn(_ s: String, font: Int16, size: Int16) -> [String] {
            tb_EraseRect(rect(0, 0, 64, 128))
            tb_TextFont(font)
            tb_TextSize(size)
            tb_TextFace(0)
            tb_TextMode(1)
            tb_MoveTo(4, 20)
            let p = tb_NewPtr(256, false, true)
            guestPString(s, at: p)
            tb_DrawString(p)
            return (8..<24).map { v in String((0..<100).map { h in pixel(h, v).0 < 0x8000 ? "#" : "." }) }
        }

        /// Finder 8.1 takes its views font by name: GetFontName(applFont),
        /// then GetFNum.  GetFontName answered nothing for applFont, and
        /// GetFNum("") is the system font, so icon names were Charcoal 10
        /// scaled from 12.  Now they are Geneva 10, as on a real Mac.
        @Test func iconNamesAreInGeneva() {
            launchTestApp()
            let name = tb_NewPtr(256, false, true), num = tb_NewPtr(2, false, true)
            tb_GetFontName(1, name)
            #expect(guestPStringValue(name) == "Geneva")
            tb_GetFNum(name, num)
            #expect(rd16(num) == 3)
            let sys = rd16(0x0BA6)
            wr16(0x0BA6, 2002)
            tb_GetFontName(0, name)
            #expect(guestPStringValue(name) == "Charcoal")
            wr16(0x0BA6, sys)
            // The name drawn as the Finder draws it is Geneva 10's pixels.
            gworld(128, 64)
            let finder = drawn("System Folder", font: Int16(bitPattern: rd16(num)), size: 10)
            #expect(finder == drawn("System Folder", font: 3, size: 10))
            #expect(finder != drawn("System Folder", font: 2002, size: 10))
            #expect(finder.joined().filter { $0 == "#" }.count > 40)
            // Geneva 10's capital S: 7 rows tall, its top a stroke of
            // several pixels, not cut into Charcoal's scaled pieces.
            let rows = finder.filter { $0.contains("#") }
            #expect(rows.count >= 8 && rows.count <= 11)
        }
    }
}

private func guestPStringValue(_ p: UInt32) -> String {
    let n = Int(rd8(p))
    return String(decoding: (0..<n).map { rd8(p + 1 + UInt32($0)) }, as: UTF8.self)
}

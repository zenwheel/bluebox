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
            #expect(!iconservices_knows_type(UInt32(0x7363_72C4)))  // 'scrƒ': a plain folder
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

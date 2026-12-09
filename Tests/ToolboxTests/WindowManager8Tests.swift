import CCore
import Testing
import Toolbox

extension BlueBox {
    /// The Window Manager's Mac OS 8 and 8.5 calls: windows by class,
    /// floating ones passed over, regions, collapsing and properties.
    @Suite struct WindowManager8 {
        func rect(_ top: Int16, _ left: Int16, _ bottom: Int16, _ right: Int16) -> UInt32 {
            let r = tb_NewPtr(8, false, true)
            wr16(r, UInt16(bitPattern: top)); wr16(r + 2, UInt16(bitPattern: left))
            wr16(r + 4, UInt16(bitPattern: bottom)); wr16(r + 6, UInt16(bitPattern: right))
            return r
        }

        func bbox(_ rgn: UInt32) -> [Int16] {
            let p = rd32(rgn)
            return (0..<4).map { Int16(bitPattern: rd16(p + 2 + UInt32($0) * 2)) }
        }

        func newWindow(_ cls: UInt32, _ attrs: UInt32, _ r: UInt32) -> UInt32 {
            let out = tb_NewPtr(4, false, true)
            #expect(tb_CreateNewWindow(cls, attrs, r, out) == 0)
            let w = rd32(out)
            tb_ShowWindow(w)
            return w
        }

        /// GetNewWindow places a window by the position word after its
        /// WIND's title, as System 7's did: Starry Night's registration
        /// window, at 0, 0 in its WIND (its title bar off the screen, under
        /// the menu bar), is centred where alerts go on the main screen, and
        /// shown there.  Without the word it stays where its WIND says.
        @Test func aWindowIsPlacedByItsPositionWord() {
            func wind(_ pos: UInt16?) -> [UInt8] {
                var d = cat(be16(0), be16(0), be16(265), be16(400), be16(5), be16(1), be16(0), be32(0),
                            [4], Array("Nag!".utf8))
                if d.count % 2 == 1 { d.append(0) }
                if let pos { d += be16(Int(pos)) }
                return d
            }
            launchTestApp([TestResource(type: "WIND", id: 128, data: wind(0x300A)),
                           TestResource(type: "WIND", id: 129, data: wind(nil)),
                           TestResource(type: "WIND", id: 130, data: wind(0x280A))])
            _ = initToolbox()
            var sw: Int32 = 0, sh: Int32 = 0
            machine_screen_size(&sw, &sh)
            let mbar = Int(Int16(bitPattern: rd16(UInt32(LM_MBarHeight))))
            let w = tb_GetNewCWindow(128, 0, 0xFFFF_FFFF)
            let s = bbox(WindowRecord_strucRgn(w)).map(Int.init)
            #expect(WindowRecord_visible(w) != 0)
            let room = Int(sh) - mbar - (s[2] - s[0])
            #expect(s[0] == mbar + room / 5, "where alerts go: a fifth of the room above it")
            #expect(s[1] == (Int(sw) - (s[3] - s[1])) / 2, "centred across")
            let centred = tb_GetNewWindow(130, 0, 0xFFFF_FFFF)
            #expect(Int(bbox(WindowRecord_strucRgn(centred))[0]) == mbar + room / 2)
            let plain = tb_GetNewWindow(129, 0, 0xFFFF_FFFF)
            #expect(bbox(WindowRecord_contRgn(plain)) == [0, 0, 265, 400])
        }

        /// SelectWindow of the window that is already active does nothing:
        /// no activate event, its highlighting as the program left it
        /// (Monitor unhighlights its window and selects it again on each
        /// activate event, which here made the next one for ever).
        @Test func selectingTheActiveWindowDoesNothing() {
            launchTestApp()
            _ = initToolbox()
            let back = tb_NewWindow(0, rect(60, 60, 160, 260), tb_NewPtr(2, false, true), 1, 0, 0xFFFF_FFFF, 0, 0)
            let front = tb_NewWindow(0, rect(80, 80, 180, 280), tb_NewPtr(2, false, true), 1, 0, 0xFFFF_FFFF, 0, 0)
            #expect(tb_FrontWindow() == front && rd8(front + UInt32(WindowRecord_hilited_off)) != 0)
            wr32(UInt32(LM_CurActivate), 0)
            tb_HiliteWindow(front, 0)
            tb_SelectWindow(front)
            #expect(rd32(UInt32(LM_CurActivate)) == 0)
            #expect(rd8(front + UInt32(WindowRecord_hilited_off)) == 0)
            // Another window comes to the front, active, and says so.
            tb_SelectWindow(back)
            #expect(tb_FrontWindow() == back && rd8(back + UInt32(WindowRecord_hilited_off)) != 0)
            #expect(rd32(UInt32(LM_CurActivate)) == back)
            tb_DisposeWindow(front)
            tb_DisposeWindow(back)
        }

        /// A window at the back closed or hidden changes no highlighting and
        /// queues no activate events; only the front one's does (Inside
        /// Macintosh's CloseWindow and HideWindow).  Photoshop 6 keeps its
        /// document highlighted behind its palettes, and makes and disposes
        /// of a window at the back as it zooms: the document went inactive,
        /// with no scroll bars, from the second zoom on.
        @Test func aWindowAtTheBackClosingLeavesTheHighlighting() {
            launchTestApp()
            _ = initToolbox()
            let doc = tb_NewWindow(0, rect(60, 60, 160, 260), tb_NewPtr(2, false, true), 1, 0, 0xFFFF_FFFF, 0, 0)
            let palette = tb_NewWindow(0, rect(40, 300, 140, 360), tb_NewPtr(2, false, true), 1, 0, 0xFFFF_FFFF, 0, 0)
            tb_HiliteWindow(doc, 1) // the program's own highlighting: both
            tb_HiliteWindow(palette, 1)
            wr32(UInt32(LM_CurActivate), 0)
            wr32(UInt32(LM_CurDeactive), 0)
            let hilited = { (w: UInt32) in rd8(w + UInt32(WindowRecord_hilited_off)) != 0 }
            for hide in [false, true] {
                let scratch = tb_NewCWindow(0, rect(-16384, -16384, -16352, -16352), tb_NewPtr(2, false, true), 0, 0, 0, 0, 0)
                tb_ShowHide(scratch, 1)
                if hide { tb_HideWindow(scratch) }
                tb_DisposeWindow(scratch)
                #expect(hilited(doc) && hilited(palette))
                #expect(rd32(UInt32(LM_CurActivate)) == 0 && rd32(UInt32(LM_CurDeactive)) == 0)
            }
            // The front window closing still makes the next one active.
            tb_DisposeWindow(palette)
            #expect(rd32(UInt32(LM_CurActivate)) == doc && hilited(doc))
            tb_DisposeWindow(doc)
        }

        /// The rounded-corner windows' WDEF 1 is a resource programs can get
        /// and call (DeskMates); NewWindow's procID 16 draws with it.
        @Test func roundedWindowDefinitionIsAResource() {
            launchTestApp()
            _ = initToolbox()
            let wdef1 = tb_GetResource(Int32(bitPattern: fourCC("WDEF")), 1)
            #expect(wdef1 != 0 && rd32(wdef1) != 0)
            #expect(rd16(rd32(wdef1)) == 0x71FF) // our native definition
            let w = tb_NewWindow(0, rect(60, 60, 160, 260), tb_NewPtr(2, false, true), 1, 16, 0xFFFF_FFFF, 0, 0)
            #expect(rd32(WindowRecord_windowDefProc(w)) != 0)
            #expect(rd32(rd32(w + UInt32(WindowRecord_strucRgn_off))) != 0)
        }

        @Test func classesRegionsAndCollapsing() {
            launchTestApp()
            _ = initToolbox()
            #expect(cfm_export_fn("CreateNewWindow") != nil && cfm_export_fn("FrontNonFloatingWindow") != nil)
            // a document window (close box, zoom, grow), then a floating one in front
            let doc = newWindow(6, 0x1F, rect(100, 100, 200, 300))
            let palette = newWindow(5, 0x01, rect(80, 400, 160, 480))
            #expect(tb_FrontWindow() == palette)
            #expect(tb_FrontNonFloatingWindow() == doc)
            #expect(tb_IsValidWindowPtr(doc) != 0 && tb_IsValidWindowPtr(0x1234) == 0)

            let v = tb_NewPtr(4, false, true)
            #expect(tb_GetWindowClass(palette, v) == 0 && rd32(v) == 5)
            #expect(tb_GetWindowClass(doc, v) == 0 && rd32(v) == 6)
            #expect(tb_GetWindowAttributes(doc, v) == 0 && rd32(v) & 0x1F == 0x1F)
            #expect(tb_GetWindowFeatures(doc, v) == 0)
            #expect(rd32(v) & 0x57 == 0x57) // grow, zoom, collapse, regions, title bar

            let rgn = tb_NewRgn()
            #expect(tb_GetWindowRegion(doc, 33, rgn) == 0) // content
            #expect(bbox(rgn) == [100, 100, 200, 300])
            #expect(tb_GetWindowRegion(doc, 0, rgn) == 0) // title bar: above the content
            let bar = bbox(rgn)
            #expect(bar[2] == 100 && bar[0] < 100)
            #expect(tb_GetWindowRegion(doc, 2, rgn) == 0) // close box: inside the title bar, at its left
            let close = bbox(rgn)
            #expect(close[0] >= bar[0] && close[2] <= bar[2] && close[1] < 150 && close[3] > close[1])
            #expect(tb_GetWindowRegion(doc, 6, rgn) == 0) // grow box
            #expect(bbox(rgn) == [185, 285, 200, 300])

            #expect(tb_IsWindowCollapsable(doc) != 0 && tb_IsWindowCollapsed(doc) == 0)
            #expect(tb_CollapseWindow(doc, 1) == 0)
            #expect(tb_IsWindowCollapsed(doc) != 0)
            #expect(tb_GetWindowRegion(doc, 6, rgn) == 0 && bbox(rgn)[2] <= bbox(rgn)[0]) // no grow box now
            #expect(tb_CollapseAllWindows(0) == 0)
            #expect(tb_IsWindowCollapsed(doc) == 0)

            // floating windows hidden and shown together
            #expect(tb_HideFloatingWindows() == 0 && tb_AreFloatingWindowsVisible() == 0)
            #expect(tb_FrontWindow() == doc)
            #expect(tb_ShowFloatingWindows() == 0 && tb_FrontWindow() == palette)
        }

        @Test func propertiesAndContentColor() {
            launchTestApp()
            _ = initToolbox()
            let w = newWindow(6, 0x01, rect(60, 60, 160, 260))
            let data = tb_NewPtr(8, false, true), back = tb_NewPtr(8, false, true), size = tb_NewPtr(4, false, true)
            wr32(data, 0xCAFE_F00D)
            #expect(tb_SetWindowProperty(w, fourCC("Test"), fourCC("prop"), 4, data) == 0)
            #expect(tb_GetWindowPropertySize(w, fourCC("Test"), fourCC("prop"), size) == 0 && rd32(size) == 4)
            #expect(tb_GetWindowProperty(w, fourCC("Test"), fourCC("prop"), 8, size, back) == 0 && rd32(back) == 0xCAFE_F00D)
            #expect(tb_RemoveWindowProperty(w, fourCC("Test"), fourCC("prop")) == 0)
            #expect(tb_GetWindowPropertySize(w, fourCC("Test"), fourCC("prop"), size) == -5604)

            let color = tb_NewPtr(6, false, true)
            #expect(tb_GetWindowContentColor(w, color) == 0 && rd16(color) == 0xFFFF) // white
            wr16(color, 0x1111); wr16(color + 2, 0x2222); wr16(color + 4, 0x3333)
            #expect(tb_SetWindowContentColor(w, color) == 0)
            gmemset(color, 0, 6)
            #expect(tb_GetWindowContentColor(w, color) == 0 && rd16(color + 2) == 0x2222)

            #expect(tb_SetWindowModified(w, 1) == 0 && tb_IsWindowModified(w) != 0)
            #expect(tb_SetWindowModified(w, 0) == 0 && tb_IsWindowModified(w) == 0)
            #expect(tb_GetWindowProxyFSSpec(w, data) == -5602)
            tb_DisposeWindow(w)
        }
    }
}

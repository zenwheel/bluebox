import CCore
import Foundation
import Testing
import Toolbox

extension BlueBox {
    @Suite struct ListManager {
        func rect(_ t: Int, _ l: Int, _ b: Int, _ r: Int) -> UInt32 {
            let p = tb_NewPtr(8, false, true)
            for (i, v) in [t, l, b, r].enumerated() { wr16(p + UInt32(i * 2), UInt16(bitPattern: Int16(v))) }
            return p
        }

        func pt(_ v: Int, _ h: Int) -> UInt32 { UInt32(UInt16(v)) << 16 | UInt32(UInt16(h)) }

        func text(_ s: String) -> (UInt32, Int16) {
            let p = tb_NewPtr(Int32(max(s.utf8.count, 1)), false, true)
            for (i, b) in s.utf8.enumerated() { wr8(p + UInt32(i), b) }
            return (p, Int16(s.utf8.count))
        }

        func cell(_ list: UInt32, _ v: Int, _ h: Int = 0) -> String {
            let buf = tb_NewPtr(64, false, true), len = tb_NewPtr(2, false, true)
            wr16(len, 64)
            tb_LGetCell(buf, len, pt(v, h), list)
            return String(decoding: (0..<Int(rd16(len))).map { rd8(buf + UInt32($0)) }, as: UTF8.self)
        }

        func makeList() -> (window: UInt32, list: UInt32) {
            launchTestApp()
            _ = initToolbox()
            let w = tb_NewWindow(0, rect(50, 50, 300, 300), 0, 1, 0, 0xFFFF_FFFF, 1, 0)
            tb_SetPort(w)
            let list = tb_LNew(rect(10, 10, 110, 150), rect(0, 0, 0, 1), 0, 0, w, 1, 0, 0, 1)
            #expect(list != 0)
            return (w, list)
        }

        /// A list whose data handle is gone (a list disposed under the
        /// program) or whose offsets run past its data takes no cell data
        /// and leaves the host's memory alone.
        @Test func cellDataWithoutItsHandle() {
            let (_, list) = makeList()
            #expect(tb_LAddRow(1, 0, list) == 0)
            let cells = rd32(rd32(list) + UInt32(ListRec_cells_off))
            wr32(rd32(list) + UInt32(ListRec_cells_off), 0)
            let (p, n) = text("a long enough cell for the size to wrap round, more than a hundred and nine bytes of it ......")
            tb_LSetCell(p, n, pt(0, 0), list)
            wr32(rd32(list) + UInt32(ListRec_cells_off), cells)
            let (q, m) = text("short")
            tb_LSetCell(q, m, pt(0, 0), list)
            #expect(cell(list, 0) == "short")
            // An offset past the data's end.
            wr16(rd32(list) + UInt32(ListRec_cellArray_off) + 2, 0x7000)
            tb_LSetCell(p, n, pt(0, 0), list)
            #expect(tb_GetHandleSize(cells) == 5)
        }

        /// A column added to a list with no rows leaves it without cells
        /// (MacFlash adds one, then a row for each card); a row added to a
        /// list with no columns brings one.
        @Test func addingToAnEmptyList() {
            launchTestApp()
            _ = initToolbox()
            let w = tb_NewWindow(0, rect(50, 50, 300, 300), 0, 1, 0, 0xFFFF_FFFF, 1, 0)
            tb_SetPort(w)
            let list = tb_LNew(rect(10, 10, 110, 150), rect(0, 0, 0, 0), 0, 0, w, 1, 0, 0, 1)
            func size(_ l: UInt32) -> (UInt16, UInt16) {
                let b = rd32(l) + UInt32(ListRec_dataBounds_off)
                return (rd16(b + 4), rd16(b + 6))
            }
            #expect(tb_LAddColumn(1, 0, list) == 0)
            #expect(size(list) == (0, 1)) // no rows, one column
            #expect(tb_LAddRow(1, 0, list) == 0)
            #expect(size(list) == (1, 1))
            let other = tb_LNew(rect(10, 10, 110, 150), rect(0, 0, 0, 0), 0, 0, w, 1, 0, 0, 1)
            #expect(tb_LAddRow(2, 0, other) == 0)
            #expect(size(other) == (2, 1))
        }

        /// A search procedure written in C leaves its arguments on the stack
        /// and still writes the Pascal result where its space was: LSearch
        /// reads it from there and leaves the stack as it was, as the ROM's
        /// LINK frame did.
        @Test func searchProcThatLeavesItsArguments() {
            let (_, list) = makeList()
            #expect(tb_LAddRow(2, 0, list) == 0)
            for (i, s) in ["one", "three"].enumerated() {
                let (p, n) = text(s)
                tb_LSetCell(p, n, pt(i, 0), list)
            }
            // MOVE.W 4(A7),D0; CMP.W 6(A7),D0 (bLen = aLen?); SNE D0;
            // EXT.W D0; MOVE.W D0,16(A7); RTS (the arguments left)
            let words: [UInt16] = [0x302F, 0x0004, 0xB06F, 0x0006, 0x56C0, 0x4880, 0x3F40, 0x0010, 0x4E75]
            let proc = tb_NewPtr(Int32(words.count * 2), false, false)
            for (i, w) in words.enumerated() { wr16(proc + UInt32(i * 2), w) }
            let stack = tb_NewPtr(4096, false, true)
            g_cpu!.pointee.a.7 = stack + 4000
            let c = tb_NewPtr(4, false, true)
            let (key, k) = text("abcde") // as long as "three"
            #expect(tb_LSearch(key, k, proc, c, list) != 0 && rd32(c) == pt(1, 0))
            #expect(g_cpu!.pointee.a.7 == stack + 4000)
        }

        /// LNew makes its scroll bars where they go, invalidating nothing:
        /// a list made while drawing an update (MacGPS's, in a user item
        /// procedure) asks for no second update.
        @Test func newListInvalidatesNothing() {
            launchTestApp()
            _ = initToolbox()
            let w = tb_NewWindow(0, rect(50, 50, 300, 300), 0, 1, 0, 0xFFFF_FFFF, 1, 0)
            tb_SetPort(w)
            tb_ValidRect(rect(-1000, -1000, 1000, 1000))
            #expect(tb_EmptyRgn(rd32(w + UInt32(WindowRecord_updateRgn_off))) != 0)
            let list = tb_LNew(rect(10, 10, 110, 150), rect(0, 0, 3, 1), 0, 0, w, 1, 1, 1, 1)
            #expect(list != 0)
            #expect(tb_EmptyRgn(rd32(w + UInt32(WindowRecord_updateRgn_off))) != 0)
        }

        @Test func rowsCellsAndData() {
            let (_, list) = makeList()
            #expect(tb_LAddRow(3, 0, list) == 0)
            for (i, s) in ["apple", "banana", "cherry"].enumerated() {
                let (p, n) = text(s)
                tb_LSetCell(p, n, pt(i, 0), list)
            }
            #expect(cell(list, 0) == "apple" && cell(list, 1) == "banana" && cell(list, 2) == "cherry")
            let (more, m) = text("!")
            tb_LAddToCell(more, m, pt(1, 0), list)
            #expect(cell(list, 1) == "banana!" && cell(list, 2) == "cherry")
            // Insert a row in the middle; data moves down with its rows.
            #expect(tb_LAddRow(1, 1, list) == 1)
            #expect(cell(list, 1) == "" && cell(list, 2) == "banana!" && cell(list, 3) == "cherry")
            tb_LDelRow(1, 1, list)
            #expect(cell(list, 1) == "banana!")
            // Search.
            let c = tb_NewPtr(4, false, true)
            let (key, k) = text("CHERRY")
            #expect(tb_LSearch(key, k, 0, c, list) != 0 && rd32(c) == pt(2, 0))
            // Geometry: cells stack down from rView's top-left.
            let r = tb_NewPtr(8, false, true)
            tb_LRect(r, pt(1, 0), list)
            let h = Int(rd16(r + 4)) - Int(rd16(r))
            #expect(rd16(r) == UInt16(10 + h) && rd16(r + 2) == 10)
            tb_LDispose(list)
        }

        @Test func selectionAndClicks() {
            let (_, list) = makeList()
            _ = tb_LAddRow(4, 0, list)
            let c = tb_NewPtr(4, false, true)
            wr32(c, pt(0, 0))
            #expect(tb_LGetSelect(1, c, list) == 0)
            tb_LSetSelect(1, pt(2, 0), list)
            wr32(c, pt(0, 0))
            #expect(tb_LGetSelect(1, c, list) != 0 && rd32(c) == pt(2, 0))
            // A click on row 1 selects it alone.
            let r = tb_NewPtr(8, false, true)
            tb_LRect(r, pt(1, 0), list)
            let inside = pt(Int(rd16(r)) + 2, Int(rd16(r + 2)) + 2)
            #expect(tb_LClick(inside, 0, list) == 0)
            wr32(c, pt(0, 0))
            #expect(tb_LGetSelect(1, c, list) != 0 && rd32(c) == pt(1, 0))
            wr32(c, pt(2, 0))
            #expect(tb_LGetSelect(1, c, list) == 0)
            #expect(tb_LLastClick(list) == Int32(bitPattern: pt(1, 0)))
            // A second click in the same cell straight away is a double click.
            #expect(tb_LClick(inside, 0, list) != 0)
            // LNextCell walks down the column and stops at the end.
            wr32(c, pt(2, 0))
            #expect(tb_LNextCell(0, 1, c, list) != 0 && rd32(c) == pt(3, 0))
            #expect(tb_LNextCell(0, 1, c, list) == 0)
            tb_LDispose(list)
        }

        /// TimeSlice counts the selected cells with LGetSelect from each
        /// LNextCell: the cell moves past the end, where LGetSelect finds
        /// no more, and past a row's end LGetSelect goes on from the next.
        @Test func countingSelectedCellsEnds() {
            let (_, list) = makeList()
            _ = tb_LAddRow(3, 0, list)
            tb_LSetSelect(1, pt(0, 0), list)
            tb_LSetSelect(1, pt(2, 0), list)
            let c = tb_NewPtr(4, false, true)
            wr32(c, pt(0, 0))
            var count = 0
            while tb_LGetSelect(1, c, list) != 0 && count < 10 {
                count += 1
                _ = tb_LNextCell(0, 1, c, list)
            }
            #expect(count == 2)
            #expect(rd32(c) == pt(3, 0))
            wr32(c, pt(0, 1))               // past row 0's only column
            #expect(tb_LGetSelect(1, c, list) != 0 && rd32(c) == pt(2, 0))
            tb_LDispose(list)
        }

        /// An inactive list shows no selection, as System 7.1 draws it:
        /// LActivate draws the selected cells plain or highlighted, cells
        /// selected meanwhile aren't drawn, and drawing an inactive list
        /// leaves them plain.  Greg's Browser sets lActive itself and
        /// outlines the selection of an inactive list in hilite mode, which
        /// over a highlighted cell left the highlight inset.
        @Test func inactiveListShowsNoSelection() {
            let (_, list) = makeList()
            _ = tb_LAddRow(4, 0, list)
            let r = tb_NewPtr(8, false, true)
            // A pixel in the blank right part of a row (LDEF 0 inverts it).
            func shown(_ v: Int) -> Bool {
                tb_LRect(r, pt(v, 0), list)
                return tb_GetPixel(Int16(rd16(r + 6)) - 3, Int16(rd16(r)) + 3) != 0
            }
            tb_LSetSelect(1, pt(1, 0), list)
            #expect(shown(1))
            tb_LActivate(0, list)
            #expect(!shown(1))
            tb_LSetSelect(1, pt(2, 0), list)
            #expect(!shown(2))
            tb_LUpdate(0, list)
            tb_LDraw(pt(1, 0), list)
            #expect(!shown(1) && !shown(2))
            tb_LActivate(1, list)
            #expect(shown(1) && shown(2) && !shown(0))
            // Set by hand, as Greg's Browser does, the field alone decides.
            wr8(rd32(list) + UInt32(ListRec_lActive_off), 0)
            tb_LUpdate(0, list)
            #expect(!shown(1) && !shown(2))
            tb_LDispose(list)
        }
            /// LDEF -15904, the Control Panel's icon list, as System 6.0.8's
        /// Sound cdev fills it for its microphones: a record of the icon's
        /// handle and, at 10, its name, drawn as the icon over the name,
        /// both inverted when selected.
        @Test func controlPanelIconList() {
            launchTestApp()
            _ = initToolbox()
            let w = tb_NewWindow(0, rect(50, 50, 300, 300), 0, 1, 0, 0xFFFF_FFFF, 1, 0)
            tb_SetPort(w)
            let list = tb_LNew(rect(10, 10, 73, 76), rect(0, 0, 0, 1), pt(63, 66), -15904, w, 1, 0, 0, 0)
            #expect(list != 0)
            #expect(tb_LAddRow(1, 0, list) == 0)
            let icon = tb_NewHandle(256, false, true)
            gmemset(rd32(icon), 0xFF, 256)                      // a black square
            let rec = tb_NewPtr(78, false, true)
            wr32(rec, icon)
            guestPString("Mic", at: rec + 10)
            tb_LSetCell(rec, 78, pt(0, 0), list)
            tb_LDraw(pt(0, 0), list)
            func black(_ x: Int32, _ y: Int32) -> Bool {
                var px = [UInt8](repeating: 0, count: 4)
                machine_screen_rgba(x, y, 1, 1, &px)
                return px[0] < 128
            }
            // the window's content at (50,50), the view 10 in, the icon
            // 3 down and centred in the 66-wide cell
            #expect(black(60 + 17 + 16, 60 + 3 + 16))
            #expect(!black(60 + 2, 60 + 20))                    // beside it: white
            let nameRow = (60 + 36..<60 + 52).contains { y in (60 + 20..<60 + 46).contains { black(Int32($0), Int32(y)) } }
            #expect(nameRow)                                    // the name under it
            tb_LSetSelect(1, pt(0, 0), list)
            #expect(!black(60 + 17 + 16, 60 + 3 + 16))          // selected: inverted
            tb_LDispose(list)
            tb_DisposeWindow(w)
        }
    }
}

import CCore
import Testing
import Toolbox

extension BlueBox {
    /// What a window looks like drawn again after it is uncovered (the
    /// redraw check, --redraw-check): the Window Manager's own drawing and
    /// erasing as a Mac's, whatever the program left set.
    @Suite struct Redraw {
        func rect(_ top: Int16, _ left: Int16, _ bottom: Int16, _ right: Int16) -> UInt32 {
            let r = tb_NewPtr(8, false, true)
            wr16(r, UInt16(bitPattern: top)); wr16(r + 2, UInt16(bitPattern: left))
            wr16(r + 4, UInt16(bitPattern: bottom)); wr16(r + 6, UInt16(bitPattern: right))
            return r
        }

        /// A pixel of the current port, as RGB.
        func pixel(_ h: Int16, _ v: Int16) -> [UInt16] {
            let c = tb_NewPtr(6, false, true)
            tb_GetCPixel(h, v, c)
            return [rd16(c), rd16(c + 2), rd16(c + 4)]
        }

        func rgb(_ r: UInt16, _ g: UInt16, _ b: UInt16) -> UInt32 {
            let c = tb_NewPtr(6, false, true)
            wr16(c, r); wr16(c + 2, g); wr16(c + 4, b)
            return c
        }

        func pstr(_ s: String) -> UInt32 {
            let p = tb_NewPtr(256, false, true)
            guestPString(s, at: p)
            return p
        }

        let black: [UInt16] = [0, 0, 0], white: [UInt16] = [0xFFFF, 0xFFFF, 0xFFFF]

        /// A document window 300 by 200, its content at (40, 40), active.
        func documentWindow() -> UInt32 {
            let w = tb_NewCWindow(0, rect(40, 40, 240, 340), pstr("Doc"), 1, 0, 0xFFFF_FFFF, 0, 0)
            tb_SetPort(w)
            return w
        }

        /// DrawGrowIcon's lines are 15 in from the right and the bottom,
        /// on the edges of the standard scroll bars (right - 15 to
        /// right + 1, top - 1 to bottom - 14): a scroll bar drawn before
        /// the size box keeps its last row, and its side is one line, not
        /// two.  (INTERFAZED READ ME draws its scroll bar, then the size
        /// box, as it activates; the box's erasing took the bar's bottom.)
        @Test func growBoxLinesAreTheScrollBarsEdges() {
            launchTestApp()
            _ = initToolbox()
            let w = documentWindow()
            let bar = tb_NewControl(w, rect(-1, 285, 186, 301), pstr(""), 1, 0, 0, 10, 16, 0)
            tb_Draw1Control(bar)
            tb_DrawGrowIcon(w)
            #expect(pixel(292, 185) == black) // the scroll bar's bottom edge
            #expect(pixel(285, 192) == black) // the size box's left line
            #expect(pixel(284, 192) == white) // and only one
            #expect(pixel(285, 100) == black) // the scroll bar's side
            #expect(pixel(284, 100) == white)
            #expect(pixel(150, 185) == black) // the line along the bottom
            #expect(pixel(150, 184) == white)
            tb_DisposeWindow(w)
        }

        /// The size box is drawn in black with a normal pen whatever the
        /// program left set, and those are put back after.  (Greg's
        /// Browser calls DrawGrowIcon with its grey theme pen still set:
        /// the box came out grey as the window activated, black when
        /// drawn again.)
        @Test func growBoxIsBlackWhateverThePen() {
            launchTestApp()
            _ = initToolbox()
            let w = documentWindow()
            tb_RGBForeColor(rgb(0x7777, 0x7777, 0x7777))
            tb_PenSize(3, 3)
            tb_PenMode(10) // patXor
            tb_DrawGrowIcon(w)
            #expect(pixel(288, 188) == black) // the icon's outer square
            #expect(pixel(285, 192) == black)
            let fore = tb_NewPtr(6, false, true)
            tb_GetForeColor(fore)
            #expect(rd16(fore) == 0x7777)
            let pen = tb_NewPtr(Int32(PenState_SIZEOF), false, true)
            tb_GetPenState(pen)
            #expect(rd16(pen + 4) == 3 && rd16(pen + 6) == 3) // pnSize (v, h)
            #expect(rd16(pen + 8) == 10) // pnMode
            tb_DisposeWindow(w)
        }

        /// The size box and the standard controls are drawn in their own
        /// colours (the content colour, the control's frame on its body:
        /// black on white), not in the background and foreground the
        /// program left in the port, which are put back after.  (Stink!
        /// sets its board's blue before drawing its scroll bars on
        /// activating and leaves a cell's grey for its update's: the bars
        /// and the box came out blue, then grey.)
        @Test func controlsAndSizeBoxIgnoreThePortsColours() {
            launchTestApp()
            _ = initToolbox()
            let w = documentWindow()
            let bar = tb_NewControl(w, rect(-1, 285, 186, 301), pstr(""), 1, 0, 0, 0, 16, 0)
            let button = tb_NewControl(w, rect(20, 20, 40, 100), pstr(""), 1, 0, 0, 1, 0, 0)
            let blue = rgb(0, 0, 0xFFFF), grey = rgb(0x7777, 0x7777, 0x7777)
            for back in [blue, grey] {
                tb_RGBBackColor(back)
                tb_RGBForeColor(rgb(0xFFFF, 0, 0))
                tb_DrawControls(w)
                tb_DrawGrowIcon(w)
                #expect(pixel(292, 100) == white) // the scroll bar's track
                #expect(pixel(285, 100) == black) // its side
                #expect(pixel(60, 30) == white)   // the button's body
                #expect(pixel(60, 20) == black)   // its frame
                #expect(pixel(298, 196) == white) // the size box
                let c = rgb(0, 0, 0)
                tb_GetBackColor(c)
                #expect([rd16(c), rd16(c + 2), rd16(c + 4)] == [rd16(back), rd16(back + 2), rd16(back + 4)])
                tb_GetForeColor(c)
                #expect([rd16(c), rd16(c + 2), rd16(c + 4)] == [0xFFFF, 0, 0])
            }
            tb_DisposeControl(button)
            tb_DisposeControl(bar)
            tb_DisposeWindow(w)
        }

        /// A window with a colour table of its own is erased in its content
        /// colour when uncovered, as PaintOne did; Shanghai II gives its
        /// board's window a lavender one and draws only the tiles in its
        /// updates.  One with the default table is erased white, whatever
        /// background the program left in its port (Lobster leaves green
        /// in its black-and-white window's and draws its labels on white
        /// after each update); one given a content colour of its own
        /// (SetWindowContentColor) in it.
        @Test func uncoveredWindowIsErasedInItsContentColour() {
            launchTestApp()
            _ = initToolbox()
            let w = documentWindow()
            let ct = tb_NewHandle(8 + 8, false, true)
            let t = rd32(ct)
            wr16(t + 6, 0) // ctSize: one entry
            wr16(t + 8, 0) // wContentColor
            wr16(t + 10, 0xCCCC); wr16(t + 12, 0xCCCC); wr16(t + 14, 0xFFFF)
            tb_SetWinColor(w, ct)
            tb_PaintRect(rect(0, 0, 200, 300))
            machine_redraw_all()
            tb_SetPort(w)
            #expect(pixel(100, 100) == [0xCCCC, 0xCCCC, 0xFFFF])
            tb_DisposeWindow(w)

            let plain = documentWindow()
            tb_RGBBackColor(rgb(0xFFFF, 0, 0))
            tb_PaintRect(rect(0, 0, 200, 300))
            machine_redraw_all()
            tb_SetPort(plain)
            #expect(pixel(100, 100) == [0xFFFF, 0xFFFF, 0xFFFF])
            tb_RGBBackColor(rgb(0xFFFF, 0, 0)) // the program's own, untouched
            let back = rgb(0, 0, 0)
            tb_GetBackColor(back)
            #expect([rd16(back), rd16(back + 2), rd16(back + 4)] == [0xFFFF, 0, 0])
            tb_DisposeWindow(plain)

            let old = tb_NewWindow(0, rect(40, 40, 240, 340), pstr("Old"), 1, 0, 0xFFFF_FFFF, 0, 0)
            tb_SetPort(old)
            tb_BackColor(341) // greenColor
            tb_PaintRect(rect(0, 0, 200, 300))
            machine_redraw_all()
            tb_SetPort(old)
            #expect(pixel(100, 100) == [0xFFFF, 0xFFFF, 0xFFFF])
            #expect(GrafPort_bkColor(old) == 341)
            tb_DisposeWindow(old)

            let own = documentWindow()
            #expect(tb_SetWindowContentColor(own, rgb(0, 0xFFFF, 0)) == 0)
            tb_PaintRect(rect(0, 0, 200, 300))
            machine_redraw_all()
            tb_SetPort(own)
            #expect(pixel(100, 100) == [0, 0xFFFF, 0])
            tb_DisposeWindow(own)
        }

        /// The redraw check's script steps: the screen kept (kind 14), and
        /// everything repainted (kind 13) at the program's next call for an
        /// event, where its windows then have their updates.
        @Test func redrawCheckStepsRepaintAtTheNextEventCall() {
            launchTestApp()
            _ = initToolbox()
            let w = documentWindow()
            let evt = tb_NewPtr(16, false, true)
            while tb_GetNextEvent(-1, evt) != 0 && rd16(evt) == 6 {
                tb_BeginUpdate(rd32(evt + 2))
                tb_EndUpdate(rd32(evt + 2))
            }
            machine_script_clear()
            let now = machine_instruction_count()
            machine_script_add(now, 14, 0, 0, 0)
            machine_script_add(now, 13, 0, 0, 0)
            events_script_pump(now) // as the run's waits pump them
            #expect(!machine_redraw_check_repainted()) // not yet: at the next call for an event
            var updated = false
            for _ in 0..<4 where !updated {
                if tb_GetNextEvent(-1, evt) != 0 && rd16(evt) == 6 && rd32(evt + 2) == w {
                    updated = true
                }
            }
            #expect(machine_redraw_check_repainted())
            #expect(updated)
            var p: UnsafePointer<UInt8>?
            var sw: Int32 = 0, sh: Int32 = 0
            #expect(machine_redraw_check_grab(0, &p, &sw, &sh) && p != nil && sw > 0 && sh > 0)
            #expect(!machine_redraw_check_grab(1, &p, &sw, &sh))
            machine_script_clear()
            tb_DisposeWindow(w)
        }
    }
}

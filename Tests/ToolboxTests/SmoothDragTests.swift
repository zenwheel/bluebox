import CCore
import CPU68K
import Foundation
#if canImport(QuartzCore)
import QuartzCore
#endif
import Testing
import Toolbox

/// What the presenters showed, looked at from DragWindow's tracking.
nonisolated(unsafe) private var dragLook: () -> Void = {}

extension BlueBox {
    /// A window dragged is shown whole (wm_hold.c, present_hold.c): the
    /// windows behind it show their own pixels where it was, during the
    /// drag and after the drop until their updates are drawn, and the
    /// program's own screen and regions are as they always were.
    @Suite struct SmoothDrag {
        func rect(_ t: Int, _ l: Int, _ b: Int, _ r: Int) -> UInt32 {
            let p = tb_NewPtr(8, false, true)
            for (i, v) in [t, l, b, r].enumerated() { wr16(p + UInt32(i * 2), UInt16(bitPattern: Int16(v))) }
            return p
        }

        func bbox(_ rgn: UInt32) -> [Int] { (0..<4).map { Int(Int16(bitPattern: rd16(rd32(rgn) + 2 + UInt32($0 * 2)))) } }

        /// The pixel at (h, v) as a host surface showing the rectangle
        /// [top, left, bottom, right] would draw it (the CPU path).
        func shown(_ r: [Int], _ h: Int, _ v: Int) -> [UInt8] {
            let w = r[3] - r[1], ht = r[2] - r[0]
            var out = [UInt8](repeating: 0, count: w * ht * 4)
            let bands: [Int32] = [Int32(r[0]), Int32(r[2])]
            machine_screen_rgba_bands(Int32(r[1]), Int32(r[0]), Int32(w), Int32(ht), bands, 1, nil, false, &out)
            let i = ((v - r[0]) * w + (h - r[1])) * 4
            return Array(out[i..<i + 3])
        }

        /// The same through the GPU presenter (nil without one).
        func gpuShown(_ r: [Int], _ h: Int, _ v: Int) -> [UInt8]? {
            let w = r[3] - r[1], ht = r[2] - r[0]
            var out = [UInt8](repeating: 0, count: w * ht * 4)
            guard present_offscreen(Double(r[1]), Double(r[0]), Double(w), Double(ht), Int32(w), Int32(ht), nil, false,
                                    &out) else { return nil }
            let i = ((v - r[0]) * w + (h - r[1])) * 4
            return Array(out[i..<i + 3])
        }

        func screen(_ h: Int, _ v: Int) -> [UInt8] {
            var px = [UInt8](repeating: 0, count: 4)
            machine_screen_rgba(Int32(h), Int32(v), 1, 1, &px)
            return Array(px[0..<3])
        }

        /// The host's pass over the windows: read, placed, and its next look.
        func hostLooks() {
            var list = [machine_window](repeating: machine_window(), count: 64)
            _ = machine_windows_version()
            _ = machine_windows(&list, 64)
            _ = machine_windows_version()
        }

        let black: [UInt8] = [0, 0, 0], white: [UInt8] = [255, 255, 255]

        /// A black document window, and a white one opened over it.
        func twoWindows() -> (back: UInt32, front: UInt32) {
            let back = tb_NewCWindow(0, rect(60, 40, 400, 500), 0, 1, 0, 0xFFFF_FFFF, 0, 0)
            tb_SetPort(back)
            tb_PaintRect(rect(0, 0, 340, 460))
            tb_ValidRect(rect(0, 0, 340, 460))
            let front = tb_NewCWindow(0, rect(100, 100, 200, 300), 0, 1, 5, 0xFFFF_FFFF, 0, 0) // movableDBoxProc
            tb_SetPort(front)
            tb_ValidRect(rect(0, 0, 100, 200))
            return (back, front)
        }

        /// Drag w from (h, v) by (dh, dv) in its tracking, with a look
        /// midway.
        func drag(_ w: UInt32, from h: Int, _ v: Int, by dh: Int, _ dv: Int, look: @escaping () -> Void) {
            track(from: h, v, by: dh, dv, look: look) {
                tb_DragWindow(w, UInt32(v) << 16 | UInt32(h), rect(20, 0, 700, 1000))
            }
        }

        /// The mouse pressed at (h, v), moved by (dh, dv) and let go, around
        /// the tracking call, with a look midway.
        @discardableResult
        func track<T>(from h: Int, _ v: Int, by dh: Int, _ dv: Int, look: @escaping () -> Void,
                      _ tracking: () -> T) -> T {
            dragLook = look
            machine_set_savepoint_handler({ _, _ in dragLook() }, nil)
            defer {
                machine_set_savepoint_handler(nil, nil)
                dragLook = {}
                events_note_savepoint() // the step's count taken, then dropped
                events_note_savepoint()
                machine_script_clear()
            }
            machine_post_mouse(Int32(h), Int32(v), 1)
            tb_FlushEvents(-1, 0)
            let t0 = machine_instruction_count()
            machine_script_add(t0 + 100_000, 1, Int32(h + dh), Int32(v + dv), -1)
            machine_script_add(t0 + 200_000, 11, Int32(MACHINE_SAVEPOINT_SAVE), 0, 0)
            machine_script_add(t0 + 300_000, 1, Int32(h + dh), Int32(v + dv), 0)
            return tracking()
        }

        /// The host's list's entry for window w: its bounds and how far a
        /// live drag has it.
        func listed(_ w: UInt32) -> machine_window? {
            var list = [machine_window](repeating: machine_window(), count: 64)
            let n = Int(machine_windows(&list, 64))
            return list[0..<n].first { $0.id == w }
        }

        /// A program that drags its window itself, as the floating-window
        /// libraries did (DragGrayRgn with a copy of its structure region in
        /// the Window Manager's port, then MoveWindow by what it returns:
        /// BBEdit Lite 4.6's documents), drags it live as DragWindow does:
        /// the host is told how far (so the GTK host on Wayland can have the
        /// compositor move it) and no gray outline is drawn, until the
        /// program's MoveWindow.  A move from the host's desktop is taken
        /// without tracking (its click held down, and in the title bar for
        /// FindWindow, until then, for a program that asks more than once);
        /// any other region is still an outline.
        @Test func aWindowsOwnDragIsLive() {
            launchTestApp()
            _ = initToolbox()
            machine_set_live_window_drag(true)
            defer {
                machine_set_live_window_drag(false)
                present_hold_end()
            }
            let (back, front) = twoWindows()
            let f0 = bbox(WindowRecord_strucRgn(front))
            let saved = tb_NewPtr(4, false, true), wmgr = tb_NewPtr(4, false, true)
            tb_GetPort(saved)
            tb_GetWMgrPort(wmgr)
            tb_SetPort(rd32(wmgr))
            let rgn = tb_NewRgn()
            tb_CopyRgn(WindowRecord_strucRgn(front), rgn)
            display_trap_done()
            // Where an outline moved by 150, 150 would be drawn: its left edge.
            let edge = (0..<4).map { (f0[1] + 150, f0[0] + 160 + $0) }
            let before = edge.map { screen($0.0, $0.1) }
            var during: (h: Int, v: Int, edge: [[UInt8]]) = (0, 0, [])
            let moved = track(from: f0[1] + 100, f0[0] + 8, by: 150, 150, look: {
                let m = self.listed(front)
                during = (Int(m?.drag_h ?? 0), Int(m?.drag_v ?? 0), edge.map { self.screen($0.0, $0.1) })
            }) {
                tb_DragGrayRgn(rgn, UInt32(f0[0] + 8) << 16 | UInt32(f0[1] + 100), rect(20, 0, 700, 1000),
                               rect(20, 0, 700, 1000), 0, 0)
            }
            #expect(moved == 150 << 16 | 150)
            #expect(during.h == 150 && during.v == 150)
            #expect(during.edge == before) // no outline
            #expect(listed(front)?.drag_h == 150) // shown there until the program moves it
            let c0 = bbox(WindowRecord_contRgn(front))
            tb_MoveWindow(front, Int16(c0[1] + 150), Int16(c0[0] + 150), 0)
            display_trap_done()
            let m = listed(front)
            #expect(m?.drag_h == 0 && m?.drag_v == 0)
            #expect(m.map { [Int($0.top), Int($0.left)] } == [f0[0] + 150, f0[1] + 150])
            hostLooks()

            // Moved from the host's desktop: FindWindow says inDrag, and the
            // program's DragGrayRgn says how far without tracking.
            let c1 = bbox(WindowRecord_contRgn(front))
            tb_CopyRgn(WindowRecord_strucRgn(front), rgn)
            machine_window_action(front, Int32(MACHINE_ACTION_MOVE), Int32(c1[1] - 30), Int32(c1[0] - 20),
                                  Int32(c1[1] + 2), Int32(c1[0] + 2))
            let wp = tb_NewPtr(4, false, true)
            let pt = UInt32(c1[0] + 2) << 16 | UInt32(c1[1] + 2)
            #expect(tb_FindWindow(pt, wp) == 4) // inDrag
            #expect(tb_FindWindow(pt, wp) == 4) // asked again for the click (BBEdit), though in the content
            #expect(tb_WaitMouseUp() != 0) // the click held, as a drag's press (BBEdit asks)
            let asked = tb_DragGrayRgn(rgn, pt, rect(20, 0, 700, 1000), rect(20, 0, 700, 1000), 0, 0)
            #expect(asked == Int32(bitPattern: UInt32(UInt16(bitPattern: -20)) << 16 | UInt32(UInt16(bitPattern: -30))))
            #expect(tb_StillDown() == 0) // taken: up again
            #expect(tb_FindWindow(pt, wp) == 3) // and the content is the content
            tb_MoveWindow(front, Int16(c1[1] - 30), Int16(c1[0] - 20), 0)
            #expect(bbox(WindowRecord_contRgn(front)) == [c1[0] - 20, c1[1] - 30, c1[2] - 20, c1[3] - 30])
            tb_FlushEvents(-1, 0)
            hostLooks()

            // Any other region: the gray outline, and the host told nothing.
            let f2 = bbox(WindowRecord_strucRgn(front))
            tb_RectRgn(rgn, rect(f2[0], f2[1], f2[0] + 50, f2[1] + 60))
            display_trap_done()
            let edge2 = (0..<4).map { (f2[1] + 150, f2[0] + 10 + 150 + $0) }
            let before2 = edge2.map { screen($0.0, $0.1) }
            during = (0, 0, [])
            track(from: f2[1] + 10, f2[0] + 8, by: 150, 150, look: {
                let m = self.listed(front)
                during = (Int(m?.drag_h ?? 0), Int(m?.drag_v ?? 0), edge2.map { self.screen($0.0, $0.1) })
            }) {
                tb_DragGrayRgn(rgn, UInt32(f2[0] + 8) << 16 | UInt32(f2[1] + 10), rect(20, 0, 700, 1000),
                               rect(20, 0, 700, 1000), 0, 0)
            }
            #expect(during.h == 0 && during.v == 0)
            #expect(during.edge != before2) // the outline
            tb_DisposeRgn(rgn)
            tb_SetPort(rd32(saved))
            tb_DisposeWindow(front)
            tb_DisposeWindow(back)
        }

        /// Rootless windows: while the front window is dragged, the window
        /// behind shows its own black where the front one was (not the
        /// front one's white, a ghost of it), and the dragged window's
        /// surface shows it.  After the drop the program's screen there is
        /// erased and waits for its update, as on a Mac, but the
        /// presenters still show the black until the update is drawn and
        /// the host has the windows where they went.
        @Test func aLiveDragShowsNoGhostAndNoErasedArea() {
            launchTestApp()
            _ = initToolbox()
            machine_set_live_window_drag(true)
            defer {
                machine_set_live_window_drag(false)
                present_hold_end()
            }
            let (back, front) = twoWindows()
            let b = bbox(WindowRecord_strucRgn(back)), f0 = bbox(WindowRecord_strucRgn(front))
            #expect(screen(200, 150) == white) // the front window's content
            var during: [[UInt8]] = []
            drag(front, from: f0[1] + 100, f0[0] + 8, by: 150, 150) {
                during = [self.shown(b, 200, 150), self.shown(f0, 200, 150), self.screen(200, 150)]
                if let g = self.gpuShown(b, 200, 150) { during.append(g) }
                if let g = self.gpuShown(f0, 200, 150) { during.append(g) }
            }
            #expect(during.count >= 3)
            if during.count >= 3 {
                #expect(during[0] == black) // behind: its own pixels
                #expect(during[1] == white) // the dragged window, where the host has it
                #expect(during[2] == white) // the program's screen untouched
            }
            if during.count == 5 {
                #expect(during[3] == black)
                #expect(during[4] == white)
            }
            let f1 = bbox(WindowRecord_strucRgn(front))
            #expect(f1 == [f0[0] + 150, f0[1] + 150, f0[2] + 150, f0[3] + 150])
            // Dropped: the program's screen as the Window Manager left it,
            // erased with an update to come; the presenters hold.
            #expect(screen(200, 150) == white)
            #expect(tb_EmptyRgn(WindowRecord_updateRgn(back)) == 0)
            #expect(present_hold_on())
            #expect(shown(b, 200, 150) == black)
            #expect(shown(f1, 300, 300) == white) // the moved window where the host takes it
            #expect(shown(f0, 300 - 150, 300 - 150) == white) // and where the host had it
            // The update drawn: the hold waits for the host's look.
            tb_BeginUpdate(back)
            tb_SetPort(back)
            tb_PaintRect(rect(0, 0, 340, 460))
            tb_EndUpdate(back)
            #expect(present_hold_on())
            hostLooks()
            #expect(!present_hold_on())
            #expect(shown(b, 200, 150) == screen(200, 150))
            #expect(shown(f1, 300, 300) == screen(300, 300))
            tb_DisposeWindow(front)
            tb_DisposeWindow(back)
        }

        /// A move from the host's desktop (a rootless window the window
        /// system moved: macOS's windowDidMove, GTK's on X11): FindWindow
        /// says inDrag for the window, and DragWindow puts its content
        /// where the host has it and brings it to the front, without
        /// tracking the mouse; a classic frame the program draws as well as
        /// the native appearance's.
        @Test func aMoveFromTheHostMovesAClassicFrame() {
            launchTestApp()
            _ = initToolbox()
            machine_set_live_window_drag(true)
            defer {
                machine_set_live_window_drag(false)
                present_hold_end()
            }
            let (back, front) = twoWindows()
            let c0 = bbox(WindowRecord_contRgn(back))
            machine_window_action(back, Int32(MACHINE_ACTION_MOVE), Int32(c0[1] + 30), Int32(c0[0] + 20),
                                  Int32(c0[1] + 2), Int32(c0[0] + 2))
            let wp = tb_NewPtr(4, false, true)
            let pt = UInt32(c0[0] + 2) << 16 | UInt32(c0[1] + 2)
            #expect(tb_FindWindow(pt, wp) == 4) // inDrag
            #expect(rd32(wp) == back)
            tb_DragWindow(back, pt, rect(20, 0, 700, 1000))
            tb_FlushEvents(-1, 0)
            #expect(bbox(WindowRecord_contRgn(back)) == [c0[0] + 20, c0[1] + 30, c0[2] + 20, c0[3] + 30])
            #expect(tb_FrontWindow() == back)
            tb_DisposeWindow(front)
            tb_DisposeWindow(back)
        }

        /// A live drag past the limit rectangle is shown pinned at its edge
        /// (the outline would wait there), and one out of DragGrayRgn's slop
        /// too, though let go there it moves nothing: the host still sees
        /// the drag to move its window (the GTK host on Wayland, where a
        /// window near the Mac screen's edge is soon dragged past it).
        @Test func aLiveDragPastTheLimitIsShownAtItsEdge() {
            launchTestApp()
            _ = initToolbox()
            machine_set_live_window_drag(true)
            defer {
                machine_set_live_window_drag(false)
                present_hold_end()
            }
            let (back, front) = twoWindows()
            let f0 = bbox(WindowRecord_strucRgn(front))
            let h = f0[1] + 100, v = f0[0] + 8
            var seen: Int16 = 0
            drag(front, from: h, v, by: -2000, 0) { seen = self.listed(front)?.drag_h ?? 0 }
            #expect(Int(seen) == -h) // at the limit's left, 0
            #expect(bbox(WindowRecord_strucRgn(front))[1] == f0[1] - h)
            hostLooks()
            let f1 = bbox(WindowRecord_strucRgn(front))
            let wmgr = tb_NewPtr(4, false, true)
            tb_GetWMgrPort(wmgr)
            tb_SetPort(rd32(wmgr))
            let rgn = tb_NewRgn()
            tb_CopyRgn(WindowRecord_strucRgn(front), rgn)
            seen = 0
            let moved = track(from: f1[1] + 100, f1[0] + 8, by: 0, 2000, look: {
                seen = self.listed(front)?.drag_v ?? 0
            }) {
                tb_DragGrayRgn(rgn, UInt32(f1[0] + 8) << 16 | UInt32(f1[1] + 100), rect(20, 0, 700, 1000),
                               rect(20, 0, 700, 1000), 0, 0)
            }
            #expect(Int(seen) == 699 - (f1[0] + 8))
            #expect(moved == Int32(bitPattern: 0x8000_8000))
            #expect(listed(front)?.drag_v == 0) // nowhere: done
            tb_DisposeRgn(rgn)
            tb_DisposeWindow(front)
            tb_DisposeWindow(back)
        }

        /// A window behind another, dragged, shows its own pixels where the
        /// other hides it (kept when the other covered it), not the
        /// other's.
        @Test func aWindowDraggedFromBehindShowsItself() {
            launchTestApp()
            _ = initToolbox()
            machine_set_live_window_drag(true)
            defer {
                machine_set_live_window_drag(false)
                present_hold_end()
            }
            let (back, front) = twoWindows()
            let b = bbox(WindowRecord_strucRgn(back))
            var seen: [UInt8] = []
            drag(back, from: b[1] + 100, b[0] + 8, by: 0, 0) {
                seen = self.shown(b, 200, 150) // under the front window
            }
            #expect(seen == black)
            tb_DisposeWindow(front)
            tb_DisposeWindow(back)
        }

        /// Rootless windows the desktop places apart (Linux, the window
        /// manager's places): a window opened over another, an About box
        /// over Greg's Browser's window, shows only in its own surface.  The
        /// window behind is marked 2 where it covers it (machine_window_mask)
        /// and its surface keeps what it showed there, not the front
        /// window's pixels a second time; never shown, it is white.
        @Test func aWindowInFrontIsNotShownInTheOneBehind() {
            launchTestApp()
            _ = initToolbox()
            let back = tb_NewCWindow(0, rect(60, 40, 400, 500), 0, 1, 0, 0xFFFF_FFFF, 0, 0)
            tb_SetPort(back)
            tb_ValidRect(rect(0, 0, 340, 460))
            display_trap_done()
            // The host's surface for the window behind: its pixels and shape,
            // kept from one look to the next as a host keeps them.
            let b = bbox(WindowRecord_strucRgn(back))
            let w = b[3] - b[1], h = b[2] - b[0]
            var out = [UInt8](repeating: 0, count: w * h * 4)
            func look() -> [UInt8] {
                var mask = [UInt8](repeating: 0, count: w * h)
                #expect(machine_window_mask(back, &mask, Int32(w), Int32(h)))
                let bands: [Int32] = [Int32(b[0]), Int32(b[2])]
                machine_screen_rgba_bands(Int32(b[1]), Int32(b[0]), Int32(w), Int32(h), bands, 1, mask, false, &out)
                let i = ((150 - b[0]) * w + (200 - b[1])) * 4
                return Array(out[i..<i + 3])
            }
            func maskAt(_ win: UInt32, _ x: Int, _ y: Int) -> UInt8 {
                let r = bbox(WindowRecord_strucRgn(win))
                var mask = [UInt8](repeating: 0, count: (r[3] - r[1]) * (r[2] - r[0]))
                _ = machine_window_mask(win, &mask, Int32(r[3] - r[1]), Int32(r[2] - r[0]))
                return mask[(y - r[0]) * (r[3] - r[1]) + (x - r[1])]
            }
            #expect(look() == white)
            let front = tb_NewCWindow(0, rect(100, 100, 200, 300), 0, 1, 5, 0xFFFF_FFFF, 0, 0) // movableDBoxProc
            tb_SetPort(front)
            tb_PaintRect(rect(0, 0, 100, 200))
            tb_ValidRect(rect(0, 0, 100, 200))
            display_trap_done()
            #expect(screen(200, 150) == black) // the front window's, on the program's screen
            #expect(maskAt(back, 200, 150) == 2)
            #expect(maskAt(back, 100, 400) == 1) // not under the front one
            #expect(maskAt(front, 200, 150) == 1)
            #expect(look() == white) // not the front window's black
            // A surface that never showed it: white, as erased.
            out = [UInt8](repeating: 0, count: w * h * 4)
            #expect(look() == white)
            // Closed: the window behind shows what the program draws there.
            tb_DisposeWindow(front)
            display_trap_done()
            #expect(maskAt(back, 200, 150) == 1)
            tb_SetPort(back)
            tb_PaintRect(rect(0, 0, 340, 460)) // its update
            #expect(look() == black)
            tb_DisposeWindow(back)
        }

        /// The pixel at (h, v) of window win as a rootless host's surface
        /// shows it: its mask, its own pixels where it is covered
        /// (machine_window_kept), the screen elsewhere.  The GPU presenter,
        /// handed the mask and kept pixels as the macOS host hands them,
        /// draws the whole window the same.
        func surface(_ win: UInt32, _ h: Int, _ v: Int) -> [UInt8] {
            let b = bbox(WindowRecord_strucRgn(win))
            let w = b[3] - b[1], ht = b[2] - b[0]
            var mask = [UInt8](repeating: 0, count: w * ht), out = [UInt8](repeating: 0, count: w * ht * 4)
            #expect(machine_window_mask(win, &mask, Int32(w), Int32(ht)))
            _ = machine_window_kept(win, &out, Int32(w), Int32(ht))
            let kept = out
            let bands: [Int32] = [Int32(b[0]), Int32(b[2])]
            machine_screen_rgba_bands(Int32(b[1]), Int32(b[0]), Int32(w), Int32(ht), bands, 1, mask, false, &out)
            #if canImport(QuartzCore) || os(Linux)
            if present_start(), case let (made, layer) = testSurface(), let s = made {
                defer { _ = layer }
                present_surface_set_visible(s, false) // (no refresh draws it)
                present_surface_set(s, Double(b[1]), Double(b[0]), Double(w), Double(ht), Int32(w), Int32(ht))
                present_surface_set_shape(s, mask, Int32(w), Int32(ht))
                present_surface_set_kept(s, kept, Int32(w), Int32(ht))
                var gpu = [UInt8](repeating: 0, count: w * ht * 4)
                #expect(present_surface_offscreen(s, Int32(w), Int32(ht), &gpu, nil))
                #expect(gpu == out, "the GPU's picture of the window as the CPU's")
                present_surface_free(s)
            }
            #endif
            let i = ((v - b[0]) * w + (h - b[1])) * 4
            return Array(out[i..<i + 3])
        }

        func qdColor(_ r: Int, _ g: Int, _ b: Int) -> UInt32 {
            let p = tb_NewPtr(6, false, true)
            for (i, v) in [r, g, b].enumerated() { wr16(p + UInt32(i * 2), UInt16(v)) }
            return p
        }

        func maskAt(_ win: UInt32, _ h: Int, _ v: Int) -> UInt8 {
            let r = bbox(WindowRecord_strucRgn(win))
            var mask = [UInt8](repeating: 0, count: (r[3] - r[1]) * (r[2] - r[0]))
            _ = machine_window_mask(win, &mask, Int32(r[3] - r[1]), Int32(r[2] - r[0]))
            return mask[(v - r[0]) * (r[3] - r[1]) + (h - r[1])]
        }

        func update(_ w: UInt32, _ draw: () -> Void) {
            tb_SetPort(w)
            tb_BeginUpdate(w)
            draw()
            tb_EndUpdate(w)
            display_trap_done()
        }

        /// Rootless, a window's own pixels where a window in front covers
        /// it (wm_hold.c): the window behind draws there too, in its update
        /// (as Greg's Browser draws its browser window with its About box up
        /// over it at launch) and outside it (its lists filled in after), and
        /// its surface shows that drawing, not white (nor the front window's
        /// pixels).  While it draws, the program's screen has the window's
        /// own pixels there (ScrollRect reads them) and the presenters show
        /// the screen as it was; after, the front window's are back.
        /// Uncovered, the part is erased and updated as on a Mac, shown from
        /// what the window drew until its update is drawn.
        @Test func aCoveredWindowShowsItsOwnDrawing() {
            launchTestApp()
            _ = initToolbox()
            let depth = qd_screen_depth() // (colour: a test before may leave it at 1)
            #expect(qd_screen_set_depth(32))
            machine_set_rootless_windows(true)
            defer {
                machine_set_rootless_windows(false)
                present_hold_end()
                _ = qd_screen_set_depth(depth)
            }
            let red: [UInt8] = [255, 0, 0], blue: [UInt8] = [0, 0, 255]
            let back = tb_NewCWindow(0, rect(60, 40, 400, 500), 0, 1, 0, 0xFFFF_FFFF, 0, 0)
            let front = tb_NewCWindow(0, rect(100, 100, 200, 300), 0, 1, 5, 0xFFFF_FFFF, 0, 0) // movableDBoxProc
            tb_SetPort(front)
            tb_PaintRect(rect(0, 0, 100, 200))
            tb_ValidRect(rect(0, 0, 100, 200))
            display_trap_done()
            #expect(maskAt(back, 200, 150) == 2)
            // The window behind takes its update with the front one up.
            let frontRect = bbox(WindowRecord_strucRgn(front))
            var during: (screen: [UInt8], shown: [UInt8], gpu: [UInt8]?) = ([], [], nil)
            update(back) {
                tb_RGBForeColor(qdColor(0xFFFF, 0, 0))
                tb_PaintRect(rect(0, 0, 340, 460))
                // Its own pixels on the program's screen there while it
                // draws; the presenters show the front window still.
                during = (screen(200, 150), shown(frontRect, 200, 150), gpuShown(frontRect, 200, 150))
            }
            #expect(during.screen == red)
            #expect(during.shown == black)
            if let gpu = during.gpu { #expect(gpu == black) }
            #expect(screen(200, 150) == black) // the front window's, put back
            #expect(present_hold_on() == false)
            #expect(surface(back, 200, 150) == red) // its own drawing
            #expect(surface(back, 100, 300) == red)
            #expect(surface(front, 200, 150) == black)
            // Outside its update too; ScrollRect moves its own pixels from
            // under the front window into view.
            tb_SetPort(back)
            tb_RGBForeColor(qdColor(0, 0, 0xFFFF))
            tb_PaintRect(rect(80, 140, 120, 180)) // (140...180, 180...220) on the screen: covered
            #expect(screen(200, 150) == blue)
            #expect(shown(frontRect, 200, 150) == black)
            let upd = tb_NewRgn()
            tb_ScrollRect(rect(0, 0, 340, 460), 0, 150, upd)
            #expect(screen(200, 310) == blue)
            tb_DisposeRgn(upd)
            wmhold_back_end() // (at its next event call, a tick, another port drawing)
            #expect(screen(200, 150) == black)
            #expect(screen(200, 310) == blue)
            display_trap_done()
            #expect(surface(back, 200, 310) == blue)
            // The front window drawing ends it first: its own pixels stay its own.
            tb_SetPort(back)
            tb_PaintRect(rect(0, 0, 340, 460))
            tb_SetPort(front)
            tb_EraseRect(rect(0, 0, 100, 200))
            #expect(screen(200, 150) == white)
            display_trap_done()
            #expect(surface(back, 200, 150) == blue)
            #expect(surface(front, 200, 150) == white)
            // Closed: erased and to be updated, as on a Mac; shown from
            // what it drew meanwhile, then as the update draws it.
            tb_DisposeWindow(front)
            display_trap_done()
            #expect(screen(200, 150) == white)
            #expect(maskAt(back, 200, 150) == 2)
            #expect(surface(back, 200, 150) == blue)
            #expect(tb_EmptyRgn(WindowRecord_updateRgn(back)) == 0)
            update(back) {
                tb_RGBForeColor(qdColor(0xFFFF, 0, 0))
                tb_PaintRect(rect(0, 0, 340, 460))
            }
            #expect(maskAt(back, 200, 150) == 1)
            #expect(surface(back, 200, 150) == red)
            #expect(screen(200, 150) == red)
            tb_DisposeWindow(back)
        }

        /// The whole screen (no rootless host): nothing changes, the update
        /// draws only where the window shows.
        @Test func aCoveredWindowsUpdateIsClippedOnTheWholeScreen() {
            launchTestApp()
            _ = initToolbox()
            let back = tb_NewCWindow(0, rect(60, 40, 400, 500), 0, 1, 0, 0xFFFF_FFFF, 0, 0)
            let front = tb_NewCWindow(0, rect(100, 100, 200, 300), 0, 1, 5, 0xFFFF_FFFF, 0, 0)
            tb_SetPort(front)
            tb_ValidRect(rect(0, 0, 100, 200))
            display_trap_done()
            var during: [UInt8] = []
            update(back) {
                tb_PaintRect(rect(0, 0, 340, 460))
                during = screen(200, 150)
            }
            #expect(during == white)
            tb_SetPort(back)
            tb_PaintRect(rect(0, 0, 340, 460))
            #expect(screen(200, 150) == white)
            #expect(present_hold_on() == false)
            var w: [UInt8] = [0, 0, 0, 0]
            #expect(machine_window_kept(back, &w, 1, 1) == false)
            tb_DisposeWindow(front)
            tb_DisposeWindow(back)
        }

        /// Rootless, a window made inactive by one opened over its title
        /// bar has its whole frame drawn inactive, also under the new one.
        @Test func aCoveredFrameIsDrawnWhole() {
            launchTestApp()
            _ = initToolbox()
            machine_set_rootless_windows(true)
            defer { machine_set_rootless_windows(false) }
            let back = tb_NewCWindow(0, rect(60, 40, 400, 500), 0, 1, 0, 0xFFFF_FFFF, 0, 0)
            tb_SetPort(back)
            tb_ValidRect(rect(0, 0, 340, 460))
            let front = tb_NewCWindow(0, rect(75, 100, 200, 300), 0, 1, 4, 0xFFFF_FFFF, 0, 0) // noGrowDocProc
            tb_SetPort(front)
            tb_ValidRect(rect(0, 0, 125, 200))
            display_trap_done()
            #expect(WindowRecord_hilited(back) == 0)
            let b = bbox(WindowRecord_strucRgn(back)), f = bbox(WindowRecord_strucRgn(front))
            #expect(f[0] < 60)
            var covered = 0
            for v in b[0]..<60 {
                if maskAt(back, 200, v) == 2 { covered += 1 }
                #expect(surface(back, 200, v) == surface(back, 450, v), "row \(v)")
            }
            #expect(covered > 0)
            tb_DisposeWindow(front)
            tb_DisposeWindow(back)
        }

        /// Rootless, a window shown behind one already up (Greg's Browser's
        /// browser window, shown after its About box) has its content
        /// erased in its own colour under the front one, as on the rest of
        /// it, and its frame drawn there: not white where its program
        /// draws nothing (the strips beside its panes and status line).
        @Test func aWindowShownBehindAnotherIsErasedUnderIt() {
            launchTestApp()
            _ = initToolbox()
            let depth = qd_screen_depth()
            #expect(qd_screen_set_depth(32))
            machine_set_rootless_windows(true)
            defer {
                machine_set_rootless_windows(false)
                present_hold_end()
                _ = qd_screen_set_depth(depth)
            }
            let front = tb_NewCWindow(0, rect(100, 200, 300, 400), 0, 1, 5, 0xFFFF_FFFF, 0, 0) // movableDBoxProc
            tb_SetPort(front)
            tb_PaintRect(rect(0, 0, 200, 200))
            tb_ValidRect(rect(0, 0, 200, 200))
            let back = tb_NewCWindow(0, rect(60, 40, 250, 300), 0, 0, 0, front, 0, 0) // documentProc, hidden
            let ct = tb_NewHandle(8 + 8, false, true)
            let t = rd32(ct)
            wr16(t + 6, 0) // ctSize: one entry
            wr16(t + 8, 0) // wContentColor
            wr16(t + 10, 0xCCCC); wr16(t + 12, 0xCCCC); wr16(t + 14, 0xCCCC)
            tb_SetWinColor(back, ct)
            tb_ShowWindow(back)
            display_trap_done()
            #expect(rd32(LM_WindowList) == front)
            let gray: [UInt8] = [0xCC, 0xCC, 0xCC]
            #expect(maskAt(back, 250, 200) == 2)
            #expect(surface(back, 100, 200) == gray) // where it shows
            #expect(surface(back, 250, 200) == gray) // under the front window
            // Its frame's right edge (and shadow) under the front window as
            // above it.
            let b = bbox(WindowRecord_strucRgn(back))
            for h in 295..<b[3] {
                #expect(surface(back, h, 200) == surface(back, h, 80), "column \(h)")
                // On the program's screen the front window's pixels, not
                // the frame drawn over them.
                #expect(screen(h, 200) == screen(250, 200))
            }
            tb_DisposeWindow(front)
            tb_DisposeWindow(back)
        }

        /// The whole screen in one window (the outline drag): after the
        /// drop the presenters show the screen as it was until the updates
        /// are drawn, then the screen as it is, with no host to wait for.
        @Test func anOutlineDragHoldsTheScreenUntilTheUpdates() {
            launchTestApp()
            _ = initToolbox()
            defer { present_hold_end() }
            let (back, front) = twoWindows()
            let f0 = bbox(WindowRecord_strucRgn(front))
            let full = [0, 0, 768, 1024]
            drag(front, from: f0[1] + 100, f0[0] + 8, by: 150, 150) {}
            #expect(screen(200, 150) == white)
            #expect(tb_EmptyRgn(WindowRecord_updateRgn(back)) == 0)
            #expect(present_hold_on())
            #expect(shown(full, 200, 150) == white) // the front window as it was there
            #expect(shown(full, 300, 300) == black) // not yet here
            tb_BeginUpdate(back)
            tb_SetPort(back)
            tb_PaintRect(rect(0, 0, 340, 460))
            tb_EndUpdate(back)
            #expect(!present_hold_on())
            #expect(shown(full, 200, 150) == black)
            #expect(shown(full, 300, 300) == white)
            tb_DisposeWindow(front)
            tb_DisposeWindow(back)
        }

        /// A desk accessory (Key Caps) dragged off a program's black window:
        /// the window shows its black there during the drag and after it,
        /// until the program's event calls have its update drawn; Key
        /// Caps's own surface shows Key Caps.
        @Test func aDeskAccessoryDraggedOffAWindow() {
            launchTestApp()
            _ = initToolbox()
            guestStack()
            // The desk accessories in the System Folder as a first run puts
            // them there, whatever tests before this one threw away.
            if let sys = machine_system_folder().map({ String(cString: $0) }) {
                try? FileManager.default.removeItem(atPath: sys + "/Preferences/Blue Box Desk Accessories")
                _ = da_install_into(sys)
            }
            let appleTitle = tb_NewPtr(4, false, true)
            guestPString("\u{14}", at: appleTitle)
            let apple = tb_NewMenu(1, appleTitle)
            tb_AppendResMenu(apple, Int32(bitPattern: 0x4452_5652))
            tb_InsertMenu(apple, 0)
            machine_set_live_window_drag(true)
            defer {
                machine_set_live_window_drag(false)
                present_hold_end()
            }
            let back = tb_NewCWindow(0, rect(60, 40, 600, 800), 0, 1, 0, 0xFFFF_FFFF, 0, 0)
            tb_SetPort(back)
            tb_PaintRect(rect(0, 0, 540, 760))
            tb_ValidRect(rect(0, 0, 540, 760))
            let name = tb_NewPtr(256, false, true)
            guestPString("\0Key Caps", at: name)
            let rn = tb_OpenDeskAcc(name)
            let calc = tb_FrontWindow()
            #expect(rn < 0 && calc != 0 && calc != back)
            let ev = tb_NewPtr(16, false, true)
            while tb_GetNextEvent(-1, ev) != 0 {} // its update drawn
            let b = bbox(WindowRecord_strucRgn(back)), c0 = bbox(WindowRecord_strucRgn(calc))
            let (mh, mv) = ((c0[1] + c0[3]) / 2, (c0[0] + c0[2]) / 2) // the middle of it
            let calcPixel = screen(mh, mv)
            #expect(calcPixel != black || screen(mh + 1, mv) != black)
            var during: [[UInt8]] = []
            let (dh, dv) = (300, 200)
            drag(calc, from: c0[1] + 20, c0[0] + 5, by: dh, dv) {
                during = [self.shown(b, mh, mv), self.shown(c0, mh, mv)]
            }
            #expect(during == [black, calcPixel])
            let c1 = bbox(WindowRecord_strucRgn(calc))
            #expect(c1 == [c0[0] + dv, c0[1] + dh, c0[2] + dv, c0[3] + dh])
            #expect(present_hold_on())
            #expect(shown(b, mh, mv) == black)
            #expect(shown(c1, mh + dh, mv + dv) == calcPixel)
            // The program's event calls: the window's update, then the host's look.
            for _ in 0..<4 where tb_GetNextEvent(-1, ev) != 0 {
                if rd16(ev) == 6 && rd32(ev + 2) == back { // updateEvt: the program redraws its black
                    tb_BeginUpdate(back)
                    tb_SetPort(back)
                    tb_PaintRect(rect(0, 0, 540, 760))
                    tb_EndUpdate(back)
                }
            }
            hostLooks()
            #expect(!present_hold_on())
            #expect(screen(mh, mv) == black)
            #expect(shown(c1, mh + dh, mv + dv) == screen(mh + dh, mv + dv))
            tb_CloseDeskAcc(rn)
            tb_DisposeWindow(back)
        }

        /// A program that never draws its update: the hold ends anyway, a
        /// third of a second on.
        @Test func aHoldEndsWithoutTheUpdate() {
            launchTestApp()
            _ = initToolbox()
            defer { present_hold_end() }
            let (back, front) = twoWindows()
            let f0 = bbox(WindowRecord_strucRgn(front))
            drag(front, from: f0[1] + 100, f0[0] + 8, by: 150, 150) {}
            #expect(present_hold_on())
            wr32(UInt32(LM_Ticks), rd32(UInt32(LM_Ticks)) &+ 30)
            machine_screen_publish()
            #expect(!present_hold_on())
            tb_DisposeWindow(front)
            tb_DisposeWindow(back)
        }

        // ---- Opening, closing and growing windows shown whole ----
        //
        // As a drag holds the presenters, a window shown, closed or sized
        // holds the screen as it was until the window and what it uncovered
        // have drawn their updates, so the moment between the Window
        // Manager's erase and the program's update is not seen (a flash of
        // white content as a window opens, or of the erased area as one
        // closes or grows).

        /// A window opened: the presenters show the screen as it was (the
        /// black backdrop where the window opens) until the new window's
        /// update is drawn, not the white content the erase left.
        @Test func openingAWindowHoldsUntilItsUpdate() {
            launchTestApp()
            _ = initToolbox()
            defer { present_hold_end() }
            let back = tb_NewCWindow(0, rect(40, 0, 760, 1024), 0, 1, 0, 0xFFFF_FFFF, 0, 0)
            tb_SetPort(back)
            tb_PaintRect(rect(0, 0, 720, 1024))
            tb_ValidRect(rect(0, 0, 720, 1024))
            let full = [40, 0, 760, 1024]
            let w = tb_NewCWindow(0, rect(200, 100, 400, 400), 0, 0, 0, 0xFFFF_FFFF, 0, 0) // invisible
            tb_ShowWindow(w)
            #expect(present_hold_on())
            #expect(tb_EmptyRgn(WindowRecord_updateRgn(w)) == 0) // its content waits for an update
            #expect(shown(full, 250, 300) == black)             // the backdrop still, not the opened window
            tb_BeginUpdate(w)
            tb_SetPort(w)
            tb_PaintRect(rect(0, 0, 200, 300)) // the program draws its content
            tb_EndUpdate(w)
            #expect(!present_hold_on())
            tb_DisposeWindow(w)
            tb_DisposeWindow(back)
        }

        /// A window closed: the screen is held (the closing window still
        /// shown where it was) until the window it uncovers has drawn again.
        @Test func closingAWindowHoldsUntilTheUpdate() {
            launchTestApp()
            _ = initToolbox()
            defer { present_hold_end() }
            let (back, front) = twoWindows()
            let b = bbox(WindowRecord_strucRgn(back)), f = bbox(WindowRecord_strucRgn(front))
            let (h, v) = ((f[1] + f[3]) / 2, (f[0] + f[2]) / 2) // the middle of the front window
            #expect(screen(h, v) == white)
            tb_CloseWindow(front)
            #expect(present_hold_on())
            #expect(tb_EmptyRgn(WindowRecord_updateRgn(back)) == 0) // the back window redraws what was under it
            #expect(shown(b, h, v) == white)                        // the front window still shown there
            tb_BeginUpdate(back)
            tb_SetPort(back)
            tb_PaintRect(rect(0, 0, 340, 460))
            tb_EndUpdate(back)
            #expect(!present_hold_on())
            tb_DisposeWindow(back)
        }

        /// A window grown: the screen is held until the new content's update
        /// is drawn, so the erased band never flashes.  The hold ends on its
        /// own with no update (a third of a second), as a drag's does.
        @Test func growingAWindowHoldsUntilItsUpdate() {
            launchTestApp()
            _ = initToolbox()
            defer { present_hold_end() }
            let w = tb_NewCWindow(0, rect(100, 100, 200, 200), 0, 1, 0, 0xFFFF_FFFF, 0, 0) // documentProc
            tb_SetPort(w)
            tb_PaintRect(rect(0, 0, 100, 100))
            tb_ValidRect(rect(0, 0, 100, 100))
            tb_SizeWindow(w, 300, 250, 1) // fUpdate: the new content queued for an update
            #expect(present_hold_on())
            #expect(tb_EmptyRgn(WindowRecord_updateRgn(w)) == 0)
            wr32(UInt32(LM_Ticks), rd32(UInt32(LM_Ticks)) &+ 30)
            machine_screen_publish()
            #expect(!present_hold_on())
            tb_DisposeWindow(w)
        }
    }
}

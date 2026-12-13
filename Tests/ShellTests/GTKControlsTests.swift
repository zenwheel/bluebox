// The native appearance's controls on Linux (Sources/HostGTK/gtkcontrols.c):
// GTK 4 widgets drawn offscreen in the theme, at the request's size and
// state.  They want a display (as `scripts/linux/linux.sh gui` gives one:
// Xvfb in the container), and skip themselves without one, as in the CI.
//
// BLUEBOX_CONTROLS_DUMP=DIR writes each control drawn as DIR/NAME.pam
// (RGBA), for looking at.

#if os(Linux)
import Foundation
import HostGTK
import Testing
import Toolbox

/// A display named (DISPLAY or WAYLAND_DISPLAY), which GTK opens.
let gtkDisplay: Bool = {
    let env = ProcessInfo.processInfo.environment
    return (!(env["DISPLAY"] ?? "").isEmpty || !(env["WAYLAND_DISPLAY"] ?? "").isEmpty) && gtkhost_available()
}()

@Suite(.serialized, .enabled(if: gtkDisplay)) struct GTKControls {
    struct Drawn {
        var rq: machine_control_request
        var rgba: [UInt8]
        var width: Int { Int(rq.width) }
        var height: Int { Int(rq.height) }
        func pixel(_ x: Int, _ y: Int) -> [UInt8] { Array(rgba[(y * width + x) * 4 ..< (y * width + x) * 4 + 4]) }
        /// Pixels drawn at all, and those neither black nor white nor clear
        /// (the theme's greys, colours and smoothed edges).
        var opaque: Int { stride(from: 3, to: rgba.count, by: 4).filter { rgba[$0] > 0 }.count }
        var shaded: Int {
            stride(from: 0, to: rgba.count, by: 4).filter { i in
                let a = rgba[i + 3]
                return a > 0 && !(rgba[i] == rgba[i + 1] && rgba[i + 1] == rgba[i + 2] && (rgba[i] == 0 || rgba[i] == a))
                    || (a > 0 && a < 255)
            }.count
        }
    }

    static func draw(_ kind: Int32, _ width: Int32, _ height: Int32, title: String = "",
                     _ set: (inout machine_control_request) -> Void = { _ in }, dump: String? = nil) -> Drawn? {
        var rq = machine_control_request()
        rq.kind = kind
        rq.width = width
        rq.height = height
        withUnsafeMutableBytes(of: &rq.title) { $0.copyBytes(from: Array(title.utf8.prefix(255))) }
        set(&rq)
        var rgba = [UInt8](repeating: 0, count: Int(width * height * 4))
        guard gtkcontrols_render(&rq, &rgba) else { return nil }
        if let dump, let dir = ProcessInfo.processInfo.environment["BLUEBOX_CONTROLS_DUMP"] {
            let header = "P7\nWIDTH \(width)\nHEIGHT \(height)\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n"
            // Premultiplied as drawn; unpremultiplied for the file.
            var straight = rgba
            for i in stride(from: 0, to: straight.count, by: 4) where straight[i + 3] > 0 {
                for c in 0..<3 { straight[i + c] = UInt8(min(255, Int(straight[i + c]) * 255 / Int(straight[i + 3]))) }
            }
            _ = FileManager.default.createFile(atPath: dir + "/" + dump + ".pam", contents: Data(header.utf8) + Data(straight))
        }
        return Drawn(rq: rq, rgba: rgba)
    }

    /// A push button: the theme's, title and all, and pressed and disabled
    /// drawn otherwise.
    @Test func pushButtons() throws {
        let b = try #require(Self.draw(Int32(MACHINE_CONTROL_BUTTON), 70, 20, title: "Cancel", dump: "button"))
        #expect(b.opaque > 70 * 20 / 2)   // the bezel fills most of it
        #expect(b.shaded > 100)           // not classic black and white
        let pressed = try #require(Self.draw(Int32(MACHINE_CONTROL_BUTTON), 70, 20, title: "Cancel", { $0.pressed = true },
                                             dump: "button-pressed"))
        let disabled = try #require(Self.draw(Int32(MACHINE_CONTROL_BUTTON), 70, 20, title: "Cancel", { $0.disabled = true },
                                              dump: "button-disabled"))
        #expect(pressed.rgba != b.rgba)
        #expect(disabled.rgba != b.rgba)
        // A long title in a narrow button is set smaller, not cut off: the
        // button's ends are still the bezel's.
        let narrow = try #require(Self.draw(Int32(MACHINE_CONTROL_BUTTON), 40, 20, title: "Don't Save", dump: "button-narrow"))
        #expect(narrow.opaque > 40 * 20 / 2)
    }

    /// Check boxes and radio buttons: the indicator only, in the request's
    /// square; on, pressed and disabled each drawn otherwise; a radio
    /// button not a check box.
    @Test func checkBoxesAndRadioButtons() throws {
        for kind in [Int32(MACHINE_CONTROL_CHECKBOX), Int32(MACHINE_CONTROL_RADIO)] {
            let name = kind == Int32(MACHINE_CONTROL_RADIO) ? "radio" : "check"
            let off = try #require(Self.draw(kind, 15, 15, dump: name))
            let on = try #require(Self.draw(kind, 15, 15, { $0.on = true }, dump: name + "-on"))
            let pressed = try #require(Self.draw(kind, 15, 15, { $0.pressed = true }, dump: name + "-pressed"))
            let disabled = try #require(Self.draw(kind, 15, 15, { $0.on = true; $0.disabled = true }, dump: name + "-disabled"))
            #expect(off.opaque > 50)
            #expect(on.rgba != off.rgba && pressed.rgba != off.rgba && disabled.rgba != on.rgba)
        }
        let check = try #require(Self.draw(Int32(MACHINE_CONTROL_CHECKBOX), 15, 15, { $0.on = true }))
        let radio = try #require(Self.draw(Int32(MACHINE_CONTROL_RADIO), 15, 15, { $0.on = true }))
        #expect(check.rgba != radio.rgba)
    }

    /// A pop-up menu's box with its item, and an edit-text frame, focused
    /// and not.
    @Test func popUpsAndEditFrames() throws {
        let popup = try #require(Self.draw(Int32(MACHINE_CONTROL_POPUP), 120, 20, title: "Helvetica", dump: "popup"))
        #expect(popup.opaque > 120 * 20 / 2 && popup.shaded > 100)
        let blank = try #require(Self.draw(Int32(MACHINE_CONTROL_POPUP), 120, 20, title: "", dump: "popup-blank"))
        #expect(blank.rgba != popup.rgba)
        let frame = try #require(Self.draw(Int32(MACHINE_CONTROL_EDITFRAME), 150, 22, dump: "edit"))
        let focused = try #require(Self.draw(Int32(MACHINE_CONTROL_EDITFRAME), 150, 22, { $0.on = true }, dump: "edit-focused"))
        #expect(frame.opaque > 0 && focused.rgba != frame.rgba)
    }

    /// A scroll bar's knob is where the theme's slider is: at the start of
    /// its slot for the first value, the end for the last, in between for
    /// others, as long as the page is of the whole; with nothing to scroll,
    /// no knob (the Control Manager then hit-tests as classic).
    @Test func scrollBarKnobs() throws {
        func bar(_ position: Double, vertical: Bool = true) throws -> Drawn {
            try #require(Self.draw(Int32(MACHINE_CONTROL_SCROLLBAR), vertical ? 16 : 200, vertical ? 200 : 16, {
                $0.vertical = vertical
                $0.position = position
                $0.proportion = 0.25
            }, dump: "scroll-\(vertical ? "v" : "h")-\(Int(position * 100))"))
        }
        for vertical in [true, false] {
            let top = try bar(0, vertical: vertical), mid = try bar(0.5, vertical: vertical), end = try bar(1, vertical: vertical)
            for b in [top, mid, end] {
                #expect(b.rq.slot_lo >= 0 && b.rq.slot_hi <= 200 && b.rq.slot_hi - b.rq.slot_lo > 150,
                        "slot \(b.rq.slot_lo)..\(b.rq.slot_hi) knob \(b.rq.knob_lo)..\(b.rq.knob_hi)")
                #expect(b.rq.knob_hi > b.rq.knob_lo && b.rq.knob_lo >= b.rq.slot_lo && b.rq.knob_hi <= b.rq.slot_hi)
                let length = Double(b.rq.knob_hi - b.rq.knob_lo), slot = Double(b.rq.slot_hi - b.rq.slot_lo)
                #expect(abs(length - slot * 0.25) <= 4, "knob \(length) of \(slot)")
            }
            #expect(top.rq.knob_lo == top.rq.slot_lo)
            #expect(end.rq.knob_hi == end.rq.slot_hi)
            let centre = Double(mid.rq.knob_lo + mid.rq.knob_hi) / 2, middle = Double(mid.rq.slot_lo + mid.rq.slot_hi) / 2
            #expect(abs(centre - middle) <= 1)
            #expect(top.rgba != end.rgba)
        }
        let idle = try #require(Self.draw(Int32(MACHINE_CONTROL_SCROLLBAR), 16, 200, { $0.vertical = true },
                                          dump: "scroll-idle"))
        #expect(idle.rq.knob_hi == 0 && idle.rq.slot_hi == 0)
        #expect(idle.opaque > 0)
        let held = try #require(Self.draw(Int32(MACHINE_CONTROL_SCROLLBAR), 16, 200, {
            $0.vertical = true
            $0.proportion = 0.25
            $0.pressed_part = 129
        }, dump: "scroll-held"))
        #expect(held.rgba != (try bar(0)).rgba)
    }
}
#endif

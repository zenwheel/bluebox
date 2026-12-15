// The Linux host (Sources/HostGTK): its keyboard map and when it is used.
// The window itself is tried on a display in memory by
// `scripts/linux/linux.sh gui` (xrun.sh), not here.

#if os(Linux)
import Foundation
import HostGTK
import Testing
import Toolbox

/// What the keyboard reader told (keyboardReaderAndGTKsEvents): "6v" key
/// code 6 down, "6^" up.
nonisolated(unsafe) private var rawKeyPosts: [String] = []

/// Serialized: the keyboard reader's tests share its state (rawkeys.c).
@Suite(.serialized) struct GTKHost {
    /// Linux's input event codes as the Mac's ADB key codes: letters, digits,
    /// the keys that aren't text, and the modifiers as the host gives them
    /// (Ctrl is Command, Alt is Option, Super is Control).
    @Test func keysAreADBCodes() {
        let expected: [(evdev: Int32, adb: Int32)] = [
            (30, 0), (31, 1), (32, 2), (16, 12), (44, 6), (50, 46), // A S D Q Z M
            (2, 18), (11, 29),                                       // 1 0
            (28, 36), (15, 48), (57, 49), (14, 51), (1, 53),         // Return Tab Space Delete Esc
            (103, 126), (108, 125), (105, 123), (106, 124),          // arrows
            (111, 117), (102, 115), (107, 119), (104, 116), (109, 121), // forward delete, Home, End, pages
            (96, 76), (82, 82), (79, 83),                            // keypad Enter, 0, 1
            (59, 122), (88, 111),                                    // F1 F12
            (42, 56), (54, 56), (58, 57),                            // Shifts, Caps Lock
            (29, 55), (97, 55), (56, 58), (100, 58), (125, 59),     // Ctrl, Alt, Super
        ]
        for (evdev, adb) in expected {
            #expect(gtkhost_adb_key(evdev) == adb, "evdev \(evdev)")
        }
        #expect(gtkhost_adb_key(0) == -1)
        #expect(gtkhost_adb_key(500) == -1)
    }

    /// What the host tells the machine of its windows, as macOS's does: in
    /// front, all of the host; shown behind another application's, half;
    /// none shown (minimized, suspended), a tenth.  Rootless and active, the
    /// program is in front with no window shown (its menu bar is).
    @Test func visibilityAsMacOSTellsIt() {
        #expect(gtkhost_visibility(true, true, false) == 0)
        #expect(gtkhost_visibility(true, false, false) == 1)
        #expect(gtkhost_visibility(false, false, false) == 2)
        #expect(gtkhost_visibility(false, true, false) == 2) // minimized, still focused
        #expect(gtkhost_visibility(false, true, true) == 0)
        #expect(gtkhost_visibility(false, false, true) == 2)
        #expect(gtkhost_visibility(true, false, true) == 1)
    }

    /// The keyboard read apart from GTK's events (rawkeys.c): the reader's
    /// keys reach the machine as they come; GTK's events, late behind a
    /// slow frame, add nothing it told, and stand in for a press it didn't
    /// see (the focus not known to it yet).
    @Test func keyboardReaderAndGTKsEvents() {
        rawKeyPosts = []
        rawkeys_reset_for_tests { adb, down in rawKeyPosts.append("\(adb)\(down != 0 ? "v" : "^")") }
        defer { rawkeys_reset_for_tests(nil) }
        // A tap the reader saw, then GTK's press and release together.
        rawkeys_key(44, true)   // Z
        rawkeys_key(44, false)
        rawkeys_gtk_key(44, true, false)
        rawkeys_gtk_key(44, false, false)
        #expect(rawKeyPosts == ["6v", "6^"])
        // A second tap seen while GTK's first release is still to come:
        // that release doesn't end the second press.
        rawKeyPosts = []
        rawkeys_key(44, true)
        rawkeys_key(44, false)
        rawkeys_key(44, true)
        rawkeys_gtk_key(44, true, false)
        rawkeys_gtk_key(44, false, false)
        #expect(rawKeyPosts == ["6v", "6^", "6v"])
        rawkeys_gtk_key(44, true, true)   // GTK's autorepeat
        rawkeys_gtk_key(44, true, false)
        rawkeys_key(44, false)
        rawkeys_gtk_key(44, false, false)
        #expect(rawKeyPosts == ["6v", "6^", "6v", "6^"])
        // Unfocused, the reader passes a press over; GTK's event tells it
        // and its release ends it.
        rawKeyPosts = []
        rawkeys_leave()
        rawkeys_key(53, true)   // slash
        rawkeys_gtk_key(53, true, false)
        rawkeys_key(53, false)
        rawkeys_gtk_key(53, false, false)
        #expect(rawKeyPosts == ["44v", "44^"])
        // The keyboard back with Shift held: what the reader held and is
        // no longer down is let go of.
        rawKeyPosts = []
        rawkeys_enter(nil, nil, 0)
        rawkeys_key(42, true)
        rawkeys_key(54, true)   // both Shifts, one Mac key
        rawkeys_key(42, false)
        #expect(rawKeyPosts == ["56v"])
        var held: [Int32] = [30]
        rawkeys_enter(nil, &held, 1)
        #expect(rawKeyPosts == ["56v", "56^"])
        // Super-Alt-Ctrl's keys are the host's; suspended, none are the program's.
        rawKeyPosts = []
        for k: Int32 in [29, 56, 125] { rawkeys_key(k, true) }
        rawkeys_key(31, true)   // S: a save point
        rawkeys_key(31, false)
        for k: Int32 in [29, 56, 125] { rawkeys_key(k, false) }
        #expect(rawKeyPosts == ["55v", "58v", "59v", "55^", "58^", "59^"])
        rawKeyPosts = []
        rawkeys_hold(true)
        rawkeys_key(44, true)
        rawkeys_hold(false)
        rawkeys_key(44, false)
        #expect(rawKeyPosts.isEmpty)
    }

    /// Where the keyboard is among the host's windows (rawkeys.c): in the
    /// program's, its keys are told; in another of the host's (a menu of
    /// the menu bar, an alert, Standard File) none are, and those held are
    /// let go of, as macOS shows a program none while an NSMenu tracks.
    @Test func keyboardReaderFollowsGTKsFocus() {
        rawKeyPosts = []
        rawkeys_reset_for_tests { adb, down in rawKeyPosts.append("\(adb)\(down != 0 ? "v" : "^")") }
        defer { rawkeys_reset_for_tests(nil) }
        let program = UnsafeMutableRawPointer(bitPattern: 0x1000)!
        let menu = UnsafeMutableRawPointer(bitPattern: 0x2000)!
        rawkeys_window(program, true)
        // The program's window clicked to the front and a key typed at
        // once: the enter comes first, and the key is the program's.
        rawkeys_enter(program, nil, 0)
        rawkeys_key(50, true)   // M
        rawkeys_key(50, false)
        #expect(rawKeyPosts == ["46v", "46^"])
        // A menu opened with Z held: Z let go of, and nothing typed in the
        // menu is the program's (GTK's events for it go to the menu).
        rawKeyPosts = []
        rawkeys_key(44, true)
        rawkeys_enter(menu, [44], 1)
        rawkeys_key(108, true)  // down the menu
        rawkeys_key(108, false)
        rawkeys_key(44, false)
        #expect(rawKeyPosts == ["6v", "6^"])
        // Back in the program's window: its keys again.
        rawKeyPosts = []
        rawkeys_enter(program, nil, 0)
        rawkeys_key(28, true)   // Return
        rawkeys_key(28, false)
        #expect(rawKeyPosts == ["36v", "36^"])
        // X11's menus leave the focus with the window: the host says a
        // menu is open (rawkeys_away), Shift held is let go of, and
        // neither the reader nor GTK's events tell a key meanwhile.
        rawKeyPosts = []
        rawkeys_key(42, true)
        rawkeys_away(true)
        rawkeys_key(103, true)  // up the menu
        rawkeys_gtk_key(103, true, false)
        rawkeys_key(103, false)
        rawkeys_away(false)
        rawkeys_key(42, false)
        rawkeys_key(30, true)   // A
        #expect(rawKeyPosts == ["56v", "56^", "0v"])
        rawkeys_key(30, false)
        // A window the keyboard is in that the host learns is the
        // program's only after (its enter before GTK's map): its keys
        // are the program's from then on.
        rawKeyPosts = []
        rawkeys_reset_for_tests { adb, down in rawKeyPosts.append("\(adb)\(down != 0 ? "v" : "^")") }
        let second = UnsafeMutableRawPointer(bitPattern: 0x3000)!
        rawkeys_window(program, true)
        rawkeys_enter(second, nil, 0)
        rawkeys_key(31, true)   // S
        rawkeys_key(31, false)
        #expect(rawKeyPosts.isEmpty)
        rawkeys_window(second, true)
        rawkeys_key(31, true)
        rawkeys_key(31, false)
        #expect(rawKeyPosts == ["1v", "1^"])
    }

    /// A menu as machine_menus gives it: items by text ("-" a separator,
    /// "Name/K" with Command-K).
    static func menu(_ id: Int16, _ title: String, _ items: [String]) -> machine_menu {
        var m = machine_menu()
        m.id = id
        m.enabled = true
        withUnsafeMutableBytes(of: &m.title) { $0.copyBytes(from: Array(title.utf8.prefix(63))) }
        m.nitems = Int32(items.count)
        withUnsafeMutableBytes(of: &m.items) { raw in
            let list = raw.bindMemory(to: machine_menu_item.self)
            for (i, text) in items.enumerated() {
                var it = machine_menu_item()
                it.enabled = true
                if text == "-" {
                    it.separator = true
                } else {
                    let parts = text.split(separator: "/")
                    withUnsafeMutableBytes(of: &it.text) { $0.copyBytes(from: Array(parts[0].utf8.prefix(63))) }
                    if parts.count > 1 { it.key = parts[1].utf8.first! }
                }
                list[i] = it
            }
        }
        return m
    }

    /// Menus changed while one is open are changed in place, item by item
    /// (an open menu stays open and shows the new text, key or mark); items
    /// added or taken away put their section in again; either way the menus
    /// shown are then the new ones.
    @Test func menusChangeInPlace() {
        let was = [Self.menu(129, "File", ["New/N", "Open.../O", "-", "Close/W", "Save/S", "-", "Quit/Q"]),
                   Self.menu(130, "Edit", ["Undo/Z", "-", "Cut/X", "Copy/C", "Paste/V"])]
        // Close becomes Close All (as with Option held), Undo Redo.
        let renamed = [Self.menu(129, "File", ["New/N", "Open.../O", "-", "Close All/W", "Save/S", "-", "Quit/Q"]),
                       Self.menu(130, "Edit", ["Redo/Z", "-", "Cut/X", "Copy/C", "Paste/V"])]
        #expect(gtkhost_menus_update_count(was, 2, renamed, 2) == 2)
        // Nothing changed: nothing put in again.
        #expect(gtkhost_menus_update_count(was, 2, was, 2) == 0)
        // A Command key changed: that item.
        let rekeyed = [Self.menu(129, "File", ["New/N", "Open.../O", "-", "Close/K", "Save/S", "-", "Quit/Q"]), was[1]]
        #expect(gtkhost_menus_update_count(was, 2, rekeyed, 2) == 1)
        // An item added to the second section: that section again, and
        // Quit, now the eighth item (its action is the eighth's).
        let added = [Self.menu(129, "File", ["New/N", "Open.../O", "-", "Close/W", "Save/S", "Save As...", "-", "Quit/Q"]), was[1]]
        #expect(gtkhost_menus_update_count(was, 2, added, 2) == 2)
        // A section added at the end, and one taken away.
        let more = [Self.menu(129, "File", ["New/N", "Open.../O", "-", "Close/W", "Save/S", "-", "Quit/Q", "-", "About"]), was[1]]
        #expect(gtkhost_menus_update_count(was, 2, more, 2) == 1)
        #expect(gtkhost_menus_update_count(more, 2, was, 2) == 1)
    }

    /// A rootless window the desktop moved (X11): the program's moves as
    /// far in Mac pixels (the host's at its scale), kept on the Mac screen
    /// under the menu bar, whole where it fits, and never pushed further
    /// off it than the program had it.
    @Test func desktopMovesInMacPixels() {
        func moved(_ l: Int32, _ t: Int32, _ w: Int32, _ h: Int32, by dx: Int32, _ dy: Int32, scale: Double = 1) -> [Int32] {
            var nl: Int32 = 0, nt: Int32 = 0
            gtkhost_moved_place(l, t, w, h, dx, dy, scale, 1024, 768, &nl, &nt)
            return [nl, nt]
        }
        #expect(moved(100, 60, 300, 200, by: 40, 25) == [140, 85])
        #expect(moved(100, 60, 300, 200, by: 60, -31, scale: 2) == [130, 44]) // -15.5 rounds away
        #expect(moved(100, 60, 300, 200, by: 60, -31, scale: 1.5) == [140, 39]) // 40, -20.67
        #expect(moved(600, 60, 300, 200, by: 400, 0) == [724, 60])  // the right edge
        #expect(moved(100, 500, 300, 200, by: 0, 200) == [100, 568]) // the bottom
        #expect(moved(100, 40, 300, 200, by: -300, -100) == [0, 20]) // the left, the menu bar
        #expect(moved(-1, 60, 300, 200, by: -50, 0) == [-1, 60])     // off as it was, no further
        #expect(moved(-1, 60, 300, 200, by: 10, 0) == [9, 60])
        #expect(moved(0, 30, 1100, 900, by: 50, 50) == [0, 30])      // larger than the screen
    }

    /// The scroll wheel as the machine's lines (up and left positive), as
    /// the macOS host has it: a notch three lines, a touchpad's twelve
    /// pixels one, what is not yet a line kept for the next scroll.
    @Test func wheelLines() {
        var leftX = 0.0, leftY = 0.0
        func lines(_ dx: Double, _ dy: Double, pixels: Bool = false) -> [Int32] {
            var lx: Int32 = 0, ly: Int32 = 0
            gtkhost_wheel_lines(dx, dy, pixels, &leftX, &leftY, &lx, &ly)
            return [lx, ly]
        }
        #expect(lines(0, 1) == [0, -3])  // a notch down (GTK's down is positive)
        #expect(lines(0, -2) == [0, 6])  // two up
        #expect(lines(1, 0) == [-3, 0])  // right: columns to the right
        // A high-resolution wheel's eighths of a notch: a line every third.
        #expect(lines(0, 0.125) == [0, 0])
        #expect(lines(0, 0.125) == [0, 0])
        #expect(lines(0, 0.125) == [0, -1])
        leftX = 0
        leftY = 0
        // A touchpad's pixels: 30 down is two lines and a half kept.
        #expect(lines(0, 30, pixels: true) == [0, -2])
        #expect(lines(0, 6, pixels: true) == [0, -1])
        #expect(lines(-24, 0, pixels: true) == [2, 0])
        #expect(abs(leftY) < 1e-9 && abs(leftX) < 1e-9)
    }

    /// The arrow and the System's cursors are the desktop's own, by name
    /// (so they show at its size, as every other window's); a program's
    /// own is drawn from its image: black, white, clear by data and mask,
    /// a set bit outside the mask (which inverts) black.
    @Test func cursors() {
        #expect(String(cString: gtkhost_cursor_name(Int32(MACHINE_CURSOR_ARROW))) == "default")
        #expect(String(cString: gtkhost_cursor_name(Int32(MACHINE_CURSOR_IBEAM))) == "text")
        #expect(String(cString: gtkhost_cursor_name(Int32(MACHINE_CURSOR_WATCH))) == "wait")
        #expect(String(cString: gtkhost_cursor_name(Int32(MACHINE_CURSOR_CROSS))) == "crosshair")
        #expect(gtkhost_cursor_name(Int32(MACHINE_CURSOR_CUSTOM)) == nil)
        var c = machine_cursor()
        c.kind = Int32(MACHINE_CURSOR_CUSTOM)
        withUnsafeMutableBytes(of: &c.data) { $0[0] = 0b1010_0000 } // row 0: x 0 and 2 set
        withUnsafeMutableBytes(of: &c.mask) { $0[0] = 0b1100_0000 } // x 0 and 1 masked
        for n in [16, 32] {
            var px = [UInt8](repeating: 7, count: n * n * 4)
            gtkhost_cursor_pixels(&c, Int32(n), &px)
            let s = n / 16
            func at(_ x: Int, _ y: Int) -> [UInt8] { Array(px[(y * s * n + x * s) * 4..<(y * s * n + x * s) * 4 + 4]) }
            #expect(at(0, 0) == [0, 0, 0, 255])       // set and masked: black
            #expect(at(1, 0) == [255, 255, 255, 255]) // masked only: white
            #expect(at(2, 0) == [0, 0, 0, 255])       // set outside the mask: black
            #expect(at(3, 0)[3] == 0 && at(0, 1)[3] == 0) // neither: clear
            if n == 32 { #expect(Array(px[4..<8]) == [0, 0, 0, 255]) } // each Mac pixel two of the host's
        }
    }

    /// No display (DISPLAY and WAYLAND_DISPLAY unset, as in the tests'
    /// container): no window, and `bluebox run` stays headless.
    @Test func noDisplayNoWindow() {
        let env = ProcessInfo.processInfo.environment
        guard (env["DISPLAY"] ?? "").isEmpty && (env["WAYLAND_DISPLAY"] ?? "").isEmpty else { return }
        #expect(!gtkhost_available())
    }

    /// New print records' paper, as GTK gives the locale's (glibc's
    /// LC_PAPER: A4, or US Letter) with its standard margins (a quarter
    /// inch, 0.56 inch at the foot of A4 and Letter), in points with the
    /// imageable area from the top left, as print.c takes Page Setup's; no
    /// display needed.
    @Test func pageDefaultsAreTheLocalesPaper() {
        var ps = machine_page_setup()
        gtkhost_page_defaults(&ps)
        let a4 = abs(ps.paper_width - 595.28) < 0.5 && abs(ps.paper_height - 841.89) < 0.5
        let letter = abs(ps.paper_width - 612) < 0.5 && abs(ps.paper_height - 792) < 0.5
        #expect(a4 || letter, "\(ps.paper_width) x \(ps.paper_height)")
        #expect(!ps.landscape)
        #expect(abs(ps.left - 18) < 0.5 && abs(ps.top - 18) < 0.5)
        #expect(abs(ps.paper_width - ps.right - 18) < 0.5 && abs(ps.paper_height - ps.bottom - 40.32) < 0.5)
    }
}

/// Linux's game controllers (Sources/HostGTK/gamepad.c): devices described
/// as evdev reports them (as `evtest` lists them for each driver) and the
/// events a pad sends, recorded, as InputSprocket gets them.  The container
/// has no input devices and no uinput, so the device side (opening
/// /dev/input/event*, hot-plug) is for a real desktop.
@Suite struct LinuxGamepads {
    // linux/input-event-codes.h
    static let EV_SYN: UInt16 = 0, EV_KEY: UInt16 = 1, EV_ABS: UInt16 = 3
    static let BTN_SOUTH: UInt16 = 0x130, BTN_EAST: UInt16 = 0x131, BTN_NORTH: UInt16 = 0x133, BTN_WEST: UInt16 = 0x134
    static let BTN_TL: UInt16 = 0x136, BTN_TR: UInt16 = 0x137, BTN_TL2: UInt16 = 0x138, BTN_TR2: UInt16 = 0x139
    static let BTN_SELECT: UInt16 = 0x13A, BTN_START: UInt16 = 0x13B, BTN_MODE: UInt16 = 0x13C
    static let BTN_THUMBL: UInt16 = 0x13D, BTN_THUMBR: UInt16 = 0x13E, BTN_TRIGGER: UInt16 = 0x120
    static let ABS_X: UInt16 = 0, ABS_Y: UInt16 = 1, ABS_Z: UInt16 = 2, ABS_RX: UInt16 = 3, ABS_RY: UInt16 = 4
    static let ABS_RZ: UInt16 = 5, ABS_HAT0X: UInt16 = 0x10, ABS_HAT0Y: UInt16 = 0x11

    static let padKeys = [BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST, BTN_TL, BTN_TR, BTN_SELECT, BTN_START, BTN_MODE,
                          BTN_THUMBL, BTN_THUMBR]
    /// xpad's Xbox 360 pad: sticks ±32767, triggers 0-255 on Z and RZ, the d-pad a hat.
    static let xboxAxes = [gtkhost_pad_axis(code: ABS_X, minimum: -32768, maximum: 32767, flat: 128),
                           gtkhost_pad_axis(code: ABS_Y, minimum: -32768, maximum: 32767, flat: 128),
                           gtkhost_pad_axis(code: ABS_Z, minimum: 0, maximum: 255, flat: 0),
                           gtkhost_pad_axis(code: ABS_RX, minimum: -32768, maximum: 32767, flat: 128),
                           gtkhost_pad_axis(code: ABS_RY, minimum: -32768, maximum: 32767, flat: 128),
                           gtkhost_pad_axis(code: ABS_RZ, minimum: 0, maximum: 255, flat: 0),
                           gtkhost_pad_axis(code: ABS_HAT0X, minimum: -1, maximum: 1, flat: 0),
                           gtkhost_pad_axis(code: ABS_HAT0Y, minimum: -1, maximum: 1, flat: 0)]

    static func pad(vendor: UInt16, keys: [UInt16], axes: [gtkhost_pad_axis]) -> OpaquePointer? {
        gtkhost_pad_new(vendor, "Test Pad", keys, Int32(keys.count), axes, Int32(axes.count))
    }

    /// Events, then the report's end: the state then.
    static func send(_ p: OpaquePointer, _ events: [(UInt16, UInt16, Int32)]) -> machine_gamepad {
        for (t, c, v) in events { _ = gtkhost_pad_event(p, t, c, v) }
        _ = gtkhost_pad_event(p, EV_SYN, 0, 0)
        var s = machine_gamepad()
        gtkhost_pad_state(p, &s)
        return s
    }

    static func axis<I: BinaryInteger>(_ s: machine_gamepad, _ i: I) -> Float {
        withUnsafeBytes(of: s.axes) { $0.load(fromByteOffset: Int(i) * 4, as: Float.self) }
    }

    @Test func xboxPad() throws {
        let p = try #require(Self.pad(vendor: 0x045E, keys: Self.padKeys, axes: Self.xboxAxes))
        defer { gtkhost_pad_free(p) }
        var s = Self.send(p, [])
        #expect(s.connected && s.buttons == 0 && Self.axis(s, MACHINE_PAD_LX) == 0 && Self.axis(s, MACHINE_PAD_LT) == 0)
        // A, then xpad's X button (BTN_X, the code BTN_NORTH has): X.
        s = Self.send(p, [(Self.EV_KEY, Self.BTN_SOUTH, 1), (Self.EV_KEY, Self.BTN_NORTH, 1)])
        #expect(s.buttons == UInt32(MACHINE_PAD_A | MACHINE_PAD_X))
        s = Self.send(p, [(Self.EV_KEY, Self.BTN_SOUTH, 0), (Self.EV_KEY, Self.BTN_NORTH, 0), (Self.EV_KEY, Self.BTN_WEST, 1)])
        #expect(s.buttons == UInt32(MACHINE_PAD_Y))
        // Start and Back: Menu and Options; the stick buttons.
        s = Self.send(p, [(Self.EV_KEY, Self.BTN_WEST, 0), (Self.EV_KEY, Self.BTN_START, 1), (Self.EV_KEY, Self.BTN_SELECT, 1),
                          (Self.EV_KEY, Self.BTN_THUMBR, 1)])
        #expect(s.buttons == UInt32(MACHINE_PAD_MENU | MACHINE_PAD_OPTIONS | MACHINE_PAD_R3))
        // The left stick pushed up and right (evdev's Y grows down), inside the flat area at rest.
        s = Self.send(p, [(Self.EV_KEY, Self.BTN_START, 0), (Self.EV_KEY, Self.BTN_SELECT, 0), (Self.EV_KEY, Self.BTN_THUMBR, 0),
                          (Self.EV_ABS, Self.ABS_X, 32767), (Self.EV_ABS, Self.ABS_Y, -32768), (Self.EV_ABS, Self.ABS_RX, 100)])
        #expect(Self.axis(s, MACHINE_PAD_LX) > 0.99 && Self.axis(s, MACHINE_PAD_LY) > 0.99 && Self.axis(s, MACHINE_PAD_RX) == 0)
        // The right trigger part way, then past half way (pressed).
        s = Self.send(p, [(Self.EV_ABS, Self.ABS_RZ, 51)])
        #expect(abs(Self.axis(s, MACHINE_PAD_RT) - 0.2) < 0.01 && s.buttons & UInt32(MACHINE_PAD_R2) == 0)
        s = Self.send(p, [(Self.EV_ABS, Self.ABS_RZ, 255)])
        #expect(Self.axis(s, MACHINE_PAD_RT) == 1 && s.buttons & UInt32(MACHINE_PAD_R2) != 0)
        // The hat: up and left.
        s = Self.send(p, [(Self.EV_ABS, Self.ABS_RZ, 0), (Self.EV_ABS, Self.ABS_HAT0X, -1), (Self.EV_ABS, Self.ABS_HAT0Y, -1)])
        #expect(s.buttons == UInt32(MACHINE_PAD_UP | MACHINE_PAD_LEFT))
        // A report with nothing new is no change.
        #expect(!gtkhost_pad_event(p, Self.EV_SYN, 0, 0))
    }

    /// Sony's drivers report the face buttons by position: square BTN_WEST
    /// (X), triangle BTN_NORTH (Y).
    @Test func playStationPad() throws {
        let p = try #require(Self.pad(vendor: 0x054C, keys: Self.padKeys + [Self.BTN_TL2, Self.BTN_TR2], axes: Self.xboxAxes))
        defer { gtkhost_pad_free(p) }
        var s = Self.send(p, [(Self.EV_KEY, Self.BTN_WEST, 1)])
        #expect(s.buttons == UInt32(MACHINE_PAD_X))
        s = Self.send(p, [(Self.EV_KEY, Self.BTN_WEST, 0), (Self.EV_KEY, Self.BTN_NORTH, 1), (Self.EV_KEY, Self.BTN_TL2, 1)])
        #expect(s.buttons == UInt32(MACHINE_PAD_Y | MACHINE_PAD_L2))
    }

    /// An older PlayStation driver, and many USB pads: the right stick on Z
    /// and RZ, the triggers on RX and RY only when the stick is there.
    @Test func rightStickOnZ() throws {
        let axes = [gtkhost_pad_axis(code: Self.ABS_X, minimum: 0, maximum: 255, flat: 0),
                    gtkhost_pad_axis(code: Self.ABS_Y, minimum: 0, maximum: 255, flat: 0),
                    gtkhost_pad_axis(code: Self.ABS_Z, minimum: 0, maximum: 255, flat: 0),
                    gtkhost_pad_axis(code: Self.ABS_RZ, minimum: 0, maximum: 255, flat: 0)]
        let p = try #require(Self.pad(vendor: 0x0079, keys: Self.padKeys, axes: axes))
        defer { gtkhost_pad_free(p) }
        let s = Self.send(p, [(Self.EV_ABS, Self.ABS_X, 128), (Self.EV_ABS, Self.ABS_Y, 128),
                              (Self.EV_ABS, Self.ABS_Z, 0), (Self.EV_ABS, Self.ABS_RZ, 255)])
        #expect(Self.axis(s, MACHINE_PAD_RX) < -0.99 && Self.axis(s, MACHINE_PAD_RY) < -0.99)
        #expect(Self.axis(s, MACHINE_PAD_LT) == 0 && Self.axis(s, MACHINE_PAD_RT) == 0)
    }

    /// A joystick: its buttons in order as A, B, X, Y; its stick the left one.
    @Test func joystick() throws {
        let keys = (0..<6).map { Self.BTN_TRIGGER + UInt16($0) }
        let axes = [gtkhost_pad_axis(code: Self.ABS_X, minimum: 0, maximum: 1023, flat: 0),
                    gtkhost_pad_axis(code: Self.ABS_Y, minimum: 0, maximum: 1023, flat: 0)]
        let p = try #require(Self.pad(vendor: 0x046D, keys: keys, axes: axes))
        defer { gtkhost_pad_free(p) }
        let s = Self.send(p, [(Self.EV_KEY, Self.BTN_TRIGGER, 1), (Self.EV_KEY, Self.BTN_TRIGGER + 3, 1),
                              (Self.EV_ABS, Self.ABS_X, 0), (Self.EV_ABS, Self.ABS_Y, 1023)])
        #expect(s.buttons == UInt32(MACHINE_PAD_A | MACHINE_PAD_Y))
        #expect(Self.axis(s, MACHINE_PAD_LX) < -0.99 && Self.axis(s, MACHINE_PAD_LY) < -0.99)
    }

    /// Not game controllers: a keyboard, a mouse, a pad's motion sensors
    /// (axes, no buttons), a touchpad.
    @Test func othersAreNot() {
        let keyboard: [UInt16] = [1, 30, 31, 32] // KEY_ESC, KEY_A...
        #expect(Self.pad(vendor: 1, keys: keyboard, axes: []) == nil)
        #expect(Self.pad(vendor: 1, keys: [0x110, 0x111], axes: Array(Self.xboxAxes.prefix(2))) == nil)
        #expect(Self.pad(vendor: 0x054C, keys: [], axes: Array(Self.xboxAxes.prefix(3))) == nil)
        #expect(Self.pad(vendor: 1, keys: [Self.BTN_SOUTH, 0x110], axes: Array(Self.xboxAxes.prefix(2))) == nil)
    }
}
/// The desktop's accent colour (accent.c): GNOME's names as libadwaita
/// draws them, for a desktop with GNOME's key and no settings portal.
@Suite struct DesktopAccent {
    @Test func gnomesNamesAreLibadwaitasColours() {
        var rgb = [Double](repeating: 0, count: 3)
        #expect(accent_named("blue", &rgb))
        #expect(rgb.map { Int(($0 * 255).rounded()) } == [0x35, 0x84, 0xE4])
        #expect(accent_named("slate", &rgb))
        #expect(rgb.map { Int(($0 * 255).rounded()) } == [0x6F, 0x83, 0x96])
        for name in ["teal", "green", "yellow", "orange", "red", "pink", "purple"] { #expect(accent_named(name, &rgb), "\(name)") }
        #expect(!accent_named("mauve", &rgb))
        #expect(!accent_named(nil, &rgb))
    }
}
#endif

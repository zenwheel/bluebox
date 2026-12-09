// The Linux host (Sources/HostGTK): its keyboard map and when it is used.
// The window itself is tried on a display in memory by
// `scripts/linux/linux.sh gui` (xrun.sh), not here.

#if os(Linux)
import Foundation
import HostGTK
import Testing

@Suite struct GTKHost {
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

    /// No display (DISPLAY and WAYLAND_DISPLAY unset, as in the tests'
    /// container): no window, and `bluebox run` stays headless.
    @Test func noDisplayNoWindow() {
        let env = ProcessInfo.processInfo.environment
        guard (env["DISPLAY"] ?? "").isEmpty && (env["WAYLAND_DISPLAY"] ?? "").isEmpty else { return }
        #expect(!gtkhost_available())
    }
}
#endif

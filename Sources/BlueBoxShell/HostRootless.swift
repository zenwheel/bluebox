// macOS host, rootless mode: every classic window is its own borderless
// macOS window, and the classic menu bar is the native menu bar.
//
// The Mac screen is a hidden framebuffer the size of the host display's
// visible area divided by the display scale (its width rounded down to 64),
// plus the classic menu bar's 20 pixels, which are never shown.  It is
// centred: Mac global (x, y) maps to host screen
// (left + x * scale, visibleFrame.maxY - (y - 20) * scale), left being
// rootlessMacLeft().  A program's period screen (the screen setting) is
// smaller, placed the same way; with the whole display it is scaled to fit
// it (ScreenMapping in BlueBoxHost).

#if canImport(AppKit)
import AppKit
import BlueBoxHost
import Toolbox

/// The classic menu bar's height (a theme file's own, else 20), hidden
/// under the host's menu bar.
var classicMenuBarHeight: CGFloat { CGFloat(machine_menu_bar_height()) }

/// The host area the Mac screen maps onto: the main screen's visible area
/// when first asked (as the Mac screen's size is set at launch), and kept.
/// Hiding the menu bar and Dock for screen mode changes the visible area,
/// and clicks were then mapped a menu bar's height below the pointer.
@MainActor private var mappedScreenFrame: NSRect?
/// The display's frame then, and how far in from it the visible area was.
@MainActor private var mappedDisplay: (frame: NSRect, left: CGFloat, bottom: CGFloat, right: CGFloat, top: CGFloat)?
@MainActor func rootlessScreenFrame() -> NSRect {
    if let f = mappedScreenFrame { return f }
    let screen = NSScreen.main ?? NSScreen.screens.first
    let f = screen?.visibleFrame ?? NSRect(x: 0, y: 0, width: 1024, height: 748)
    mappedScreenFrame = f
    if let d = screen?.frame {
        mappedDisplay = (d, f.minX - d.minX, f.minY - d.minY, d.maxX - f.maxX, d.maxY - f.maxY)
    }
    return f
}

/// The display the Mac screen maps onto.
@MainActor func rootlessDisplay() -> NSScreen? {
    _ = rootlessScreenFrame()
    return NSScreen.screens.first { $0.frame == mappedDisplay?.frame } ?? NSScreen.main ?? NSScreen.screens.first
}

/// The display changed (another resolution, another main display): the
/// area mapped again, true if it moved or changed size.  The visible area
/// is the new display's less what the menu bar and Dock took of the old
/// one (hidden for screen mode, they leave the visible area the whole
/// display).
@MainActor func remapRootlessScreen() -> Bool {
    guard let old = mappedDisplay, let d = (NSScreen.main ?? NSScreen.screens.first)?.frame, d != old.frame else {
        return false
    }
    mappedScreenFrame = NSRect(x: d.minX + old.left, y: d.minY + old.bottom, width: d.width - old.left - old.right,
                               height: d.height - old.bottom - old.top)
    mappedDisplay = (d, old.left, old.bottom, old.right, old.top)
    return true
}

/// The Mac screen's size for the host's visible area at the display scale:
/// the classic menu bar's 20 pixels on top, which are never shown.
/// The Mac screen for the host display: as wide as a whole number of 64
/// pixels and as tall as a whole number of 2, as every Mac's was
/// (machine_fit_screen).  Programs relied on it: Bachman centres its
/// 512-wide window and draws in long words, and on a 1200-wide screen (an
/// 1800-point display at 1.5) the window sat 344 pixels in and his picture
/// jumped back every few frames; Space Junkie, on a display whose visible
/// area left an odd height, drew its screen with the halves swapped.
@MainActor func rootlessMacScreenSize() -> (Int32, Int32) {
    periodScreenSize ?? displayMacScreenSize()
}

/// The Mac screen the display itself calls for (rootlessMacScreenSize
/// without a period screen).
@MainActor func displayMacScreenSize() -> (Int32, Int32) {
    let vf = rootlessScreenFrame()
    var w = Int32((vf.width / displayScale).rounded(.down))
    var h = Int32((vf.height / displayScale).rounded(.down) + classicMenuBarHeight)
    machine_fit_screen(&w, &h)
    // Never smaller than the smallest Mac screen (512 by 342): at 3x a
    // laptop's display is narrower than that, and the screen goes a little
    // past its edges rather than not being made at all.
    return (max(w, 512), max(h, 342))
}

/// The host x of the Mac screen's left edge: the Mac screen centred in the
/// visible area, the width it leaves (its rounding to 64) shared by both
/// sides; a program with the whole screen has black there (the backdrop).
/// The Mac screen as it is: a resumed program that could not take this
/// display's size keeps a narrower or wider one, centred the same way.
/// A period screen (the screen setting, or --screen with --rootless) is
/// placed the same way: centred across, its top under the menu bar, at the
/// display scale, so its windows are the size they are on any Mac and the
/// pointer going up from them reaches the menu bar as before.
@MainActor func rootlessMacLeft() -> CGFloat { CGFloat(rootlessMapping().left) }

@MainActor func rootlessMapping() -> ScreenMapping {
    let vf = rootlessScreenFrame()
    var w: Int32 = 0, h: Int32 = 0
    machine_screen_size(&w, &h)
    return .rootless(visibleMinX: vf.minX, visibleWidth: vf.width, visibleMaxY: vf.maxY,
                     menuBar: classicMenuBarHeight, scale: displayScale, mac: (w, h))
}

/// Where a period screen with the whole display is (scaled to fit it,
/// centred, black around it): set while it has it, else nil, and the
/// whole screen is where the rootless windows were.
@MainActor var wholeScreenMapping: ScreenMapping?

/// The Mac screen's place on the host now.
@MainActor func screenMapping() -> ScreenMapping { wholeScreenMapping ?? rootlessMapping() }

/// Host points per Mac pixel now: the display scale, or a period screen's
/// with the whole display.
@MainActor func macPointsPerPixel() -> CGFloat { CGFloat(screenMapping().scale) }

@MainActor func macToHost(_ x: CGFloat, _ y: CGFloat) -> NSPoint {
    let p = screenMapping().host(Double(x), Double(y))
    return NSPoint(x: p.x, y: p.y)
}

@MainActor func hostToMac(_ p: NSPoint) -> (Int32, Int32) { screenMapping().mac(Double(p.x), Double(p.y)) }

/// Whether the mouse is captured (a program reading its motion): the
/// host's pointer is frozen then, so clicks carry the program's own mouse
/// position, and drags add nothing beyond the motion already sent.
@MainActor var mouseCaptured = false

/// A click, release or drag from the host: at the host pointer, or while
/// captured at wherever the program's mouse is.
/// The scroll wheel, in lines: a trackpad's or Magic Mouse's points made
/// lines of a classic program's text (about 12 points), a wheel's notches
/// a few lines each, as macOS scrolls its own windows.
@MainActor private var wheelLeft = (x: CGFloat(0), y: CGFloat(0))

@MainActor func postHostWheel(_ event: NSEvent, in view: MacScreenView) {
    if event.phase == .began || event.phase == .mayBegin { wheelLeft = (0, 0) }
    let (dx, dy) = event.hasPreciseScrollingDeltas
        ? (event.scrollingDeltaX / 12, event.scrollingDeltaY / 12)
        : (event.scrollingDeltaX * 3, event.scrollingDeltaY * 3)
    wheelLeft.x += dx
    wheelLeft.y += dy
    let lines = (x: Int32(wheelLeft.x.rounded(.towardZero)), y: Int32(wheelLeft.y.rounded(.towardZero)))
    guard lines.x != 0 || lines.y != 0 else { return }
    wheelLeft.x -= CGFloat(lines.x)
    wheelLeft.y -= CGFloat(lines.y)
    let (x, y) = view.macPoint(screen: NSEvent.mouseLocation)
    machine_post_wheel(x, y, lines.x, lines.y)
}

@MainActor func postHostMouse(button: Int32) {
    if mouseCaptured {
        guard button >= 0 else { return }
        var x: Int32 = 0, y: Int32 = 0, relative = false
        _ = machine_mouse_state(&x, &y, &relative)
        machine_post_mouse(x, y, button)
        return
    }
    let (x, y) = hostToMac(NSEvent.mouseLocation)
    machine_post_mouse(x, y, button)
}

/// The secondary button (a right-click, a two-finger click): a Control-click
/// to the program, as a two-button mouse's driver gave it on Mac OS 8, so a
/// program with contextual menus (the Finder's too) shows its menu.
@MainActor func postHostSecondaryMouse(button: Int32) {
    var x: Int32 = 0, y: Int32 = 0
    if mouseCaptured {
        var relative = false
        _ = machine_mouse_state(&x, &y, &relative)
    } else {
        (x, y) = hostToMac(NSEvent.mouseLocation)
    }
    machine_post_mouse_secondary(x, y, button)
}

/// The same, the point kept on a Mac screen of the size given.
@MainActor func postHostMouse(button: Int32, clampedTo size: (Int32, Int32)) {
    if mouseCaptured { return postHostMouse(button: button) }
    let (x, y) = hostToMac(NSEvent.mouseLocation)
    machine_post_mouse(min(max(x, 0), size.0 - 1), min(max(y, 0), size.1 - 1), button)
}

/// The black behind a program with the whole screen, over the macOS menu
/// bar and Dock.  Its clicks never bring it forward: one above the Mac
/// screen (where the hidden macOS menu bar is, a strip taller than the Mac's
/// own) is the Mac's at its top edge, as the pointer would have stopped
/// there on a Mac, so the menu bar is still reached; any other is dropped.
final class BackdropWindow: NSWindow {
    weak var screenWindow: NSWindow?
    private var clicking = false

    override func sendEvent(_ event: NSEvent) {
        switch event.type {
        case .leftMouseDown, .rightMouseDown, .otherMouseDown:
            screenWindow?.makeKeyAndOrderFront(nil)
            guard !Suspender.shared.suspended else { return }
            var w: Int32 = 0, h: Int32 = 0
            machine_screen_size(&w, &h)
            let (x, y) = hostToMac(NSEvent.mouseLocation)
            guard y < 0, x >= 0, x < w else { return }
            clicking = true
            postHostMouse(button: 1, clampedTo: (w, h))
        case .leftMouseDragged, .rightMouseDragged, .otherMouseDragged:
            if clicking { postHostMouse(button: -1, clampedTo: screenSize()) }
        case .leftMouseUp, .rightMouseUp, .otherMouseUp:
            if clicking { postHostMouse(button: 0, clampedTo: screenSize()) }
            clicking = false
        default:
            super.sendEvent(event)
        }
    }

    private func screenSize() -> (Int32, Int32) {
        var w: Int32 = 0, h: Int32 = 0
        machine_screen_size(&w, &h)
        return (w, h)
    }
}

final class MacWindow: NSWindow {
    var macID: UInt32 = 0
    var native = false
    override var canBecomeKey: Bool { true }
    override var canBecomeMain: Bool { true }
}

final class MacWindowView: NSView, MacScreenView {
    var macBounds = (top: Int16(0), left: Int16(0), bottom: Int16(0), right: Int16(0))
    var mask = [UInt8]() { didSet { maskChanged = true } }
    private var maskChanged = true
    /// The GPU presenter's surface (the layer a CAMetalLayer), or nil: the
    /// CPU path, an image as the layer's contents.
    private var surface: PresenterSurface?
    override func makeBackingLayer() -> CALayer { presenterOn ? CAMetalLayer() : CALayer() }
    /// The whole screen of a program in the background: its desktop left
    /// out, so only its windows and its own drawing show over the host's.
    var clearDesktop = false
    private var shownCopy = [UInt8]() // the screen as last shown
    private let pixels = LayerPixels()
    private var lastClear = false
    private var rgba = [UInt32]()
    private var keptGPU = [UInt32]() // the GPU path's: what machine_window_kept gave

    override var isFlipped: Bool { true }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }
    override var wantsUpdateLayer: Bool { true }
    override func resetCursorRects() { addCursorRect(bounds, cursor: CursorSync.shared.cursor) }

    // A suspended program takes no drops.
    override func draggingEntered(_ sender: NSDraggingInfo) -> NSDragOperation {
        Suspender.shared.suspended ? [] : FileDrops.send(Int32(MACHINE_DRAG_ENTER), sender, at: mac(sender))
    }
    override func draggingUpdated(_ sender: NSDraggingInfo) -> NSDragOperation {
        Suspender.shared.suspended ? [] : FileDrops.send(Int32(MACHINE_DRAG_MOVE), sender, at: mac(sender))
    }
    override func draggingExited(_ sender: NSDraggingInfo?) {
        if let sender, !Suspender.shared.suspended { _ = FileDrops.send(Int32(MACHINE_DRAG_LEAVE), sender, at: mac(sender)) }
    }
    override func performDragOperation(_ sender: NSDraggingInfo) -> Bool {
        !Suspender.shared.suspended && FileDrops.send(Int32(MACHINE_DRAG_DROP), sender, at: mac(sender)) != []
    }

    /// A drag's point on the Mac screen.
    private func mac(_ info: NSDraggingInfo) -> (Int32, Int32) {
        hostToMac(window?.convertPoint(toScreen: info.draggingLocation) ?? info.draggingLocation)
    }

    func macPoint(screen: NSPoint) -> (Int32, Int32) { hostToMac(screen) }

    override init(frame: NSRect) {
        super.init(frame: frame)
        registerForDraggedTypes(FileDrops.types)
        wantsLayer = true
        layerContentsRedrawPolicy = .never
        layer?.magnificationFilter = .nearest
        layer?.contentsGravity = .resize
        if let metal = layer as? CAMetalLayer {
            metal.isOpaque = false
            surface = PresenterSurface(layer: metal)
        }
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    /// Shown on the display (an occluded window isn't drawn).
    func setSeen(_ on: Bool) { surface?.visible(on) }

    /// The window's own pixels where one in front covers it, or where it
    /// waits for its update (machine_window_kept).  The CPU path's
    /// conversion keeps them there; the GPU path is handed them (only
    /// what changed goes up), white where there are none, as the CPU's.
    func takeKept(_ id: UInt32) {
        let w = Int(macBounds.right) - Int(macBounds.left), h = Int(macBounds.bottom) - Int(macBounds.top)
        guard w > 0, h > 0 else { return }
        if let surface {
            if keptGPU.count != w * h { keptGPU = [UInt32](repeating: 0, count: w * h) } else { keptGPU.withUnsafeMutableBufferPointer { $0.update(repeating: 0) } }
            let any = keptGPU.withUnsafeMutableBytes {
                machine_window_kept(id, $0.baseAddress!.assumingMemoryBound(to: UInt8.self), Int32(w), Int32(h))
            }
            surface.kept(any ? keptGPU : nil, width: w, height: h)
            return
        }
        if rgba.count != w * h { rgba = [UInt32](repeating: 0, count: w * h) }
        rgba.withUnsafeMutableBytes {
            _ = machine_window_kept(id, $0.baseAddress!.assumingMemoryBound(to: UInt8.self), Int32(w), Int32(h))
        }
    }

    /// Rebuild the image from the screen if this window's pixels changed.
    func refresh(force: Bool) {
        let left = Int(macBounds.left), top = Int(macBounds.top)
        let w = Int(macBounds.right) - left, h = Int(macBounds.bottom) - top
        guard w > 0, h > 0, mask.count == w * h else { return }
        timedPresent {
            if let surface {
                // Drawn by the GPU at the next refresh if its pixels changed;
                // at once when the window just moved or changed size.
                surface.set(x: CGFloat(left), y: CGFloat(top), width: CGFloat(w), height: CGFloat(h), points: bounds.size,
                            scale: window?.backingScaleFactor ?? 2)
                if maskChanged {
                    maskChanged = false
                    surface.shape(mask, width: w, height: h)
                }
                surface.desktop(clearDesktop)
                if force { surface.drawNow() }
                return
            }
            // Converted only where it changed: every frame, a screen the size
            // of the host's display cost the main thread most of a core.  Clear
            // outside the window's shape, and where the desktop shows.
            let changed = convertChangedRows(x: left, y: top, width: w, height: h, shadow: &shownCopy, rgba: &rgba,
                                             shape: mask, desktop: clearDesktop,
                                             force: force || clearDesktop != lastClear || maskChanged)
            lastClear = clearDesktop
            maskChanged = false
            if changed { pixels.show(rgba, width: w, height: h, on: layer) }
        }
    }

    private func post(_ event: NSEvent, button: Int32) { postHostMouse(button: button) }

    override func mouseDown(with event: NSEvent) {
        post(event, button: 1)
        DragOut.shared.note(event, in: self)
    }
    override func mouseUp(with event: NSEvent) { post(event, button: 0) }
    override func scrollWheel(with event: NSEvent) { postHostWheel(event, in: self) }
    override func mouseDragged(with event: NSEvent) {
        post(event, button: -1)
        DragOut.shared.note(event, in: self)
    }
    // The secondary button is a Control-click; its release comes here
    // even when the pointer is over a pop-up menu's window by then.
    override func rightMouseDown(with event: NSEvent) { postHostSecondaryMouse(button: 1) }
    override func rightMouseUp(with event: NSEvent) { postHostSecondaryMouse(button: 0) }
    override func rightMouseDragged(with event: NSEvent) { postHostSecondaryMouse(button: -1) }
}

/// While a pop-up menu is up: a window over the whole screen showing the
/// menu (drawn outside the classic windows, which show only their own
/// shapes) and taking every click, so the menu sees its clicks and a click
/// elsewhere reaches it to cancel.
final class TransientView: NSView {
    let menuLayer: CALayer = presenterOn ? CAMetalLayer() : CALayer()
    private var surface: PresenterSurface?
    private var rgba = [UInt32]()
    private var shownCopy = [UInt8]()
    private let pixels = LayerPixels()
    private var shown = [Int16]()
    override var isFlipped: Bool { true }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    override init(frame: NSRect) {
        super.init(frame: frame)
        wantsLayer = true
        menuLayer.magnificationFilter = .nearest
        menuLayer.actions = ["contents": NSNull(), "bounds": NSNull(), "position": NSNull()]
        if let metal = menuLayer as? CAMetalLayer { surface = PresenterSurface(layer: metal) }
        layer?.addSublayer(menuLayer)
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    /// Show the Mac screen's rectangle (top, left, bottom, right) at its place.
    @MainActor func show(_ r: [Int16]) {
        let top = Int(r[0]), left = Int(r[1]), w = Int(r[3]) - left, h = Int(r[2]) - top
        guard w > 0, h > 0 else { return }
        let moved = r != shown
        shown = r
        // At its place on the host, in this (flipped) view over the window.
        let s = macPointsPerPixel()
        let at = macToHost(CGFloat(left), CGFloat(top)), area = window?.frame ?? rootlessScreenFrame()
        let frame = CGRect(x: at.x - area.minX, y: area.maxY - at.y, width: CGFloat(w) * s, height: CGFloat(h) * s)
        timedPresent {
            CATransaction.begin()
            CATransaction.setDisableActions(true)
            if menuLayer.frame != frame { menuLayer.frame = frame }
            if let surface {
                // Redrawn by the GPU as the menu highlights.
                let scale = window?.backingScaleFactor ?? 2
                menuLayer.contentsScale = scale
                surface.set(x: CGFloat(left), y: CGFloat(top), width: CGFloat(w), height: CGFloat(h), points: frame.size,
                            scale: scale)
                if moved { surface.drawNow() }
            } else if convertChangedRows(x: left, y: top, width: w, height: h, shadow: &shownCopy, rgba: &rgba, shape: nil,
                                         desktop: false, force: moved) {
                pixels.show(rgba, width: w, height: h, on: menuLayer)
            }
            CATransaction.commit()
        }
    }

    private func post(_ button: Int32) { postHostMouse(button: button) }

    override func mouseDown(with event: NSEvent) { post(1) }
    override func mouseUp(with event: NSEvent) { post(0) }
    override func mouseDragged(with event: NSEvent) { post(-1) }
    override func rightMouseDown(with event: NSEvent) { postHostSecondaryMouse(button: 1) }
    override func rightMouseUp(with event: NSEvent) { postHostSecondaryMouse(button: 0) }
    override func rightMouseDragged(with event: NSEvent) { postHostSecondaryMouse(button: -1) }
}

@MainActor final class RootlessHost: NSObject, NSApplicationDelegate, NSMenuDelegate, NSWindowDelegate {
    let title: String
    var script: [String] = []
    var windows: [UInt32: MacWindow] = [:]
    var windowsVersion: UInt32 = .max
    /// A program that covers the whole screen with a window (a full-screen
    /// game), draws on the screen outside its windows, hides the menu bar
    /// or changes the screen's depth wants the whole screen: from then on
    /// it is shown, in one window, as on a Mac.
    var screenWindow: MacWindow?
    /// False when the program's display setting keeps it rootless.
    static var switchesToScreen = true
    /// Told why, once, when the program is switched (main.swift saves it).
    static var screenModeChosen: ((String) -> Void)?
    /// On the whole screen from the start (display whole: a program that
    /// went there by itself opens as it was shown, no rootless windows first).
    static var startsWhole = false
    var menusVersion: UInt32 = .max
    var lastMouse = NSPoint(x: -1, y: -1)
    var timer: Timer?
    var launchEvents = LaunchEvents()
    var transientVersion: UInt32 = .max
    var transientWindow: NSWindow?
    /// What the system's own code drew over the desktop (the Talking Moose).
    var overlayWindow: NSPanel?
    /// Run in the background (bluebox run --background): no Dock icon or
    /// menu bar; the program's menus are in a status item's menu.
    let background: Bool
    var statusItem: NSStatusItem?
    var statusMenusVersion: UInt32 = .max
    /// The user's presses in other applications, noted as activity.
    var elsewhere = ElsewhereActivity()
    /// Why nobody is at the host: its displays asleep, its screen locked,
    /// its screen saver running, the host itself asleep.
    var awayReasons = Set<String>()

    /// The emulator thread's body: the machine run until it stops, or a
    /// native program's main (runNativeProgram).
    let emulatorBody: @Sendable () -> Void

    init(title: String, background: Bool = false, body: @escaping @Sendable () -> Void = runMachine) {
        self.title = title
        self.background = background
        emulatorBody = body
    }

    func applicationWillFinishLaunching(_ notification: Notification) { HostAppleEvents.shared.install() }
    func application(_ application: NSApplication, open urls: [URL]) { launchEvents.open(urls) }
    func applicationDidBecomeActive(_ notification: Notification) { ClipboardSync.shared.didBecomeActive() }
    func applicationWillResignActive(_ notification: Notification) {
        ClipboardSync.shared.willResignActive()
        setCaptured(false)
        setChromeHidden(false)
    }

    // MARK: Capturing the mouse
    //
    // Classic games read the mouse in one of two ways, and each gets it as
    // on a Mac.  A program that moves the cursor itself (writes RawMouse and
    // MTemp and sets CrsrNew, recentring it each frame to measure the
    // mouse's motion, as Ingemar's skiing game and Apeiron do) is reading
    // relative motion: it gets the mouse's own motion, added to wherever it
    // put the cursor; the host's pointer catches up when the capture ends.
    // A program that has the whole screen gets the macOS menu bar and Dock
    // hidden behind a black backdrop, so stray clicks can't reach them.
    // Both only while we are the active app; Command-Tab lets go.

    var captured = false
    var hidingChrome = false
    /// BLUEBOX_DEBUG_MOUSE: say why the mouse is captured or not.
    static let debugMouse = ProcessInfo.processInfo.environment["BLUEBOX_DEBUG_MOUSE"] != nil
    var debugActive = false, debugRelative = false
    var backdrop: BackdropWindow?
    var motionMonitor: Any?
    var programWarps: UInt32 = 0

    func updateCapture() {
        var x: Int32 = 0, y: Int32 = 0, relative = false
        let warps = machine_mouse_state(&x, &y, &relative)
        let active = NSApp.isActive && openMenus == 0 && transientWindow == nil
        setChromeHidden(active && screenWindow != nil)
        let wasCaptured = captured
        if Self.debugMouse, active != debugActive || relative != debugRelative {
            debugActive = active
            debugRelative = relative
            FileHandle.standardError.write(Data(("mouse: active \(active) (app \(NSApp.isActive), menus \(openMenus), "
                + "pop-up \(transientWindow != nil)), program reading motion \(relative)\n").utf8))
        }
        setCaptured(active && relative)
        // The program moved the cursor: the host's pointer goes there, but
        // not while captured: macOS counts a warp in the next motion it
        // reports, which would come back to the program as a move the other
        // way (each recentring undone, so a game never steers straight).
        // When the capture ends the pointer catches up.
        if warps != programWarps {
            programWarps = warps
            if active && !captured { warpHostPointer(to: x, y) }
        } else if wasCaptured && !captured {
            warpHostPointer(to: x, y)
        }
    }

    func setChromeHidden(_ on: Bool) {
        guard on != hidingChrome else { return }
        hidingChrome = on
        if on {
            NSApp.presentationOptions = [.hideDock, .hideMenuBar]
            let screen = NSScreen.main ?? NSScreen.screens[0]
            if backdrop == nil {
                let w = BackdropWindow(contentRect: screen.frame, styleMask: .borderless, backing: .buffered, defer: false)
                w.backgroundColor = .black
                w.isReleasedWhenClosed = false
                w.hasShadow = false
                backdrop = w
            }
            guard let backdrop else { return }
            backdrop.setFrame(screen.frame, display: false)
            backdrop.orderFront(nil)
            // The screen is the backdrop's child, so always above it: a
            // click on the black (above the Mac's menu bar, where the
            // hidden macOS menu bar is reached, or at the sides) brought
            // the backdrop forward over the whole screen, which stayed
            // black until the app was hidden or left and came back.
            if let screenWindow {
                backdrop.screenWindow = screenWindow
                backdrop.addChildWindow(screenWindow, ordered: .above)
                screenWindow.orderFront(nil)
            }
        } else {
            NSApp.presentationOptions = []
            // Let go of the screen first: ordering out a parent takes its
            // children with it.
            if let backdrop, let screenWindow, screenWindow.parent === backdrop {
                backdrop.removeChildWindow(screenWindow)
            }
            backdrop?.orderOut(nil)
        }
    }

    func setCaptured(_ on: Bool) {
        guard on != captured else { return }
        captured = on
        mouseCaptured = on
        CGAssociateMouseAndMouseCursorPosition(on ? 0 : 1)
        if on && motionMonitor == nil {
            motionMonitor = NSEvent.addLocalMonitorForEvents(
                matching: [.mouseMoved, .leftMouseDragged, .rightMouseDragged, .otherMouseDragged]
            ) { [weak self] event in
                MainActor.assumeIsolated {
                    if self?.captured == true {
                        let s = macPointsPerPixel()
                        machine_post_mouse_delta(Double(event.deltaX / s), Double(event.deltaY / s))
                    }
                }
                return event
            }
        }
    }

    /// Put the host's pointer where the Mac's mouse is (Mac global).
    func warpHostPointer(to x: Int32, _ y: Int32) {
        let (hx, hy) = hostToMac(NSEvent.mouseLocation)
        guard hx != x || hy != y else { return }
        let p = macToHost(CGFloat(x), CGFloat(y))
        let top = NSScreen.screens.first?.frame.maxY ?? 0
        CGWarpMouseCursorPosition(CGPoint(x: p.x, y: top - p.y))
        /* Associating again ends the quarter second macOS ignores the mouse
         * after a warp; captured, it stays dissociated. */
        CGAssociateMouseAndMouseCursorPosition(captured ? 0 : 1)
        lastMouse = NSEvent.mouseLocation
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
        // After launch: AppKit sets the icon from the main bundle while launching.
        if let appIcon { NSApp.applicationIconImage = appIcon }
        launchEvents.finishLaunching()
        if background {
            installStatusItem()
            watchAway()
        } else if !launchedBehind { // launchDontSwitch: its launcher stays in front
            activateFromShell()
        }
        PickerStandIn.closeWhenAnotherShows()
        Suspender.shared.installHibernateKey()
        installKeyMonitor()
        Suspender.shared.changed = { [weak self] on in self?.showSuspended(on) }
        Suspender.shared.listen()
        // Windows the program drags move with the pointer: the Window
        // Manager's outline would show only where it crosses a window.
        machine_set_live_window_drag(true)
        if Self.startsWhole && !background { showWholeScreenNow() }
        let script = self.script
        startMachineThread(emulatorBody)
        if !script.isEmpty {
            // Scripted input from its own thread, with wall-clock pauses
            // (the emulator thread sleeps while the app waits for events).
            Thread.detachNewThread { postScriptLive(script) }
        }
        timer = Timer.scheduledTimer(withTimeInterval: 1.0 / 60.0, repeats: true) { [weak self] _ in
            MainActor.assumeIsolated { self?.tick() }
        }
        if !presenterOn {
            Vsync.shared.cpuDraw = { [weak self] in
                guard let self, !Suspender.shared.suspended, !machine_halted() else { return false }
                return self.drawWindows()
            }
        }
        followVsync() // the presenter's refreshes, from a program window's display
        NotificationCenter.default.addObserver(forName: NSApplication.didChangeScreenParametersNotification,
                                               object: nil, queue: .main) { _ in
            MainActor.assumeIsolated { (NSApp.delegate as? RootlessHost)?.displayChanged() }
        }
        DragOut.shared.refresh = { [weak self] in
            guard let self else { return }
            for w in self.windows.values { (w.contentView as? MacWindowView)?.refresh(force: false) }
            (self.screenWindow?.contentView as? MacWindowView)?.refresh(force: false)
        }
    }

    /// The display changed: the Mac screen follows it, as it does a
    /// resumed program's (machine_request_screen_size; the program gets it
    /// at its next event call), and the windows are placed again.
    func displayChanged() {
        Vsync.shared.forget()
        followVsync()
        guard remapRootlessScreen() else { return }
        if hidingChrome, let backdrop, let screen = NSScreen.main ?? NSScreen.screens.first {
            backdrop.setFrame(screen.frame, display: false)
        }
        let (w, h) = rootlessMacScreenSize()
        var sw: Int32 = 0, sh: Int32 = 0
        machine_screen_size(&sw, &sh)
        if (w, h) != (sw, sh) {
            if let why = machine_screen_fixed_at(w, h) {
                eprint("bluebox: the screen stays \(sw)×\(sh), not this display's \(w)×\(h): \(String(cString: why))\n")
            } else {
                machine_request_screen_size(w, h)
            }
        }
        screenSizeShown = (0, 0) // placed again at the next tick
    }

    /// The Mac screen's size when the windows were last placed.
    var screenSizeShown: (Int32, Int32) = (0, 0)

    /// The whole screen's window over the Mac screen as it now is.
    func reframeWholeScreen() {
        guard let window = screenWindow, let view = window.contentView as? MacWindowView else { return }
        var sw: Int32 = 0, sh: Int32 = 0
        machine_screen_size(&sw, &sh)
        let frame = placeWholeScreen(Int(sw), Int(sh))
        window.setFrame(frame, display: false)
        view.frame = NSRect(origin: .zero, size: frame.size)
        view.macBounds = (0, 0, Int16(sh), Int16(sw))
        view.mask = [UInt8](repeating: 1, count: Int(sw) * Int(sh))
        view.refresh(force: true)
    }

    func tick() {
        if machine_halted() {
            timer?.invalidate() /* one report, not one each tick */
            relaunchAtWantedDepth()
            reportUnexpectedStop()
            NSApp.terminate(nil)
            return
        }
        if Suspender.shared.suspended { // the machine still: nothing to show or send
            Vsync.shared.standIn(surfaceSeen: false)
            return
        }
        updateCapture()
        var sw: Int32 = 0, sh: Int32 = 0
        machine_screen_size(&sw, &sh)
        let mouse = NSEvent.mouseLocation
        if !captured && mouse != lastMouse {
            lastMouse = mouse
            var (x, y) = hostToMac(mouse)
            // A period screen is smaller than the display: the pointer off
            // it is at its edge, as a Mac's stopped there.
            if periodScreenSize != nil { (x, y) = ScreenMapping.clamp((x, y), to: (sw, sh)) }
            machine_post_mouse(x, y, -1)
        }
        if (sw, sh) != screenSizeShown {
            // The screen changed size (the display did): every window placed again.
            let first = screenSizeShown == (0, 0) && windowsVersion == .max
            screenSizeShown = (sw, sh)
            if !first {
                windowsVersion = .max
                reframeWholeScreen()
            }
        }
        syncWindows()
        // A window unseen is drawn when it shows again (the machine is
        // throttled meanwhile when none is seen).
        noteHostVisibility(frontIsSeen: true)
        for w in windows.values { (w.contentView as? MacWindowView)?.setSeen(w.occlusionState.contains(.visible)) }
        if let w = screenWindow, let view = w.contentView as? MacWindowView {
            view.clearDesktop = !NSApp.isActive
            view.setSeen(w.occlusionState.contains(.visible))
        }
        // The CPU path draws at the display's refreshes while they come.
        if Vsync.shared.tickDraws { drawWindows() }
        followVsync()
        syncTransient()
        syncOverlay()
        syncMenus()
        if background { noteActivityElsewhere() }
        CursorSync.shared.tick()
        DragOut.shared.tick()
        present_stats_host_look()
        present_stats_tick()
    }

    /// The windows seen drawn where their pixels changed: whether any is.
    @discardableResult func drawWindows() -> Bool {
        var any = false
        for w in windows.values where w.occlusionState.contains(.visible) {
            any = true
            (w.contentView as? MacWindowView)?.refresh(force: false)
        }
        if let w = screenWindow, let view = w.contentView as? MacWindowView {
            any = any || w.occlusionState.contains(.visible)
            view.refresh(force: false)
        }
        return any
    }

    // MARK: Pop-up menus

    func syncTransient() {
        var r = [Int16](repeating: 0, count: 4)
        var on = false
        let version = r.withUnsafeMutableBufferPointer { machine_transient($0.baseAddress!, &on) }
        if !on {
            if let w = transientWindow {
                w.orderOut(nil)
                transientWindow = nil
            }
            transientVersion = version
            return
        }
        if transientWindow == nil {
            // Over the whole display while a period screen has it (the
            // menu can be anywhere on it), else over the visible area.
            let frame = wholeScreenMapping != nil ? rootlessDisplay()?.frame ?? rootlessScreenFrame() : rootlessScreenFrame()
            let w = NSWindow(contentRect: frame, styleMask: .borderless, backing: .buffered, defer: false)
            w.isOpaque = false
            // Nearly clear: a fully transparent window would let clicks through.
            w.backgroundColor = NSColor(white: 0, alpha: 0.01)
            w.level = .popUpMenu
            w.hasShadow = false
            w.isReleasedWhenClosed = false
            w.contentView = TransientView(frame: NSRect(origin: .zero, size: frame.size))
            w.orderFrontRegardless()
            transientWindow = w
        }
        // Redraw every tick while up: the menu highlights as the mouse moves.
        (transientWindow?.contentView as? TransientView)?.show(r)
        transientVersion = version
    }

    // MARK: Windows

    func syncWindows() {
        if screenWindow == nil, Self.switchesToScreen, let why = machine_screen_mode_wanted() {
            switchToScreen(because: String(cString: why))
            return
        }
        let version = machine_windows_version()
        guard version != windowsVersion else { return }
        windowsVersion = version
        var list = [machine_window](repeating: machine_window(), count: 64)
        let n = Int(machine_windows(&list, 64))
        let current = Array(list[0..<n])
        if ProcessInfo.processInfo.environment["BLUEBOX_DEBUG_HOST"] != nil {
            FileHandle.standardError.write("rootless: version \(version), \(n) windows: \(current.map { "\($0.id) \($0.left),\($0.top)-\($0.right),\($0.bottom)" })\n".data(using: .utf8)!)
        }
        var sw: Int32 = 0, sh: Int32 = 0
        machine_screen_size(&sw, &sh)
        // Decided as every rootless host does (it wants the whole screen,
        // or a window of its covers the screen).
        if screenWindow == nil, Self.switchesToScreen, let why = machine_rootless_whole_screen(current, Int32(n)) {
            switchToScreen(because: String(cString: why))
        }
        if screenWindow != nil {
            for w in windows.values { w.orderOut(nil) }
            windows.removeAll()
            return
        }
        let ids = Set(current.map(\.id))
        for (id, w) in windows where !ids.contains(id) {
            w.orderOut(nil)
            windows[id] = nil
        }
        for mw in current {
            let width = Int(mw.right) - Int(mw.left), height = Int(mw.bottom) - Int(mw.top)
            // Being dragged: shown where the pointer has taken it, its pixels
            // still captured where it is (macBounds) until the drag ends.
            let origin = macToHost(CGFloat(Int(mw.left) + Int(mw.drag_h)), CGFloat(Int(mw.bottom) + Int(mw.drag_v)))
            let frame = NSRect(x: origin.x, y: origin.y, width: CGFloat(width) * displayScale,
                               height: CGFloat(height) * displayScale)
            let native = mw.flags & UInt8(MACHINE_WINDOW_NATIVE) != 0
            if let existing = windows[mw.id], existing.native != native {
                existing.orderOut(nil)
                windows[mw.id] = nil
            }
            let window: MacWindow
            if let existing = windows[mw.id] {
                window = existing
                if native {
                    let current = window.contentRect(forFrameRect: window.frame)
                    if current != frame && !window.inLiveResize {
                        applyingFrame = true
                        window.setFrame(window.frameRect(forContentRect: frame), display: false)
                        applyingFrame = false
                    }
                } else if window.frame != frame {
                    window.setFrame(frame, display: false)
                }
            } else if native {
                var style: NSWindow.StyleMask = [.titled, .miniaturizable]
                if mw.flags & UInt8(MACHINE_WINDOW_CLOSE) != 0 { style.insert(.closable) }
                if mw.flags & UInt8(MACHINE_WINDOW_GROW) != 0 { style.insert(.resizable) }
                window = MacWindow(contentRect: frame, styleMask: style, backing: .buffered, defer: false)
                window.native = true
                window.isReleasedWhenClosed = false
                window.acceptsMouseMovedEvents = true
                window.delegate = self
                window.contentView = MacWindowView(frame: NSRect(origin: .zero, size: frame.size))
                window.standardWindowButton(.zoomButton)?.isEnabled = mw.flags & UInt8(MACHINE_WINDOW_ZOOM) != 0
                applyingFrame = true
                window.setFrame(window.frameRect(forContentRect: frame), display: false)
                applyingFrame = false
                windows[mw.id] = window
            } else {
                // In the background, a window the program opens (a desk
                // accessory's, chosen from the status item) comes to the front.
                if background { NSApp.activate(ignoringOtherApps: true) }
                window = MacWindow(contentRect: frame, styleMask: [.borderless], backing: .buffered, defer: false)
                window.isOpaque = false
                window.backgroundColor = .clear
                window.hasShadow = false
                window.isReleasedWhenClosed = false
                window.acceptsMouseMovedEvents = true
                window.contentView = MacWindowView(frame: NSRect(origin: .zero, size: frame.size))
                windows[mw.id] = window
            }
            window.macID = mw.id
            if native {
                var mutable = mw
                let title = withUnsafeBytes(of: &mutable.title) { Self.string($0.baseAddress!, 256) }
                if window.title != title { window.title = title }
            }
            guard let view = window.contentView as? MacWindowView else { continue }
            view.frame = NSRect(origin: .zero, size: frame.size)
            view.macBounds = (mw.top, mw.left, mw.bottom, mw.right)
            var mask = [UInt8](repeating: 0, count: width * height)
            if machine_window_mask(mw.id, &mask, Int32(width), Int32(height)) { view.mask = mask }
            view.takeKept(mw.id)
            view.refresh(force: true)
        }
        // Stack them in Mac order: back first, so the front ends up on top.
        for mw in current.reversed() { windows[mw.id]?.orderFront(nil) }
        if let front = current.first, let w = windows[front.id], NSApp.isActive { w.makeKey() }
    }

    /// The GPU presenter's refreshes follow the display link of the whole
    /// screen's window, else a program window's (the key one, else the
    /// frontmost), else the main display's.  The main display's link alone
    /// brought no refreshes (PixelToy's whole screen showed nothing new on
    /// the GPU paths), and the render thread starts at the first.  Should
    /// the followed link go quiet while a window is seen anyway, the
    /// host's tick drives the presenter until it comes back.
    func followVsync() {
        func candidate(_ w: NSWindow) -> VsyncCandidate<NSWindow> {
            VsyncCandidate(w, ordered: w.isVisible, seen: w.occlusionState.contains(.visible), key: w.isKeyWindow)
        }
        let ours = Set(windows.values.map(ObjectIdentifier.init))
        let ordered = NSApp.orderedWindows.filter { ours.contains(ObjectIdentifier($0)) }
        let rest: [NSWindow] = windows.values.filter { w in !ordered.contains { $0 === w } }
        let target = VsyncTarget.choose(wholeScreen: screenWindow.map(candidate),
                                        frontToBack: (ordered + rest).map(candidate))
        Vsync.shared.keepFollowing(target?.contentView)
        let seen: [NSWindow] = (screenWindow.map { [$0] } ?? []) + Array(windows.values)
        Vsync.shared.standIn(surfaceSeen: seen.contains { $0.isVisible && $0.occlusionState.contains(.visible) })
    }

    func switchToScreen(because why: String) {
        showWholeScreenNow()
        Self.screenModeChosen?(why)
    }

    /// The whole screen from now on, in place of the program's windows.
    func showWholeScreenNow() {
        machine_set_live_window_drag(false) // the whole screen shows the outline
        var sw: Int32 = 0, sh: Int32 = 0
        machine_screen_size(&sw, &sh)
        showWholeScreen(Int(sw), Int(sh))
        for w in windows.values { w.orderOut(nil) }
        windows.removeAll()
        machine_drop_native_frames()
    }

    /// Where the whole screen's window goes.  A program with the display's
    /// own size keeps the place its rootless windows had; a period screen
    /// is scaled to fit the whole display (ScreenMapping.wholeDisplay),
    /// centred, the backdrop's black around it, and the pointer is mapped
    /// back through the same placement.
    func placeWholeScreen(_ width: Int, _ height: Int) -> NSRect {
        wholeScreenMapping = nil
        if periodScreenSize != nil, let screen = rootlessDisplay() {
            let d = screen.frame
            wholeScreenMapping = .wholeDisplay(mac: (Int32(width), Int32(height)), displayX: d.minX, displayY: d.minY,
                                               displayWidth: d.width, displayHeight: d.height,
                                               backing: screen.backingScaleFactor)
        }
        cursorPointsPerPixel = wholeScreenMapping.map { CGFloat($0.scale) }
        let f = screenMapping().frame((Int32(width), Int32(height)))
        return NSRect(x: f.x, y: f.y, width: f.width, height: f.height)
    }

    func showWholeScreen(_ width: Int, _ height: Int) {
        let frame = placeWholeScreen(width, height)
        let window = MacWindow(contentRect: frame, styleMask: [.borderless], backing: .buffered, defer: false)
        window.hasShadow = false
        window.isReleasedWhenClosed = false
        window.acceptsMouseMovedEvents = true
        window.isOpaque = false /* in the background, its desktop is left out */
        window.backgroundColor = .clear
        let view = MacWindowView(frame: NSRect(origin: .zero, size: frame.size))
        view.macBounds = (0, 0, Int16(height), Int16(width))
        view.mask = [UInt8](repeating: 1, count: width * height)
        window.contentView = view
        view.refresh(force: true)
        window.orderFront(nil)
        if NSApp.isActive { window.makeKey() }
        screenWindow = window
    }

    // MARK: Menus

    static func string(_ tuple: UnsafeRawPointer, _ max: Int) -> String {
        let bytes = tuple.assumingMemoryBound(to: UInt8.self)
        var out = [UInt8]()
        for i in 0..<max {
            if bytes[i] == 0 { break }
            out.append(bytes[i])
        }
        return String(bytes: out, encoding: .macOSRoman) ?? ""
    }

    var openMenus = 0
    /// Whether the open menus are a classic menu session (not while suspended).
    var menusTrack = true
    var applyingFrame = false

    // MARK: Native window frames
    //
    // The title bar's actions go to the classic app as the clicks it knows:
    // it calls TrackGoAway, TrackBox, DragWindow or GrowWindow and gets the
    // host's answer, so its own code moves, sizes and closes the window.

    private func action(_ window: NSWindow, _ kind: Int32, _ a: Int32, _ b: Int32) {
        guard let w = window as? MacWindow, w.native, !Suspender.shared.suspended else { return }
        // Where the click lands matters to some apps (a grow click inside the
        // grow box); use the window's current Mac position.
        guard let view = w.contentView as? MacWindowView else { return }
        let m = view.macBounds
        let (x, y) = kind == Int32(MACHINE_ACTION_RESIZE)
            ? (Int32(m.right) - 8, Int32(m.bottom) - 8) : (Int32(m.left) + 2, Int32(m.top) + 2)
        machine_window_action(w.macID, kind, a, b, x, y)
    }

    func windowShouldClose(_ sender: NSWindow) -> Bool {
        action(sender, Int32(MACHINE_ACTION_CLOSE), 0, 0)
        return false
    }

    func windowShouldZoom(_ window: NSWindow, toFrame newFrame: NSRect) -> Bool {
        action(window, Int32(MACHINE_ACTION_ZOOM), 0, 0)
        return false
    }

    func windowDidMove(_ notification: Notification) {
        guard !applyingFrame, let w = notification.object as? MacWindow, w.native, !w.inLiveResize else { return }
        let content = w.contentRect(forFrameRect: w.frame)
        let (left, top) = hostToMac(NSPoint(x: content.minX, y: content.maxY))
        action(w, Int32(MACHINE_ACTION_MOVE), left, top)
    }

    func windowDidResize(_ notification: Notification) {
        // Resizes outside a live drag (window tiling, scripts) as well.
        guard !applyingFrame, let w = notification.object as? MacWindow, w.native, !w.inLiveResize else { return }
        let content = w.contentRect(forFrameRect: w.frame)
        action(w, Int32(MACHINE_ACTION_RESIZE), Int32((content.width / displayScale).rounded()),
               Int32((content.height / displayScale).rounded()))
    }

    func windowDidEndLiveResize(_ notification: Notification) {
        guard let w = notification.object as? MacWindow, w.native else { return }
        let content = w.contentRect(forFrameRect: w.frame)
        action(w, Int32(MACHINE_ACTION_RESIZE), Int32((content.width / displayScale).rounded()),
               Int32((content.height / displayScale).rounded()))
    }

    /// A classic menu's items as host menu items, which choose them.
    /// The program's hierarchical menus by ID, read with the menu bar's.
    static func submenus() -> [Int16: machine_menu] {
        var subs = [machine_menu](repeating: machine_menu(), count: 64)
        let n = Int(machine_submenus(&subs, 64))
        var out: [Int16: machine_menu] = [:]
        for i in 0..<n { out[subs[i].id] = subs[i] }
        return out
    }

    /// An item's icon (Apple Menu Options' small icons, an item's 'ICON').
    static func itemImage(_ menu: Int16, _ item: Int) -> NSImage? {
        var rgba = [UInt8](repeating: 0, count: 16 * 16 * 4)
        guard machine_menu_icon(menu, Int32(item), &rgba),
              let provider = CGDataProvider(data: Data(rgba) as CFData),
              let cg = CGImage(width: 16, height: 16, bitsPerComponent: 8, bitsPerPixel: 32, bytesPerRow: 64,
                               space: CGColorSpaceCreateDeviceRGB(),
                               bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.last.rawValue),
                               provider: provider, decode: nil, shouldInterpolate: false, intent: .defaultIntent)
        else { return nil }
        return NSImage(cgImage: cg, size: NSSize(width: 16, height: 16))
    }

    func hostItems(_ m: inout machine_menu, keys: Bool = true, subs: [Int16: machine_menu]? = nil,
                   depth: Int = 0) -> [NSMenuItem] {
        let subs = subs ?? Self.submenus()
        var out: [NSMenuItem] = []
        let id = Int(m.id), menuEnabled = m.enabled
        withUnsafeBytes(of: &m.items) { raw in
            let items = raw.bindMemory(to: machine_menu_item.self)
            for k in 0..<Int(m.nitems) {
                var it = items[k]
                if it.separator {
                    out.append(.separator())
                    continue
                }
                let text = withUnsafeBytes(of: &it.text) { Self.string($0.baseAddress!, 64) }
                let hier = it.key == 0x1B
                // below $20: a submenu, an icon's kind or a script, not a key
                let key = keys && it.key >= 0x20 ? String(UnicodeScalar(it.key)).lowercased() : ""
                let ni = NSMenuItem(title: text, action: hier ? nil : #selector(chooseMenu(_:)), keyEquivalent: key)
                ni.target = self
                if it.has_icon { ni.image = Self.itemImage(m.id, k + 1) }
                if hier, depth < 5, var sub = subs[Int16(it.mark)] {
                    let title = withUnsafeBytes(of: &sub.title) { Self.string($0.baseAddress!, 64) }
                    let menu = NSMenu(title: title)
                    menu.autoenablesItems = false
                    menu.delegate = self
                    for si in hostItems(&sub, keys: keys, subs: subs, depth: depth + 1) { menu.addItem(si) }
                    ni.submenu = menu
                }
                if keys && it.modifiers != 0 { // Mac OS 8's item modifiers (SetMenuItemModifiers, 'xmnu')
                    var mask: NSEvent.ModifierFlags = it.modifiers & 8 != 0 ? [] : [.command]
                    if it.modifiers & 1 != 0 { mask.insert(.shift) }
                    if it.modifiers & 2 != 0 { mask.insert(.option) }
                    if it.modifiers & 4 != 0 { mask.insert(.control) }
                    ni.keyEquivalentModifierMask = mask
                }
                ni.isEnabled = it.enabled && menuEnabled
                ni.state = !hier && it.mark == 0x12 ? .on : .off
                ni.representedObject = [id, k + 1]
                if it.style & 1 != 0 { ni.attributedTitle = NSAttributedString(string: text, attributes: [.font: NSFont.boldSystemFont(ofSize: 0)]) }
                out.append(ni)
            }
        }
        return out
    }

    func syncMenus() {
        let version = machine_menus_version()
        guard version != menusVersion, openMenus == 0 else { return }
        menusVersion = version
        var menus = [machine_menu](repeating: machine_menu(), count: 32)
        let n = Int(machine_menus(&menus, 32))
        if background {
            syncStatusMenu(menus, n)
            return
        }
        let bar = NSMenu()
        let appItem = NSMenuItem()
        bar.addItem(appItem)
        let appMenu = NSMenu()
        appMenu.autoenablesItems = false
        appMenu.delegate = self
        appItem.submenu = appMenu
        for i in 0..<n {
            var m = menus[i]
            let title = withUnsafeBytes(of: &m.title) { Self.string($0.baseAddress!, 64) }
            let target: NSMenu
            if i == 0 && (title == "\u{14}" || title.isEmpty || title.unicodeScalars.first?.value == 0x14) {
                target = appMenu // the classic Apple menu becomes the application menu
            } else {
                let item = NSMenuItem(title: title, action: nil, keyEquivalent: "")
                let sub = NSMenu(title: title)
                sub.autoenablesItems = false
                sub.delegate = self
                item.submenu = sub
                item.isEnabled = m.enabled
                bar.addItem(item)
                target = sub
            }
            for ni in hostItems(&m) { target.addItem(ni) }
        }
        if appMenu.numberOfItems > 0 { appMenu.addItem(.separator()) }
        // Hide, Hide Others and Show All; Suspend, and Quit, which asks the
        // classic app to quit; with Option held Suspend, with Control-Option
        // Force Quit, which ends it at once.  (Command keys themselves go to
        // the app, Command-Q too; the key monitor keeps the host's, and
        // Command-H when the app has no Command-H item, as Hide's key then
        // shows: this menu is made again when the app's menus change.)
        Suspender.shared.applicationMenuItems(title: title).forEach { appMenu.addItem($0) }
        NSApp.mainMenu = bar
    }

    // MARK: Menu tracking
    //
    // Opening a host menu is a click in the classic menu bar: the app adjusts
    // its menus (enabling items, changing their text) and calls MenuSelect,
    // which waits until the host menu closes.

    func menuWillOpen(_ menu: NSMenu) {
        if background { elsewhere.seen(upTo: Date()) } // the click on the status item is the program's
        Suspender.shared.menuOpening(menu) // Hibernate enabled as the machine is now
        // A suspended program's menus are only looked at: no click in its
        // menu bar for it to find when it goes on, and its items dimmed.
        if openMenus == 0 { menusTrack = !Suspender.shared.suspended }
        openMenus += 1
        guard menusTrack else {
            for item in menu.items where item.representedObject is [Int] { item.isEnabled = false }
            return
        }
        machine_menu_tracking_begin() // the first menu starts the session; later ones just wait for it
        refreshItems(of: menu)
    }

    // Command keys go to the classic app through the key monitor.
    func menuHasKeyEquivalent(_ menu: NSMenu, for event: NSEvent, target: AutoreleasingUnsafeMutablePointer<AnyObject?>,
                              action: UnsafeMutablePointer<Selector?>) -> Bool { false }

    func menuDidClose(_ menu: NSMenu) {
        if background { elsewhere.seen(upTo: Date()) } // and so is the one that chose an item
        // The chosen item's action comes after this; end tracking after it.
        // Moving to another menu opens it before this close is handled, so
        // the session ends only when no host menu is open.
        DispatchQueue.main.async {
            MainActor.assumeIsolated {
                self.openMenus = max(0, self.openMenus - 1)
                if self.openMenus == 0 && self.menusTrack { machine_menu_tracking_end() }
            }
        }
    }

    /// Update a menu's items in place from the current snapshot.
    func refreshItems(of menu: NSMenu) {
        var menus = [machine_menu](repeating: machine_menu(), count: 32)
        let n = Int(machine_menus(&menus, 32))
        let subs = Self.submenus()
        for item in menu.items {
            guard let pair = item.representedObject as? [Int], pair.count == 2 else { continue }
            guard var m = menus[0..<n].first(where: { Int($0.id) == pair[0] }) ?? subs[Int16(pair[0])] else { continue }
            let k = pair[1] - 1
            guard k >= 0, k < Int(m.nitems) else { continue }
            withUnsafeBytes(of: &m.items) { raw in
                var it = raw.bindMemory(to: machine_menu_item.self)[k]
                let text = withUnsafeBytes(of: &it.text) { Self.string($0.baseAddress!, 64) }
                item.isEnabled = it.enabled && m.enabled
                item.state = it.key != 0x1B && it.mark == 0x12 ? .on : .off
                if item.title != text { item.title = text }
            }
        }
    }

    @objc func chooseMenu(_ sender: NSMenuItem) {
        guard let pair = sender.representedObject as? [Int], pair.count == 2 else { return }
        machine_choose_menu(Int16(pair[0]), Int16(pair[1]))
    }

    // MARK: Keyboard

    func installKeyMonitor() {
        NSEvent.addLocalMonitorForEvents(matching: [.keyDown, .keyUp, .flagsChanged]) { event in
            let forClassic = MainActor.assumeIsolated { () -> Bool in
                // Native panels and alerts (Standard File, Alert) keep their keys.
                if let w = event.window ?? NSApp.keyWindow, !(w is MacWindow) { return false }
                // Command-Option-Q is the host's Force Quit, for a program
                // that ignores Command-Q (which it gets, as on a Mac).  The menus
                // leave command keys to this monitor, so it acts here.  A
                // suspended program gets no keys: Command-Q quits it.
                let suspended = Suspender.shared.suspended
                if event.type == .keyDown {
                    let key = HostKey.classify(event.modifierFlags, event.charactersIgnoringModifiers, suspended: suspended)
                    if Suspender.shared.handle(key) { return true }
                } else if suspended {
                    return true
                }
                let mods = ScreenView.modifiers(event.modifierFlags)
                switch event.type {
                case .keyDown:
                    machine_post_key(ScreenView.charCode(event), Int32(event.keyCode), mods, 1, event.isARepeat ? 1 : 0)
                case .keyUp:
                    machine_post_key(ScreenView.charCode(event), Int32(event.keyCode), mods, 0, 0)
                default:
                    ScreenView.postModifier(event)
                }
                return true
            }
            return forClassic ? nil : event // the classic app handles every key, command keys included
        }
    }
}

/// Post scripted input while the machine runs; wait:N pauses N/1000 ms (at least 200 ms).
func postScriptLive(_ script: [String]) {
    for step in script {
        if step.hasPrefix("wait:"), let n = UInt64(step.dropFirst(5)) {
            usleep(useconds_t(max(200_000, min(n, 10_000_000))))
            continue
        }
        if let (menu, item) = menuStep(step) {
            machine_choose_menu(menu, item)
            continue
        }
        if step.hasPrefix("snap:") {
            _ = machine_screenshot(String(step.dropFirst(5)))
            continue
        }
        if step.hasPrefix("pause:"), let ms = UInt32(step.dropFirst(6)) {
            machine_pause_for(ms)
            continue
        }
        if step == "savepoint" || step == "restore" {
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    if step == "savepoint" { SavePointer.shared.save() } else { SavePointer.shared.restore() }
                }
            }
            continue
        }
        if let colon = step.firstIndex(of: ":"), ["keydown", "keyup"].contains(String(step[..<colon])) {
            let name = String(step[step.index(after: colon)...])
            if let code = scriptKeyCodes[name] {
                machine_post_key(scriptKeyChar(name), code, 0, step.hasPrefix("keydown") ? 1 : 0, 0)
            }
            continue
        }
        // rclick, rdown, rup: the secondary button, a Control-click.
        if let colon = step.firstIndex(of: ":"),
           let button = ["click": 2, "down": 1, "up": 0, "move": -1, "rclick": 2, "rdown": 1, "rup": 0][step[..<colon]] {
            let xy = step[step.index(after: colon)...].split(separator: "/").compactMap { Int32($0) }
            guard xy.count == 2 else { continue }
            let send = step.hasPrefix("r") ? machine_post_mouse_secondary : machine_post_mouse
            send(xy[0], xy[1], button == 2 ? 1 : Int32(button))
            if button == 2 {
                usleep(100_000)
                send(xy[0], xy[1], 0)
            }
            continue
        }
        // A key named alone (b, escape, delete ...): pressed and let go.
        if let code = scriptKeyCodes[step], step != "return" {
            machine_post_key(scriptKeyChar(step), code, 0, 1, 0)
            machine_post_key(scriptKeyChar(step), code, 0, 0, 0)
            usleep(20_000)
            continue
        }
        var mods: UInt32 = 0
        var chars: [UInt8] = []
        if step.hasPrefix("cmd-") {
            mods = 0x100
            chars = Array(step.dropFirst(4).utf8)
        } else if step.hasPrefix("text:") {
            chars = Array(step.dropFirst(5).utf8)
        } else if step == "return" {
            chars = [13]
        }
        // Each on its own key, as typed: a program may look at the key code.
        for ch in chars {
            let key = typedKey(ch)
            let m = mods | (key.shift ? 0x200 : 0)
            machine_post_key(Int32(ch), key.code, m, 1, 0)
            machine_post_key(Int32(ch), key.code, m, 0, 0)
            usleep(20_000)
        }
    }
}

/// Run with rootless windows and the native menu bar until the app quits.
@MainActor func runRootless(title: String, icon: NSImage?, script: [String] = [], background: Bool = false,
                            body: @escaping @Sendable () -> Void = runMachine) -> Never {
    nameProcess(title)
    machine_attach_host(true)
    let app = NSApplication.shared
    app.setActivationPolicy(background ? .accessory : .regular)
    appIcon = icon
    installAlertHandler()
    installFileHandler()
    installLaunchHandler()
    installColorPicker()
    installPrintHandlers()
    ClipboardSync.shared.install()
    DragOut.shared.install()
    if soundRecord == nil { ClassicAudio.shared.install() }
    ClassicSoundInput.shared.install()
    if cameraWanted { ClassicVideoInput.shared.install() }
    if soundRecord == nil { ClassicMusic.shared.install() }
    ClassicMIDI.shared.install()
    GameControllers.shared.install()
    NativeControls.install()
    if !speechBackend.hasPrefix("record:") { ClassicSpeech.shared.install(avspeech: speechBackend == "avspeech") }
    NotificationRelay.shared.install()
    let host = RootlessHost(title: title, background: background, body: body)
    host.script = script
    app.delegate = host
    app.run()
    exit(0)
}
#endif

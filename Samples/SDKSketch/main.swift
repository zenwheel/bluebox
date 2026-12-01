// SDKSketch: a drawing program written in Swift against Blue Box's native
// SDK (docs/SDK.md) and its Swift overlay: a window to draw in with the
// mouse, a palette of colour swatches that are controls of the program's
// own CDEF, a Colour menu drawn by its own MDEF (both native Swift, called
// by the Control and Menu Managers), menus, an About alert from the
// program's own resources, printing through the Carbon Printing Manager's session calls,
// the drawing described aloud (the Speech Manager), a note for each stroke
// (the Sound Manager, its callback a closure), and every stroke kept in a
// history in one handle of more than 4 GB (host memory), its index at the
// top end: Undo takes strokes back off it.
//
//   swift run SDKSketch --headless --keys "drag:100/150/300/250,snap:/tmp/s.png"
//   --history-gb N   the history's size (default 5; 0 for a small one)

import BlueBoxSDKSwift
// Only exit from the C library: all of Darwin would bring MacTypes.h's own
// Rect and Point in beside the SDK's, and the overlay's conveniences are
// on the SDK's.
#if canImport(Darwin)
import func Darwin.exit
import struct Darwin.DarwinBoolean
#else
import func Glibc.exit
#endif

let appleMenu: Int16 = 128, fileMenu: Int16 = 129, editMenu: Int16 = 131, colourMenu: Int16 = 130

func rect(_ top: Int16, _ left: Int16, _ bottom: Int16, _ right: Int16) -> Rect {
    Rect(top: top, left: left, bottom: bottom, right: right)
}

func be16(_ v: Int) -> [UInt8] { [UInt8((v >> 8) & 0xFF), UInt8(v & 0xFF)] }

struct Swatch {
    var name: String
    var colour: RGBColor
}

let swatches = [
    Swatch(name: "Black", colour: RGBColor(red: 0, green: 0, blue: 0)),
    Swatch(name: "Red", colour: RGBColor(red: 0xDD00, green: 0x0800, blue: 0x0600)),
    Swatch(name: "Orange", colour: RGBColor(red: 0xFF00, green: 0x6400, blue: 0x0200)),
    Swatch(name: "Yellow", colour: RGBColor(red: 0xFC00, green: 0xF300, blue: 0x0500)),
    Swatch(name: "Green", colour: RGBColor(red: 0x1F00, green: 0xB700, blue: 0x1400)),
    Swatch(name: "Blue", colour: RGBColor(red: 0x0000, green: 0x0000, blue: 0xD400)),
    Swatch(name: "Purple", colour: RGBColor(red: 0x4600, green: 0x0000, blue: 0xA500)),
]

/// A stroke: its colour, pen width and points (window coordinates).
struct Stroke {
    var swatch: Int
    var width: Int16
    var points: [Point]
}

var window: WindowRef?
var current = 1
var penWidth: Int16 = 3
var quitting = false

let paletteHeight: Int16 = 28

func swatchRect(_ i: Int) -> Rect {
    let left = Int16(8 + i * 34)
    return rect(6, left, 6 + 18, left + 28)
}

// MARK: - The palette's swatches: controls of a CDEF of the program's own

let swatchCDEF: Int16 = 300

/// What a swatch control keeps in its refCon (pointer-wide in the SDK).
final class SwatchInfo {
    let index: Int
    init(_ index: Int) { self.index = index }
}

func swatchIndex(_ c: ControlRef?) -> Int? {
    guard let ref = GetControlReference(c) else { return nil }
    return Unmanaged<SwatchInfo>.fromOpaque(ref).takeUnretainedValue().index
}

var swatchControls: [ControlRef?] = []

/// The swatch's colour in a frame; the chosen one (value 1) ringed, a
/// pressed one (highlighted) outlined in grey.
func drawSwatch(_ c: ControlRef?) {
    guard let i = swatchIndex(c) else { return }
    var bounds = Rect()
    GetControlBounds(c, &bounds)
    withPenState {
        var outer = bounds
        EraseRect(&outer)
        var r = bounds.insetBy(dh: 3, dv: 3)
        withForeColor(swatches[i].colour) { PaintRect(&r) }
        ForeColor(Int32(blackColor))
        FrameRect(&r)
        if GetControlValue(c) == 1 {
            PenSize(2, 2)
            FrameRect(&outer)
        } else if GetControlHilite(c) == 1 {
            var grey = Pattern()
            GetQDGlobalsGray(&grey)
            PenPat(&grey)
            FrameRect(&outer)
        }
    }
}

func swatchDefinition() -> ControlDefinition {
    var d = ControlDefinition()
    d.draw = { c, _ in drawSwatch(c) }
    d.dispose = { c in
        if let ref = GetControlReference(c) { Unmanaged<SwatchInfo>.fromOpaque(ref).release() }
    }
    return d
}

func makeSwatchControls() {
    for i in swatches.indices {
        var r = swatchRect(i).insetBy(dh: -3, dv: -3)
        let c = NewControl(window, &r, pascal(swatches[i].name), true, i == current ? 1 : 0, 0, 1,
                           swatchCDEF * 16, 0)
        SetControlReference(c, Unmanaged.passRetained(SwatchInfo(i)).toOpaque())
        Draw1Control(c)
        swatchControls.append(c)
    }
}

// MARK: - The Colour menu: an MDEF of the program's own, a chip per colour

let chipItemHeight = 18

func colourItemRect(_ menuRect: Rect, _ item: Int16) -> Rect {
    Rect(left: Int(menuRect.left), top: Int(menuRect.top) + (Int(item) - 1) * chipItemHeight,
         width: menuRect.width, height: chipItemHeight)
}

/// An item: its mark, its colour's chip and its name; the item under the
/// mouse in white on black, its chip as it is.
func drawColourItem(_ menu: MenuRef?, _ menuRect: Rect, _ item: Int16, hilited: Bool) {
    var row = colourItemRect(menuRect, item)
    let ink = hilited ? RGBColor(red: 0xFFFF, green: 0xFFFF, blue: 0xFFFF) : RGBColor(red: 0, green: 0, blue: 0)
    withPenState {
        if hilited { PaintRect(&row) } else { EraseRect(&row) }
        withForeColor(ink) {
            var mark: Int16 = 0
            GetItemMark(menu, item, &mark)
            if mark != 0 {
                MoveTo(row.left + 3, row.bottom - 5)
                DrawChar(mark)
            }
            var chip = Rect(left: Int(row.left) + 16, top: Int(row.top) + 3, width: 24, height: chipItemHeight - 6)
            withForeColor(swatches[Int(item) - 1].colour) { PaintRect(&chip) }
            FrameRect(&chip)
            MoveTo(row.left + 48, row.bottom - 5)
            DrawString(pascal(menuItemText(menu, item)))
        }
    }
}

func colourMenuDefinition() -> MenuDefinition {
    var d = MenuDefinition()
    d.size = { menu in
        var widest = 0
        for i in 1 ... CountMItems(menu) { widest = max(widest, Int(StringWidth(pascal(menuItemText(menu, i))))) }
        return (width: 48 + widest + 12, height: Int(CountMItems(menu)) * chipItemHeight)
    }
    d.draw = { menu, r in
        for i in 1 ... CountMItems(menu) { drawColourItem(menu, r, i, hilited: false) }
    }
    d.itemAt = { _, r, p in Int16((Int(p.v) - Int(r.top)) / chipItemHeight + 1) }
    d.hilite = { menu, r, item, on in drawColourItem(menu, r, item, hilited: on) }
    return d
}

// MARK: - The history: one handle, the points from the bottom up, each
// stroke's entry from the top down (past 4 GB when the handle is that big)

/// A stroke's entry: where its points start, how many, its colour and pen.
struct Entry {
    var start: Int
    var count: Int32
    var swatch: UInt8
    var width: UInt8
    var unused: UInt16 = 0
}

final class History {
    private(set) var handle: Handle?
    private(set) var size = 0
    private(set) var count = 0      // strokes
    private var pointsTop = 0       // bytes of points from the bottom

    init(bytes: Int) {
        do {
            handle = try checkMemory(NewHandle(bytes))
            size = bytes
        } catch {
            let small = 64 << 20
            print("SDKSketch: no room for a history of \(gb(bytes)) (\(error)); keeping one of \(gb(small))")
            handle = NewHandle(small)
            size = handle == nil ? 0 : small
        }
    }

    private var base: UnsafeMutableRawPointer { UnsafeMutableRawPointer(handle!.pointee!) }
    static let entrySize = MemoryLayout<Entry>.stride

    /// The offset of stroke i's entry: from the handle's top down.
    func entryOffset(_ i: Int) -> Int { size - (i + 1) * History.entrySize }

    func entry(_ i: Int) -> Entry { base.load(fromByteOffset: entryOffset(i), as: Entry.self) }

    func append(_ s: Stroke) -> Bool {
        let bytes = s.points.count * MemoryLayout<Point>.stride
        guard handle != nil, pointsTop + bytes <= entryOffset(count) else { return false }
        s.points.withUnsafeBytes { base.advanced(by: pointsTop).copyMemory(from: $0.baseAddress!, byteCount: bytes) }
        let e = Entry(start: pointsTop, count: Int32(s.points.count), swatch: UInt8(s.swatch), width: UInt8(s.width))
        base.storeBytes(of: e, toByteOffset: entryOffset(count), as: Entry.self)
        pointsTop += bytes
        count += 1
        return true
    }

    func stroke(_ i: Int) -> Stroke {
        let e = entry(i)
        let p = base.advanced(by: e.start).assumingMemoryBound(to: Point.self)
        return Stroke(swatch: Int(e.swatch), width: Int16(e.width),
                      points: Array(UnsafeBufferPointer(start: p, count: Int(e.count))))
    }

    var strokes: [Stroke] { (0 ..< count).map(stroke) }
    var points: Int { pointsTop / MemoryLayout<Point>.stride }

    func undo() {
        guard count > 0 else { return }
        count -= 1
        pointsTop = entry(count).start
    }

    func clear() { count = 0; pointsTop = 0 }
}

func gb(_ bytes: Int) -> String {
    bytes >= 1 << 30 ? "\(Double(bytes) / Double(1 << 30)) GB" : "\(bytes >> 20) MB"
}

var history: History!

// MARK: - Sound: a note for each stroke, its pitch the colour's

var channel: SndChannelPtr?
var notesHeard = 0

func openSound() {
    // The channel's callback is a closure (the overlay's makeSndCallBackUPP).
    let callback = makeSndCallBackUPP { _, cmd in
        if cmd?.pointee.param1 == 1 { notesHeard += 1 }
    }
    do {
        try check(SndNewChannel(&channel, Int16(squareWaveSynth), 0, callback))
    } catch {
        print("SDKSketch: no sound channel (\(error))")
    }
}

func playNote(for swatch: Int) {
    guard let channel else { return }
    var note = SndCommand(cmd: UInt16(freqDurationCmd), param1: 200, param2: 60 + 2 * swatch) // a tenth of a second
    var done = SndCommand(cmd: UInt16(callBackCmd), param1: 1, param2: 0)
    _ = SndDoCommand(channel, &note, true)
    _ = SndDoCommand(channel, &done, true)
}

// MARK: - Speech

func describe() -> String {
    let strokes = history.strokes
    if strokes.isEmpty { return "The sketch is empty." }
    var used: [String] = []
    for s in strokes where !used.contains(swatches[s.swatch].name) { used.append(swatches[s.swatch].name) }
    let n = strokes.count
    return "The sketch has \(n) stroke\(n == 1 ? "" : "s") in \(used.joined(separator: ", ")), " +
        "\(history.points) points in all."
}

func speakDrawing() {
    let text = describe()
    _ = SpeakString(pascal(text))
    print("spoken: \(text)")
}

func drawPalette() {
    var bounds = Rect()
    GetPortBounds(window, &bounds)
    var strip = rect(0, 0, paletteHeight, bounds.right)
    EraseRect(&strip)
    DrawControls(window) // the swatches, by the CDEF
    MoveTo(0, paletteHeight - 1)
    LineTo(bounds.right, paletteHeight - 1)
    var label = rect(4, Int16(8 + swatches.count * 34 + 4), paletteHeight - 2, bounds.right)
    EraseRect(&label)
    MoveTo(Int16(8 + swatches.count * 34 + 8), 20)
    TextFont(Int16(kFontIDGeneva))
    TextSize(10)
    DrawString(pascal("Drag to draw. \(history.count) stroke\(history.count == 1 ? "" : "s")."))
}

func drawStroke(_ s: Stroke) {
    guard let first = s.points.first else { return }
    var c = swatches[s.swatch].colour
    RGBForeColor(&c)
    PenSize(s.width, s.width)
    MoveTo(first.h, first.v)
    for p in s.points.dropFirst() { LineTo(p.h, p.v) }
    if s.points.count == 1 { Line(0, 0) }
    PenNormal()
    ForeColor(Int32(blackColor))
}

func redraw() {
    var bounds = Rect()
    GetPortBounds(window, &bounds)
    EraseRect(&bounds)
    // A frame of shapes, drawn each time: QuickDraw's own, from Swift.
    var oval = rect(Int16(bounds.bottom - 70), Int16(bounds.right - 110), Int16(bounds.bottom - 12), Int16(bounds.right - 12))
    var grey = Pattern()
    GetQDGlobalsLightGray(&grey)
    FillOval(&oval, &grey)
    FrameOval(&oval)
    for s in history.strokes { drawStroke(s) }
    drawPalette()
}

func choose(_ i: Int, from source: String) {
    let menu = GetMenuHandle(colourMenu)
    CheckItem(menu, Int16(current + 1), false)
    current = i
    CheckItem(menu, Int16(current + 1), true)
    withPort(window) {
        for c in swatchControls { SetControlValue(c, swatchIndex(c) == i ? 1 : 0) } // drawn by the CDEF
    }
    print("colour: \(swatches[i].name) (\(source))")
}

/// Drawing with the mouse held down: the stroke follows it until let go.
func track(from start: Point) {
    var stroke = Stroke(swatch: current, width: penWidth, points: [start])
    var c = swatches[current].colour
    RGBForeColor(&c)
    PenSize(penWidth, penWidth)
    MoveTo(start.h, start.v)
    var last = start
    while StillDown() && !BBQuitRequested() {
        var p = Point()
        GetMouse(&p)
        if p.v < paletteHeight + Int16(penWidth) { p.v = paletteHeight + Int16(penWidth) }
        if p.h != last.h || p.v != last.v {
            LineTo(p.h, p.v)
            stroke.points.append(p)
            last = p
        }
    }
    // Where it was let go.
    var end = Point()
    GetMouse(&end)
    if end.v < paletteHeight + Int16(penWidth) { end.v = paletteHeight + Int16(penWidth) }
    if end.h != last.h || end.v != last.v {
        LineTo(end.h, end.v)
        stroke.points.append(end)
    }
    if stroke.points.count == 1 { Line(0, 0) }
    PenNormal()
    ForeColor(Int32(blackColor))
    if !history.append(stroke) { SysBeep(1) } // full
    playNote(for: stroke.swatch)
    drawPalette()
}

// MARK: - Printing (the Carbon Printing Manager's session calls)

/// The page format Page Setup chose, kept for the next Print.
var pageFormat: PMPageFormat?

func withSession(_ body: (PMPrintSession?) -> Void) {
    var session: PMPrintSession?
    guard PMCreateSession(&session) == noErr else { return }
    if pageFormat == nil, PMCreatePageFormat(&pageFormat) == noErr {
        _ = PMSessionDefaultPageFormat(session, pageFormat)
    }
    body(session)
    _ = PMRelease(UnsafeMutableRawPointer(session))
}

func pageSetup() {
    withSession { session in
        var accepted: DarwinBoolean = false
        _ = PMSessionPageSetupDialog(session, pageFormat, &accepted)
    }
}

/// The drawing on one page, its strokes where they are in the window.
func printSketch() {
    withSession { session in
        var settings: PMPrintSettings?
        guard PMCreatePrintSettings(&settings) == noErr else { return }
        defer { _ = PMRelease(UnsafeMutableRawPointer(settings)) }
        _ = PMSessionDefaultPrintSettings(session, settings)
        var accepted: DarwinBoolean = false
        guard PMSessionPrintDialog(session, settings, pageFormat, &accepted) == noErr, accepted.boolValue,
              PMSessionBeginDocument(session, settings, pageFormat) == noErr else { return }
        var saved: GrafPtr?
        GetPort(&saved)
        if PMSessionBeginPage(session, pageFormat, nil) == noErr {
            var context: UnsafeMutableRawPointer?
            if PMSessionGetGraphicsContext(session, nil, &context) == noErr, let context {
                SetPort(OpaquePointer(context))
                for s in history.strokes { drawStroke(s) }
                MoveTo(8, 16)
                TextFont(Int16(kFontIDGeneva))
                TextSize(10)
                DrawString(pascal("Sketch: \(history.count) stroke\(history.count == 1 ? "" : "s"), printed natively."))
            }
            _ = PMSessionEndPage(session)
        }
        _ = PMSessionEndDocument(session)
        SetPort(saved)
        print("printed: \(history.count) strokes, error \(PMSessionError(session))")
    }
}

func doMenu(_ choice: MenuChoice) {
    let item = choice.item
    switch choice.menu {
    case appleMenu where item == 1:
        _ = NoteAlert(128, nil) // ALRT and DITL 128: the program's own resources
    case fileMenu:
        switch item {
        case 1:
            history.clear()
            withPort(window) { redraw() }
        case 3: pageSetup()
        case 4: printSketch()
        case 6: speakDrawing()
        case 8: quitting = true
        default: break
        }
    case editMenu where item == 1: // Undo: the last stroke off the history
        history.undo()
        withPort(window) {
            var all = bounds(window)
            InvalRect(&all)
        }
    case colourMenu:
        choose(Int(item) - 1, from: "menu")
    default:
        break
    }
    HiliteMenu(0)
}

func mouseDown(_ ev: inout EventRecord) {
    var w: WindowRef?
    let part = FindWindow(ev.where, &w)
    switch Int(part) {
    case Int(inMenuBar):
        doMenu(MenuChoice(MenuSelect(ev.where)))
    case Int(inDrag):
        var bounds = Rect()
        GetQDGlobalsScreenBounds(&bounds)
        DragWindow(w, ev.where, &bounds)
    case Int(inGoAway):
        if TrackGoAway(w, ev.where) { quitting = true }
    case Int(inContent):
        SetPort(w)
        var p = ev.where
        GlobalToLocal(&p)
        if p.v < paletteHeight {
            var c: ControlRef?
            if FindControl(p, w, &c) != 0, TrackControl(c, p, nil) != 0, let i = swatchIndex(c) {
                choose(i, from: "palette")
            }
        } else {
            track(from: p)
        }
    default:
        break
    }
}

func bounds(_ w: WindowRef?) -> Rect {
    var r = Rect()
    GetPortBounds(w, &r)
    return r
}

let appMain: BBMainProc = { argc, argv in
    var historyBytes = 5 << 30
    var i = 1
    while i < Int(argc) {
        if let a = argv?[i], String(cString: a) == "--history-gb", i + 1 < Int(argc), let v = argv?[i + 1],
           let n = Double(String(cString: v)) {
            historyBytes = n > 0 ? Int(n * Double(1 << 30)) : 1 << 20
            i += 1
        }
        i += 1
    }
    history = History(bytes: historyBytes)
    openSound()
    _ = addMenu(appleMenu, "\u{14}", "About SDKSketch...")
    _ = addMenu(fileMenu, "File", "Clear/K;-;Page Setup...;Print.../P;-;Speak Drawing/J;-;Quit/Q")
    _ = addMenu(editMenu, "Edit", "Undo/Z")
    let colours = addMenu(colourMenu, "Colour", swatches.map { $0.name }.joined(separator: ";"))
    CheckItem(colours, Int16(current + 1), true)
    do {
        try setMenuDefinition(colours, colourMenuDefinition())
        try registerControlDefinition(id: swatchCDEF, swatchDefinition())
    } catch {
        print("SDKSketch: no definition procedures (\(error))")
    }
    DrawMenuBar()

    var r = rect(44, 16, 464, 624)
    window = NewCWindow(nil, &r, pascal("Sketch (native Swift)"), true, Int16(documentProc),
                        WindowRef(bitPattern: -1), true, 0)
    SetPort(window)
    makeSwatchControls()
    redraw()

    var ev = EventRecord()
    while !quitting && !BBQuitRequested() {
        guard WaitNextEvent(Int16(bitPattern: UInt16(everyEvent)), &ev, 10, nil) else { continue }
        switch Int(ev.what) {
        case Int(mouseDown):
            mouseDown(&ev)
        case Int(keyDown):
            let c = Int16(ev.character)
            if ev.commandDown {
                doMenu(MenuChoice(MenuKey(c)))
            } else if let d = Int16(exactly: c - 48), d >= 1, d <= 9 {
                penWidth = d // 1 to 9: the pen's width
            }
        case Int(updateEvt):
            let w = ev.window
            SetPort(w)
            BeginUpdate(w)
            redraw()
            EndUpdate(w)
        default:
            break
        }
    }
    print("sketch: \(history.count) strokes, \(history.points) points")
    if history.count > 0 {
        let top = history.entryOffset(history.count - 1)
        print("history: a handle of \(gb(history.size)), the last stroke's entry at offset \(top)" +
              (top >= 1 << 32 ? ", beyond 4 GB" : ""))
    }
    if let channel {
        for _ in 0 ..< 1000 where notesHeard < history.count { _ = TickCount() } // the last notes' callbacks
        _ = SndDisposeChannel(channel, true)
    }
    print("notes: \(notesHeard) heard")
    DisposeWindow(window)
    return 0
}

// The About alert, as resources of the program's own: ALRT 128 and DITL 128.
let alrt = be16(80) + be16(120) + be16(190) + be16(520) + be16(128) + be16(0x5555)
var ditl = be16(1)
ditl += [0, 0, 0, 0] + be16(78) + be16(320) + be16(98) + be16(388) + [4, 2] + Array("OK".utf8)
let about = Array("SDKSketch draws with QuickDraw from Swift, natively, through Blue Box's SDK.".utf8)
ditl += [0, 0, 0, 0] + be16(12) + be16(60) + be16(70) + be16(388) + [8 + 128, UInt8(about.count)] + about
if ditl.count % 2 == 1 { ditl.append(0) }
_ = BBAddResource(0x414C_5254 /* ALRT */, 128, nil, alrt, alrt.count)
_ = BBAddResource(0x4449_544C /* DITL */, 128, nil, ditl, ditl.count)

exit(BBRun(CommandLine.argc, CommandLine.unsafeArgv, appMain))

// SDKSketch: a drawing program written in Swift against Blue Box's native
// SDK (docs/SDK.md) and its Swift overlay: a window to draw in with the
// mouse, a palette of colours, menus, an About alert from the program's own
// resources, printing through the Carbon Printing Manager's session calls,
// the drawing described aloud (the Speech Manager), a note for each stroke
// (the Sound Manager, its callback a closure), and every stroke kept in a
// history in one handle of more than 4 GB (host memory), its index at the
// top end: Undo takes strokes back off it.
//
//   swift run SDKSketch --headless --keys "drag:100/150/300/250,snap:/tmp/s.png"
//   --history-gb N   the history's size (default 5; 0 for a small one)

import BlueBoxSDKSwift
#if canImport(Darwin)
import Darwin
#else
import Glibc
#endif

let appleMenu: Int16 = 128, fileMenu: Int16 = 129, editMenu: Int16 = 131, colourMenu: Int16 = 130

/// A Pascal string's bytes (the overlay's: MacRoman).
func pstr(_ s: String) -> [UInt8] { pascal(s) }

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
    _ = SpeakString(pstr(text))
    print("spoken: \(text)")
}

func drawPalette() {
    var bounds = Rect()
    GetPortBounds(window, &bounds)
    var strip = rect(0, 0, paletteHeight, bounds.right)
    EraseRect(&strip)
    for (i, s) in swatches.enumerated() {
        var r = swatchRect(i)
        var c = s.colour
        RGBForeColor(&c)
        PaintRect(&r)
        ForeColor(Int32(blackColor))
        FrameRect(&r)
        if i == current {
            InsetRect(&r, -3, -3)
            PenSize(2, 2)
            FrameRect(&r)
            PenNormal()
        }
    }
    MoveTo(0, paletteHeight - 1)
    LineTo(bounds.right, paletteHeight - 1)
    MoveTo(Int16(8 + swatches.count * 34 + 8), 20)
    TextFont(Int16(kFontIDGeneva))
    TextSize(10)
    DrawString(pstr("Drag to draw. \(history.count) stroke\(history.count == 1 ? "" : "s")."))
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

func choose(_ i: Int) {
    let menu = GetMenuHandle(colourMenu)
    CheckItem(menu, Int16(current + 1), false)
    current = i
    CheckItem(menu, Int16(current + 1), true)
    SetPort(window)
    drawPalette()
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
                DrawString(pstr("Sketch: \(history.count) stroke\(history.count == 1 ? "" : "s"), printed natively."))
            }
            _ = PMSessionEndPage(session)
        }
        _ = PMSessionEndDocument(session)
        SetPort(saved)
        print("printed: \(history.count) strokes, error \(PMSessionError(session))")
    }
}

func doMenu(_ choice: Int32) {
    let menu = Int16(truncatingIfNeeded: choice >> 16), item = Int16(truncatingIfNeeded: choice)
    switch menu {
    case appleMenu where item == 1:
        _ = NoteAlert(128, nil) // ALRT and DITL 128: the program's own resources
    case fileMenu:
        switch item {
        case 1:
            history.clear()
            SetPort(window)
            redraw()
        case 3: pageSetup()
        case 4: printSketch()
        case 6: speakDrawing()
        case 8: quitting = true
        default: break
        }
    case editMenu where item == 1: // Undo: the last stroke off the history
        history.undo()
        SetPort(window)
        var all = bounds(window)
        InvalRect(&all)
    case colourMenu:
        choose(Int(item) - 1)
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
        doMenu(MenuSelect(ev.where))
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
            for i in swatches.indices {
                var r = swatchRect(i)
                if PtInRect(p, &r) { choose(i) }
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

func addMenu(_ id: Int16, _ title: String, _ items: String) -> MenuRef? {
    let m = NewMenu(id, pstr(title))
    AppendMenu(m, pstr(items))
    InsertMenu(m, 0)
    return m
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
    DrawMenuBar()

    var r = rect(44, 16, 464, 624)
    window = NewCWindow(nil, &r, pstr("Sketch (native Swift)"), true, Int16(documentProc),
                        WindowRef(bitPattern: -1), true, 0)
    SetPort(window)
    redraw()

    var ev = EventRecord()
    while !quitting && !BBQuitRequested() {
        guard WaitNextEvent(Int16(bitPattern: UInt16(everyEvent)), &ev, 10, nil) else { continue }
        switch Int(ev.what) {
        case Int(mouseDown):
            mouseDown(&ev)
        case Int(keyDown):
            let c = Int16(ev.message & Int32(charCodeMask))
            if Int(ev.modifiers) & Int(cmdKey) != 0 {
                doMenu(MenuKey(c))
            } else if let d = Int16(exactly: c - 48), d >= 1, d <= 9 {
                penWidth = d // 1 to 9: the pen's width
            }
        case Int(updateEvt):
            let w = BBEventWindow(&ev)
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

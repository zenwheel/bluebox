// SDKSketch: a drawing program written in Swift against Blue Box's native
// SDK (docs/SDK.md): a window to draw in with the mouse, a palette of
// colours, menus, an About alert from the program's own resources, and
// printing through the Carbon Printing Manager's session calls.
//
//   swift run SDKSketch --headless --keys "drag:100/150/300/250,snap:/tmp/s.png"

import BlueBoxSDK
#if canImport(Darwin)
import Darwin
#else
import Glibc
#endif

let appleMenu: Int16 = 128, fileMenu: Int16 = 129, colourMenu: Int16 = 130

/// A Pascal string's bytes (MacRoman for ASCII).
func pstr(_ s: String) -> [UInt8] {
    let bytes = Array(s.utf8.prefix(255))
    return [UInt8(bytes.count)] + bytes + [UInt8](repeating: 0, count: 256 - bytes.count - 1)
}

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
var strokes: [Stroke] = []
var current = 1
var penWidth: Int16 = 3
var quitting = false

let paletteHeight: Int16 = 28

func swatchRect(_ i: Int) -> Rect {
    let left = Int16(8 + i * 34)
    return rect(6, left, 6 + 18, left + 28)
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
    DrawString(pstr("Drag to draw. \(strokes.count) stroke\(strokes.count == 1 ? "" : "s")."))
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
    for s in strokes { drawStroke(s) }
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
    strokes.append(stroke)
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
                for s in strokes { drawStroke(s) }
                MoveTo(8, 16)
                TextFont(Int16(kFontIDGeneva))
                TextSize(10)
                DrawString(pstr("Sketch: \(strokes.count) stroke\(strokes.count == 1 ? "" : "s"), printed natively."))
            }
            _ = PMSessionEndPage(session)
        }
        _ = PMSessionEndDocument(session)
        SetPort(saved)
        print("printed: \(strokes.count) strokes, error \(PMSessionError(session))")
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
            strokes.removeAll()
            SetPort(window)
            redraw()
        case 3: pageSetup()
        case 4: printSketch()
        case 6: quitting = true
        default: break
        }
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

func addMenu(_ id: Int16, _ title: String, _ items: String) -> MenuRef? {
    let m = NewMenu(id, pstr(title))
    AppendMenu(m, pstr(items))
    InsertMenu(m, 0)
    return m
}

let appMain: BBMainProc = { _, _ in
    _ = addMenu(appleMenu, "\u{14}", "About SDKSketch...")
    _ = addMenu(fileMenu, "File", "Clear/K;-;Page Setup...;Print.../P;-;Quit/Q")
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
    let points = strokes.reduce(0) { $0 + $1.points.count }
    print("sketch: \(strokes.count) strokes, \(points) points")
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

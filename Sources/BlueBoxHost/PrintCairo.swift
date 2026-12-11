// Recorded QuickDraw pages to PDF on Linux, with cairo: the same drawing as
// PrintRenderer.swift's CoreGraphics one (shapes as paths with QuickDraw's
// pen and frame rules, patterns as grey levels, text set in a host font with
// the LaserWriter's classic substitutions and scaled to the width the classic
// metrics gave, TextBegin's rotation about its centre), with the transforms
// made in the same order so the two put everything in the same place.
//
// Fonts are found by fontconfig, which has the URW clones of the
// LaserWriter's 35 (Nimbus Sans for Helvetica, Nimbus Roman for Times, ...)
// under the Adobe names; cairo embeds the subsets it uses, as real text.
// What cairo has no form for: colour management (no ICC spaces or rendering
// intents: device CMYK and grey colours are given as RGB), and the
// Outline style, which is stroked glyph outlines over the text at 0.5%.

#if !canImport(AppKit)
import CCairo
import ClassicFiles
import Foundation
import Toolbox

public enum ClassicPrint {
    /// Render a print job as PDF data, one PDF page per recorded page.
    public static func pdf(_ job: UnsafePointer<machine_print_job>) -> Data {
        let j = job.pointee
        let (size, sx, sy) = pageSize(j)
        let sink = PDFSink()
        let box = Unmanaged.passRetained(sink)
        defer { box.release() }
        guard let surface = cairo_pdf_surface_create_for_stream({ closure, bytes, length in
            guard let closure, let bytes else { return CAIRO_STATUS_WRITE_ERROR }
            Unmanaged<PDFSink>.fromOpaque(closure).takeUnretainedValue().data.append(bytes, count: Int(length))
            return CAIRO_STATUS_SUCCESS
        }, box.toOpaque(), size.width, size.height) else { return Data() }
        cairo_pdf_surface_set_metadata(surface, CAIRO_PDF_METADATA_CREATOR, "Blue Box")
        let ctx = cairo_create(surface)!
        let fonts = Fonts()
        let spaces = Spaces(profile: "")
        for p in 0..<Int(j.npages) {
            drawPage(j, p, in: ctx, size: size, sx: sx, sy: sy, fonts: fonts, spaces: spaces)
            cairo_show_page(ctx)
        }
        cairo_destroy(ctx)
        cairo_surface_finish(surface)
        cairo_surface_destroy(surface)
        return sink.data
    }

    /// The pages as cairo recording surfaces (`cairo_surface_t *`, one a
    /// page, in points from the sheet's top left), for GTK's print dialog to
    /// play back into whatever it prints or saves (GtkPrintOperation: its
    /// pages, copies, pages a sheet, scale and file formats), and the
    /// sheet's size.  freeRecordings releases them.
    public static func recordings(_ job: UnsafePointer<machine_print_job>) -> (pages: [OpaquePointer], size: CGSize) {
        let j = job.pointee
        let (size, sx, sy) = pageSize(j)
        let fonts = Fonts()
        let spaces = Spaces(profile: "")
        var extents = cairo_rectangle_t(x: 0, y: 0, width: Double(size.width), height: Double(size.height))
        var out: [OpaquePointer] = []
        for p in 0..<Int(j.npages) {
            guard let surface = cairo_recording_surface_create(CAIRO_CONTENT_COLOR_ALPHA, &extents) else { break }
            let ctx = cairo_create(surface)!
            drawPage(j, p, in: ctx, size: size, sx: sx, sy: sy, fonts: fonts, spaces: spaces)
            cairo_destroy(ctx)
            out.append(surface)
        }
        return (out, size)   // the fonts' faces live on in the surfaces that use them
    }

    public static func freeRecordings(_ pages: [OpaquePointer]) {
        for p in pages { cairo_surface_destroy(p) }
    }

    /// The pages drawn on white at dpi dots an inch, for printers that
    /// take raster rather than PDF (AirPrint.swift's Raster): each page's
    /// size in points, its size in dots and its pixels, rows top first,
    /// 3 bytes a pixel (sRGB) in colour, else 1 (grey).
    public static func raster(_ job: UnsafePointer<machine_print_job>, dpi: Int, color: Bool)
        -> [(points: CGSize, width: Int, height: Int, pixels: [UInt8])] {
        let j = job.pointee
        let (size, sx, sy) = pageSize(j)
        let w = Int((size.width * CGFloat(dpi) / 72).rounded()), h = Int((size.height * CGFloat(dpi) / 72).rounded())
        guard w > 0, h > 0 else { return [] }
        let fonts = Fonts()
        let spaces = Spaces(profile: "")
        var out: [(CGSize, Int, Int, [UInt8])] = []
        for p in 0..<Int(j.npages) {
            guard let surface = cairo_image_surface_create(CAIRO_FORMAT_RGB24, Int32(w), Int32(h)) else { return [] }
            let ctx = cairo_create(surface)!
            cairo_set_source_rgb(ctx, 1, 1, 1)
            cairo_paint(ctx)
            cairo_scale(ctx, Double(w) / Double(size.width), Double(h) / Double(size.height))
            drawPage(j, p, in: ctx, size: size, sx: sx, sy: sy, fonts: fonts, spaces: spaces)
            cairo_destroy(ctx)
            cairo_surface_flush(surface)
            let stride = Int(cairo_image_surface_get_stride(surface))
            let src = cairo_image_surface_get_data(surface)!
            var px = [UInt8](repeating: 0, count: w * h * (color ? 3 : 1))
            for y in 0..<h {
                let row = src.advanced(by: y * stride).withMemoryRebound(to: UInt32.self, capacity: w) { $0 }
                for x in 0..<w {
                    let v = row[x]                      // native-endian xRGB
                    let r = UInt8(v >> 16 & 0xFF), g = UInt8(v >> 8 & 0xFF), b = UInt8(v & 0xFF)
                    if color {
                        px[(y * w + x) * 3] = r
                        px[(y * w + x) * 3 + 1] = g
                        px[(y * w + x) * 3 + 2] = b
                    } else { // as a grey colour space takes it
                        px[y * w + x] = UInt8((Int(r) * 299 + Int(g) * 587 + Int(b) * 114 + 500) / 1000)
                    }
                }
            }
            cairo_surface_destroy(surface)
            out.append((size, w, h, px))
        }
        return out
    }

    final class PDFSink { var data = Data() }

    /// The sheet in points, and the scale from the drawing's resolution
    /// (PrGeneral) back to points.
    static func pageSize(_ j: machine_print_job) -> (CGSize, Double, Double) {
        let paper = j.paper
        let sx = j.hres > 0 ? 72 / Double(j.hres) : 1, sy = j.vres > 0 ? 72 / Double(j.vres) : 1
        return (CGSize(width: Double(paper.right - paper.left) * sx, height: Double(paper.bottom - paper.top) * sy), sx, sy)
    }

    static func drawPage(_ j: machine_print_job, _ p: Int, in ctx: OpaquePointer, size: CGSize, sx: Double, sy: Double,
                         fonts: Fonts, spaces: Spaces) {
        let W = Double(size.width), H = Double(size.height)
        cairo_save(ctx)
        // Quartz's PDF space (y up from the bottom), so the transforms below
        // are PrintRenderer.swift's, in its order.
        cairo_translate(ctx, 0, H)
        cairo_scale(ctx, 1, -1)
        cairo_save(ctx)
        // Page Setup's PostScript Options: mirrored, upside down, 96%
        if j.flip_h { cairo_translate(ctx, W, 0); cairo_scale(ctx, -1, 1) }
        if j.flip_v { cairo_translate(ctx, 0, H); cairo_scale(ctx, 1, -1) }
        if j.precision {
            cairo_translate(ctx, 0, H); cairo_scale(ctx, 0.96, 0.96); cairo_translate(ctx, 0, -H)
        }
        // QuickDraw coordinates: y down, 0,0 at the printable area's corner.
        cairo_translate(ctx, 0, H)
        cairo_scale(ctx, sx, -sy)
        cairo_translate(ctx, Double(-j.paper.left), Double(-j.paper.top))
        let page = j.pages[p]
        for i in 0..<Int(page.nops) { draw(page.ops[i], in: ctx, fonts: fonts, spaces: spaces) }
        cairo_restore(ctx)
        if j.invert { // black for white: the whole sheet turned over
            cairo_set_operator(ctx, CAIRO_OPERATOR_DIFFERENCE)
            cairo_set_source_rgb(ctx, 1, 1, 1)
            cairo_paint(ctx)
            cairo_set_operator(ctx, CAIRO_OPERATOR_OVER)
        }
        cairo_restore(ctx)
    }

    /// The operations' colours as cairo's RGB: QuickDraw's are sRGB; those
    /// matched to a printer profile are in its device space, which cairo
    /// cannot tag, so CMYK and grey are turned into RGB the plain way.
    struct Spaces {
        init(profile: String) {}
        func rgb(_ c: machine_print_color) -> (Double, Double, Double, Double) {
            let v = withUnsafeBytes(of: c.v) { Array($0.bindMemory(to: Double.self).prefix(Int(c.n))) }
            let a = c.alpha
            switch v.count {
            case 4: return ((1 - v[0]) * (1 - v[3]), (1 - v[1]) * (1 - v[3]), (1 - v[2]) * (1 - v[3]), a)
            case 1: return (v[0], v[0], v[0], a)
            case 3: return (v[0], v[1], v[2], a)
            default: return (0, 0, 0, a)
            }
        }
        func set(_ c: machine_print_color, in ctx: OpaquePointer) {
            let (r, g, b, a) = rgb(c)
            cairo_set_source_rgba(ctx, r, g, b, a)
        }
    }

    static func rect(_ r: mprect) -> (Double, Double, Double, Double) {
        (Double(r.left), Double(r.top), Double(r.right - r.left), Double(r.bottom - r.top))
    }

    static func draw(_ op: machine_print_op, in ctx: OpaquePointer, fonts: Fonts, spaces: Spaces) {
        guard op.nclip > 0 else { return } // clipped away entirely
        cairo_save(ctx)
        defer { cairo_restore(ctx) }
        cairo_new_path(ctx)
        for i in 0..<Int(op.nclip) {
            let (x, y, w, h) = rect(op.clip[i])
            if w > 0 && h > 0 { cairo_rectangle(ctx, x, y, w, h) }
        }
        cairo_clip(ctx)
        if Int(op.kind) == Int(MACHINE_PRINT_TEXT) {
            text(op, in: ctx, fonts: fonts, spaces: spaces)
            return
        }
        if Int(op.kind) == Int(MACHINE_PRINT_IMAGE) {
            image(op, in: ctx, spaces: spaces)
            return
        }
        guard let evenOdd = shape(op, in: ctx) else { return }
        paint(evenOdd: evenOdd, op: op, in: ctx, spaces: spaces)
    }

    // MARK: Shapes

    /// The operation's shape as the current path; whether it fills even-odd
    /// (a frame: the shape less its inset), or nil for nothing.
    static func shape(_ op: machine_print_op, in ctx: OpaquePointer) -> Bool? {
        let r = rect(op.r)
        let pw = Double(op.pen_w), ph = Double(op.pen_h)
        let frame = Int(op.verb) == Int(MACHINE_VERB_FRAME)
        func inset(_ r: (Double, Double, Double, Double)) -> (Double, Double, Double, Double) {
            (r.0 + pw, r.1 + ph, r.2 - 2 * pw, r.3 - 2 * ph)
        }
        cairo_new_path(ctx)
        switch Int(op.kind) {
        case Int(MACHINE_PRINT_RECT):
            addRect(ctx, r)
            if frame { addRect(ctx, inset(r)) }
        case Int(MACHINE_PRINT_OVAL):
            addEllipse(ctx, r)
            if frame { addEllipse(ctx, inset(r)) }
        case Int(MACHINE_PRINT_RRECT):
            addRoundRect(ctx, r, Double(op.a), Double(op.b))
            if frame { addRoundRect(ctx, inset(r), Double(op.a) - 2 * pw, Double(op.b) - 2 * ph) }
        case Int(MACHINE_PRINT_ARC):
            let start = Double(op.a), angle = Double(op.b)
            let pts = frame ? arcPoints(r, start, angle) + arcPoints(inset(r), start, angle).reversed()
                : [(r.0 + r.2 / 2, r.1 + r.3 / 2)] + arcPoints(r, start, angle)
            addLines(ctx, pts)
            cairo_close_path(ctx)
            return false
        case Int(MACHINE_PRINT_REGION):
            for i in 0..<Int(op.nrects) { addRect(ctx, rect(op.rects[i])) }
            return false
        case Int(MACHINE_PRINT_LINE):
            guard op.pen_w > 0, op.pen_h > 0 else { return nil }
            addLines(ctx, penHull(op))
            cairo_close_path(ctx)
            return false
        default:
            return nil
        }
        return frame
    }

    /// Rectangles all wound the same way (as Quartz's addRect), so a frame's
    /// inset is a hole even-odd.
    static func addRect(_ ctx: OpaquePointer, _ r: (Double, Double, Double, Double)) {
        guard r.2 > 0, r.3 > 0 else { return }
        cairo_rectangle(ctx, r.0, r.1, r.2, r.3)
    }

    static func addEllipse(_ ctx: OpaquePointer, _ r: (Double, Double, Double, Double)) {
        guard r.2 > 0, r.3 > 0 else { return }
        cairo_save(ctx)
        cairo_translate(ctx, r.0 + r.2 / 2, r.1 + r.3 / 2)
        cairo_scale(ctx, r.2 / 2, r.3 / 2)
        cairo_new_sub_path(ctx)
        cairo_arc(ctx, 0, 0, 1, 0, 2 * .pi)
        cairo_close_path(ctx)
        cairo_restore(ctx)
    }

    /// A rectangle with elliptical corners ow by oh across, clamped as
    /// Quartz's addRoundedRect clamps them.
    static func addRoundRect(_ ctx: OpaquePointer, _ r: (Double, Double, Double, Double), _ ow: Double, _ oh: Double) {
        guard r.2 > 0, r.3 > 0 else { return }
        let cw = max(0, min(ow / 2, r.2 / 2)), ch = max(0, min(oh / 2, r.3 / 2))
        guard cw > 0, ch > 0 else { cairo_rectangle(ctx, r.0, r.1, r.2, r.3); return }
        func corner(_ cx: Double, _ cy: Double, _ from: Double) {
            cairo_save(ctx)
            cairo_translate(ctx, cx, cy)
            cairo_scale(ctx, cw, ch)
            cairo_arc(ctx, 0, 0, 1, from, from + .pi / 2)
            cairo_restore(ctx)
        }
        cairo_new_sub_path(ctx)
        corner(r.0 + r.2 - cw, r.1 + ch, -.pi / 2)
        corner(r.0 + r.2 - cw, r.1 + r.3 - ch, 0)
        corner(r.0 + cw, r.1 + r.3 - ch, .pi / 2)
        corner(r.0 + cw, r.1 + ch, .pi)
        cairo_close_path(ctx)
    }

    static func addLines(_ ctx: OpaquePointer, _ pts: [(Double, Double)]) {
        guard let first = pts.first else { return }
        cairo_move_to(ctx, first.0, first.1)
        for p in pts.dropFirst() { cairo_line_to(ctx, p.0, p.1) }
    }

    /// Points on an oval's edge: QuickDraw angles start at 12 o'clock and run clockwise.
    static func arcPoints(_ r: (Double, Double, Double, Double), _ start: Double, _ angle: Double) -> [(Double, Double)] {
        let steps = max(2, Int(abs(angle) / 2))
        let mx = r.0 + r.2 / 2, my = r.1 + r.3 / 2
        return (0...steps).map { i in
            let a = (start + angle * Double(i) / Double(steps)) * .pi / 180
            return (mx + r.2 / 2 * sin(a), my - r.3 / 2 * cos(a))
        }
    }

    /// The area a rectangular pen covers moving from one end to the other.
    static func penHull(_ op: machine_print_op) -> [(Double, Double)] {
        let w = Double(op.pen_w), h = Double(op.pen_h)
        var pts: [(Double, Double)] = []
        for (x, y) in [(op.h0, op.v0), (op.h1, op.v1)] {
            let px = Double(x), py = Double(y)
            pts += [(px, py), (px + w, py), (px, py + h), (px + w, py + h)]
        }
        return convexHull(pts)
    }

    static func convexHull(_ points: [(Double, Double)]) -> [(Double, Double)] {
        var seen = Set<[Double]>()
        let p = points.filter { seen.insert([$0.0, $0.1]).inserted }.sorted { $0.0 != $1.0 ? $0.0 < $1.0 : $0.1 < $1.1 }
        guard p.count > 2 else { return p }
        func cross(_ o: (Double, Double), _ a: (Double, Double), _ b: (Double, Double)) -> Double {
            (a.0 - o.0) * (b.1 - o.1) - (a.1 - o.1) * (b.0 - o.0)
        }
        var lower: [(Double, Double)] = [], upper: [(Double, Double)] = []
        for pt in p {
            while lower.count >= 2 && cross(lower[lower.count - 2], lower[lower.count - 1], pt) <= 0 { lower.removeLast() }
            lower.append(pt)
        }
        for pt in p.reversed() {
            while upper.count >= 2 && cross(upper[upper.count - 2], upper[upper.count - 1], pt) <= 0 { upper.removeLast() }
            upper.append(pt)
        }
        return Array(lower.dropLast() + upper.dropLast())
    }

    // MARK: Patterns and transfer modes

    /// Fraction of a pattern's pixels that are set.
    static func coverage(_ pat: (UInt8, UInt8, UInt8, UInt8, UInt8, UInt8, UInt8, UInt8)) -> Double {
        let bytes = [pat.0, pat.1, pat.2, pat.3, pat.4, pat.5, pat.6, pat.7]
        return Double(bytes.reduce(0) { $0 + $1.nonzeroBitCount }) / 64
    }

    static func paint(evenOdd: Bool, op: machine_print_op, in ctx: OpaquePointer, spaces: Spaces) {
        var o = op
        var c = machine_print_color()
        if machine_print_paint(&o, &c) {
            // the pattern's foreground over its background, or one of them where it is set
            spaces.set(c, in: ctx)
        } else if op.mode & 3 == 2 {
            // xor: invert under the set pixels
            var cov = coverage(op.pattern)
            if op.mode & 4 != 0 { cov = 1 - cov }
            guard cov > 0 else { cairo_new_path(ctx); return }
            cairo_set_operator(ctx, CAIRO_OPERATOR_DIFFERENCE)
            cairo_set_source_rgba(ctx, 1, 1, 1, cov)
        } else {
            cairo_new_path(ctx)
            return
        }
        cairo_set_fill_rule(ctx, evenOdd ? CAIRO_FILL_RULE_EVEN_ODD : CAIRO_FILL_RULE_WINDING)
        cairo_fill(ctx)
    }

    // MARK: Images

    static func image(_ op: machine_print_op, in ctx: OpaquePointer, spaces: Spaces) {
        let w = Int(op.image_w), h = Int(op.image_h)
        guard w > 0, h > 0, let px = op.image else { return }
        let r = rect(op.r)
        guard r.2 > 0, r.3 > 0, let surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, Int32(w), Int32(h))
        else { return }
        defer { cairo_surface_destroy(surface) }
        cairo_surface_flush(surface)
        let stride = Int(cairo_image_surface_get_stride(surface))
        let dst = cairo_image_surface_get_data(surface)!
        let n = op.dev_space == 0x434D_594B ? 4 : op.dev_space == 0x4752_4159 ? 1 : 3
        for y in 0..<h {
            let row = dst.advanced(by: y * stride).withMemoryRebound(to: UInt32.self, capacity: w) { $0 }
            for x in 0..<w {
                let i = y * w + x
                var rgba: (UInt32, UInt32, UInt32, UInt32)
                if let dev = op.image_dev {
                    // matched to the printer profile: its device's values, the coverage from the pixels' alpha
                    var c = machine_print_color()
                    c.n = Int32(n)
                    withUnsafeMutableBytes(of: &c.v) { raw in
                        let v = raw.bindMemory(to: Double.self)
                        for k in 0..<n { v[k] = Double(dev[i * n + k]) / 255 }
                    }
                    let (cr, cg, cb, _) = spaces.rgb(c)
                    let a = UInt32(px[4 * i + 3])
                    rgba = (UInt32(cr * 255 + 0.5) * a / 255, UInt32(cg * 255 + 0.5) * a / 255,
                            UInt32(cb * 255 + 0.5) * a / 255, a)
                } else { // premultiplied already
                    rgba = (UInt32(px[4 * i]), UInt32(px[4 * i + 1]), UInt32(px[4 * i + 2]), UInt32(px[4 * i + 3]))
                }
                row[x] = rgba.3 << 24 | rgba.0 << 16 | rgba.1 << 8 | rgba.2
            }
        }
        cairo_surface_mark_dirty(surface)
        cairo_translate(ctx, r.0, r.1)
        cairo_scale(ctx, r.2 / Double(w), r.3 / Double(h))
        cairo_set_source_surface(ctx, surface, 0, 0)
        // Enlarged bitmaps keep their pixels crisp, as on a LaserWriter.
        cairo_pattern_set_filter(cairo_get_source(ctx), r.2 >= Double(w) ? CAIRO_FILTER_NEAREST : CAIRO_FILTER_BEST)
        cairo_rectangle(ctx, 0, 0, Double(w), Double(h))
        cairo_fill(ctx)
    }

    // MARK: Text

    /// Fonts by family and style, found by fontconfig and kept for the job.
    final class Fonts {
        var faces: [String: OpaquePointer] = [:]
        var fallbacks: [String: String] = [:]
        deinit { for f in faces.values { cairo_font_face_destroy(f) } }

        /// The file fontconfig gives for a family in a style; and whether it
        /// is that family's own (or an alias's, as Helvetica's Nimbus Sans)
        /// rather than the font it gives for any name it doesn't know.
        func match(_ family: String, _ style: (bold: Bool, italic: Bool, width: Int32)) -> (OpaquePointer, Bool)? {
            func find(_ name: String) -> OpaquePointer? {
                guard let pat = FcPatternCreate() else { return nil }
                defer { FcPatternDestroy(pat) }
                FcPatternAddString(pat, FC_FAMILY, name)
                if style.bold { FcPatternAddInteger(pat, FC_WEIGHT, FC_WEIGHT_BOLD) }
                if style.italic { FcPatternAddInteger(pat, FC_SLANT, FC_SLANT_ITALIC) }
                if style.width != FC_WIDTH_NORMAL { FcPatternAddInteger(pat, FC_WIDTH, style.width) }
                FcConfigSubstitute(nil, pat, FcMatchPattern)
                FcDefaultSubstitute(pat)
                var result = FcResultMatch
                return FcFontMatch(nil, pat, &result)
            }
            func file(_ p: OpaquePointer) -> String {
                var s: UnsafeMutablePointer<FcChar8>?
                guard FcPatternGetString(p, FC_FILE, 0, &s) == FcResultMatch, let s else { return "" }
                return String(cString: s)
            }
            guard let found = find(family) else { return nil }
            let key = "\(style.bold)\(style.italic)\(style.width)"
            if fallbacks[key] == nil, let none = find("Blue Box: no such font") {
                fallbacks[key] = file(none)
                FcPatternDestroy(none)
            }
            return (found, file(found) != fallbacks[key])
        }

        /// A cairo font for a classic family, as PrintRenderer.swift's font()
        /// picks the host's: the LaserWriter's substitutions for the system
        /// fonts, then the family by its name, then Helvetica.
        func face(_ op: machine_print_op) -> OpaquePointer? {
            let name = withUnsafeBytes(of: op.font_name) { raw in macRomanText(raw.prefix { $0 != 0 }) }
            let substitute: [Int16: (String, Bool)] = [
                0: ("Helvetica", true), 2: ("Times", false), 3: ("Helvetica", false), 4: ("Courier", false),
                20: ("Times", false), 21: ("Helvetica", false), 22: ("Courier", false), 23: ("Symbol", false),
            ]
            let width: Int32 = op.face & 32 != 0 ? FC_WIDTH_CONDENSED : op.face & 64 != 0 ? FC_WIDTH_EXPANDED : FC_WIDTH_NORMAL
            var bold = op.face & 1 != 0
            var candidates: [String] = []
            if let (s, b) = substitute[op.font_id] { candidates.append(s); bold = bold || b }
            candidates += [name, name.replacingOccurrences(of: " ", with: ""), "Helvetica"]
            let style = (bold: bold, italic: op.face & 2 != 0, width: width)
            let key = "\(candidates.joined(separator: "/"))|\(style)"
            if let f = faces[key] { return f }
            for (i, family) in candidates.enumerated() where !family.isEmpty {
                guard let (pattern, own) = match(family, style) else { continue }
                defer { FcPatternDestroy(pattern) }
                if !own && i < candidates.count - 1 { continue }
                guard let f = cairo_ft_font_face_create_for_pattern(pattern) else { continue }
                faces[key] = f
                return f
            }
            return nil
        }
    }

    /// The run in its font's own outlines, y up from the baseline, and its
    /// advance, when the Mac has the font as Type 1.
    static func outline(_ op: machine_print_op) -> ([machine_path_seg], Double)? {
        var o = op
        var segs: UnsafeMutablePointer<machine_path_seg>?
        var advance = 0.0
        let n = Int(machine_print_text_outline(&o, &segs, &advance))
        defer { machine_print_outline_free(segs) }
        guard n >= 0 else { return nil }
        return (segs.map { Array(UnsafeBufferPointer(start: $0, count: n)) } ?? [], advance)
    }

    static func addOutline(_ ctx: OpaquePointer, _ segs: [machine_path_seg]) {
        cairo_new_path(ctx)
        for s in segs {
            switch Int(s.op) {
            case Int(MACHINE_PATH_MOVE): cairo_move_to(ctx, s.x, s.y)
            case Int(MACHINE_PATH_LINE): cairo_line_to(ctx, s.x, s.y)
            case Int(MACHINE_PATH_CURVE): cairo_curve_to(ctx, s.x1, s.y1, s.x2, s.y2, s.x, s.y)
            default: cairo_close_path(ctx)
            }
        }
    }

    /// A run in the Symbol font: its characters (Greek, signs) as the PDF's
    /// text, its glyphs those the font has for them, or where it has them
    /// only by the Symbol encoding's bytes (Standard Symbols PS, whose cmap
    /// is a symbol font's), the glyphs at those bytes.
    static func symbolRun(_ s: String, bytes: UnsafeBufferPointer<UInt8>, outlined: Bool, size: Double, width: Double,
                          color c: machine_print_color, in ctx: OpaquePointer, spaces: Spaces) {
        guard let font = cairo_get_scaled_font(ctx) else { return }
        func glyphs(_ text: String) -> ([cairo_glyph_t], [cairo_text_cluster_t], cairo_text_cluster_flags_t)? {
            var g: UnsafeMutablePointer<cairo_glyph_t>?
            var ng: Int32 = 0
            var cl: UnsafeMutablePointer<cairo_text_cluster_t>?
            var nc: Int32 = 0
            var flags = cairo_text_cluster_flags_t(0)
            let utf8 = Array(text.utf8)
            let status = utf8.withUnsafeBufferPointer { u in
                u.withMemoryRebound(to: CChar.self) { u8 in
                    cairo_scaled_font_text_to_glyphs(font, 0, 0, u8.baseAddress, Int32(u8.count), &g, &ng, &cl, &nc, &flags)
                }
            }
            defer {
                cairo_glyph_free(g)
                cairo_text_cluster_free(cl)
            }
            guard status == CAIRO_STATUS_SUCCESS, let g else { return nil }
            return (Array(UnsafeBufferPointer(start: g, count: Int(ng))),
                    cl.map { Array(UnsafeBufferPointer(start: $0, count: Int(nc))) } ?? [], flags)
        }
        guard let (found, clusters, flags) = glyphs(s) else { return }
        var run = found
        if run.contains(where: { $0.index == 0 }) {
            // the bytes as Latin-1 characters, which fontconfig finds a
            // symbol cmap's glyphs by (0xF020 to 0xF0FF)
            let latin1 = String(String.UnicodeScalarView(bytes.map { Unicode.Scalar($0 == 0x0D ? 0x20 : $0) }))
            if let (byByte, _, _) = glyphs(latin1), byByte.count == run.count { run = byByte }
        }
        var ext = cairo_text_extents_t()
        cairo_glyph_extents(ctx, run, Int32(run.count), &ext)
        let sx = ext.x_advance > 0 && width > 0 ? width / ext.x_advance : 1
        cairo_scale(ctx, sx, 1)
        let utf8 = Array(s.utf8).map { CChar(bitPattern: $0) }
        if outlined { // as the other fonts' Outline: the text all but unseen, its outlines stroked
            cairo_set_source_rgba(ctx, 0, 0, 0, 0.005)
            cairo_show_text_glyphs(ctx, utf8, Int32(utf8.count), run, Int32(run.count), clusters, Int32(clusters.count), flags)
            cairo_new_path(ctx)
            cairo_glyph_path(ctx, run, Int32(run.count))
            spaces.set(c, in: ctx)
            cairo_set_line_width(ctx, size * 0.03)
            cairo_stroke(ctx)
        } else {
            spaces.set(c, in: ctx)
            cairo_show_text_glyphs(ctx, utf8, Int32(utf8.count), run, Int32(run.count), clusters, Int32(clusters.count), flags)
        }
    }

    static func text(_ op: machine_print_op, in ctx: OpaquePointer, fonts: Fonts, spaces: Spaces) {
        guard op.len > 0, let raw = op.text else { return }
        let bytes = UnsafeBufferPointer(start: raw, count: Int(op.len))
        let fontName = withUnsafeBytes(of: op.font_name) { raw in macRomanText(raw.prefix { $0 != 0 }) }
        let symbol = isSymbolFont(id: op.font_id, name: fontName)
        let s = (symbol ? symbolText(bytes) : macRomanText(bytes)).replacingOccurrences(of: "\r", with: " ")
        var o = op
        var c = machine_print_color()
        machine_print_ink(&o, &c)   // the foreground, or for srcBic the background
        let size = Double(op.size > 0 ? op.size : 12)
        let outlined = op.face & 8 != 0
        cairo_save(ctx)
        defer { cairo_restore(ctx) }
        if op.angle != 0 || op.flip_h || op.flip_v {      // TextBegin's rotation or flip, about its centre
            cairo_translate(ctx, op.rot_h, op.rot_v)
            cairo_rotate(ctx, op.angle * .pi / 180)       // clockwise, with y down
            cairo_scale(ctx, op.flip_h ? -1 : 1, op.flip_v ? -1 : 1)
            cairo_translate(ctx, -op.rot_h, -op.rot_v)
        }
        cairo_save(ctx)
        cairo_translate(ctx, Double(op.h0), Double(op.v0))
        if let (segs, advance) = outline(op) {
            // the font's own outlines (a Type 1 font the Mac has), to the run's width
            let ox = advance > 0 && op.width > 0 ? Double(op.width) / advance : 1
            cairo_scale(ctx, ox, -1)
            addOutline(ctx, segs)
            spaces.set(c, in: ctx)
            if outlined {
                cairo_set_line_width(ctx, size / 30)
                cairo_stroke(ctx)
            } else {
                cairo_fill(ctx)
            }
        } else if let face = fonts.face(op), symbol {
            cairo_set_font_face(ctx, face)
            cairo_set_font_size(ctx, size)
            symbolRun(s, bytes: bytes, outlined: outlined, size: size, width: Double(op.width), color: c,
                      in: ctx, spaces: spaces)
        } else if let face = fonts.face(op) {
            cairo_set_font_face(ctx, face)
            cairo_set_font_size(ctx, size)
            var ext = cairo_text_extents_t()
            cairo_text_extents(ctx, s, &ext)
            let sx = ext.x_advance > 0 && op.width > 0 ? Double(op.width) / ext.x_advance : 1
            cairo_scale(ctx, sx, 1)
            cairo_move_to(ctx, 0, 0)
            if outlined {
                // the text, all but unseen, for finding and copying (cairo has no
                // stroked text mode, and leaves out text it takes to be clear:
                // alpha up to 255/65535); its glyphs' outlines stroked at
                // CoreText's stroke width 3 (3% of the size)
                cairo_set_source_rgba(ctx, 0, 0, 0, 0.005)
                cairo_show_text(ctx, s)
                cairo_move_to(ctx, 0, 0)
                cairo_text_path(ctx, s)
                spaces.set(c, in: ctx)
                cairo_set_line_width(ctx, size * 0.03)
                cairo_stroke(ctx)
            } else {
                spaces.set(c, in: ctx)
                cairo_show_text(ctx, s)
            }
        }
        cairo_restore(ctx)
        if op.face & 4 != 0 {                            // underline, as QuickDraw draws it
            spaces.set(c, in: ctx)
            cairo_rectangle(ctx, Double(op.h0), Double(op.v0) + 1, Double(op.width), 1)
            cairo_fill(ctx)
        }
    }
}
#endif

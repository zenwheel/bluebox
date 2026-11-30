// Native controls for the native appearance: AppKit draws real macOS
// buttons, checkboxes, radio buttons and scroll bars offscreen, and the
// classic control definitions show the pixels in the control's place.

#if canImport(AppKit)
import AppKit
import Toolbox

public enum NativeControls {
    /// A rendered control: its pixels, and for a scroll bar where the knob
    /// and its slot are along the bar (lo, hi pairs; zeros when none).
    private struct Rendered {
        var pixels: [UInt8]
        var knob = (0, 0), slot = (0, 0)
    }

    nonisolated(unsafe) private static var cache: [String: Rendered] = [:]
    private static let lock = NSLock()

    public static func install() {
        machine_set_control_renderer({ rqp, rgba, _ in
            guard let rqp, let rgba else { return false }
            let rq = rqp.pointee
            let key = NativeControls.key(rq)
            NativeControls.lock.lock()
            let cached = NativeControls.cache[key]
            NativeControls.lock.unlock()
            let result: Rendered
            if let cached {
                result = cached
            } else {
                var rendered: Rendered?
                let render = { rendered = MainActor.assumeIsolated { NativeControls.render(rq) } }
                if Thread.isMainThread { render() } else { DispatchQueue.main.sync(execute: render) }
                guard let r = rendered else { return false }
                result = r
                NativeControls.lock.lock()
                if NativeControls.cache.count > 512 { NativeControls.cache.removeAll() }
                NativeControls.cache[key] = r
                NativeControls.lock.unlock()
            }
            guard result.pixels.count == Int(rq.width) * Int(rq.height) * 4 else { return false }
            result.pixels.withUnsafeBytes {
                rgba.update(from: $0.bindMemory(to: UInt8.self).baseAddress!, count: result.pixels.count)
            }
            rqp.pointee.knob_lo = Int32(result.knob.0)
            rqp.pointee.knob_hi = Int32(result.knob.1)
            rqp.pointee.slot_lo = Int32(result.slot.0)
            rqp.pointee.slot_hi = Int32(result.slot.1)
            return true
        }, nil)
    }

    private static func title(_ rq: machine_control_request) -> String {
        withUnsafeBytes(of: rq.title) { String(decoding: $0.prefix { $0 != 0 }, as: UTF8.self) }
    }

    private static func key(_ rq: machine_control_request) -> String {
        "\(rq.kind) \(rq.width)x\(rq.height) p\(rq.pressed) d\(rq.disabled) o\(rq.on) v\(rq.vertical) " +
            "\(Int(rq.position * 1000)) \(Int(rq.proportion * 1000)) \(rq.pressed_part) \(title(rq))"
    }

    /// A push button in a classic button's rectangle.  Classic buttons were
    /// sized for 12-point Chicago with little room at the ends; macOS's push
    /// bezel and 13-point system font are wider, so a 59-pixel Cancel showed
    /// "Canc…".  A title that doesn't fit takes the next smaller control
    /// size, then smaller type, until it does.
    @MainActor public static func pushButton(_ title: String, _ bounds: NSRect) -> NSButton {
        let b = NSButton(title: title, target: nil, action: nil)
        b.bezelStyle = .push
        b.frame = bounds
        func fits() -> Bool { b.cell.map { $0.cellSize.width <= bounds.width } ?? true }
        let sizes: [NSControl.ControlSize] = bounds.height < 18 ? [.small, .mini] : [.regular, .small, .mini]
        for size in sizes {
            b.controlSize = size
            b.font = .systemFont(ofSize: NSFont.systemFontSize(for: size))
            if fits() { return b }
        }
        var points = NSFont.systemFontSize(for: .mini)
        while !fits() && points > 7 {
            points -= 0.5
            b.font = .systemFont(ofSize: points)
        }
        return b
    }

    @MainActor private static func control(_ rq: machine_control_request, _ bounds: NSRect) -> NSView {
        switch Int(rq.kind) {
        case Int(MACHINE_CONTROL_BUTTON):
            let b = pushButton(title(rq), bounds)
            b.isEnabled = !rq.disabled
            b.highlight(rq.pressed)
            return b
        case Int(MACHINE_CONTROL_CHECKBOX), Int(MACHINE_CONTROL_RADIO):
            let b = Int(rq.kind) == Int(MACHINE_CONTROL_RADIO)
                ? NSButton(radioButtonWithTitle: "", target: nil, action: nil)
                : NSButton(checkboxWithTitle: "", target: nil, action: nil)
            b.controlSize = .small
            b.frame = bounds
            b.state = rq.on ? .on : .off
            b.isEnabled = !rq.disabled
            b.highlight(rq.pressed)
            return b
        case Int(MACHINE_CONTROL_POPUP):
            let p = NSPopUpButton(frame: bounds, pullsDown: false)
            p.controlSize = bounds.height < 20 ? .small : .regular
            p.addItem(withTitle: title(rq))
            p.isEnabled = !rq.disabled
            p.highlight(rq.pressed)
            return p
        case Int(MACHINE_CONTROL_EDITFRAME):
            // The bezel alone: the classic text is drawn inside it.
            let t = NSTextField(frame: bounds)
            t.isBezeled = true
            t.bezelStyle = .squareBezel
            t.isEditable = false
            t.drawsBackground = true
            t.backgroundColor = .white
            t.stringValue = ""
            return t
        default:
            let s = NSScroller(frame: bounds)
            s.scrollerStyle = .legacy
            s.controlSize = .regular
            s.isEnabled = !rq.disabled && rq.proportion > 0
            s.knobProportion = rq.proportion > 0 ? CGFloat(rq.proportion) : 1
            s.doubleValue = rq.position
            return s
        }
    }

    @MainActor private static func render(_ rq: machine_control_request) -> Rendered? {
        let w = Int(rq.width), h = Int(rq.height)
        guard w > 0, h > 0 else { return nil }
        let bounds = NSRect(x: 0, y: 0, width: w, height: h)
        let container = NSView(frame: bounds)
        container.appearance = NSAppearance(named: .aqua)
        let view = control(rq, bounds)
        container.addSubview(view)
        var knob = (0, 0), slot = (0, 0)
        if let s = view as? NSScroller, s.isEnabled {
            // Along the bar from its top or left: NSScroller is flipped, so
            // its rects already count down from the top.
            func span(_ r: NSRect) -> (Int, Int) {
                guard rq.vertical else { return (Int(r.minX.rounded()), Int(r.maxX.rounded())) }
                return s.isFlipped ? (Int(r.minY.rounded()), Int(r.maxY.rounded()))
                                   : (Int((bounds.height - r.maxY).rounded()), Int((bounds.height - r.minY).rounded()))
            }
            knob = span(s.rect(for: .knob))
            slot = span(s.rect(for: .knobSlot))
        }
        guard let rep = container.bitmapImageRepForCachingDisplay(in: bounds) else { return nil }
        container.cacheDisplay(in: bounds, to: rep)
        // Into plain RGBA (premultiplied), top row first.
        var pixels = [UInt8](repeating: 0, count: w * h * 4)
        let ok = pixels.withUnsafeMutableBytes { buf -> Bool in
            guard let ctx = CGContext(data: buf.baseAddress, width: w, height: h, bitsPerComponent: 8,
                                      bytesPerRow: w * 4, space: CGColorSpaceCreateDeviceRGB(),
                                      bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue),
                  let image = rep.cgImage else { return false }
            ctx.draw(image, in: CGRect(x: 0, y: 0, width: w, height: h))
            return true
        }
        return ok ? Rendered(pixels: pixels, knob: knob, slot: slot) : nil
    }
}
#endif

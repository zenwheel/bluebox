// The Blue Box Browser's icons and file operations on macOS, shared by its
// windows: a classic file's icon read off the main thread from its bundle
// or its creator's (ClassicIconLookup), a host file's from macOS.  What a
// folder holds and the browser's rules are BrowserListing.swift's, shared
// with Linux's window.

#if canImport(AppKit)
import AppKit
import BlueBoxHost
import ForkStore
import Toolbox
import UniformTypeIdentifiers

/// Icons and the file operations, shared by the browser's windows.
@MainActor final class BrowserCore {
    static let shared = BrowserCore()

    /// The operations (which open the catalog beside Macintosh HD), for
    /// any thread.
    nonisolated static let ops = ClassicFileOps(disk: defaultDisk())
    nonisolated var ops: ClassicFileOps { Self.ops }
    nonisolated let applications = ClassicApplicationIndex(roots: [defaultLibrary(), defaultDisk()])
    lazy var lookup = ClassicIconLookup(applications: applications) { path, meta in
        // Desk accessories, suitcases and other bundle-less files: the
        // System's icons, as the Finder had them.
        meta.resourceFork.withUnsafeBufferPointer {
            fileIcons(fork: ResourceFork(fork: $0.baseAddress, length: $0.count), rsrc: $0.baseAddress, length: $0.count,
                      type: meta.type, flags: meta.flags)
        }
    }
    /// Where operations run, one at a time, off the main thread.
    nonisolated let queue = DispatchQueue(label: "Blue Box Browser operations")
    private var iconCache: [String: NSImage] = [:]
    private var loading: Set<String> = []
    private var waiting: [String: [(NSImage) -> Void]] = [:]

    private init() {}

    private func key(_ item: BrowserItem) -> String { "\(item.path)|\(item.modified.timeIntervalSince1970)|\(item.flags)" }

    /// An item's icon now (a generic one while its own is read), and its
    /// own when it has been read, if that is another.
    func icon(_ item: BrowserItem, ready: @escaping (NSImage) -> Void) -> NSImage {
        if !item.isClassic { return NSWorkspace.shared.icon(forFile: item.path) }
        let k = key(item)
        if let cached = iconCache[k] { return cached }
        waiting[k, default: []].append(ready)
        if loading.insert(k).inserted {
            let lookup = lookup, path = item.path
            let alias = item.isAlias ? ops.aliasTarget(path) : nil
            DispatchQueue.global(qos: .userInitiated).async {
                var icons = lookup.icons(forFileAt: path)
                // An alias shows its original's icon.
                if icons.isEmpty, let alias { icons = lookup.icons(forFileAt: alias) }
                let images = icons
                DispatchQueue.main.async {
                    MainActor.assumeIsolated {
                        let image = images.isEmpty ? (alias.map { NSWorkspace.shared.icon(forFile: $0) } ?? Self.generic(item))
                            : Self.image(images)
                        self.iconCache[k] = image
                        self.loading.remove(k)
                        for f in self.waiting.removeValue(forKey: k) ?? [] { f(image) }
                    }
                }
            }
        }
        return Self.generic(item)
    }

    /// The icon to show before a classic file's own is read, or when it
    /// has none: an application's or a document's.
    static func generic(_ item: BrowserItem) -> NSImage {
        if item.isApplication { return NSWorkspace.shared.icon(for: .application) }
        return NSWorkspace.shared.icon(for: .data)
    }

    /// Classic icons as an image: blown up by whole pixels, so they stay
    /// sharp at the browser's sizes (the 16-pixel one where it is drawn
    /// that small).
    static func image(_ icons: [IconImage]) -> NSImage {
        guard let large = icons.max(by: { $0.size < $1.size }) else { return NSImage() }
        let image = NSImage(size: NSSize(width: large.size, height: large.size))
        for scale in [1, 2, 4, 8, 16] {
            let px = scaled(large, to: large.size * scale)
            guard let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: px.size, pixelsHigh: px.size,
                                             bitsPerSample: 8, samplesPerPixel: 4, hasAlpha: true, isPlanar: false,
                                             colorSpaceName: .deviceRGB, bytesPerRow: px.size * 4, bitsPerPixel: 32),
                  let dst = rep.bitmapData else { continue }
            px.rgba.withUnsafeBufferPointer { dst.update(from: $0.baseAddress!, count: px.rgba.count) }
            rep.size = image.size
            image.addRepresentation(rep)
        }
        return image
    }

    /// Icons read again (a folder changed under them).
    func forget(_ paths: [String]) {
        let set = Set(paths)
        iconCache = iconCache.filter { !set.contains(String($0.key.split(separator: "|").first ?? "")) }
    }
}
#endif

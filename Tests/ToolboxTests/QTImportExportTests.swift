import CCore
import CPU68K
import Foundation
import Testing
import Toolbox

private func le16(_ v: Int) -> [UInt8] { [UInt8(v & 0xFF), UInt8(v >> 8 & 0xFF)] }
private func le32(_ v: UInt32) -> [UInt8] { (0..<4).map { UInt8(v >> (8 * UInt32($0)) & 0xFF) } }

/// An AIFF of 16-bit mono samples at 8000 Hz.
private func aiff(_ samples: [Int16]) -> [UInt8] {
    let rate: [UInt8] = [0x40, 0x0B, 0xFA, 0, 0, 0, 0, 0, 0, 0] // 8000 as an 80-bit extended
    let comm = Array("COMM".utf8) + be32(18) + be16(1) + be32(UInt32(samples.count)) + be16(16) + rate
    let data = samples.flatMap { be16(Int(UInt16(bitPattern: $0))) }
    let ssnd = Array("SSND".utf8) + be32(UInt32(8 + data.count)) + be32(0) + be32(0) + data
    return Array("FORM".utf8) + be32(UInt32(4 + comm.count + ssnd.count)) + Array("AIFF".utf8) + comm + ssnd
}

/// A WAVE of 24-bit mono samples at 8000 Hz (an encoding the importer converts).
private func wave24(_ samples: [Int16]) -> [UInt8] {
    let data = samples.flatMap { s -> [UInt8] in let v = Int(s) << 8; return [UInt8(v & 0xFF), UInt8(v >> 8 & 0xFF), UInt8(v >> 16 & 0xFF)] }
    let fmt = Array("fmt ".utf8) + le32(16) + le16(1) + le16(1) + le32(8000) + le32(24000) + le16(3) + le16(24)
    let d = Array("data".utf8) + le32(UInt32(data.count)) + data
    return Array("RIFF".utf8) + le32(UInt32(4 + fmt.count + d.count)) + Array("WAVE".utf8) + fmt + d
}

/// A Standard MIDI File: middle C then E, a quarter note each at 120 bpm (96 ticks a quarter).
private let midiFile: [UInt8] = {
    let events: [UInt8] = [0x00, 0xC0, 0x00, 0x00, 0x90, 60, 100, 0x60, 0x80, 60, 0, 0x00, 0x90, 64, 90,
                           0x60, 0x80, 64, 0, 0x00, 0xFF, 0x2F, 0x00]
    return Array("MThd".utf8) + be32(6) + be16(0) + be16(1) + be16(96) + Array("MTrk".utf8) + be32(UInt32(events.count))
        + events
}()

private func handle(_ bytes: [UInt8]) -> UInt32 {
    let h = tb_NewHandle(Int32(bytes.count), false, false)
    if !bytes.isEmpty { gput(rd32(h), bytes, UInt32(bytes.count)) }
    return h
}

private func bytes(of h: UInt32) -> [UInt8] {
    let n = Int(tb_GetHandleSize(h))
    var out = [UInt8](repeating: 0, count: n)
    if n > 0 { gget(&out, rd32(h), UInt32(n)) }
    return out
}

nonisolated(unsafe) private var wiredMIDI: [UInt8] = []

/// qtMachine's machine, and the test application's folder.
private func qtMachineDir() -> URL {
    let dir = launchTestApp()
    _ = initToolbox()
    let stack = tb_NewPtr(65536, false, true)
    g_cpu!.pointee.a.7 = stack + 65536 - 16
    g_cpu!.pointee.halted = false
    _ = tb_EnterMovies()
    return dir
}

/// A movie of a host file, through NewMovieFromFile (and so a movie importer).
private func movieOf(_ bytes: [UInt8], named name: String, in dir: URL) throws -> Int32 {
    let path = dir.appendingPathComponent(name).path
    try Data(bytes).write(to: URL(fileURLWithPath: path))
    let spec = tb_NewPtr(Int32(FSSpec_SIZEOF), false, true)
    fm_spec_for_path(path, spec)
    let rn = tb_NewPtr(2, false, true)
    #expect(tb_OpenMovieFile(spec, rn, 1) == 0)
    let mp = tb_NewPtr(4, false, true)
    #expect(tb_NewMovieFromFile(mp, Int16(bitPattern: rd16(rn)), 0, 0, 0, 0) == 0)
    _ = tb_CloseMovieFile(Int16(bitPattern: rd16(rn)))
    return Int32(bitPattern: rd32(mp))
}

/// A movie exported through our 'spit' component of the kind, into a handle.
private func export(_ movie: Int32, _ kind: String, settings: UInt32 = 0) -> [UInt8] {
    let ci = components_open_default(fourCC("spit"), fourCC(kind))
    #expect(ci != 0)
    if settings != 0 { #expect(qtCall("MovieExportSetSettingsFromAtomContainer", [ci, settings]) == 0) }
    let h = tb_NewHandle(0, false, false)
    let r = qtCallErr("MovieExportToHandle", [ci, h, UInt32(bitPattern: movie), 0, 0,
                                              UInt32(bitPattern: tb_GetMovieDuration(movie))])
    #expect(r == 0)
    components_close(ci)
    return bytes(of: h)
}

private func samples16(aiff b: [UInt8]) -> (channels: Int, frames: Int, bits: Int, data: [Int16]) {
    var at = 12, channels = 0, frames = 0, bits = 0
    var data: [Int16] = []
    while at + 8 <= b.count {
        let id = String(decoding: b[at..<at + 4], as: UTF8.self)
        let len = Int(b[at + 4]) << 24 | Int(b[at + 5]) << 16 | Int(b[at + 6]) << 8 | Int(b[at + 7])
        if id == "COMM" {
            channels = Int(b[at + 8]) << 8 | Int(b[at + 9])
            frames = Int(b[at + 10]) << 24 | Int(b[at + 11]) << 16 | Int(b[at + 12]) << 8 | Int(b[at + 13])
            bits = Int(b[at + 14]) << 8 | Int(b[at + 15])
        } else if id == "SSND", bits == 16 {
            var i = at + 16
            while i + 1 < at + 8 + len { data.append(Int16(bitPattern: UInt16(b[i]) << 8 | UInt16(b[i + 1]))); i += 2 }
        }
        at += 8 + len + (len & 1)
    }
    return (channels, frames, bits, data)
}

extension BlueBox {
    @Suite struct QTImportExport {
        let ramp: [Int16] = (0..<4000).map { Int16(($0 % 200) * 300 - 30000) }

        /// The importers and exporters are components programs can find,
        /// with the flags QuickTime gave them.
        @Test func componentsAreRegistered() {
            qtMachine()
            for t in ["AIFF", "WAVE", "Midi", "PICT", "TEXT", "JPEG", "sfil", "PICS", "GIFf"] {
                #expect(components_find_next(0, fourCC("eat "), fourCC(t), 0) != 0, "eat \(t)")
            }
            for t in ["MooV", "AIFF", "WAVE", "ULAW", "sfil", "PICT", "TEXT", "Midi"] {
                #expect(components_find_next(0, fourCC("spit"), fourCC(t), 0) != 0, "spit \(t)")
            }
            let ci = components_open_default(fourCC("eat "), fourCC("WAVE"))
            let out = tb_NewPtr(4, false, true)
            #expect(qtCall("MovieImportGetMIMETypeList", [ci, out]) == 0 && rd32(out) != 0)
            #expect(qtCall("MovieImportGetFileType", [ci, out]) == 0 && rd32(out) == fourCC("WAVE"))
            components_close(ci)
        }

        /// An AIFF file opens as a movie of one sound track, its samples
        /// where the file has them; exported as AIFF they come back the same.
        @Test func aiffImportsInPlaceAndExports() throws {
            let dir = qtMachineDir()
            let movie = try movieOf(aiff(ramp), named: "Ramp.aif", in: dir)
            #expect(movie != 0)
            #expect(tb_GetMovieTrackCount(movie) == 1)
            let t = tb_GetMovieIndTrack(movie, 1)
            let media = tb_GetTrackMedia(t)
            #expect(tb_GetMediaTimeScale(media) == 8000)
            #expect(tb_GetMediaDuration(media) == 4000)
            #expect(tb_GetMovieDuration(movie) * 8000 == 4000 * tb_GetMovieTimeScale(movie))
            let type = tb_NewPtr(4, false, true)
            let ref = tb_NewPtr(4, false, true)
            #expect(tb_GetMediaDataRef(media, 1, ref, type, 0) == 0 && rd32(type) == fourCC("alis"))
            let out = samples16(aiff: export(movie, "AIFF"))
            #expect(out.channels == 1 && out.bits == 16 && out.frames == 4000)
            #expect(out.data == ramp)
        }

        /// A 24-bit WAVE is converted to 16-bit samples of its own; the
        /// sound exporter's settings give 8-bit stereo.
        @Test func waveConvertsAndSettingsApply() throws {
            let dir = qtMachineDir()
            let movie = try movieOf(wave24(ramp), named: "Ramp.wav", in: dir)
            #expect(tb_GetMovieTrackCount(movie) == 1)
            let out = samples16(aiff: export(movie, "AIFF"))
            #expect(out.frames == 4000 && out.data == ramp)
            // 8-bit stereo through the settings atoms
            let c = qt_atoms_new()
            var err: Int16 = 0
            let soun = qt_atoms_insert(c, 0, fourCC("soun"), 1, 0, nil, 0, &err)
            var rate = be32(8000 << 16), size = be16(8), chans = be16(2)
            _ = qt_atoms_insert(c, soun, fourCC("ssrt"), 1, 0, &rate, 4, &err)
            _ = qt_atoms_insert(c, soun, fourCC("ssss"), 1, 0, &size, 2, &err)
            _ = qt_atoms_insert(c, soun, fourCC("sscc"), 1, 0, &chans, 2, &err)
            let wav = export(movie, "WAVE", settings: c)
            #expect(Array(wav[0..<4]) == Array("RIFF".utf8))
            #expect(wav[22] == 2 && wav[34] == 8) // channels, bits
            #expect(wav.count == 44 + 8000)
        }

        /// A MIDI file becomes a music track of its notes; exported, the
        /// notes come back as a MIDI file.
        @Test func midiImportsAsMusicAndExports() throws {
            let dir = qtMachineDir()
            let movie = try movieOf(midiFile, named: "Tune.mid", in: dir)
            #expect(tb_GetMovieTrackCount(movie) == 1)
            let t = tb_GetMovieIndTrack(movie, 1)
            let media = tb_GetTrackMedia(t)
            let mtype = tb_NewPtr(4, false, true)
            tb_GetMediaHandlerDescription(media, mtype, 0, 0)
            #expect(rd32(mtype) == fourCC("musi"))
            // two quarters at 120 bpm: a second, in 600ths
            #expect(abs(tb_GetMediaDuration(media) - 601) <= 1)
            let smf = export(movie, "Midi")
            #expect(Array(smf[0..<4]) == Array("MThd".utf8))
            var notes: [UInt8] = []
            for i in 22..<smf.count - 2 where smf[i] & 0xF0 == 0x90 && smf[i + 2] > 0 { notes.append(smf[i + 1]) }
            #expect(notes == [60, 64])
        }

        /// Text imported from a handle: a sample a line, two seconds each;
        /// QTtext's time stamps place them; the text exporter gives it back.
        @Test func textImportsAndExports() {
            qtMachine()
            let movie = tb_NewMovie(0)
            let ci = components_open_default(fourCC("eat "), fourCC("TEXT"))
            let out = tb_NewPtr(12, false, true)
            let h = handle(Array("Hello\rWorld".utf8))
            #expect(qtCall("MovieImportHandle", [ci, h, UInt32(bitPattern: movie), 0, out, 0, out + 4, 0, out + 8]) == 0)
            #expect(rd32(out) != 0)
            #expect(tb_GetMovieDuration(movie) == 2400)
            #expect(String(decoding: export(movie, "TEXT"), as: UTF8.self) == "Hello\rWorld\r")
            let timed = tb_NewMovie(0)
            let q = handle(Array("{QTtext}{timeScale:10}\r[00:00:00.0]\rOne\r[00:00:01.5]\rTwo\r[00:00:03.0]\r".utf8))
            #expect(qtCall("MovieImportHandle", [ci, q, UInt32(bitPattern: timed), 0, out, 0, out + 4, 0, out + 8]) == 0)
            let media = tb_GetTrackMedia(tb_GetMovieIndTrack(timed, 1))
            #expect(tb_GetMediaTimeScale(media) == 10)
            #expect(tb_GetMediaDuration(media) == 30)
            #expect(String(decoding: export(timed, "TEXT"), as: UTF8.self) == "One\rTwo\r")
            components_close(ci)
        }

        /// A picture pasted into a movie becomes a frame of a video track;
        /// the PICT exporter draws the same picture back.
        @Test func pictureImportsAsAFrame() {
            qtMachine()
            let gw = tb_NewPtr(4, false, true)
            let r = tb_NewPtr(8, false, true)
            wr16(r + 4, 10); wr16(r + 6, 16)
            #expect(tb_NewGWorld(gw, 32, r, 0, 0, 0) == 0)
            tb_SetGWorld(rd32(gw), 0)
            let pic = tb_OpenPicture(r)
            tb_EraseRect(r)
            let red = tb_NewPtr(6, false, true)
            wr16(red, 0xFFFF)
            tb_RGBForeColor(red)
            let half = tb_NewPtr(8, false, true)
            wr16(half + 4, 10); wr16(half + 6, 8)
            tb_PaintRect(half)
            tb_ClosePicture()
            let movie = tb_NewMovie(0)
            #expect(tb_PasteHandleIntoMovie(Int32(bitPattern: pic), Int32(bitPattern: fourCC("PICT")), movie, 0, 0) == 0)
            #expect(tb_GetMovieTrackCount(movie) == 1)
            let back = export(movie, "PICT")
            #expect(back.count > 10)
            let ph = handle(back)
            tb_SetGWorld(rd32(gw), 0)
            let fg = tb_NewPtr(6, false, true)
            tb_RGBForeColor(fg)
            tb_EraseRect(r)
            tb_DrawPicture(ph, r)
            let c = tb_NewPtr(6, false, true)
            tb_GetCPixel(2, 5, c)
            #expect(rd16(c) == 0xFFFF && rd16(c + 2) == 0 && rd16(c + 4) == 0)
            tb_GetCPixel(12, 5, c)
            #expect(rd16(c) == 0xFFFF && rd16(c + 2) == 0xFFFF && rd16(c + 4) == 0xFFFF)
            tb_DisposeGWorld(rd32(gw))
        }

        /// A movie exported as a QuickTime movie is self-contained: the
        /// bytes open as a movie of the same length.
        @Test func movieExportIsSelfContained() throws {
            let dir = qtMachineDir()
            let movie = try movieOf(aiff(ramp), named: "Ramp.aif", in: dir)
            let flat = export(movie, "MooV")
            #expect(flat.count > 8000)
            let again = try movieOf(flat, named: "Flat.mov", in: dir)
            #expect(tb_GetMovieDuration(again) == tb_GetMovieDuration(movie))
            #expect(samples16(aiff: export(again, "AIFF")).data == ramp)
        }
    }
}

extension BlueBox {
    @Suite struct QTSpriteToolbox {
        func gworld(_ w: Int, _ h: Int) -> UInt32 {
            let gw = tb_NewPtr(4, false, true)
            let r = tb_NewPtr(8, false, true)
            wr16(r + 4, UInt16(h)); wr16(r + 6, UInt16(w))
            #expect(tb_NewGWorld(gw, 32, r, 0, 0, 0) == 0)
            return rd32(gw)
        }

        func pixel(_ port: UInt32, _ h: Int16, _ v: Int16) -> UInt32 {
            let saved = tb_NewPtr(8, false, true)
            tb_GetGWorld(saved, saved + 4)
            tb_SetGWorld(port, 0)
            let c = tb_NewPtr(6, false, true)
            tb_GetCPixel(h, v, c)
            tb_SetGWorld(rd32(saved), rd32(saved + 4))
            return UInt32(rd16(c) >> 8) << 16 | UInt32(rd16(c + 2) >> 8) << 8 | UInt32(rd16(c + 4) >> 8)
        }

        /// A 4x4 red image as a raw 32-bit ImageDescription and its data.
        func redImage() -> (UInt32, UInt32) {
            let idh = tb_NewHandle(86, false, true)
            let d = rd32(idh)
            wr32(d, 86); wr32(d + 4, fourCC("raw "))
            wr16(d + 32, 4); wr16(d + 34, 4)
            wr32(d + 36, 72 << 16); wr32(d + 40, 72 << 16)
            wr32(d + 44, 64); wr16(d + 48, 1); wr16(d + 82, 32); wr16(d + 84, 0xFFFF)
            let data = tb_NewPtr(64, false, true)
            for i in 0..<16 { wr32(data + UInt32(i * 4), 0xFFFF_0000) }
            return (idh, data)
        }

        /// Sprites composited over the background colour and copied to the
        /// destination when the world is idled; moved, hidden and hit tested.
        @Test func spritesDrawMoveAndHit() {
            qtMachine()
            let dest = gworld(32, 32), layer = gworld(32, 32)
            let blue = tb_NewPtr(6, false, true)
            wr16(blue + 4, 0xFFFF)
            let out = tb_NewPtr(4, false, true)
            #expect(tb_NewSpriteWorld(out, Int32(bitPattern: dest), Int32(bitPattern: layer), blue, 0) == 0)
            let world = Int32(bitPattern: rd32(out))
            let (idh, data) = redImage()
            let m = tb_NewPtr(36, false, true)
            wr32(m, 0x10000); wr32(m + 16, 0x10000); wr32(m + 24, 8 << 16); wr32(m + 28, 10 << 16); wr32(m + 32, 0x4000_0000)
            #expect(tb_NewSprite(out, world, Int32(bitPattern: idh), Int32(bitPattern: data), m, 1, 0) == 0)
            let sprite = Int32(bitPattern: rd32(out))
            let flags = tb_NewPtr(4, false, true)
            #expect(tb_SpriteWorldIdle(world, 0, flags) == 0 && rd32(flags) & 1 == 1)
            #expect(pixel(dest, 9, 11) == 0xFF0000)
            #expect(pixel(dest, 2, 2) == 0x0000FF)
            // nothing changed: nothing drawn
            #expect(tb_SpriteWorldIdle(world, 0, flags) == 0 && rd32(flags) == 0)
            // hit tests: on the sprite, beside it
            let hit = tb_NewPtr(4, false, true)
            #expect(tb_SpriteWorldHitTest(world, 1, 11 << 16 | 9, hit) == 0 && rd32(hit) == UInt32(bitPattern: sprite))
            #expect(tb_SpriteWorldHitTest(world, 1, 2 << 16 | 2, hit) == 0 && rd32(hit) == 0)
            // moved, then hidden
            wr32(m + 24, 20 << 16)
            #expect(tb_SetSpriteProperty(sprite, 1, m) == 0)
            #expect(tb_SpriteWorldIdle(world, 0, flags) == 0)
            #expect(pixel(dest, 9, 11) == 0x0000FF && pixel(dest, 21, 11) == 0xFF0000)
            #expect(tb_SetSpriteProperty(sprite, 4, 0) == 0)
            let vis = tb_NewPtr(2, false, true)
            #expect(tb_GetSpriteProperty(sprite, 4, vis) == 0 && rd8(vis) == 0)
            #expect(tb_SpriteWorldIdle(world, 0, flags) == 0)
            #expect(pixel(dest, 21, 11) == 0x0000FF)
            #expect(tb_SetSpriteProperty(sprite, 99, 0) == -2065)
            tb_DisposeSprite(sprite)
            tb_DisposeSpriteWorld(world)
        }
    }
}

extension BlueBox {
    @Suite struct QTTweens {
        /// A Fixed tween and a rectangle tween half way, into a handle and a
        /// pointer; a change since the last call when asked; tweener components.
        @Test func tweensInterpolate() {
            qtMachine()
            let c = qt_atoms_new()
            var err: Int16 = 0
            func ins(_ parent: UInt32, _ type: String, _ data: [UInt8]) -> UInt32 {
                var d = data
                return qt_atoms_insert(c, parent, fourCC(type), 1, 0, &d, UInt32(d.count), &err)
            }
            let tw = qt_atoms_insert(c, 0, fourCC("twen"), 1, 0, nil, 0, &err)
            _ = ins(tw, "twnt", be32(3))
            _ = ins(tw, "data", be32(0) + be32(10 << 16))
            _ = ins(tw, "twdu", be32(100))
            let out = tb_NewPtr(4, false, true)
            #expect(tb_QTNewTween(out, Int32(bitPattern: c), Int32(bitPattern: tw), 1000) == 0)
            let tween = Int32(bitPattern: rd32(out))
            let h = tb_NewHandle(0, false, false)
            #expect(tb_QTDoTween(tween, 50, Int32(bitPattern: h), out, 0, 0) == 0)
            #expect(rd32(out) == 4 && rd32(rd32(h)) == 5 << 16)
            #expect(tb_QTDoTween(tween, 500, Int32(bitPattern: h), out, 0, 0) == 0 && rd32(rd32(h)) == 10 << 16)
            #expect(tb_QTDisposeTween(tween) == 0)
            // a rectangle, into a pointer
            let r = qt_atoms_insert(c, 0, fourCC("twen"), 2, 0, nil, 0, &err)
            var t5 = be32(5), rects = be16(0) + be16(0) + be16(10) + be16(20) + be16(10) + be16(20) + be16(30) + be16(60)
            _ = qt_atoms_insert(c, r, fourCC("twnt"), 1, 0, &t5, 4, &err)
            _ = qt_atoms_insert(c, r, fourCC("data"), 1, 0, &rects, 16, &err)
            #expect(tb_QTNewTween(out, Int32(bitPattern: c), Int32(bitPattern: r), 100) == 0)
            let rt = Int32(bitPattern: rd32(out))
            let p = tb_NewPtr(8, false, true)
            #expect(tb_QTDoTweenPtr(rt, 20, Int32(bitPattern: p), 8) == 0)
            #expect(rd16(p) == 2 && rd16(p + 2) == 4 && rd16(p + 4) == 14 && rd16(p + 6) == 28)
            // the Fixed tweener component, through a TweenRecord with no data proc
            let tc = components_open_default(fourCC("twen"), 3)
            #expect(tc != 0)
            #expect(qtCall("TweenerInitialize", [tc, c, tw, 0]) == 0)
            components_close(tc)
            // a type no tweener has
            let q = qt_atoms_insert(c, 0, fourCC("twen"), 3, 0, nil, 0, &err)
            var t3 = be32(fourCC("zzzz"))
            _ = qt_atoms_insert(c, q, fourCC("twnt"), 1, 0, &t3, 4, &err)
            #expect(tb_QTNewTween(out, Int32(bitPattern: c), Int32(bitPattern: q), 100) == -2053)
        }

        private func fx(_ v: Double) -> [UInt8] { be32(UInt32(bitPattern: Int32(v * 65536))) }
        private func fl(_ v: Float) -> [UInt8] { be32(v.bitPattern) }
        private func fixed(_ p: UInt32) -> Double { Double(Int32(bitPattern: rd32(p))) / 65536 }
        private func float(_ p: UInt32) -> Float { Float(bitPattern: rd32(p)) }

        /// A tween of a type, its data, at a time of 100: its value in a handle.
        private func tween(_ type: UInt32, _ data: [UInt8], at time: Int32, extra: ((UInt32, UInt32) -> Void)? = nil)
            -> UInt32? {
            let c = qt_atoms_new()
            var err: Int16 = 0
            var d = data, t = be32(type)
            let tw = qt_atoms_insert(c, 0, fourCC("twen"), 1, 0, nil, 0, &err)
            _ = qt_atoms_insert(c, tw, fourCC("twnt"), 1, 0, &t, 4, &err)
            if !d.isEmpty { _ = qt_atoms_insert(c, tw, fourCC("data"), 1, 0, &d, UInt32(d.count), &err) }
            extra?(c, tw)
            let out = tb_NewPtr(4, false, true)
            guard tb_QTNewTween(out, Int32(bitPattern: c), Int32(bitPattern: tw), 100) == 0 else { return nil }
            let h = tb_NewHandle(0, false, false)
            let r = tb_QTDoTween(Int32(bitPattern: rd32(out)), time, Int32(bitPattern: h), out, 0, 0)
            return r == 0 ? rd32(h) : nil
        }

        /// A GX path: one contour of points, those given off the curve.
        private func path(_ pts: [(Double, Double)], off: Set<Int> = []) -> [UInt8] {
            var bits = [UInt8](repeating: 0, count: 4)
            for i in off { bits[i / 8] |= UInt8(0x80 >> (i % 8)) }
            return be32(1) + be32(UInt32(pts.count)) + bits + pts.flatMap { fx($0.0) + fx($0.1) }
        }

        /// Path tweens: a point and matrices along a GX path's length, and
        /// y for x; polygons as perspective matrices; QuickDraw 3D's
        /// transforms as 4x4 matrices; an atom list; non-linear time.
        @Test func pathsPolygonsThreeDAndLists() throws {
            qtMachine()
            // a curve from (0, 0) through the control (50, 100) to (100, 0): half way along is (50, 50)
            let curve = path([(0, 0), (50, 100), (100, 0)], off: [1])
            let p = try #require(tween(fourCC("gxfp"), curve, at: 50))
            #expect(abs(fixed(p) - 50) < 0.5 && abs(fixed(p + 4) - 50) < 0.5)
            let m = try #require(tween(fourCC("gxmr"), curve, at: 50))
            #expect(abs(fixed(m) - 1) < 0.01 && abs(fixed(m + 4)) < 0.02) // level at the top of the curve
            #expect(abs(fixed(m + 24) - 50) < 0.5 && abs(fixed(m + 28) - 50) < 0.5)
            let r = try #require(tween(fourCC("gxpr"), path([(0, 0), (0, 10)]), at: 30)) // straight down: 90 degrees
            #expect(abs(fixed(r)) < 0.01 && abs(fixed(r + 4) - 1) < 0.01 && fixed(r + 24) == 0)
            let t = try #require(tween(fourCC("gxmt"), path([(0, 0), (40, 0)]), at: 25))
            #expect(fixed(t) == 1 && fixed(t + 24) == 10)
            let y = try #require(tween(fourCC("gxxy"), path([(0, 0), (100, 200)]), at: 25))
            #expect(abs(fixed(y) - 50) < 0.01)
            // a 10-square to itself and to a 20-square: half way, scaled by 1.5
            let sq = { (s: Double) -> [UInt8] in be32(4) + [(0, 0), (s, 0), (s, s), (0, s)].flatMap { self.fx($0.0) + self.fx($0.1) } }
            let pm = try #require(tween(fourCC("poly"), sq(10) + sq(10) + sq(20), at: 50))
            #expect(abs(fixed(pm) - 1.5) < 0.01 && abs(fixed(pm + 16) - 1.5) < 0.01 && abs(fixed(pm + 24)) < 0.01)
            // QuickDraw 3D: a translation half way, a quaternion a quarter turn about z half way (45 degrees)
            let tr = try #require(tween(fourCC("3tra"), fl(0) + fl(0) + fl(0) + fl(10) + fl(20) + fl(30), at: 50))
            #expect(float(tr + 48) == 5 && float(tr + 52) == 10 && float(tr + 56) == 15 && float(tr) == 1)
            let s = Float(0.5).squareRoot()
            let qu = try #require(tween(fourCC("3qua"), fl(1) + fl(0) + fl(0) + fl(0) + fl(s) + fl(0) + fl(0) + fl(s), at: 50))
            #expect(abs(float(qu) - s) < 0.001 && abs(float(qu + 4) - s) < 0.001)
            let ro = try #require(tween(fourCC("3rot"), be32(2) + fl(0) + be32(2) + fl(.pi), at: 50)) // about z
            #expect(abs(float(ro)) < 0.001 && abs(float(ro + 4) - 1) < 0.001)
            let cam = try #require(tween(fourCC("3cam"), (0..<17).flatMap { _ in fl(0) } + (0..<17).flatMap { fl(Float($0)) }, at: 50))
            #expect(float(cam + 64) == 8)
            // an atom list: three elements, the second half way
            let el = try #require(tween(fourCC("atom"), [], at: 50) { c, tw in
                var err: Int16 = 0
                let d = qt_atoms_insert(c, tw, fourCC("data"), 1, 0, nil, 0, &err)
                for (i, v) in ["one", "two", "six"].enumerated() {
                    var b = Array(v.utf8)
                    _ = qt_atoms_insert(c, d, fourCC("elem"), UInt32(i + 1), 0, &b, 3, &err)
                }
            })
            #expect(rd8(el) == UInt8(ascii: "t") && rd8(el + 1) == UInt8(ascii: "w"))
            // a Fixed tween 0 to 100 bent by an interpolation path: flat to the middle, then up
            let bent = { (at: Int32) in self.tween(3, self.fx(0) + self.fx(100), at: at) { c, tw in
                var err: Int16 = 0
                var id = be32(7), ty = be32(fourCC("gxxy")), d = self.path([(0, 0), (50, 0), (100, 100)])
                _ = qt_atoms_insert(c, tw, fourCC("intr"), 1, 0, &id, 4, &err)
                let it = qt_atoms_insert(c, 0, fourCC("twen"), 7, 0, nil, 0, &err)
                _ = qt_atoms_insert(c, it, fourCC("twnt"), 1, 0, &ty, 4, &err)
                _ = qt_atoms_insert(c, it, fourCC("data"), 1, 0, &d, UInt32(d.count), &err)
            } }
            #expect(abs(fixed(try #require(bent(40)))) < 0.01)
            #expect(abs(fixed(try #require(bent(75))) - 50) < 0.01)
            // a path tweener component through TweenerDoTween
            #expect(components_open_default(fourCC("twen"), fourCC("gxfp")) != 0)
        }
    }
}

extension BlueBox {
    @Suite struct QTMovieControl {
        func box(_ t: Int, _ l: Int, _ b: Int, _ r: Int) -> UInt32 {
            let p = tb_NewPtr(8, false, true)
            wr16(p, UInt16(t)); wr16(p + 2, UInt16(l)); wr16(p + 4, UInt16(b)); wr16(p + 6, UInt16(r))
            return p
        }
        func title(_ s: String) -> UInt32 {
            let p = tb_NewPtr(256, false, true)
            wr8(p, UInt8(s.utf8.count))
            for (i, c) in s.utf8.enumerated() { wr8(p + 1 + UInt32(i), c) }
            return p
        }
        /// CreateMovieControl: a control in the window holding a movie
        /// controller, which GetControlData gives with its movie.
        @Test func movieControlHoldsAController() throws {
            let dir = qtMachineDir()
            let ramp: [Int16] = (0..<800).map { Int16($0) }
            let movie = try movieOf(aiff(ramp), named: "Ctl.aif", in: dir)
            let w = tb_NewCWindow(0, box(40, 40, 240, 340), title("Movie"), 1, 0, 0xFFFF_FFFF, 0, 0)
            let r = box(10, 10, 60, 210)
            let out = tb_NewPtr(4, false, true)
            #expect(tb_CreateMovieControl(Int32(bitPattern: w), r, movie, 1 << 2, out) == 0)
            let ch = rd32(out)
            #expect(ch != 0)
            let buf = tb_NewPtr(8, false, true)
            #expect(tb_GetControlData(ch, 0, Int32(bitPattern: fourCC("mc  ")), 4, buf, buf + 4) == 0)
            let mc = rd32(buf)
            #expect(mc != 0 && rd32(buf + 4) == 4)
            #expect(tb_GetControlData(ch, 0, Int32(bitPattern: fourCC("moov")), 4, buf, 0) == 0)
            #expect(rd32(buf) == UInt32(bitPattern: movie))
            #expect(tb_GetControlData(ch, 0, Int32(bitPattern: fourCC("manu")), 1, buf, 0) == 0 && rd8(buf) == 0)
            #expect(qtCall("MCGetControllerPort", [mc]) == w)
            tb_DrawControls(w)
        }

        /// ShowMovieInformation's dialog, dismissed by a filter procedure
        /// that answers OK at once.
        @Test func movieInformationShowsAndCloses() throws {
            let dir = qtMachineDir()
            let movie = try movieOf(aiff((0..<800).map { Int16($0) }), named: "Info.aif", in: dir)
            // pascal Boolean filter(dialog, event, short *item): *item = 1; return true
            let words: [UInt16] = [0x206F, 0x0004, 0x30BC, 0x0001, 0x1F7C, 0x0001, 0x0010, 0x205F, 0x4FEF, 0x000C, 0x4ED0]
            let f = tb_NewPtr(Int32(words.count * 2), false, false)
            for (i, w) in words.enumerated() { wr16(f + UInt32(i * 2), w) }
            tb_ShowMovieInformation(movie, Int32(bitPattern: f), 0)
            #expect(tb_GetMoviesError() == 0)
        }
    }
}

extension BlueBox {
    @Suite struct QTGestalt {
        /// QuickTime 4.1.2, with QuickTime VR and streaming.
        @Test func quickTimeVersions() {
            qtMachine()
            var v: Int32 = 0
            #expect(tb_Gestalt(Int32(bitPattern: fourCC("qtim")), &v) == 0 && UInt32(bitPattern: v) == 0x0412_8000)
            #expect(tb_Gestalt(Int32(bitPattern: fourCC("qtvr")), &v) == 0 && v & 0x7 == 0x7)
            #expect(tb_Gestalt(Int32(bitPattern: fourCC("qtst")), &v) == 0 && v >> 16 == 0x0412)
        }
    }
}

extension BlueBox {
    @Suite struct QTWiredController {
        private func qa(_ type: String, _ id: Int, _ kids: [[UInt8]]? = nil, data: [UInt8] = []) -> [UInt8] {
            let body = kids?.flatMap { $0 } ?? data
            return be32(UInt32(20 + body.count)) + Array(type.utf8) + be32(UInt32(id)) + be16(0) + be16(kids?.count ?? 0)
                + be32(0) + body
        }
        private func action(_ which: Int, _ parms: [[UInt8]]) -> [UInt8] {
            qa("actn", 1, [qa("whic", 1, data: be32(UInt32(which)))] + parms.enumerated().map { qa("parm", $0.offset + 1, data: $0.element) })
        }
        private func execute(_ movie: Int32, _ a: [UInt8]) {
            let bytes = [UInt8](repeating: 0, count: 12) + qa("sean", 1, [a])
            var vars = [Float](repeating: 0, count: 4), ids = [UInt32](repeating: 0, count: 4)
            var n: Int32 = 0
            _ = qt_wired_execute(qt_movie_model(UInt32(bitPattern: movie)), UInt32(bitPattern: movie), nil, 0, bytes,
                                 UInt32(bytes.count), 32, &vars, &ids, &n, 4)
        }

        /// GoToURL: a movie beside this one takes its place in the
        /// controller; a URL on the network is never fetched (and with no
        /// host handler in the tests, goes nowhere).
        @Test func goToURLOpensALocalMovie() throws {
            let dir = qtMachineDir()
            let first = try movieOf(aiff((0..<800).map { Int16($0) }), named: "First.aif", in: dir)
            let second = try movieOf(aiff((0..<1600).map { Int16($0) }), named: "Second.aif", in: dir)
            let flat = export(second, "MooV")
            try Data(flat).write(to: dir.appendingPathComponent("Next Movie.mov"))
            let rect = tb_NewPtr(8, false, true)
            wr16(rect + 4, 40); wr16(rect + 6, 40)
            let mc = tb_NewMovieController(UInt32(bitPattern: first), rect, 0)
            #expect(mc != 0)
            #expect(qtCall("MCGetIndMovie", [mc, 0]) == UInt32(bitPattern: first))
            #expect(!qt_movie_go_to_url(UInt32(bitPattern: first), "<http://example.invalid/movie.mov> T<myself>"))
            execute(first, action(6146, [Array("<Next%20Movie.mov> T<myself>".utf8) + [0]]))
            let now = Int32(bitPattern: qtCall("MCGetIndMovie", [mc, 0]))
            #expect(now != first && now != 0)
            #expect(tb_GetMovieDuration(now) == tb_GetMovieDuration(second))
        }

        /// Music actions play on the movie's synthesizer; a script the
        /// program doesn't take that's AppleScript runs here.
        @Test func musicNotesAndScripts() throws {
            let dir = qtMachineDir()
            let movie = try movieOf(aiff([0, 1, 2, 3]), named: "Tune.aif", in: dir)
            wiredMIDI = []
            machine_set_midi_handler({ _, events, n, _ in
                for i in 0..<Int(n) { let e = events![i]; wiredMIDI += [e.status, e.data1, e.data2] }
            }, nil)
            defer { machine_set_midi_handler(nil, nil) }
            execute(movie, action(5120, [be32(1), be32(1), be32(0), be32(60), be32(100), be32(30)]))
            #expect(Array(wiredMIDI.prefix(6)) == [0x90, 60, 100, 0x80, 60, 0])
            wiredMIDI = []
            execute(movie, action(5121, [be32(1), be32(2), be32(0), be32(7), be32(100 << 8)]))
            #expect(wiredMIDI.first == 0xB1)
            // AppleScript: a script that sets a property is compiled and run
            execute(movie, action(6158, [be32(32), Array("set x to 3 + 4".utf8) + [0], [0]]))
        }
    }
}

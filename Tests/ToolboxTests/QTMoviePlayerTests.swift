import CCore
import CPU68K
import Foundation
import ForkStore
import Testing
import Toolbox

/// A 2x2 'raw ' image description at 32 bits, and four pixels of a colour.
private func rawImage() -> (desc: UInt32, data: (UInt8, UInt8, UInt8) -> UInt32) {
    let d = cat(be32(86), Array("raw ".utf8), [0, 0, 0, 0, 0, 0], be16(0), [UInt8](repeating: 0, count: 16),
                be16(2), be16(2), be32(72 << 16), be32(72 << 16), be32(0), be16(1),
                [UInt8](repeating: 0, count: 32), be16(32), be16(0xFFFF))
    let h = tb_NewHandle(Int32(d.count), false, false)
    gput(rd32(h), d, UInt32(d.count))
    return (h, { r, g, b in
        let p = tb_NewHandle(16, false, false)
        var px: [UInt8] = []
        for _ in 0..<4 { px += [255, r, g, b] }
        gput(rd32(p), px, 16)
        return p
    })
}

/// A two-frame video track (red, then blue, a second each) in movie.
private func addVideo(_ movie: UInt32) {
    let M = Int32(bitPattern: movie)
    let track = tb_NewMovieTrack(M, 2 << 16, 2 << 16, 0)
    let media = tb_NewTrackMedia(track, Int32(bitPattern: fourCC("vide")), 600, 0, 0)
    #expect(tb_BeginMediaEdits(media) == 0)
    let img = rawImage()
    for c in [(UInt8(255), UInt8(0), UInt8(0)), (0, 0, 255)] {
        #expect(tb_AddMediaSample(media, Int32(bitPattern: img.data(c.0, c.1, c.2)), 0, 16, 600,
                                  Int32(bitPattern: img.desc), 1, 0, 0) == 0)
    }
    #expect(tb_EndMediaEdits(media) == 0)
    #expect(tb_InsertMediaIntoTrack(track, 0, 0, tb_GetMediaDuration(media), 0x10000) == 0)
}

/// A movie file of our own in dir: its description a 'moov' resource
/// (CreateMovieFile and AddMovieResource), or flattened into the data fork.
private func movieFile(_ dir: URL, _ name: String, flattened: Bool) -> UInt32 {
    let path = dir.appendingPathComponent(name).path
    let spec = tb_NewPtr(Int32(FSSpec_SIZEOF), false, true)
    fm_spec_for_path(path, spec)
    if flattened {
        let movie = UInt32(bitPattern: tb_NewMovie(0))
        addVideo(movie)
        let flat = tb_FlattenMovieData(Int32(bitPattern: movie), 1, spec, Int32(bitPattern: fourCC("TVOD")), 0,
                                       Int32(bitPattern: 0x8000_0000))
        #expect(flat != 0)
        tb_DisposeMovie(UInt32(bitPattern: flat))
        tb_DisposeMovie(movie)
    } else {
        let out = tb_NewPtr(8, false, true)
        #expect(tb_CreateMovieFile(spec, Int32(bitPattern: fourCC("TVOD")), 0, Int32(bitPattern: 0x8000_0000),
                                   out, out + 4) == 0)
        let rn = Int16(bitPattern: rd16(out)), movie = rd32(out + 4)
        addVideo(movie)
        let id = tb_NewPtr(2, false, true)
        #expect(tb_AddMovieResource(Int32(bitPattern: movie), rn, id, 0) == 0)
        #expect(tb_CloseMovieFile(rn) == 0)
        tb_DisposeMovie(movie)
    }
    return spec
}

/// The movie's user data text of a kind ('©inf'), or "".
private func info(_ movie: Int32) -> String {
    let got = tb_NewHandle(0, false, false)
    guard tb_GetUserDataText(tb_GetMovieUserData(movie), Int32(bitPattern: got), Int32(bitPattern: 0xA969_6E66), 1, 0) == 0
    else { return "" }
    return String(decoding: (0..<Int(tb_GetHandleSize(got))).map { rd8(rd32(got) + UInt32($0)) }, as: UTF8.self)
}

private func setInfo(_ movie: Int32, _ text: String) {
    let h = tb_NewHandle(Int32(text.utf8.count), false, false)
    gput(rd32(h), Array(text.utf8), UInt32(text.utf8.count))
    #expect(tb_AddUserDataText(tb_GetMovieUserData(movie), Int32(bitPattern: h), Int32(bitPattern: 0xA969_6E66), 1, 0) == 0)
}

extension BlueBox {
    /// What Apple's MoviePlayer 2.5 (Mac OS 8.1's) asks of QuickTime: a
    /// movie file opened as QuickTime opened it and saved back into it;
    /// Export's dialog; a new movie given what is pasted into it; the
    /// standard controller's speaker, step buttons and keys.
    @Suite(.serialized) struct QTMoviePlayer {
        nonisolated(unsafe) static var answer = ""
        nonisolated(unsafe) static var asked: machine_file_request?

        /// OpenMovieFile gives a movie with a 'moov' resource its resource
        /// file, which UpdateMovieResource saves the movie into (MoviePlayer's
        /// Save said "an invalid file reference number" with the data fork's).
        @Test func savedIntoItsResourceFile() {
            let dir = launchTestApp()
            _ = initToolbox()
            _ = tb_EnterMovies()
            let spec = movieFile(dir, "Res", flattened: false)
            let rn = tb_NewPtr(2, false, true), mp = tb_NewPtr(4, false, true), id = tb_NewPtr(2, false, true)
            #expect(tb_OpenMovieFile(spec, rn, 3) == 0)
            let ref = Int16(bitPattern: rd16(rn))
            #expect(tb_NewMovieFromFile(mp, ref, id, 0, 0, 0) == 0)
            #expect(Int16(bitPattern: rd16(id)) > 0)
            let movie = Int32(bitPattern: rd32(mp))
            // the reference number is a resource file's
            let saved = tb_CurResFile()
            tb_UseResFile(ref)
            #expect(tb_CurResFile() == ref)
            tb_UseResFile(saved)
            setInfo(movie, "saved")
            #expect(tb_UpdateMovieResource(movie, ref, Int16(bitPattern: rd16(id)), 0) == 0)
            #expect(tb_CloseMovieFile(ref) == 0)
            tb_DisposeMovie(UInt32(bitPattern: movie))
            #expect(tb_OpenMovieFile(spec, rn, 1) == 0)
            #expect(tb_NewMovieFromFile(mp, Int16(bitPattern: rd16(rn)), 0, 0, 0, 0) == 0)
            _ = tb_CloseMovieFile(Int16(bitPattern: rd16(rn)))
            #expect(info(Int32(bitPattern: rd32(mp))) == "saved")
            #expect(tb_GetMovieDuration(Int32(bitPattern: rd32(mp))) == 1200)
            tb_DisposeMovie(rd32(mp))
        }

        /// A flattened movie's resource ID is movieInDataForkResID (-1), and
        /// UpdateMovieResource with it writes the description into the data
        /// fork again: in the old one's place when it fits, else at the end.
        @Test func aFlattenedMovieIsSavedInItsDataFork() throws {
            let dir = launchTestApp()
            _ = initToolbox()
            _ = tb_EnterMovies()
            let spec = movieFile(dir, "Flat", flattened: true)
            let path = dir.appendingPathComponent("Flat").path
            for text in ["a", String(repeating: "longer ", count: 40)] {
                let rn = tb_NewPtr(2, false, true), mp = tb_NewPtr(4, false, true), id = tb_NewPtr(2, false, true)
                #expect(tb_OpenMovieFile(spec, rn, 3) == 0)
                let ref = Int16(bitPattern: rd16(rn))
                #expect(tb_NewMovieFromFile(mp, ref, id, 0, 0, 0) == 0)
                #expect(Int16(bitPattern: rd16(id)) == -1)
                let movie = Int32(bitPattern: rd32(mp))
                setInfo(movie, text)
                #expect(tb_UpdateMovieResource(movie, ref, -1, 0) == 0)
                #expect(tb_CloseMovieFile(ref) == 0)
                tb_DisposeMovie(UInt32(bitPattern: movie))
                #expect(tb_OpenMovieFile(spec, rn, 1) == 0)
                #expect(tb_NewMovieFromFile(mp, Int16(bitPattern: rd16(rn)), 0, 0, 0, 0) == 0)
                _ = tb_CloseMovieFile(Int16(bitPattern: rd16(rn)))
                let again = Int32(bitPattern: rd32(mp))
                #expect(info(again) == text)
                #expect(tb_GetMovieDuration(again) == 1200)
                let data = tb_NewHandle(0, false, false)
                #expect(tb_GetMediaSample(tb_GetTrackMedia(tb_GetMovieIndTrack(again, 1)), Int32(bitPattern: data), 0, 0,
                                          700, 0, 0, 0, 0, 1, 0, 0) == 0)
                #expect(rd32(rd32(data)) == 0xFF00_00FF)
                tb_DisposeMovie(UInt32(bitPattern: again))
            }
            // one 'moov' atom at the top level, the old one marked free
            let bytes = [UInt8](try Data(contentsOf: URL(fileURLWithPath: path)))
            var at = 0, moovs = 0, atoms: [String] = []
            while at + 8 <= bytes.count {
                var n = Int(bytes[at]) << 24 | Int(bytes[at + 1]) << 16 | Int(bytes[at + 2]) << 8 | Int(bytes[at + 3])
                if n == 1, at + 16 <= bytes.count { // a 64-bit size
                    n = bytes[at + 8..<at + 16].reduce(0) { $0 << 8 | Int($1) }
                }
                atoms.append(String(decoding: bytes[at + 4..<at + 8], as: UTF8.self) + " \(n)")
                if String(decoding: bytes[at + 4..<at + 8], as: UTF8.self) == "moov" { moovs += 1 }
                if n < 8 { break }
                at += n
            }
            #expect(moovs == 1 && at == bytes.count, "\(atoms) \(bytes.count)")
        }

        /// A flattened movie with a resource fork (QT Clock's: a 'pnot'
        /// preview and its picture): OpenMovieFile gives the resource file,
        /// and the description is still read from, and saved into, the data
        /// fork, NewMovieFromDataFork taking that reference number too.
        @Test func aFlattenedMovieWithAPreview() throws {
            let dir = launchTestApp()
            _ = initToolbox()
            _ = tb_EnterMovies()
            let spec = movieFile(dir, "Preview", flattened: true)
            let path = dir.appendingPathComponent("Preview").path
            var data = [UInt8](try Data(contentsOf: URL(fileURLWithPath: path)))
            var fork = buildFork([TestResource(type: "pnot", id: 0, data: [UInt8](repeating: 0, count: 12))])
            var f = mac_file()
            var err = [CChar](repeating: 0, count: 256)
            data.withUnsafeMutableBufferPointer { d in
                fork.withUnsafeMutableBufferPointer { r in
                    f.data = d.baseAddress; f.data_len = d.count
                    f.rsrc = r.baseAddress; f.rsrc_len = r.count
                    #expect(appledouble_write(path, &f, &err, err.count))
                }
            }
            let rn = tb_NewPtr(2, false, true), mp = tb_NewPtr(4, false, true), id = tb_NewPtr(2, false, true)
            #expect(tb_OpenMovieFile(spec, rn, 3) == 0)
            let ref = Int16(bitPattern: rd16(rn))
            let saved = tb_CurResFile()
            tb_UseResFile(ref)
            #expect(tb_CurResFile() == ref) // the resource file
            tb_UseResFile(saved)
            #expect(tb_NewMovieFromFile(mp, ref, id, 0, 0, 0) == 0)
            #expect(Int16(bitPattern: rd16(id)) == -1)
            let movie = Int32(bitPattern: rd32(mp))
            setInfo(movie, "previewed")
            #expect(tb_UpdateMovieResource(movie, ref, -1, 0) == 0)
            let mp2 = tb_NewPtr(4, false, true)
            #expect(tb_NewMovieFromDataFork(mp2, ref, 0, 0, 0) == 0)
            #expect(info(Int32(bitPattern: rd32(mp2))) == "previewed")
            #expect(tb_CloseMovieFile(ref) == 0)
            tb_DisposeMovie(rd32(mp2))
            tb_DisposeMovie(UInt32(bitPattern: movie))
        }

        /// A new, empty movie given a movie pasted into it takes its size, and
        /// its controller grows and tells the program (MoviePlayer's New, then
        /// Paste, sizes the window by it).
        @Test func pastedIntoANewMovie() {
            qtMachine()
            let src = UInt32(bitPattern: tb_NewMovie(1))
            addVideo(src)
            let movie = UInt32(bitPattern: tb_NewMovie(1))
            let M = Int32(bitPattern: movie)
            let rect = tb_NewPtr(8, false, true)
            wr16(rect, 10); wr16(rect + 2, 10); wr16(rect + 4, 10); wr16(rect + 6, 10)
            let mc = UInt32(bitPattern: Int32(bitPattern: tb_NewMovieController(movie, rect, 0)))
            #expect(qtCall("MCEnableEditing", [mc, 1]) == 0)
            #expect(qtCall("MCPaste", [mc, src]) == 0)
            let box = tb_NewPtr(8, false, true)
            tb_GetMovieBox(movie, box)
            #expect(rd16(box) == 10 && rd16(box + 2) == 10 && rd16(box + 4) == 12 && rd16(box + 6) == 12)
            #expect(tb_GetMovieDuration(M) == 1200)
            let bounds = tb_NewPtr(8, false, true)
            #expect(qtCall("MCGetControllerBoundsRect", [mc, bounds]) == 0)
            #expect(rd16(bounds + 4) > 12) // the movie and the bar under it
            tb_DisposeMovieController(mc)
            tb_DisposeMovie(movie)
            tb_DisposeMovie(src)
        }

        /// The controller's keys: the right and left arrows step a frame,
        /// option with them goes to the end and the start, up and down
        /// change the volume; its buttons leave room for the step buttons
        /// unless suppressed.
        @Test func controllerKeysAndButtons() {
            qtMachine()
            let movie = UInt32(bitPattern: tb_NewMovie(1))
            let M = Int32(bitPattern: movie)
            addVideo(movie)
            let rect = tb_NewPtr(8, false, true)
            let mc = UInt32(bitPattern: Int32(bitPattern: tb_NewMovieController(movie, rect, 0)))
            #expect(qtCall("MCDoAction", [mc, 3, 0]) == 0) // mcActionActivate
            #expect(qtCall("MCKey", [mc, 0x1D, 0]) == 1)
            #expect(tb_GetMovieTime(M, 0) == 600)
            #expect(qtCall("MCKey", [mc, 0x1C, 0]) == 1)
            #expect(tb_GetMovieTime(M, 0) == 0)
            #expect(qtCall("MCKey", [mc, 0x1D, 0x0800]) == 1)
            #expect(tb_GetMovieTime(M, 0) == 1200)
            tb_SetMovieVolume(M, 0x100)
            #expect(qtCall("MCKey", [mc, 0x1F, 0]) == 1)
            #expect(tb_GetMovieVolume(movie) < 0x100)
            #expect(qtCall("MCKey", [mc, 0x1E, 0]) == 1)
            #expect(tb_GetMovieVolume(movie) == 0x100)
            #expect(qtCall("MCKey", [mc, UInt32(UInt8(ascii: "x")), 0]) == 0)
            // a 2x2 movie's controller is as wide as its buttons need
            let bounds = tb_NewPtr(8, false, true)
            #expect(qtCall("MCGetControllerBoundsRect", [mc, bounds]) == 0)
            let withSteps = Int16(bitPattern: rd16(bounds + 6)) - Int16(bitPattern: rd16(bounds + 2))
            #expect(qtCall("MCDoAction", [mc, 38, 2]) == 0) // mcActionSetFlags: mcFlagSuppressStepButtons
            #expect(qtCall("MCSetControllerBoundsRect", [mc, rect]) == 0)
            #expect(qtCall("MCGetControllerBoundsRect", [mc, bounds]) == 0)
            let without = Int16(bitPattern: rd16(bounds + 6)) - Int16(bitPattern: rd16(bounds + 2))
            #expect(withSteps > without)
            tb_DisposeMovieController(mc)
            tb_DisposeMovie(movie)
        }

        /// ConvertMovieToFile with showUserSettingsDialog (MoviePlayer's
        /// Export): a save panel with an "Export:" pop-up of what the movie
        /// can be made into; a name ending ".pct" picks the picture; Cancel
        /// is userCanceledErr, and the movie's own file is left alone.
        @Test func exportAsks() throws {
            let dir = launchTestApp()
            _ = initToolbox()
            _ = tb_EnterMovies()
            let spec = movieFile(dir, "Source", flattened: true)
            let before = try Data(contentsOf: dir.appendingPathComponent("Source"))
            let rn = tb_NewPtr(2, false, true), mp = tb_NewPtr(4, false, true)
            #expect(tb_OpenMovieFile(spec, rn, 3) == 0)
            #expect(tb_NewMovieFromFile(mp, Int16(bitPattern: rd16(rn)), 0, 0, 0, 0) == 0)
            let movie = Int32(bitPattern: rd32(mp))
            machine_set_file_handler({ rq, out, size, _ in
                guard let rq, let out else { return false }
                BlueBox.QTMoviePlayer.asked = rq.pointee
                let a = BlueBox.QTMoviePlayer.answer
                if a.isEmpty { return false }
                let bytes = Array(a.utf8.prefix(size - 1)) + [0]
                for (i, b) in bytes.enumerated() { out[i] = CChar(bitPattern: b) }
                return true
            }, nil)
            defer { machine_set_file_handler(nil, nil) }
            let out = dir.appendingPathComponent("Frame.pct").path
            Self.answer = out
            // showUserSettingsDialog | movieFileSpecValid, the movie's own file as the default
            #expect(tb_ConvertMovieToFile(movie, 0, spec, Int32(bitPattern: fourCC("MooV")), Int32(bitPattern: fourCC("TVOD")),
                                          0, 0, 2 | 8, 0) == 0)
            if let rq = Self.asked {
                #expect(rq.save && rq.nitems == 1)
                let item = rq.items.0
                #expect(item.kind == Int32(MACHINE_ITEM_POPUP))
                let choices = withUnsafeBytes(of: item.choices) { String(decoding: $0.prefix { $0 != 0 }, as: UTF8.self) }
                #expect(choices.contains("Movie to QuickTime Movie") && choices.contains("Movie to Picture"))
                #expect(!choices.contains("Movie to AIFF")) // no sound
                #expect(withUnsafeBytes(of: rq.default_name) { String(decoding: $0.prefix { $0 != 0 }, as: UTF8.self) } == "Source")
            } else {
                Issue.record("no panel")
            }
            #expect(machine_file_type(out) == fourCC("PICT"))
            Self.answer = ""
            #expect(tb_ConvertMovieToFile(movie, 0, spec, 0, 0, 0, 0, 2 | 8, 0) == -128)
            #expect(try Data(contentsOf: dir.appendingPathComponent("Source")) == before)
            _ = tb_CloseMovieFile(Int16(bitPattern: rd16(rn)))
            tb_DisposeMovie(UInt32(bitPattern: movie))
        }
    }
}

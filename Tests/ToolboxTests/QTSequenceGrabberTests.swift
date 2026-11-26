import CCore
import CPU68K
import Foundation
import Testing
import Toolbox

/// A machine for the sequence grabber: the test application, the Toolbox,
/// QuickTime, and the folder the application is in.
@discardableResult
private func sgMachine() -> URL {
    let dir = launchTestApp()
    _ = initToolbox()
    let stack = tb_NewPtr(65536, false, true)
    g_cpu!.pointee.a.7 = stack + 65536 - 16
    g_cpu!.pointee.halted = false
    _ = tb_EnterMovies()
    return dir
}

private func sgRect(_ t: Int, _ l: Int, _ b: Int, _ r: Int) -> UInt32 {
    let p = tb_NewPtr(8, false, true)
    for (i, v) in [t, l, b, r].enumerated() { wr16(p + UInt32(i * 2), UInt16(truncatingIfNeeded: v)) }
    return p
}

/// A 32-bit world w by h.
private func world(_ w: Int, _ h: Int) -> UInt32 {
    let gw = tb_NewPtr(4, false, true)
    #expect(tb_NewGWorld(gw, 32, sgRect(0, 0, h, w), 0, 0, 0) == 0)
    return rd32(gw)
}

/// The world's pixel (x, y) as 0xRRGGBB.
private func pixel(_ gw: UInt32, _ x: Int, _ y: Int) -> UInt32 {
    let pm = tb_GetGWorldPixMap(gw)
    let base = tb_GetPixBaseAddr(pm), rb = UInt32(tb_GetPixRowBytes(pm))
    return rd32(base + UInt32(y) * rb + UInt32(x) * 4) & 0xFF_FFFF
}

private func near(_ a: UInt32, _ b: UInt32) -> Bool {
    (0..<3).allSatisfy { k in abs(Int((a >> (k * 8)) & 0xFF) - Int((b >> (k * 8)) & 0xFF)) <= 12 }
}

/// The test pattern's 75% bars, left to right, as the world's columns
/// show them (the middle of each seventh), in its top rows.
private func checkBars(_ gw: UInt32, width w: Int, y: Int, _ comment: Comment? = nil) {
    let bars: [UInt32] = [0xBFBFBF, 0xBFBF00, 0x00BFBF, 0x00BF00, 0xBF00BF, 0xBF0000, 0x0000BF]
    for (i, c) in bars.enumerated() {
        let x = (2 * i + 1) * w / 14
        let got = pixel(gw, x, y)
        #expect(near(got, c), "bar \(i) at \(x),\(y): \(String(got, radix: 16))")
    }
}

private let seqGrabToDisk: UInt32 = 1, seqGrabToMemory: UInt32 = 2, seqGrabDontMakeMovie: UInt32 = 32
private let seqGrabRecord: UInt32 = 1, seqGrabPreview: UInt32 = 2, seqGrabPlayDuringRecord: UInt32 = 4
private let frameNs: UInt64 = 33_333_334

/// What the data procedure was given.
nonisolated(unsafe) private var dataCalls: [(len: UInt32, time: UInt32)] = []

extension BlueBox {
    @Suite(.serialized) struct QTSequenceGrabber {
        /// The grabber, its channels and the test pattern's digitizer are
        /// registered components; the camera's is not unless asked for.
        @Test func componentsAreThere() {
            sgMachine()
            #expect(components_find_next(0, fourCC("barg"), 0, 0) != 0)
            #expect(components_find_next(0, fourCC("sgch"), fourCC("vide"), 0) != 0)
            #expect(components_find_next(0, fourCC("sgch"), fourCC("soun"), 0) != 0)
            let vdig = components_find_next(0, fourCC("vdig"), 0, 0)
            #expect(vdig != 0)
            #expect(components_find_next(vdig, fourCC("vdig"), 0, 0) == 0) // no camera in a test
            #expect(components_find_next(0, fourCC("vdig"), fourCC("bbcm"), 0) == 0)
        }

        /// The digitizer on its own: its description, picture controls, and
        /// a grab into a buffer of the program's at half size.
        @Test func digitizerGrabsIntoBuffers() {
            sgMachine()
            let vd = components_open_default(fourCC("vdig"), 0)
            #expect(vd != 0)
            let info = tb_NewPtr(64, false, true)
            #expect(qtCall("VDGetDigitizerInfo", [vd, info]) == 0)
            #expect(rd16(info) == 0) // vdTypeBasic
            #expect(rd32(info + 2) & 1 == 1) // digiInDoesNTSC
            #expect(rd32(info + 6) & (1 << 25) != 0) // digiOutDoesAsyncGrabs
            #expect(rd16(info + 32) == 480 && rd16(info + 34) == 640)
            let r = tb_NewPtr(8, false, true)
            #expect(qtCall("VDGetMaxSrcRect", [vd, 0, r]) == 0)
            #expect(rd16(r + 4) == 480 && rd16(r + 6) == 640)
            let name = tb_NewPtr(256, false, true)
            #expect(qtCall("VDGetInputName", [vd, 0, name]) == 0)
            #expect(rd8(name) == 12) // "Test Pattern"
            let v = tb_NewPtr(2, false, true)
            wr16(v, 0x9000)
            #expect(qtCall("VDSetBrightness", [vd, v]) == 0)
            wr16(v, 0)
            #expect(qtCall("VDGetBrightness", [vd, v]) == 0 && rd16(v) == 0x9000)
            wr16(v, 0x8000)
            #expect(qtCall("VDSetBrightness", [vd, v]) == 0)
            // one buffer, 320 by 240, the whole picture scaled into it
            let gw = world(320, 240)
            let list = tb_NewHandle(22, false, true)
            wr16(rd32(list), 1)
            let m = tb_NewPtr(36, false, true)
            tb_RectMatrix(m, sgRect(0, 0, 480, 640), sgRect(0, 0, 240, 320))
            wr32(rd32(list) + 2, m)
            wr32(rd32(list) + 10, tb_GetGWorldPixMap(gw))
            #expect(qtCall("VDSetupBuffers", [vd, list]) == 0)
            #expect(qtCall("VDDone", [vd, 0]) == 0)
            #expect(qtCall("VDGrabOneFrameAsync", [vd, 0]) == 0)
            #expect(qtCall("VDDone", [vd, 0]) != 0)
            checkBars(gw, width: 320, y: 20)
            // the strip under the bars: dark, with the white time code
            #expect(near(pixel(gw, 2, 230), 0x101010))
            #expect(qtCall("VDReleaseAsyncBuffers", [vd]) == 0)
            components_close(vd)
        }

        /// SGStartPreview and SGIdle draw the video channel into the
        /// grabber's world at the channel's bounds.
        @Test func previewDrawsIntoTheWorld() {
            sgMachine()
            let sg = components_open_default(fourCC("barg"), 0)
            #expect(sg != 0)
            let gw = world(200, 150)
            #expect(qtCall("SGInitialize", [sg]) == 0)
            #expect(qtCall("SGSetGWorld", [sg, gw, 0]) == 0)
            let out = tb_NewPtr(8, false, true)
            #expect(qtCall("SGNewChannel", [sg, fourCC("vide"), out]) == 0)
            let c = rd32(out)
            #expect(c != 0)
            #expect(qtCall("SGGetSrcVideoBounds", [c, out]) == 0 && rd16(out + 6) == 640)
            #expect(qtCall("SGSetChannelBounds", [c, sgRect(10, 20, 130, 180)]) == 0)
            #expect(qtCall("SGSetChannelUsage", [c, seqGrabPreview]) == 0)
            #expect(qtCall("SGGetChannelUsage", [c, out]) == 0 && rd32(out) == seqGrabPreview)
            #expect(qtCall("SGStartPreview", [sg]) == 0)
            let mode = tb_NewPtr(2, false, true)
            #expect(qtCall("SGGetMode", [sg, mode, mode + 1]) == 0 && rd8(mode) == 1 && rd8(mode + 1) == 0)
            #expect(qtCall("SGIdle", [sg]) == 0)
            #expect(pixel(gw, 5, 5) == 0xFFFFFF) // outside the bounds: untouched
            let bars: [UInt32] = [0xBFBFBF, 0xBFBF00, 0x00BFBF, 0x00BF00, 0xBF00BF, 0xBF0000, 0x0000BF]
            for (i, col) in bars.enumerated() {
                #expect(near(pixel(gw, 20 + (2 * i + 1) * 160 / 14, 30), col), "bar \(i)")
            }
            // the time code moves on with the clock: the strip changes
            func strip() -> [UInt32] { (0..<160).map { pixel(gw, 20 + $0, 10 + 92) } }
            let before = strip()
            machine_skip_time(frameNs * 3)
            #expect(qtCall("SGIdle", [sg]) == 0)
            #expect(strip() != before)
            // paused, the picture stays; going on, it moves again
            #expect(qtCall("SGPause", [sg, 1]) == 0)
            let paused = strip()
            machine_skip_time(frameNs * 3)
            #expect(qtCall("SGIdle", [sg]) == 0)
            #expect(strip() == paused)
            #expect(qtCall("SGGetPause", [sg, mode]) == 0 && rd8(mode) == 1)
            #expect(qtCall("SGPause", [sg, 0]) == 0)
            machine_skip_time(frameNs * 3)
            #expect(qtCall("SGIdle", [sg]) == 0)
            #expect(strip() != paused)
            #expect(qtCall("SGStop", [sg]) == 0)
            #expect(qtCall("SGGetMode", [sg, mode, mode + 1]) == 0 && rd8(mode) == 0)
            components_close(sg)
        }

        /// SGGrabPict: a picture of a frame, of the size asked for.
        @Test func grabPictMakesAPicture() {
            sgMachine()
            let sg = components_open_default(fourCC("barg"), 0)
            let gw = world(64, 48)
            #expect(qtCall("SGInitialize", [sg]) == 0)
            #expect(qtCall("SGSetGWorld", [sg, gw, 0]) == 0)
            let out = tb_NewPtr(8, false, true)
            #expect(qtCall("SGNewChannel", [sg, fourCC("vide"), out]) == 0)
            #expect(qtCall("SGGrabPict", [sg, out + 4, sgRect(0, 0, 120, 160), 0, 1]) == 0)
            let pic = rd32(out + 4)
            #expect(pic != 0 && tb_GetHandleSize(pic) > 100)
            #expect(rd16(rd32(pic) + 6) == 120 && rd16(rd32(pic) + 8) == 160) // picFrame
            let shown = world(160, 120)
            let save = tb_NewPtr(8, false, true)
            tb_GetGWorld(save, save + 4)
            tb_SetGWorld(shown, 0)
            tb_DrawPicture(pic, sgRect(0, 0, 120, 160))
            tb_SetGWorld(rd32(save), rd32(save + 4))
            checkBars(shown, width: 160, y: 10)
            tb_KillPicture(pic)
            components_close(sg)
        }

        /// Recording to disk: a movie file with a video and a sound track,
        /// which opens and plays back the test pattern.
        @Test func recordsAMovieThatPlaysBack() throws {
            let dir = sgMachine()
            let sg = components_open_default(fourCC("barg"), 0)
            let gw = world(160, 120)
            #expect(qtCall("SGInitialize", [sg]) == 0)
            #expect(qtCall("SGSetGWorld", [sg, gw, 0]) == 0)
            let out = tb_NewPtr(16, false, true)
            #expect(qtCall("SGNewChannel", [sg, fourCC("vide"), out]) == 0)
            let video = rd32(out)
            #expect(qtCall("SGSetChannelBounds", [video, sgRect(0, 0, 120, 160)]) == 0)
            #expect(qtCall("SGSetChannelUsage", [video, seqGrabRecord | seqGrabPlayDuringRecord]) == 0)
            #expect(qtCall("SGSetVideoCompressorType", [video, fourCC("rle ")]) == 0)
            #expect(qtCall("SGNewChannel", [sg, fourCC("soun"), out + 4]) == 0)
            let sound = rd32(out + 4)
            #expect(qtCall("SGSetChannelUsage", [sound, seqGrabRecord]) == 0)
            #expect(qtCall("SGSetSoundInputRate", [sound, 11025 << 16]) == 0)
            #expect(qtCall("SGSetSoundInputParameters", [sound, 16, 1, fourCC("twos")]) == 0)
            #expect(qtCall("SGSetSoundRecordChunkSize", [sound, 1 << 15]) == 0) // half a second
            let path = dir.appendingPathComponent("Grabbed").path
            let spec = tb_NewPtr(Int32(FSSpec_SIZEOF), false, true)
            fm_spec_for_path(path, spec)
            #expect(qtCall("SGSetDataOutput", [sg, spec, seqGrabToDisk]) == 0)
            #expect(qtCall("SGStartRecord", [sg]) == 0)
            for _ in 0..<30 {
                machine_skip_time(frameNs)
                #expect(qtCall("SGIdle", [sg]) == 0)
            }
            #expect(qtCall("SGStop", [sg]) == 0)
            #expect(qtCall("SGGetLastMovieResID", [sg, out + 8]) == 0 && rd16(out + 8) != 0)
            #expect(FileManager.default.fileExists(atPath: path))
            // open it again and look
            let rn = tb_NewPtr(2, false, true)
            #expect(tb_OpenMovieFile(spec, rn, 1) == 0)
            let mp = tb_NewPtr(4, false, true)
            #expect(tb_NewMovieFromFile(mp, Int16(bitPattern: rd16(rn)), 0, 0, 1 /* newMovieActive */, 0) == 0)
            _ = tb_CloseMovieFile(Int16(bitPattern: rd16(rn)))
            let movie = Int32(bitPattern: rd32(mp))
            #expect(tb_GetMovieTrackCount(movie) == 2)
            let d = tb_GetMovieDuration(movie)
            #expect(d >= 590 && d <= 620, "duration \(d)") // a second at 600
            var sawVideo = false, sawSound = false
            for i in 1...2 {
                let media = tb_GetTrackMedia(tb_GetMovieIndTrack(movie, Int32(i)))
                let type = tb_NewPtr(4, false, true)
                tb_GetMediaHandlerDescription(media, type, 0, 0)
                if rd32(type) == fourCC("vide") {
                    sawVideo = true
                    let n = tb_GetMediaSampleCount(media)
                    #expect(n >= 29 && n <= 31, "frames \(n)")
                } else if rd32(type) == fourCC("soun") {
                    sawSound = true
                    #expect(tb_GetMediaTimeScale(media) == 11025)
                    let frames = tb_GetMediaDuration(media)
                    #expect(frames >= 10900 && frames <= 11300, "sound frames \(frames)") // the time base's second
                }
            }
            #expect(sawVideo && sawSound)
            // play it into a world of its own: the bars come back
            let shown = world(160, 120)
            tb_SetMovieGWorld(UInt32(bitPattern: movie), shown, 0)
            tb_SetMovieTimeValue(movie, 100)
            _ = tb_UpdateMovie(UInt32(bitPattern: movie))
            tb_MoviesTask(UInt32(bitPattern: movie), 0)
            checkBars(shown, width: 160, y: 10)
            tb_DisposeMovie(UInt32(bitPattern: movie))
            components_close(sg)
        }

        /// Recording to memory with the data procedure called for each
        /// frame; seqGrabDontMakeMovie gives it the data and no movie.
        @Test func dataProcedureSeesEveryFrame() {
            sgMachine()
            let sg = components_open_default(fourCC("barg"), 0)
            let gw = world(80, 60)
            #expect(qtCall("SGInitialize", [sg]) == 0)
            #expect(qtCall("SGSetGWorld", [sg, gw, 0]) == 0)
            let out = tb_NewPtr(8, false, true)
            #expect(qtCall("SGNewChannel", [sg, fourCC("vide"), out]) == 0)
            let video = rd32(out)
            #expect(qtCall("SGSetChannelBounds", [video, sgRect(0, 0, 60, 80)]) == 0)
            #expect(qtCall("SGSetChannelUsage", [video, seqGrabRecord]) == 0)
            #expect(qtCall("SGSetFrameRate", [video, 10 << 16]) == 0)
            let proc = native_register({ c, _ in
                guard let c else { return }
                let ret = cpu_pop32(c)
                _ = cpu_pop32(c) // refCon
                _ = cpu_pop16(c) // writeType
                let time = cpu_pop32(c)
                _ = cpu_pop32(c) // chRefCon
                _ = cpu_pop32(c) // offset
                let len = cpu_pop32(c)
                _ = cpu_pop32(c) // p
                _ = cpu_pop32(c) // channel
                dataCalls.append((len, time))
                wr16(c.pointee.a.7, 0)
                cpu_push32(c, ret)
            }, "TestSGDataProc", 0)
            dataCalls = []
            #expect(qtCall("SGSetDataProc", [sg, proc, 7]) == 0)
            #expect(qtCall("SGSetDataOutput", [sg, 0, seqGrabDontMakeMovie]) == 0)
            #expect(qtCall("SGStartRecord", [sg]) == 0)
            for _ in 0..<30 {
                machine_skip_time(frameNs)
                #expect(qtCall("SGIdle", [sg]) == 0)
            }
            #expect(qtCall("SGStop", [sg]) == 0)
            #expect(qtCall("SGGetMovie", [sg]) == 0)
            let calls = dataCalls
            #expect(calls.count >= 10 && calls.count <= 11, "\(calls.count) frames at 10 a second")
            #expect(calls.allSatisfy { $0.len > 0 })
            #expect(calls.count > 2 && calls[2].time > calls[1].time)
            components_close(sg)
        }

        /// The recording ends at SGSetMaximumRecordTime: SGIdle says so.
        @Test func maximumRecordTimeEndsIt() {
            sgMachine()
            let sg = components_open_default(fourCC("barg"), 0)
            let gw = world(80, 60)
            #expect(qtCall("SGInitialize", [sg]) == 0)
            #expect(qtCall("SGSetGWorld", [sg, gw, 0]) == 0)
            let out = tb_NewPtr(8, false, true)
            #expect(qtCall("SGNewChannel", [sg, fourCC("vide"), out]) == 0)
            #expect(qtCall("SGSetChannelBounds", [rd32(out), sgRect(0, 0, 60, 80)]) == 0)
            #expect(qtCall("SGSetChannelUsage", [rd32(out), seqGrabRecord]) == 0)
            #expect(qtCall("SGSetDataOutput", [sg, 0, seqGrabToMemory]) == 0)
            #expect(qtCall("SGSetMaximumRecordTime", [sg, 30]) == 0) // half a second
            #expect(qtCall("SGStartRecord", [sg]) == 0)
            var result: Int32 = 0
            for _ in 0..<30 where result == 0 {
                machine_skip_time(frameNs)
                result = qtCallErr("SGIdle", [sg])
            }
            #expect(result == -9401) // grabTimeComplete
            #expect(qtCall("SGStop", [sg]) == 0)
            let movie = Int32(bitPattern: qtCall("SGGetMovie", [sg]))
            #expect(movie != 0)
            let d = tb_GetMovieDuration(movie)
            #expect(d >= 280 && d <= 300, "duration \(d)")
            components_close(sg)
        }

        /// Settings round-trip: the grabber's user data makes the same
        /// channels, set as they were, in another grabber.
        @Test func settingsRoundTrip() {
            sgMachine()
            let sg = components_open_default(fourCC("barg"), 0)
            #expect(qtCall("SGInitialize", [sg]) == 0)
            let out = tb_NewPtr(16, false, true)
            #expect(qtCall("SGNewChannel", [sg, fourCC("vide"), out]) == 0)
            let video = rd32(out)
            #expect(qtCall("SGSetChannelBounds", [video, sgRect(0, 0, 90, 120)]) == 0)
            #expect(qtCall("SGSetVideoCompressorType", [video, fourCC("jpeg")]) == 0)
            #expect(qtCall("SGSetFrameRate", [video, 15 << 16]) == 0)
            #expect(qtCall("SGSetChannelUsage", [video, seqGrabRecord | seqGrabPreview]) == 0)
            #expect(qtCall("SGNewChannel", [sg, fourCC("soun"), out]) == 0)
            let sound = rd32(out)
            #expect(qtCall("SGSetSoundInputRate", [sound, 44100 << 16]) == 0)
            #expect(qtCall("SGSetSoundInputParameters", [sound, 16, 2, fourCC("twos")]) == 0)
            #expect(qtCall("SGGetSettings", [sg, out, 0]) == 0)
            let ud = rd32(out)
            #expect(ud != 0)
            #expect(tb_CountUserDataType(Int32(bitPattern: ud), Int32(bitPattern: fourCC("chan"))) == 2)

            let sg2 = components_open_default(fourCC("barg"), 0)
            #expect(qtCall("SGInitialize", [sg2]) == 0)
            #expect(qtCall("SGSetSettings", [sg2, ud, 0]) == 0)
            let type = tb_NewPtr(4, false, true)
            #expect(qtCall("SGGetIndChannel", [sg2, 1, out, type]) == 0 && rd32(type) == fourCC("vide"))
            let v2 = rd32(out)
            #expect(qtCall("SGGetIndChannel", [sg2, 2, out + 4, type]) == 0 && rd32(type) == fourCC("soun"))
            let s2 = rd32(out + 4)
            #expect(qtCall("SGGetIndChannel", [sg2, 3, out + 8, type]) != 0)
            let r = tb_NewPtr(8, false, true)
            #expect(qtCall("SGGetChannelBounds", [v2, r]) == 0 && rd16(r + 4) == 90 && rd16(r + 6) == 120)
            #expect(qtCall("SGGetVideoCompressorType", [v2, type]) == 0 && rd32(type) == fourCC("jpeg"))
            #expect(qtCall("SGGetFrameRate", [v2, type]) == 0 && rd32(type) == 15 << 16)
            #expect(qtCall("SGGetChannelUsage", [v2, type]) == 0 && rd32(type) == seqGrabRecord | seqGrabPreview)
            #expect(qtCall("SGGetSoundInputRate", [s2]) == 44100 << 16)
            let p = tb_NewPtr(8, false, true)
            #expect(qtCall("SGGetSoundInputParameters", [s2, p, p + 2, p + 4]) == 0)
            #expect(rd16(p) == 16 && rd16(p + 2) == 2 && rd32(p + 4) == fourCC("twos"))
            // one channel's settings on their own
            #expect(qtCall("SGGetChannelSettings", [sg, video, out, 0]) == 0)
            #expect(qtCall("SGSetVideoCompressorType", [v2, fourCC("raw ")]) == 0)
            #expect(qtCall("SGSetChannelSettings", [sg2, v2, rd32(out), 0]) == 0)
            #expect(qtCall("SGGetVideoCompressorType", [v2, type]) == 0 && rd32(type) == fourCC("jpeg"))
            components_close(sg2)
            components_close(sg)
        }

        /// The device lists: the digitizers for video, the sound input
        /// device for sound.
        @Test func deviceLists() {
            sgMachine()
            let sg = components_open_default(fourCC("barg"), 0)
            #expect(qtCall("SGInitialize", [sg]) == 0)
            let out = tb_NewPtr(16, false, true)
            #expect(qtCall("SGNewChannel", [sg, fourCC("vide"), out]) == 0)
            #expect(qtCall("SGGetChannelDeviceList", [rd32(out), 0, out + 8]) == 0)
            let list = rd32(out + 8)
            #expect(rd16(rd32(list)) == 1 && rd16(rd32(list) + 2) == 0)
            #expect(rd8(rd32(list) + 8) == 12) // "Test Pattern"
            #expect(qtCall("SGDisposeDeviceList", [sg, list]) == 0)
            #expect(qtCall("SGNewChannel", [sg, fourCC("soun"), out + 4]) == 0)
            #expect(qtCall("SGGetChannelDeviceList", [rd32(out + 4), 0, out + 8]) == 0)
            #expect(rd16(rd32(rd32(out + 8))) == 1)
            #expect(qtCall("SGNewChannel", [sg, fourCC("text"), out + 12]) == UInt32(bitPattern: -9400)) // noDeviceForChannel
            components_close(sg)
        }

        /// The settings dialog: Return takes it, Escape cancels it.
        @Test func settingsDialogAnswers() {
            sgMachine()
            let sg = components_open_default(fourCC("barg"), 0)
            #expect(qtCall("SGInitialize", [sg]) == 0)
            let out = tb_NewPtr(8, false, true)
            #expect(qtCall("SGNewChannel", [sg, fourCC("vide"), out]) == 0)
            let video = rd32(out)
            machine_post_key(27, 0x35, 0, 1, 0)
            #expect(qtCallErr("SGSettingsDialog", [sg, video, 0, 0, 0, 0, 0]) == -128)
            machine_post_key(13, 0x24, 0, 1, 0)
            #expect(qtCall("SGSettingsDialog", [sg, video, 0, 0, 0, 0, 0]) == 0)
            components_close(sg)
        }
    }
}

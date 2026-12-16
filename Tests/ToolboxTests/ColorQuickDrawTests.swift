import CCore
import Foundation
import Testing
import Toolbox

extension BlueBox {
    @Suite struct ColorQuickDraw {
        func rect(_ t: Int, _ l: Int, _ b: Int, _ r: Int) -> UInt32 {
            let p = tb_NewPtr(8, false, true)
            for (i, v) in [t, l, b, r].enumerated() { wr16(p + UInt32(i * 2), UInt16(truncatingIfNeeded: v)) }
            return p
        }

        func rgb(_ r: UInt16, _ g: UInt16, _ b: UInt16) -> UInt32 {
            let p = tb_NewPtr(6, false, true)
            wr16(p, r); wr16(p + 2, g); wr16(p + 4, b)
            return p
        }

        /// A 'pltt' saying more entries than it holds (SoundEdit 16's 9100:
        /// 16 entries, 12 there) makes a palette with room for them all,
        /// those left out zero; a copy of the resource alone had its private
        /// fields cleared past its end, over the next block.
        @Test func aShortPlttMakesAWholePalette() {
            var pltt = cat(be16(16), be16(0), be32(0), be32(0), be32(0))
            for i in 0..<12 { pltt += cat(be16(i * 1000), be16(0), be16(0), be16(2), be16(0), be16(0), be32(0x1234_5678)) }
            launchTestApp([TestResource(type: "pltt", id: 9100, data: pltt)])
            let pal = tb_GetNewPalette(9100)
            #expect(pal != 0)
            #expect(tb_GetHandleSize(pal) == 16 + 16 * 16)
            #expect(rd16(rd32(pal)) == 16)
            #expect(rd16(rd32(pal) + 16 + 11 * 16) == 11000) // the last there, as it was
            #expect(rd32(rd32(pal) + 16 + 11 * 16 + 12) == 0) // its private field cleared
            #expect(rd16(rd32(pal) + 16 + 15 * 16) == 0)      // the four left out
            #expect(mm_check_zone(rd32(UInt32(LM_ApplZone))))
            tb_DisposePalette(pal)
        }

        /// GetCIcon makes a CIcon from the 'cicn': the PixMap's pmTable a
        /// handle to the colour table and iconData one to the pixels, which
        /// a program may change (iView MediaPro sets the first colour through
        /// pmTable); PlotCIcon draws what they hold, DisposeCIcon frees them.
        @Test func colourIconsHaveTheirOwnHandles() {
            // 4x2 at 8 bits: every pixel colour 1 (red); the mask all set.
            let pmap = cat(be32(0), be16(0x8004), be16(0), be16(0), be16(2), be16(4), be16(0), be16(0), be32(0),
                           be32(0x0048_0000), be32(0x0048_0000), be16(0), be16(8), be16(1), be16(8),
                           be32(0), be32(0), be32(0))
            let bits = cat(be32(0), be16(2), be16(0), be16(0), be16(2), be16(4))
            var cicn = pmap + bits + bits + be32(0) + [0xF0, 0, 0xF0, 0] + [0, 0, 0, 0]
            cicn += cat(be32(0), be16(0), be16(1),
                        be16(0), be16(0xFFFF), be16(0xFFFF), be16(0xFFFF),
                        be16(1), be16(0xFFFF), be16(0), be16(0))
            cicn += [UInt8](repeating: 1, count: 8)
            launchTestApp([TestResource(type: "cicn", id: 300, data: cicn)])
            _ = initToolbox()
            let icon = tb_GetCIcon(300)
            #expect(icon != 0 && tb_GetHandleSize(icon) == 82 + 8)
            let table = rd32(rd32(icon) + 42), pixels = rd32(rd32(icon) + 78)
            #expect(table != 0 && tb_GetHandleSize(table) == 8 + 2 * 8 && rd16(rd32(table) + 6) == 1)
            #expect(pixels != 0 && tb_GetHandleSize(pixels) == 8 && rd8(rd32(pixels)) == 1)
            wr16(rd32(table) + 8 + 8 + 4, 0xFFFF)  // colour 1 now yellow
            let screen = tb_NewPtr(4, false, true), dev = tb_NewPtr(4, false, true)
            tb_GetGWorld(screen, dev)
            let gw = tb_NewPtr(4, false, true)
            #expect(tb_NewGWorld(gw, 32, rect(0, 0, 10, 10), 0, 0, 0) == 0)
            tb_SetGWorld(rd32(gw), 0)
            _ = tb_LockPixels(tb_GetGWorldPixMap(rd32(gw)))
            tb_PlotCIcon(rect(0, 0, 2, 4), icon)
            let back = rgb(0, 0, 0)
            tb_GetCPixel(1, 1, back)
            #expect(rd16(back) == 0xFFFF && rd16(back + 2) == 0xFFFF && rd16(back + 4) == 0)
            tb_SetGWorld(rd32(screen), rd32(dev))
            tb_DisposeGWorld(rd32(gw))
            tb_DisposeCIcon(icon)
            #expect(mm_check_zone(rd32(UInt32(LM_ApplZone))))
        }

        @Test func gworldDrawsIntoItsOwnPixels() {
            launchTestApp()
            _ = initToolbox()
            let screen = tb_NewPtr(4, false, true), dev = tb_NewPtr(4, false, true)
            tb_GetGWorld(screen, dev)
            let gw = tb_NewPtr(4, false, true)
            #expect(tb_NewGWorld(gw, 32, rect(0, 0, 20, 30), 0, 0, 0) == 0)
            let port = rd32(gw)
            #expect(port != 0)
            tb_SetGWorld(port, 0)
            #expect(tb_LockPixels(tb_GetGWorldPixMap(port)) != 0)
            #expect(tb_GetPixBaseAddr(tb_GetGWorldPixMap(port)) != 0)
            let red = rgb(0xFFFF, 0, 0)
            tb_SetCPixel(5, 5, red)
            let back = rgb(0, 0, 0)
            tb_GetCPixel(5, 5, back)
            #expect(rd16(back) == 0xFFFF && rd16(back + 2) == 0 && rd16(back + 4) == 0)
            tb_GetCPixel(6, 6, back)
            #expect(rd16(back + 2) == 0xFFFF) // still white
            tb_SetGWorld(rd32(screen), rd32(dev))
            tb_DisposeGWorld(port)
        }

        /// A port's own patterns have a pixel map with a colour table and
        /// data handles, as NewPixPat's did, and CopyPixPat copies into the
        /// destination's own: Apple's StyleWriter II copies the port's
        /// patterns, sizes their data and flattens their colour table.
        @Test func copyPixPatCopiesTheMapAndDataIntoTheCopysOwn() {
            launchTestApp()
            _ = initToolbox()
            let zone = rd32(UInt32(LM_ApplZone))
            let saved = tb_NewPtr(4, false, true)
            tb_GetPort(saved)
            let port = tb_NewPtr(108, true, true)
            tb_OpenCPort(port)
            let bk = rd32(port + 32)
            let map = rd32(rd32(bk) + 2), data = rd32(rd32(bk) + 6)
            #expect(map != 0 && rd32(map) != 0 && data != 0)
            let ctab = rd32(rd32(map) + 42)
            #expect(ctab != 0 && rd32(ctab) != 0 && rd16(rd32(ctab) + 6) == 1) // two entries
            let copy = tb_NewPixPat()
            let copyMap = rd32(rd32(copy) + 2), copyData = rd32(rd32(copy) + 6)
            tb_CopyPixPat(bk, copy)
            #expect(rd16(rd32(copy)) == 0) // the source's type
            #expect(rd32(rd32(copy) + 2) == copyMap && rd32(rd32(copy) + 6) == copyData)
            #expect(rd16(rd32(copyMap) + 32) == 1) // the source's one-bit map
            #expect(tb_GetHandleSize(copyData) == tb_GetHandleSize(data))
            #expect(tb_GetHandleSize(rd32(rd32(copyMap) + 42)) == tb_GetHandleSize(ctab))
            tb_DisposePixPat(copy)
            #expect(rd32(map) != 0 && rd32(ctab) != 0 && rd32(data) != 0)
            #expect(mm_check_zone(zone))
            tb_SetPort(rd32(saved))
            tb_CloseCPort(port)
            #expect(mm_check_zone(zone))
        }

        /// BackPixPat and PenPixPat put the program's own pattern in the port:
        /// a program that reads it back and disposes of it before setting the
        /// next (Chromosomethingorother) leaves the heap whole, BackPat goes
        /// back to the port's own pattern, and CloseCPort disposes only that.
        @Test func pixPatsGoInThePortAsTheyAre() {
            launchTestApp()
            _ = initToolbox()
            let zone = rd32(UInt32(LM_ApplZone))
            let saved = tb_NewPtr(4, false, true)
            tb_GetPort(saved)
            let port = tb_NewPtr(108, true, true)
            tb_OpenCPort(port)
            let bkOff: UInt32 = 32, pnOff: UInt32 = 58
            let own = rd32(port + bkOff)
            let first = tb_NewPixPat()
            tb_BackPixPat(first)
            #expect(rd32(port + bkOff) == first)
            tb_DisposePixPat(rd32(port + bkOff))
            let second = tb_NewPixPat()
            tb_BackPixPat(second)
            #expect(rd32(port + bkOff) == second)
            #expect(mm_check_zone(zone))
            let white = tb_NewPtr(8, true, true)
            for i in 0..<8 { wr8(white + UInt32(i), 0) }
            tb_BackPat(white)
            #expect(rd32(port + bkOff) == own)
            #expect(rd16(rd32(second)) == 1) // still the program's pixel pattern
            let pen = tb_NewPixPat()
            tb_PenPixPat(pen)
            #expect(rd32(port + pnOff) == pen)
            tb_PenNormal()
            #expect(rd32(port + pnOff) != pen)
            tb_SetPort(rd32(saved))
            tb_CloseCPort(port)
            #expect(rd32(second) != 0 && rd32(pen) != 0) // not the port's to dispose
            tb_DisposePixPat(second)
            tb_DisposePixPat(pen)
            #expect(mm_check_zone(zone))
        }

        /// A palette disposed of twice, its master pointer by then a
        /// region's (FracPPC): the second DisposePalette stays within the
        /// region's block, whose size word is no count of entries.
        @Test func disposingAPaletteTwiceStaysInTheBlock() {
            launchTestApp()
            _ = initToolbox()
            let pal = tb_NewPalette(4, 0, 2, 0)
            tb_DisposePalette(pal)
            let rgn = tb_NewRgn()
            #expect(rgn == pal) // the master pointer used again
            let after = tb_NewPtr(256, false, true)
            for i in 0..<256 { wr8(after + UInt32(i), 0x5A) }
            wr16(rd32(rgn), 10)
            tb_DisposePalette(pal)
            #expect((0..<256).allSatisfy { rd8(after + UInt32($0)) == 0x5A })
            #expect(mm_check_zone(rd32(UInt32(LM_ApplZone))))
        }

        /// OpenCPort gives the port the current device's pixmap, as an
        /// offscreen device made with NewGDevice and SetGDevice gave a port
        /// its pixels (Tech Note 120; Medieval Empires), and covers it;
        /// InitCPort leaves anything but a colour port alone (Harvest calls
        /// it with &qd.thePort, 24 bytes from the end of its globals).
        @Test func openCPortTakesTheCurrentDevicesPixMap() {
            launchTestApp()
            _ = initToolbox()
            let saved = tb_NewPtr(4, false, true)
            tb_GetPort(saved)
            let gdh = tb_NewGDevice(0, -1)
            let pm = rd32(rd32(rd32(gdh) + UInt32(GDevice_gdPMap_off)))
            let pixels = tb_NewPtr(100 * 60, false, true)
            wr32(pm, pixels)
            wr16(pm + 4, 0x8000 | 100)
            for (i, v) in [0, 0, 60, 100].enumerated() { wr16(pm + 6 + UInt32(i * 2), UInt16(v)) }
            wr16(pm + 32, 8) // pixelSize
            let main = rd32(UInt32(LM_TheGDevice))
            tb_SetGDevice(gdh)
            let port = tb_NewPtr(108, false, true)
            tb_OpenCPort(port)
            tb_SetGDevice(main)
            let ppm = rd32(rd32(port + 2))
            #expect(rd32(ppm) == pixels && rd16(ppm + 4) & 0x3FFF == 100 && rd16(ppm + 10) == 60)
            #expect(rd16(port + 16 + 4) == 60 && rd16(port + 16 + 6) == 100) // portRect
            let rect = self.rect(0, 0, 100, 200)
            tb_PaintRect(rect) // clipped to the 100 by 60 pixmap
            #expect(rd8(pixels) != 0 && mm_check_zone(rd32(UInt32(LM_ApplZone))))
            tb_SetGDevice(gdh) // a window is on the screen whatever the current device
            let window = tb_NewCWindow(0, self.rect(40, 40, 100, 100), tb_NewPtr(1, false, true), 0, 0, 0xFFFF_FFFF, 0, 0)
            tb_SetGDevice(main)
            #expect(window != 0 && rd32(rd32(rd32(window + 2))) == rd32(UInt32(LM_ScrnBase)))
            tb_SetPort(rd32(saved))
            let globals = tb_NewPtr(40, false, true)
            tb_InitCPort(globals) // no colour port: untouched
            #expect((0..<40).allSatisfy { rd8(globals + UInt32($0)) == 0 })
        }

        /// A port's own pattern the program disposes of itself (read back
        /// from the port before its first BackPixPat, as Rune Cast does) is
        /// not disposed of again by CloseCPort, whose handle has by then
        /// gone to a block of the program's; BackPat makes a new one.
        @Test func ownPixPatDisposedByTheProgramIsNotDisposedAgain() {
            launchTestApp()
            _ = initToolbox()
            let zone = rd32(UInt32(LM_ApplZone))
            let saved = tb_NewPtr(4, false, true)
            tb_GetPort(saved)
            let port = tb_NewPtr(108, true, true)
            tb_OpenCPort(port)
            let bkOff: UInt32 = 32
            let own = rd32(port + bkOff)
            tb_DisposePixPat(own)
            let mine = tb_NewHandle(54, false, true)
            #expect(mine == own) // the master pointer is the next one given out
            let pat = tb_NewPixPat()
            tb_BackPixPat(pat)
            let white = tb_NewPtr(8, true, true)
            tb_BackPat(white)
            let fresh = rd32(port + bkOff)
            #expect(fresh != 0 && fresh != mine && fresh != pat && rd32(fresh) != 0)
            tb_SetPort(rd32(saved))
            tb_CloseCPort(port)
            #expect(rd32(mine) != 0 && tb_GetHandleSize(mine) == 54)
            tb_DisposePixPat(pat)
            tb_DisposeHandle(mine)
            #expect(mm_check_zone(zone))
        }

        /// ClosePort is CloseCPort's trap too: a colour port closed with it
        /// gives back its pixmap, patterns and grafVars (MandelZot opens and
        /// closes one for each band it draws, and its heap filled with them).
        @Test func closePortClosesAColourPortWhole() {
            launchTestApp()
            _ = initToolbox()
            let zone = rd32(UInt32(LM_ApplZone))
            let saved = tb_NewPtr(4, false, true)
            tb_GetPort(saved)
            let port = tb_NewPtr(108, true, true)
            func blocks() -> Int {
                var b: UInt32 = 0, n = 0
                var blk = mm_block()
                while mm_zone_block(zone, &b, &blk) { n += blk.use == 0 ? 0 : 1 }
                return n
            }
            tb_OpenCPort(port)
            tb_ClosePort(port)
            let before = blocks()
            for _ in 0..<50 {
                tb_OpenCPort(port)
                tb_ClosePort(port)
            }
            #expect(blocks() == before)
            tb_SetPort(rd32(saved))
            #expect(mm_check_zone(zone))
        }

        /// InitCPort leaves alone a port that is not a colour one: BeeBop
        /// 2000 passes NIL, and the port written at 0 put white over the
        /// A-line vector, so its next trap jumped to FFFFFFFF.
        @Test func initCPortLeavesAnOldPortAlone() {
            launchTestApp()
            _ = initToolbox()
            let vectors = (0..<0x40).map { rd8(UInt32($0)) }
            tb_InitCPort(0)
            #expect((0..<0x40).map { rd8(UInt32($0)) } == vectors)
            let port = tb_NewPtr(108, true, true)
            tb_InitCPort(port)
            #expect(rd32(port + 2) == 0 && rd16(port + 6) == 0) // nothing written
            let saved = tb_NewPtr(4, false, true)
            tb_GetPort(saved)
            tb_OpenCPort(port)
            #expect(rd16(port + 6) == 0xC000)
            #expect(rd16(port + 36) == 0 && rd16(port + 42) == 0xFFFF) // black on white
            tb_SetPort(rd32(saved))
            tb_CloseCPort(port)
        }

        /// The world's pixels can need the heap purged and compacted, which
        /// moves the pixmap NewGWorld has just made: it is described where it
        /// is afterwards, and the heap stays whole (PixelToy's full-screen
        /// world wrote where its pixmap had been).
        @Test func worldWhosePixelsMoveItsPixMap() {
            launchTestApp()
            _ = initToolbox()
            let zone = rd32(UInt32(LM_ApplZone))
            let gw = tb_NewPtr(4, false, true), bounds = rect(0, 0, 219, 300)
            // The heap full (and grown as far as it goes), then a purgeable
            // block in the middle with a small hole just after it for the
            // port's handles: the pixels purge the block and compact the
            // heap, moving the pixmap.
            let low = tb_NewPtr(1024, false, false) // room below for the port itself
            var fill = [UInt32]()
            while fill.count < 100_000 {
                let h = tb_NewHandle(16 * 1024, false, false)
                if h == 0 { break }
                fill.append(h)
            }
            #expect(fill.count > 200)
            // 17 blocks one after another (no master pointers between).
            let step = rd32(fill[fill.count / 2 + 1]) &- rd32(fill[fill.count / 2])
            let k = (0..<(fill.count - 17)).first { i in
                (0..<17).allSatisfy { rd32(fill[i + $0 + 1]) &- rd32(fill[i + $0]) == step }
            } ?? 0
            for h in fill[k..<(k + 17)] { tb_DisposeHandle(h) }
            fill.removeSubrange(k..<(k + 17))
            let purgeable = tb_NewHandle(256 * 1024 - 64, false, false)
            #expect(purgeable != 0)
            tb_HPurge(purgeable)
            tb_DisposePtr(low)
            #expect(tb_NewGWorld(gw, 32, bounds, 0, 0, 0) == 0)
            #expect(mm_check_zone(zone))
            let pmh = tb_GetGWorldPixMap(rd32(gw)), pm = rd32(pmh)
            #expect(rd32(purgeable) == 0) // purged for the pixels
            #expect(rd16(pm + 32) == 32) // pixelSize
            #expect(rd16(pm + 4) & 0x3FFF >= 1200) // rowBytes
            #expect(rd32(pm + 42) != 0) // pmTable
            #expect(tb_LockPixels(pmh) != 0 && tb_GetPixBaseAddr(pmh) != 0)
            tb_DisposeGWorld(rd32(gw))
            #expect(mm_check_zone(zone))
            for h in fill { tb_DisposeHandle(h) }
        }

        /// At depth 0 the rectangle is global, only to choose the screen: the
        /// world starts at 0,0 (Squark draws at 0,0 into a world made from
        /// its window's global rectangle).  A given depth keeps the rectangle.
        @Test func screenDepthWorldsStartAtTheOrigin() {
            launchTestApp()
            _ = initToolbox()
            let gw = tb_NewPtr(4, false, true)
            func rects(_ port: UInt32) -> [Int16] {
                let pm = rd32(tb_GetGWorldPixMap(port))
                return (0..<4).map { Int16(bitPattern: rd16(port + 16 + UInt32($0 * 2))) }
                    + (0..<4).map { Int16(bitPattern: rd16(pm + 6 + UInt32($0 * 2))) }
            }
            #expect(tb_NewGWorld(gw, 0, rect(144, 192, 624, 832), 0, 0, 2) == 0)
            #expect(rects(rd32(gw)) == [0, 0, 480, 640, 0, 0, 480, 640])
            tb_DisposeGWorld(rd32(gw))
            #expect(tb_NewGWorld(gw, 32, rect(144, 192, 624, 832), 0, 0, 0) == 0)
            #expect(rects(rd32(gw)) == [144, 192, 624, 832, 144, 192, 624, 832])
            tb_DisposeGWorld(rd32(gw))
            // A left edge off a long word of screen pixels keeps its alignment.
            #expect(tb_NewGWorld(gw, 0, rect(-50, -60, 50, 140), 0, 0, 0) == 0)
            let depth = Int(rd16(rd32(tb_GetGWorldPixMap(rd32(gw))) + 32))
            let shift = Int16(depth < 32 ? ((-60 % (32 / depth)) + 32 / depth) % (32 / depth) : 0)
            #expect(rects(rd32(gw)) == [0, 0, 100, 200, 0, -shift, 100, 200])
            tb_DisposeGWorld(rd32(gw))
        }

        /// A picture recorded in colour plays back in colour (RGBFgCol).
        @Test func picturesKeepTheirColours() {
            launchTestApp()
            _ = initToolbox()
            let screen = tb_NewPtr(4, false, true), dev = tb_NewPtr(4, false, true)
            tb_GetGWorld(screen, dev)
            let gw = tb_NewPtr(4, false, true)
            #expect(tb_NewGWorld(gw, 32, rect(0, 0, 20, 20), 0, 0, 0) == 0)
            let port = rd32(gw)
            tb_SetGWorld(port, 0)
            let pic = tb_OpenPicture(rect(0, 0, 20, 20))
            tb_RGBForeColor(rgb(0xFFFF, 0, 0))
            tb_PaintRect(rect(2, 2, 10, 10))
            tb_ClosePicture()
            tb_RGBForeColor(rgb(0, 0, 0))
            tb_EraseRect(rect(0, 0, 20, 20))
            tb_DrawPicture(pic, rect(0, 0, 20, 20))
            let back = rgb(0, 0, 0)
            tb_GetCPixel(5, 5, back)
            #expect(rd16(back) == 0xFFFF && rd16(back + 2) == 0 && rd16(back + 4) == 0)
            tb_SetGWorld(rd32(screen), rd32(dev))
            tb_DisposeGWorld(port)
        }

        /// Rows have a long word of room for realigning the image, and a
        /// row more follows the last: an 8-bit world 32 pixels wide steps
        /// by 36 (Space Pebbles), and a scroller's tile run off the last
        /// row's end lands in the world's own memory (Slippy).
        @Test func gworldRowsHaveRoomToSpare() {
            launchTestApp()
            _ = initToolbox()
            let gw = tb_NewPtr(4, false, true)
            #expect(tb_NewGWorld(gw, 8, rect(0, 0, 32, 32), 0, 0, 0) == 0)
            let pm = rd32(tb_GetGWorldPixMap(rd32(gw)))
            #expect(rd16(pm + 4) & 0x3FFF == 36)
            #expect(tb_GetHandleSize(PixMap_baseAddr(pm)) >= 36 * 33)
            tb_DisposeGWorld(rd32(gw))
            #expect(tb_NewGWorld(gw, 32, rect(0, 0, 10, 10), 0, 0, 0) == 0)
            #expect(rd16(rd32(tb_GetGWorldPixMap(rd32(gw))) + 4) & 0x3FFF == 40)
            tb_DisposeGWorld(rd32(gw))
        }

        /// Making room for a world's pixels may move its pixmap (a handle,
        /// unlocked): the bounds and the rest go in the pixmap where it
        /// ends up, not where it was (1995 Toyota Test Drive's 7450-pixel
        /// strip of cars, in a crowded heap, damaged it).  Here a NewHandle
        /// patch moves the new port's pixmap first.
        @Test func gworldPixmapThatMovesIsFilledIn() {
            launchTestApp()
            _ = initToolbox()
            let old = tb_GetTrapAddress(0xA122, true, false)
            let words: [UInt16] = [0x2F00,                                // MOVE.L D0,-(SP)
                                   0x2255, 0x2251, 0x2069, 0x0002,        // MOVEA.L (A5),A1; (A1),A1; 2(A1),A0: thePort's pixmap
                                   0xA064,                                // _MoveHHi
                                   0x201F,                                // MOVE.L (SP)+,D0
                                   0x4EF9, hiWord(old), loWord(old)]      // JMP old
            let patch = tb_NewPtr(Int32(words.count * 2), false, false)
            for (i, w) in words.enumerated() { wr16(patch + UInt32(i * 2), w) }
            tb_SetTrapAddress(patch, 0xA122, true, false)
            defer { tb_SetTrapAddress(old, 0xA122, true, false) }
            let gw = tb_NewPtr(4, false, true)
            #expect(tb_NewGWorld(gw, 8, rect(-1, -1, 73, 1999), 0, 0, 0) == 0)
            let pm = rd32(tb_GetGWorldPixMap(rd32(gw)))
            #expect((0..<4).map { Int16(bitPattern: rd16(pm + 6 + UInt32($0 * 2))) } == [-1, -1, 73, 1999])
            #expect(rd16(pm + 32) == 8) // pixelSize
            #expect(mm_heap_valid())
            tb_DisposeGWorld(rd32(gw))
        }

        /// System 7.5's QuickDraw and later round rows up to 16 bytes: the
        /// Mac OS 8 that PowerPC programs see (Angel Egg reads backgrounds
        /// saved 400 bytes a row straight into a 384-pixel 8-bit world).
        @Test func gworldRowsRoundTo16BytesFromSystem75() {
            launchTestApp()
            _ = initToolbox()
            let saved = rd16(UInt32(LM_SysVersion))
            wr16(UInt32(LM_SysVersion), 0x0810)
            defer { wr16(UInt32(LM_SysVersion), saved) }
            let gw = tb_NewPtr(4, false, true)
            for (depth, rb) in [(8, 400), (16, 784), (32, 1552)] {
                #expect(tb_NewGWorld(gw, Int16(depth), rect(0, 0, 582, 384), 0, 0, 0) == 0)
                #expect(Int(rd16(rd32(tb_GetGWorldPixMap(rd32(gw))) + 4) & 0x3FFF) == rb)
                tb_DisposeGWorld(rd32(gw))
            }
        }

        /// A GWorld's pixels are a handle, held in baseAddr until LockPixels
        /// puts their address there (pmVersion 2, then 1), as QuickDraw's
        /// were.  HunterDeer moves its pixels into a handle of its own by it;
        /// drawing then stays inside them.
        @Test func gworldPixelsAreAHandleUntilLocked() {
            launchTestApp()
            _ = initToolbox()
            let zone = rd32(UInt32(LM_ApplZone))
            let screen = tb_NewPtr(4, false, true), dev = tb_NewPtr(4, false, true)
            tb_GetGWorld(screen, dev)
            let gw = tb_NewPtr(4, false, true)
            let bounds = rect(0, 0, 40, 60)
            #expect(tb_NewGWorld(gw, 8, bounds, 0, 0, 0) == 0)
            let port = rd32(gw), pmh = tb_GetGWorldPixMap(port), pm = rd32(pmh)
            let h = PixMap_baseAddr(pm)
            #expect(rd16(pm + 14) == 2)
            let size = tb_GetHandleSize(h)
            #expect(size >= 40 * Int32(rd16(pm + 4) & 0x3FFF))
            #expect(tb_GetPixBaseAddr(pmh) == rd32(h))
            #expect(tb_LockPixels(pmh) != 0)
            #expect(PixMap_baseAddr(pm) == rd32(h) && rd16(pm + 14) == 1)
            #expect(tb_GetPixelsState(pmh) & 0x80 != 0)
            tb_UnlockPixels(pmh)
            #expect(PixMap_baseAddr(pm) == h && rd16(pm + 14) == 2)
            #expect(tb_GetPixelsState(pmh) & 0x80 == 0)
            // The pixels moved into a handle of the program's own.
            tb_DisposeHandle(h)
            let mine = tb_NewHandle(size, false, false)
            wr32(pm, mine)
            #expect(tb_LockPixels(pmh) != 0)
            #expect(PixMap_baseAddr(pm) == rd32(mine))
            tb_SetGWorld(port, 0)
            tb_EraseRect(bounds)
            #expect(rd8(rd32(mine)) == 0) // white, at 8 bits
            #expect(mm_check_zone(zone))
            tb_SetGWorld(rd32(screen), rd32(dev))
            tb_DisposeGWorld(port)
            #expect(mm_check_zone(zone))
        }

        /// A PixMap of the program's own whose pmVersion has bit 1 set but
        /// whose baseAddr is no handle is drawn into where baseAddr points:
        /// Sargon IV builds one on its stack, pmVersion left as whatever was
        /// there, and its first pixels were taken for a master pointer.
        @Test func aPixMapsBaseIsAHandleOnlyWhenItIsOne() {
            launchTestApp()
            _ = initToolbox()
            let zone = rd32(UInt32(LM_ApplZone))
            let screen = tb_NewPtr(4, false, true), dev = tb_NewPtr(4, false, true)
            tb_GetGWorld(screen, dev)
            let gw = tb_NewPtr(4, false, true)
            let bounds = rect(0, 0, 8, 8)
            #expect(tb_NewGWorld(gw, 8, bounds, 0, 0, 0) == 0)
            let port = rd32(gw), spm = tb_GetGWorldPixMap(port)
            tb_SetGWorld(port, 0)
            tb_PaintRect(bounds) // black: index 255
            tb_SetGWorld(rd32(screen), rd32(dev))
            // Pixels of its own whose first long is a handle's address.
            let victim = tb_NewHandle(64, false, true)
            let pixels = tb_NewPtr(8 * 8, false, true)
            wr32(pixels, victim)
            let pm = tb_NewPtr(Int32(PixMap_SIZEOF), false, true)
            wr32(pm, pixels)
            wr16(pm + 4, 0x8000 | 8)
            for (i, v) in [0, 0, 8, 8].enumerated() { wr16(pm + 6 + UInt32(i) * 2, UInt16(v)) }
            PixMap_set_pmVersion(pm, -11070) // 0xD4C2, as Sargon's stack held
            PixMap_set_pixelSize(pm, 8)
            PixMap_set_cmpCount(pm, 1)
            PixMap_set_pmTable(pm, PixMap_pmTable(rd32(spm)))
            #expect(tb_LockPixels(spm) != 0)
            tb_CopyBits(rd32(spm), pm, bounds, bounds, 0, 0)
            tb_UnlockPixels(spm)
            #expect((0..<64).allSatisfy { rd8(pixels + UInt32($0)) == 0xFF })
            #expect((0..<64).allSatisfy { rd8(rd32(victim) + UInt32($0)) == 0 })
            #expect(mm_check_zone(zone))
            tb_DisposeGWorld(port)
        }

        /// A direct screen's device table has 256 entries all the same, for
        /// 256-colour games fading through it with SetEntries (Squish).
        @Test func directScreenTableHas256Entries() {
            launchTestApp()
            _ = initToolbox()
            let pm = rd32(GDevice_gdPMap(rd32(rd32(UInt32(LM_MainDevice)))))
            guard PixMap_pixelSize(pm) > 8 else { return }
            let ct = PixMap_pmTable(pm)
            #expect(rd16(rd32(ct) + 6) == 255)
            #expect(tb_GetHandleSize(ct) == 8 + 256 * 8)
        }

        /// An 8-bit GWorld brings its own device: while it is current,
        /// Color2Index gives indices into its table, not 32-bit pixels.
        @Test func gworldHasItsOwnDevice() {
            launchTestApp()
            _ = initToolbox()
            let screen = tb_NewPtr(4, false, true), dev = tb_NewPtr(4, false, true)
            tb_GetGWorld(screen, dev)
            let gw = tb_NewPtr(4, false, true)
            #expect(tb_NewGWorld(gw, 8, rect(0, 0, 10, 10), 0, 0, 0) == 0)
            let port = rd32(gw)
            tb_SetGWorld(port, 0)
            let gdh = tb_GetGDevice()
            #expect(gdh != rd32(dev) && gdh == tb_GetGWorldDevice(port))
            #expect(PixMap_pixelSize(rd32(GDevice_gdPMap(rd32(gdh)))) == 8)
            #expect(tb_Color2Index(rgb(0xFFFF, 0, 0)) == 35)
            #expect(rd16(port + UInt32(CGrafPort_portVersion_off)) == 0xC001) // a GWorld says so
            // Its inverse table: red cut to 4 bits a component is cell $F00.
            let itab = rd32(rd32(gdh) + UInt32(GDevice_gdITable_off))
            #expect(itab != 0 && rd16(rd32(itab) + 4) == 4)
            #expect(rd8(rd32(itab) + 6 + 0xF00) == 35)
            tb_SetGWorld(rd32(screen), rd32(dev))
            #expect(tb_GetGDevice() == rd32(dev))
            tb_DisposeGWorld(port)
        }

        /// Direct devices have an inverse table handle too, unbuilt: Color
        /// It! stores the colour seed in a 32-bit GWorld's.
        @Test func directDevicesHaveAnInverseTableHandle() {
            launchTestApp()
            _ = initToolbox()
            let gw = tb_NewPtr(4, false, true)
            #expect(tb_NewGWorld(gw, 32, rect(0, 0, 10, 10), 0, 0, 0) == 0)
            for gdh in [tb_GetGWorldDevice(rd32(gw)), rd32(UInt32(LM_MainDevice)), tb_NewGDevice(0, 0)] {
                let itab = rd32(rd32(gdh) + UInt32(GDevice_gdITable_off))
                #expect(itab != 0 && rd32(itab) != 0 && tb_GetHandleSize(itab) >= 6)
            }
            tb_DisposeGWorld(rd32(gw))
        }

        @Test func colorTablesAndIndices() {
            launchTestApp()
            _ = initToolbox()
            let ct = tb_GetCTable(8)
            #expect(ct != 0 && rd16(rd32(ct) + 6) == 255)
            let black = rgb(0, 0, 0)
            let i = tb_Color2Index(black)
            let c = rgb(1, 1, 1)
            tb_Index2Color(i, c)
            #expect(rd16(c) == 0 && rd16(c + 2) == 0 && rd16(c + 4) == 0)
            tb_InvertColor(c)
            #expect(rd16(c) == 0xFFFF)
            tb_DisposeCTable(ct)
        }

        /// SaveEntries and RestoreEntries take their selection as a ReqListRec
        /// (a pointer: reqLSize, the count less one, then entry numbers).
        @Test func saveAndRestoreEntriesTakeARequestList() {
            launchTestApp()
            _ = initToolbox()
            let src = tb_GetCTable(8), dst = tb_GetCTable(8)
            let entry = { (ct: UInt32, i: Int) -> UInt32 in rd32(ct) + 8 + UInt32(i * 8) }
            wr16(entry(src, 5) + 2, 0x1234)
            wr16(entry(src, 9) + 2, 0x5678)
            let sel = tb_NewPtr(6, false, true)
            wr16(sel, 1); wr16(sel + 2, 5); wr16(sel + 4, 9)
            let saved = tb_NewHandle(0, false, true)
            tb_SaveEntries(src, saved, sel)
            #expect(tb_GetHandleSize(saved) == 8 + 2 * 8)
            #expect(rd16(rd32(saved) + 6) == 1)
            #expect(rd16(entry(saved, 0)) == 5 && rd16(entry(saved, 0) + 2) == 0x1234)
            #expect(rd16(entry(saved, 1)) == 9 && rd16(entry(saved, 1) + 2) == 0x5678)
            // Back into other entries of another table.
            wr16(sel + 2, 1); wr16(sel + 4, 2)
            let seed = rd32(rd32(dst))
            tb_RestoreEntries(saved, dst, sel)
            #expect(rd16(entry(dst, 1) + 2) == 0x1234 && rd16(entry(dst, 2) + 2) == 0x5678)
            #expect(rd32(rd32(dst)) == seed) // unlike SetEntries, the seed stays
            tb_DisposeHandle(saved)
            tb_DisposeCTable(src)
            tb_DisposeCTable(dst)
        }

        /// Tables 66, 68 and 72 (the standard tables with the highlight
        /// colour) exist too: the Star Trek demo writes through table 72's
        /// handle unchecked.
        @Test func highlightColorTablesExist() {
            launchTestApp()
            _ = initToolbox()
            for (id, entries) in [(66, 3), (68, 15), (72, 255)] {
                let ct = tb_GetCTable(Int16(id))
                #expect(ct != 0 && rd32(ct) != 0 && rd16(rd32(ct) + 6) == UInt16(entries))
                tb_DisposeCTable(ct)
            }
            #expect(tb_GetCTable(73) == 0)
        }

        /// Black is the table's last entry even while a fade has made every
        /// entry black, so it is still black when the colours come back.
        @Test func blackIsTheLastEntryDuringAFade() {
            launchTestApp()
            _ = initToolbox()
            let ct = tb_GetCTable(8)
            for i in 0..<256 { for k in 0..<3 { wr16(rd32(ct) + 8 + UInt32(i * 8 + 2 + k * 2), 0) } }
            let screen = tb_NewPtr(4, false, true), dev = tb_NewPtr(4, false, true)
            tb_GetGWorld(screen, dev)
            let gw = tb_NewPtr(4, false, true)
            #expect(tb_NewGWorld(gw, 8, rect(0, 0, 4, 4), ct, 0, 0) == 0)
            tb_SetGWorld(rd32(gw), 0)
            tb_SetCPixel(1, 1, rgb(0, 0, 0))
            let base = tb_GetPixBaseAddr(tb_GetGWorldPixMap(rd32(gw)))
            let rowBytes = UInt32(rd16(rd32(tb_GetGWorldPixMap(rd32(gw))) + 4) & 0x3FFF)
            #expect(rd8(base + rowBytes + 1) == 255)
            tb_SetGWorld(rd32(screen), rd32(dev))
            tb_DisposeGWorld(rd32(gw))
        }

        /// UpdateGWorld with a new colour table for a world of the same size
        /// and depth gives the world that table: NASCAR Pinball makes its
        /// colours with Palette2CTab and CTabChanged and passes them in,
        /// and its pictures came out in the standard table's colours.  With
        /// clipPix the pixels are remapped to keep their colours (mapPix);
        /// a new size reallocates them (reallocPix, and newDepth for a new
        /// depth).
        @Test func updateGWorldTakesANewColourTable() {
            launchTestApp()
            _ = initToolbox()
            let screen = tb_NewPtr(4, false, true), dev = tb_NewPtr(4, false, true)
            tb_GetGWorld(screen, dev)
            let gw = tb_NewPtr(4, false, true)
            #expect(tb_NewGWorld(gw, 8, rect(0, 0, 4, 4), 0, 0, 0) == 0)
            let port = rd32(gw), pmh = tb_GetGWorldPixMap(port)
            func entry(_ i: Int) -> [UInt16] {
                let ct = rd32(PixMap_pmTable(rd32(pmh)))
                return (0..<3).map { rd16(ct + 8 + UInt32(i * 8 + 2 + $0 * 2)) }
            }
            let pal = tb_NewPalette(256, tb_GetCTable(8), 2, 0)
            tb_SetEntryColor(pal, 1, rgb(0x1234, 0x5678, 0x9ABC))
            let ct = tb_GetCTable(8)
            tb_Palette2CTab(pal, ct)
            tb_CTabChanged(ct)
            #expect(tb_UpdateGWorld(gw, 8, rect(0, 0, 4, 4), ct, 0, 0) == 0)
            #expect(entry(1) == [0x1234, 0x5678, 0x9ABC])
            #expect(PixMap_pmTable(rd32(pmh)) != ct) // the world's own copy
            // The world's device answers by the new table.
            tb_SetGWorld(port, 0)
            #expect(tb_Color2Index(rgb(0x1234, 0x5678, 0x9ABC)) == 1)
            // clipPix keeps the colours: swap entries 1 and 2 and pixel 1 becomes 2.
            let base = tb_GetPixBaseAddr(pmh)
            wr8(base, 1)
            let swapped = tb_GetCTable(8)
            tb_Palette2CTab(pal, swapped)
            for k in 0..<3 {
                let a = rd32(swapped) + 8 + UInt32(8 + 2 + k * 2), b = a + 8
                let t = rd16(a)
                wr16(a, rd16(b)); wr16(b, t)
            }
            tb_CTabChanged(swapped)
            #expect(tb_UpdateGWorld(gw, 8, rect(0, 0, 4, 4), swapped, 0, 1 << 28) == 1 << 16)
            #expect(rd8(tb_GetPixBaseAddr(pmh)) == 2 && entry(2) == [0x1234, 0x5678, 0x9ABC])
            // The same table again changes nothing; one edited in place, with
            // its seed as it was, is new.
            #expect(tb_UpdateGWorld(gw, 8, rect(0, 0, 4, 4), swapped, 0, 1 << 28) == 0)
            wr16(rd32(swapped) + 8 + UInt32(3 * 8 + 2), 0x4321)
            #expect(tb_UpdateGWorld(gw, 8, rect(0, 0, 4, 4), swapped, 0, 0) == 0)
            #expect(entry(3)[0] == 0x4321)
            #expect(tb_UpdateGWorld(gw, 8, rect(0, 0, 8, 8), 0, 0, 0) == 1 << 20)
            #expect(tb_UpdateGWorld(gw, 32, rect(0, 0, 8, 8), 0, 0, 0) == (1 << 20 | 1 << 17))
            tb_SetGWorld(rd32(screen), rd32(dev))
            tb_DisposeGWorld(port)
            tb_DisposePalette(pal)
            for h in [ct, swapped] { tb_DisposeCTable(h) }
        }

        /// The host sees the cursor's level, image and shield rectangle.
        @Test func cursorStateReachesTheHost() {
            launchTestApp()
            _ = initToolbox()
            var c = machine_cursor()
            tb_InitCursor()
            _ = machine_cursor_state(&c)
            #expect(!c.hidden && c.arrow)
            #expect(rd8(0x8CC) != 0) // CrsrVis
            tb_HideCursor()
            _ = machine_cursor_state(&c)
            #expect(c.hidden && Int16(bitPattern: rd16(0x8D0)) == -1) // CrsrState
            tb_ShowCursor()
            _ = machine_cursor_state(&c)
            #expect(!c.hidden)
            let crsr = tb_NewPtr(68, false, true)
            for i in 0..<16 { wr16(crsr + UInt32(i * 2), 0x0FF0); wr16(crsr + 32 + UInt32(i * 2), 0x1FF8) }
            wr16(crsr + 64, 8); wr16(crsr + 66, 8)
            tb_SetCursor(crsr)
            _ = machine_cursor_state(&c)
            #expect(!c.arrow && c.hot_h == 8 && c.data.0 == 0x0F)
            #expect(c.kind == Int32(MACHINE_CURSOR_CUSTOM))
            // The System's I-beam (CURS 1) is known, for the host's own.
            tb_SetCursor(rd32(tb_GetCursor(1)))
            _ = machine_cursor_state(&c)
            #expect(c.kind == Int32(MACHINE_CURSOR_IBEAM))
            tb_SetCursor(crsr)
            // Shielded: hidden only while the mouse is in the rectangle.
            tb_ShieldCursor(rect(100, 100, 200, 200), 0)
            machine_post_mouse(150, 150, -1)
            _ = machine_cursor_state(&c)
            #expect(c.hidden)
            machine_post_mouse(20, 20, -1)
            _ = machine_cursor_state(&c)
            #expect(!c.hidden)
            tb_ShowCursor()
            machine_post_mouse(150, 150, -1)
            _ = machine_cursor_state(&c)
            #expect(!c.hidden)
        }

        @Test func palettesKeepTheirColours() {
            launchTestApp()
            let w = initToolbox()
            let pal = tb_NewPalette(4, 0, 2, 0)
            #expect(pal != 0)
            tb_SetEntryColor(pal, 2, rgb(0x1234, 0x5678, 0x9ABC))
            let c = rgb(0, 0, 0)
            tb_GetEntryColor(pal, 2, c)
            #expect(rd16(c) == 0x1234 && rd16(c + 4) == 0x9ABC)
            tb_SetPalette(w, pal, 1)
            #expect(tb_GetPalette(w) == pal)
            tb_ResizePalette(pal, 8)
            tb_GetEntryColor(pal, 2, c)
            #expect(rd16(c + 2) == 0x5678)
            tb_DisposePalette(pal)
            #expect(tb_GetPalette(w) == 0)
        }

        /// CalcMask: the outline and what it encloses.  SeedFill: the white
        /// area around the seed.  A source that is nearly all white floods
        /// every pixel (Slabbers' sprites overran the fill's stack).
        @Test func calcMaskAndSeedFill() {
            launchTestApp()
            _ = initToolbox()
            let rows = 12, rb: Int16 = 2
            let src = tb_NewPtr(Int32(rows * 2), false, true)
            let dst = tb_NewPtr(Int32(rows * 2), false, true)
            // A ring: rows 2 and 9 from bit 2 to bit 9, columns 2 and 9 between.
            for y in 2...9 {
                let v: UInt16 = (y == 2 || y == 9) ? 0x3FC0 : 0x2040
                wr16(src + UInt32(y * 2), v)
            }
            tb_CalcMask(src, dst, rb, rb, Int16(rows), 1)
            #expect(rd16(dst) == 0)                  // outside the ring
            #expect(rd16(dst + 5 * 2) == 0x3FC0)     // the ring and its inside
            #expect(rd16(dst + 2 * 2) == 0x3FC0)
            tb_SeedFill(src, dst, rb, rb, Int16(rows), 1, 5, 5)
            #expect(rd16(dst + 5 * 2) == 0x1F80)     // inside the ring only
            #expect(rd16(dst) == 0)
            // All white: nothing in the mask, everything filled.
            gmemset(src, 0, UInt32(rows * 2))
            tb_CalcMask(src, dst, rb, rb, Int16(rows), 1)
            #expect((0..<rows).allSatisfy { rd16(dst + UInt32($0 * 2)) == 0 })
            tb_SeedFill(src, dst, rb, rb, Int16(rows), 1, 0, 0)
            #expect((0..<rows).allSatisfy { rd16(dst + UInt32($0 * 2)) == 0xFFFF })
        }

        /// Pen modes 40..47 are the arithmetic modes with the pattern bit, so
        /// 44 is transparent: the pattern's 0 bits leave the pixels alone, and
        /// so do its 1 bits when the foreground is the background colour (The
        /// Journeyman Project goes over its buttons white on white).
        @Test func transparentPenMode() {
            launchTestApp()
            _ = initToolbox()
            let screen = tb_NewPtr(4, false, true), dev = tb_NewPtr(4, false, true)
            tb_GetGWorld(screen, dev)
            let gw = tb_NewPtr(4, false, true)
            #expect(tb_NewGWorld(gw, 32, rect(0, 0, 16, 16), 0, 0, 0) == 0)
            let port = rd32(gw)
            tb_SetGWorld(port, 0)
            _ = tb_LockPixels(tb_GetGWorldPixMap(port))
            let all = rect(0, 0, 16, 16)
            func pixel(_ h: Int16, _ v: Int16) -> [UInt16] {
                let c = rgb(0, 0, 0)
                tb_GetCPixel(h, v, c)
                return [rd16(c), rd16(c + 2), rd16(c + 4)]
            }
            tb_RGBForeColor(rgb(0xFFFF, 0, 0))
            tb_PaintRect(all)
            let pat = tb_NewPtr(8, false, true)
            wr16(pat + 6, 0xFFFF) // the last two rows of each eight
            tb_PenPat(pat)
            tb_PenMode(44)
            tb_RGBForeColor(rgb(0xFFFF, 0xFFFF, 0xFFFF))
            tb_RGBBackColor(rgb(0xFFFF, 0xFFFF, 0xFFFF))
            tb_PaintRect(all)
            #expect(pixel(3, 2) == [0xFFFF, 0, 0])
            #expect(pixel(3, 7) == [0xFFFF, 0, 0])
            tb_RGBForeColor(rgb(0, 0, 0xFFFF))
            tb_PaintRect(all)
            #expect(pixel(3, 2) == [0xFFFF, 0, 0])
            #expect(pixel(3, 7) == [0, 0, 0xFFFF])
            tb_PenNormal()
            tb_SetGWorld(rd32(screen), rd32(dev))
            tb_DisposeGWorld(port)
        }

        @Test func auxiliaryControlRecord() {
            launchTestApp()
            _ = initToolbox()
            let h = tb_NewPtr(4, false, true)
            // No colours of its own: false, and the default record (owner nil).
            #expect(tb_GetAuxiliaryControlRecord(0x1000, h) == 0)
            #expect(rd32(h) != 0 && rd32(rd32(rd32(h)) + 4) == 0)
        }
    }
}

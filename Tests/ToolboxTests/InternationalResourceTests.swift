import CCore
import Testing
import Toolbox

extension BlueBox {
    /// The international resources' remaining parts: Pack6's weak order
    /// (selector 18), the itl1 extension's abbreviated names, 64-bit long
    /// dates, StyledLineBreak on the itl2's line-break table, IntlTokenize on
    /// an itl4's token map, and the itlm's order of scripts and languages.
    @Suite struct InternationalResources {
        func text(_ s: String) -> (UInt32, Int16) {
            let b = Array(s.utf8)
            let p = tb_NewPtr(Int32(max(b.count, 1)), false, true)
            for (i, x) in b.enumerated() { wr8(p + UInt32(i), x) }
            return (p, Int16(b.count))
        }

        func bytes(_ b: [UInt8]) -> UInt32 {
            let p = tb_NewPtr(Int32(max(b.count, 1)), false, true)
            for (i, x) in b.enumerated() { wr8(p + UInt32(i), x) }
            return p
        }

        func pascal(_ strings: [String]) -> [UInt8] {
            strings.flatMap { s -> [UInt8] in [UInt8(s.utf8.count)] + Array(s.utf8) }
        }

        @Test func weakOrderOfSelector18() {
            launchTestApp()
            // Excel 2.2 finds and sorts by it: case and marks ignored, -1, 0 or 1.
            let (a, la) = text("abc"), (b, lb) = text("ABD")
            #expect(tb_IUMystery(a, b, la, lb) == -1)
            #expect(tb_IUMystery(b, a, lb, la) == 1)
            let e = bytes([0x83, 0x74, 0x8E]) // Été in Mac OS Roman
            let (f, lf) = text("ete")
            #expect(tb_IUMystery(e, f, 3, lf) == 0)
            #expect(tb_IUMagIDString(e, f, 3, lf) == 1) // the marks count there
        }

        /// abbrevDate takes the Itl1ExtRec's abbreviated names when the
        /// itl1 has them, else the full names cut to abbrLen.
        @Test func abbreviatedNamesFromTheExtension() {
            launchTestApp()
            let sys = tb_GetIntlResource(1)
            #expect(sys != 0)
            var itl1 = (0..<UInt32(tb_GetHandleSize(sys))).map { rd8(rd32(sys) + $0) }
            #expect(itl1.count > 378 && itl1[330] == 0xA8 && itl1[331] == 0x9F)
            // New abbreviated day and month tables at the end.
            let days = [0, 7] + pascal(["dim.", "lun.", "mar.", "mer.", "jeu.", "ven.", "sam."])
            let months = [0, 12] + pascal(["janv.", "févr.", "mars", "avr.", "mai", "juin", "juil.", "août",
                                           "sept.", "oct.", "nov.", "déc."])
            func put32(_ at: Int, _ v: Int) { for i in 0..<4 { itl1[at + i] = UInt8(truncatingIfNeeded: v >> (24 - 8 * i)) } }
            put32(354, itl1.count); put32(358, days.count)
            put32(362, itl1.count + days.count); put32(366, months.count)
            itl1 += days + months
            let h = tb_NewHandle(Int32(itl1.count), false, true)
            for (i, x) in itl1.enumerated() { wr8(rd32(h) + UInt32(i), x) }

            let d = tb_NewPtr(14, false, true)
            for (i, v) in [1996, 7, 2, 13, 5, 7, 0].enumerated() { wr16(d + UInt32(i * 2), UInt16(v)) }
            var secs: UInt32 = 0
            tb_DateToSeconds(d, &secs)
            let s = tb_NewPtr(256, false, true)
            tb_IUDatePString(Int32(bitPattern: secs), 2, s, h)
            #expect(pstring(at: s) == "mar., juil. 2, 1996")
            tb_IUDatePString(Int32(bitPattern: secs), 1, s, h)
            #expect(pstring(at: s) == "Tuesday, July 2, 1996")
            // The System's own: three letters, from its table.
            tb_IUDateString(Int32(bitPattern: secs), 2, s)
            #expect(pstring(at: s) == "Tue, Jul 2, 1996")
        }

        /// LongDateTimes before 1904 and after 2040.
        @Test func longDatesTakeAll64Bits() {
            launchTestApp()
            let ldt = tb_NewPtr(8, false, true), s = tb_NewPtr(256, false, true)
            let before: Int64 = -86_400 * 365 // 1 January 1903
            wr32(ldt, UInt32(truncatingIfNeeded: before >> 32)); wr32(ldt + 4, UInt32(truncatingIfNeeded: before))
            tb_IULDateString(ldt, 1, s, 0)
            #expect(pstring(at: s) == "Thursday, January 1, 1903")
            let later: Int64 = 0x1_0000_0000 + 86_400 * 30 // past the 32-bit end in 2040
            wr32(ldt, UInt32(truncatingIfNeeded: later >> 32)); wr32(ldt + 4, UInt32(truncatingIfNeeded: later))
            tb_IULDateString(ldt, 0, s, 0)
            #expect(pstring(at: s).hasSuffix("/40"))
        }

        func port() {
            let port = tb_NewPtr(Int32(GrafPort_SIZEOF), false, true)
            tb_OpenPort(port)
            tb_TextFont(3)
            tb_TextSize(12)
        }

        /// StyledLineBreak (result, offset, width left in pixels).
        func lineBreak(_ t: UInt32, _ len: Int32, _ start: Int32, _ end: Int32, width: Int32,
                       first: Bool) -> (UInt8, UInt32, Int32) {
            let wp = tb_NewPtr(4, false, true), op = tb_NewPtr(4, false, true)
            wr32(wp, UInt32(bitPattern: width << 16))
            wr32(op, first ? 1 : 0)
            let r = tb_StyledLineBreak(t, len, start, end, 0, wp, op)
            return (r, rd32(op), Int32(bitPattern: rd32(wp)) >> 16)
        }

        @Test func styledLineBreakFollowsTheLineBreakTable() {
            launchTestApp()
            _ = initToolbox()
            port()
            let (t, n) = text("hello world foo")
            let w = { (k: Int16) in Int32(tb_TextWidth(t, 0, k)) }
            // "hello wor" fits: the line ends after the blank, before "world".
            #expect(lineBreak(t, Int32(n), 0, Int32(n), width: w(9), first: true) == (0, 6, w(9)))
            // The blank hangs past the width.
            #expect(lineBreak(t, Int32(n), 0, Int32(n), width: w(5), first: true).1 == 6)
            // A word wider than the line, first on it: between characters.
            let r = lineBreak(t, Int32(n), 0, Int32(n), width: w(3), first: true)
            #expect(r.0 == 1 && r.1 == 3) // smBreakChar
            // After a hyphen.
            let (h, hn) = text("well-known thing")
            let hw = Int32(tb_TextWidth(h, 0, 7))
            #expect(lineBreak(h, Int32(hn), 0, Int32(hn), width: hw, first: true).1 == 5)
            // A return ends the line after it.
            let (c, cn) = text("ab\rcd")
            #expect(lineBreak(c, Int32(cn), 0, Int32(cn), width: 500, first: true) == (0, 3, 500))
            // Everything fits: overflow, the width left.
            let all = lineBreak(t, Int32(n), 0, 5, width: 500, first: true)
            #expect(all.0 == 2 && all.1 == 5 && all.2 == 500 - w(5)) // smBreakOverflow
            // A later run that doesn't fit at its first piece: the line ends at
            // the piece's start, in the run before when the word began there.
            #expect(lineBreak(t, Int32(n), 6, Int32(n), width: 4, first: false).1 == 6)
            #expect(lineBreak(t, Int32(n), 8, Int32(n), width: 4, first: false).1 == 8)
        }

        @Test func intlTokenizeReadsTheTokenMap() {
            launchTestApp()
            let (src, n) = text("a#b 12")
            let tb = tb_NewPtr(100, false, true), tokens = tb_NewPtr(14 * 16, false, true)
            wr32(tb, src); wr32(tb + 4, UInt32(n))
            wr32(tb + 8, tokens); wr32(tb + 12, 16)
            for k in stride(from: 36, to: 62, by: 2) { wr16(tb + UInt32(k), 0xFFFF) } // no delimiters
            wr16(tb + 60, 0); wr16(tb + 62, 0)
            func kinds() -> [Int16] {
                #expect(tb_IntlTokenize(tb) == 0)
                return (0..<Int(rd32(tb + 16))).map { Int16(bitPattern: rd16(tokens + UInt32($0 * 14))) }
            }
            // The System's itl4: # is its own token (69).
            #expect(kinds() == [4, 69, 4, 1, 5])
            // A program's own itl4 that makes # a letter.
            let sys = tb_GetIntlResource(4)
            let size = tb_GetHandleSize(sys)
            let mine = tb_NewHandle(size, false, true)
            for i in 0..<UInt32(size) { wr8(rd32(mine) + i, rd8(rd32(sys) + i)) }
            wr8(rd32(mine) + rd32(rd32(mine) + 20) + UInt32(Character("#").asciiValue!), 4)
            wr32(tb + 64, mine)
            #expect(kinds() == [4, 1, 5])
        }

        @Test func itlmOrdersScriptsAndLanguages() {
            launchTestApp()
            let itlm = tb_GetResource(Int32(bitPattern: fourCC("itlm")), 0)
            #expect(itlm != 0 && rd16(rd32(itlm)) == 0x0700 && rd16(rd32(itlm) + 4) == 3)
            let roman: Int16 = 0, japanese: Int16 = 1, korean: Int16 = 3, greek: Int16 = 6, cyrillic: Int16 = 7
            #expect(tb_IUScriptOrder(roman, japanese) == -1)
            #expect(tb_IUScriptOrder(japanese, greek) == 1)
            #expect(tb_IUScriptOrder(greek, cyrillic) == -1)
            #expect(tb_IUScriptOrder(korean, japanese) == 1)
            #expect(tb_IUScriptOrder(-1, roman) == 0) // smSystemScript
            #expect(tb_IUScriptOrder(cyrillic, roman) == 1) // the system script first
            let english: Int16 = 0, french: Int16 = 1, japaneseLang: Int16 = 11, greekLang: Int16 = 14
            #expect(tb_IULangOrder(french, greekLang) == -1)
            #expect(tb_IULangOrder(japaneseLang, english) == 1)
            #expect(tb_IULangOrder(english, french) == -1)
            // Text in two scripts: by script first, whatever the text.
            let (a, la) = text("zebra"), (b, lb) = text("apple")
            #expect(tb_IUTextOrder(a, b, la, lb, roman, greek, english, greekLang) == -1)
            #expect(tb_IUTextOrder(a, b, la, lb, roman, roman, english, english) == 1)
            #expect(tb_IUTextOrder(a, a, la, la, roman, roman, french, english) == 1)
        }

        @Test func intlResourcesByTheBundle() {
            launchTestApp()
            #expect(tb_GetIntlResource(0) != 0 && tb_GetIntlResource(4) != 0)
            #expect(tb_GetIntlResource(5) == 0) // the U.S. System has no itl5
            #expect(tb_GetIntlResource(3) == 0)
            // SetIntlResource: a copy written into the file as its itl0.
            let mine = tb_NewHandle(32, false, true)
            for i in 0..<32 { wr8(rd32(mine) + UInt32(i), UInt8(i)) }
            let file = tb_CurResFile()
            tb_SetIntlResource(file, 0, mine)
            let saved = tb_CurResFile()
            tb_UseResFile(file)
            let got = tb_Get1Resource(Int32(bitPattern: fourCC("itl0")), 0)
            tb_UseResFile(saved)
            #expect(got != 0 && got != mine && rd8(rd32(got) + 31) == 31)
        }
    }
}

import CCore
import CPU68K
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// The speechd backend (speech-dispatcher, Linux's host speech): the
    /// text as SSML, the classic voices' host voices, and, where
    /// speech-dispatcher is installed (the Linux container), speech.
    @Suite struct Speechd {
        func ssml(_ text: String, rate: Double = 180, pitch: Double = 46, modulation: Double = 35,
                  volume: Double = 1) -> String {
            raw(text, rate: rate, pitch: pitch, modulation: modulation, volume: volume)
                .replacingOccurrences(of: "<s>", with: "").replacingOccurrences(of: "</s>", with: "")
        }

        func raw(_ text: String, rate: Double = 180, pitch: Double = 46, modulation: Double = 35, volume: Double = 1) -> String {
            guard let p = speechd_ssml(text, rate, pitch, modulation, volume) else { return "" }
            defer { free(p) }
            return String(cString: p)
        }

        /// Each sentence is an <s> of its own (eSpeak NG loses the marks
        /// after a sentence's end otherwise), the prosody opened again in
        /// the next, and a sync between sentences in the later one.
        @Test func sentencesAreTheirOwn() {
            #expect(raw("Hi. [[rate 360]]Go (now!) [[sync 1]]Done") ==
                "<speak><s><mark name=\"w0:3\"/>Hi.</s> <s><prosody rate=\"200%\"><mark name=\"w16:2\"/>Go "
                + "<mark name=\"w19:6\"/>(now!)</prosody></s> <s><prosody rate=\"200%\"><mark name=\"s1\"/>"
                + "<mark name=\"w36:4\"/>Done</prosody></s></speak>")
            #expect(raw("") == "<speak></speak>")
        }

        /// A mark before each word gives its offset and length in the
        /// program's characters (MacRoman bytes, however long in UTF-8).
        @Test func everyWordHasAMark() {
            #expect(ssml("Hello, world.") == "<speak><mark name=\"w0:6\"/>Hello, <mark name=\"w7:6\"/>world.</speak>")
            #expect(ssml("café  au\rlait") == "<speak><mark name=\"w0:4\"/>café  <mark name=\"w6:2\"/>au <mark name=\"w9:4\"/>lait</speak>")
            #expect(ssml("a<b & c") == "<speak><mark name=\"w0:3\"/>a&lt;b <mark name=\"w4:1\"/>&amp; <mark name=\"w6:1\"/>c</speak>")
        }

        /// The classic embedded commands become SSML, relative to the
        /// message's own settings; a word next to a command is still a word
        /// with its own offset.
        @Test func embeddedCommandsBecomeSSML() {
            #expect(ssml("Go [[rate 270]]fast") ==
                "<speak><mark name=\"w0:2\"/>Go <prosody rate=\"150%\"><mark name=\"w15:4\"/>fast</prosody></speak>")
            #expect(ssml("[[pbas +2; volm 0.5]]up[[rset]] down") ==
                "<speak><prosody pitch=\"+2.0st\" volume=\"50%\"><mark name=\"w21:2\"/>up </prosody><mark name=\"w32:4\"/>down</speak>")
            #expect(ssml("[[pmod 70]]wide") == "<speak><prosody range=\"200%\"><mark name=\"w11:4\"/>wide</prosody></speak>")
            #expect(ssml("[[rate -30]]slow", rate: 200) == "<speak><prosody rate=\"85%\"><mark name=\"w12:4\"/>slow</prosody></speak>")
            #expect(ssml("wait[[slnc 500]]now") ==
                "<speak><mark name=\"w0:4\"/>wait<break time=\"500ms\"/><mark name=\"w16:3\"/>now</speak>")
            #expect(ssml("a [[sync 0x61626364]]b [[sync 'wxyz']]") ==
                "<speak><mark name=\"w0:1\"/>a <mark name=\"s1633837924\"/><mark name=\"w21:1\"/>b <mark name=\"s2004384122\"/></speak>")
            #expect(ssml("[[emph +]]very [[emph -]]little more") ==
                "<speak><mark name=\"w10:4\"/><emphasis level=\"strong\">very</emphasis> "
                + "<mark name=\"w25:6\"/><emphasis level=\"reduced\">little</emphasis> <mark name=\"w32:4\"/>more</speak>")
            #expect(ssml("[[char LTRL]]IBM[[char NORM]] is") ==
                "<speak><mark name=\"w13:3\"/><say-as interpret-as=\"characters\">IBM</say-as> <mark name=\"w30:2\"/>is</speak>")
            #expect(ssml("[[nmbr LTRL]]1984 is a year") ==
                "<speak><mark name=\"w13:4\"/><say-as interpret-as=\"characters\">1984</say-as> <mark name=\"w18:2\"/>is "
                + "<mark name=\"w21:1\"/>a <mark name=\"w23:4\"/>year</speak>")
            // Comments, and what the host has no use for, say nothing.
            #expect(ssml("[[cmnt rate 300]]hi[[inpt TEXT; xtnd 0x12345678]]") == "<speak><mark name=\"w17:2\"/>hi</speak>")
        }

        /// The classic voices' host voices: by gender and age, or the
        /// profile table's, and the mapping can be changed.
        @Test func classicVoicesMapByGenderAndAge() {
            func spec(_ v: String, _ g: Int32, _ a: Int32) -> String {
                var out = [CChar](repeating: 0, count: 128)
                return String(cString: speechd_voice_spec(v, g, a, &out, out.count))
            }
            #expect(spec("Fred", 1, 30) == "male1")
            #expect(spec("Ralph", 1, 50) == "male3")
            #expect(spec("Victoria", 2, 35) == "female1")
            #expect(spec("Victoria, high quality", 2, 35) == "female1")
            #expect(spec("Kathy", 2, 30) == "female2")
            #expect(spec("Junior", 1, 8) == "child_male")
            #expect(spec("Princess", 2, 8) == "child_female")
            #expect(spec("Cellos", 0, 0) == "male2")
            #expect(spec("Whisper", 0, 0) == "+whisper")
            #expect(spec("Zarvox", 0, 0) == "+Robosoft")
            machine_set_speech_voices("Victoria=female3; Fred = English (America)+klatt;Junior=male2")
            defer { machine_set_speech_voices(nil) }
            #expect(spec("Victoria, high quality", 2, 35) == "female3")
            #expect(spec("Fred", 1, 30) == "English (America)+klatt")
            #expect(spec("Junior", 1, 8) == "male2")
            #expect(spec("Ralph", 1, 50) == "male3")
        }

        nonisolated(unsafe) static var asked: [(String, Int32, Int32)] = []

        /// Hosts are told each voice's gender and age (VoiceSpecs stay the
        /// Speech Manager's own, the same with every backend).
        @Test func theHostIsToldTheVoicesGenderAndAge() {
            launchTestApp()
            _ = initToolbox()
            g_cpu!.pointee.a.7 = tb_NewPtr(65536, false, true) + 65536 - 16
            Self.asked = []
            machine_set_speech_handler({ rq, _ in
                guard let rq = rq?.pointee, rq.op == Int32(MACHINE_SPEECH_SPEAK) else { return }
                Speechd.asked.append((String(cString: rq.voice), rq.gender, rq.age))
                machine_speech_event(rq.channel, 0, 0, 0)
            }, nil)
            defer { machine_set_speech_handler(nil, nil) }
            let spec = tb_NewPtr(8, false, true)
            let chp = tb_NewPtr(4, false, true)
            let text = tb_NewPtr(8, false, true)
            for (i, b) in "Hi".utf8.enumerated() { wr8(text + UInt32(i), b) }
            for (id, name) in [(14, "Junior"), (20, "Victoria"), (18, "Ralph")] {
                #expect(tb_MakeVoiceSpec(Int32(bitPattern: 0x6761_6C61), Int32(id), spec) == 0)
                #expect(tb_NewSpeechChannel(spec, chp) == 0)
                #expect(tb_SpeakText(rd32(chp), text, 2) == 0)
                #expect(tb_SpeechBusy() == 0)
                #expect(tb_DisposeSpeechChannel(rd32(chp)) == 0)
                #expect(Self.asked.last?.0 == name)
            }
            #expect(Self.asked.map(\.1) == [1, 2, 1] && Self.asked.map(\.2) == [8, 35, 50])
        }

        nonisolated(unsafe) static var ops: [(Int32, Int32)] = []

        /// The host's Suspend (RunControlGTK.swift asks machine_speech_set_suspended)
        /// pauses every speaking channel so the voice stops with the clock,
        /// and Resume continues them; a channel the program itself paused is
        /// left paused.  The handler stands in for the host (it reports no
        /// end, so the channels stay speaking).
        @Test func suspendPausesSpeakingChannels() {
            launchTestApp()
            _ = initToolbox()
            g_cpu!.pointee.a.7 = tb_NewPtr(65536, false, true) + 65536 - 16
            machine_set_speech_handler({ rq, _ in
                guard let rq = rq?.pointee else { return }
                Speechd.ops.append((rq.channel, rq.op))
            }, nil)
            defer { machine_set_speech_handler(nil, nil) }
            let spec = tb_NewPtr(8, false, true)
            let chp = tb_NewPtr(4, false, true)
            let text = tb_NewPtr(8, false, true)
            for (i, b) in "Hi".utf8.enumerated() { wr8(text + UInt32(i), b) }
            #expect(tb_MakeVoiceSpec(Int32(bitPattern: 0x6761_6C61), 20, spec) == 0)
            #expect(tb_NewSpeechChannel(spec, chp) == 0)
            let a = rd32(chp)
            #expect(tb_NewSpeechChannel(spec, chp) == 0)
            let b = rd32(chp)
            Self.ops = []
            #expect(tb_SpeakText(a, text, 2) == 0)
            #expect(tb_SpeakText(b, text, 2) == 0)
            // The channel ids the handler was told (its own 0-based, not the
            // gaddr), read from the two SpeakText requests.
            let speaks = Self.ops.filter { $0.1 == Int32(MACHINE_SPEECH_SPEAK) }
            #expect(speaks.count == 2)
            let idA = speaks[0].0
            #expect(tb_PauseSpeechAt(b, 0) == 0) // the program paused b
            Self.ops = []
            machine_speech_set_suspended(true)
            // Only a is paused: b was already paused by the program.
            #expect(Self.ops.map { [$0.0, $0.1] } == [[idA, Int32(MACHINE_SPEECH_PAUSE)]], "\(Self.ops)")
            // Suspending again pauses nothing more.
            Self.ops = []
            machine_speech_set_suspended(true)
            #expect(Self.ops.isEmpty)
            machine_speech_set_suspended(false)
            // Only a is continued: b stays as the program left it.
            #expect(Self.ops.map { [$0.0, $0.1] } == [[idA, Int32(MACHINE_SPEECH_CONTINUE)]], "\(Self.ops)")
            #expect(tb_DisposeSpeechChannel(a) == 0)
            #expect(tb_DisposeSpeechChannel(b) == 0)
        }

        nonisolated(unsafe) static var words: [(UInt32, UInt16)] = []
        nonisolated(unsafe) static var syncs: [UInt32] = []
        nonisolated(unsafe) static var done = 0

        static let wordProc: native_fn = { c, _ in /* WordCallBack(chan, refCon, wordPos, wordLen) */
            guard let c else { return }
            let ret = cpu_pop32(c)
            let len = cpu_pop16(c)
            let pos = cpu_pop32(c)
            _ = cpu_pop32(c)
            _ = cpu_pop32(c)
            Speechd.words.append((pos, len))
            cpu_push32(c, ret)
        }
        static let syncProc: native_fn = { c, _ in /* SyncCallBack(chan, refCon, syncMessage) */
            guard let c else { return }
            let ret = cpu_pop32(c)
            let msg = cpu_pop32(c)
            _ = cpu_pop32(c)
            _ = cpu_pop32(c)
            Speechd.syncs.append(msg)
            cpu_push32(c, ret)
        }
        static let doneProc: native_fn = { c, _ in /* SpeechDone(chan, refCon) */
            guard let c else { return }
            let ret = cpu_pop32(c)
            _ = cpu_pop32(c)
            _ = cpu_pop32(c)
            Speechd.done += 1
            cpu_push32(c, ret)
        }

        /// speech-dispatcher is there (the Linux container has it, with
        /// eSpeak NG and its audio to ALSA's null device).
        static var speechDispatcher: Bool {
            #if os(Linux)
            FileManager.default.isExecutableFile(atPath: "/usr/bin/speech-dispatcher")
            #else
            false
            #endif
        }

        /// Speech through speech-dispatcher: the words come back from its
        /// index marks with the program's offsets, then the sync and the
        /// end; a stopped utterance's end isn't the next one's.
        @Test(.enabled(if: speechDispatcher)) func speechDispatcherSpeaks() throws {
            launchTestApp()
            _ = initToolbox()
            g_cpu!.pointee.a.7 = tb_NewPtr(65536, false, true) + 65536 - 16
            setenv("BLUEBOX_SPEECH_VOLUME", "0", 1)
            var why = [CChar](repeating: 0, count: 256)
            let ok = machine_set_speech_speechd(&why, why.count)
            try #require(ok, "\(why.withUnsafeBufferPointer { String(cString: $0.baseAddress!) })")
            defer { machine_set_speech_handler(nil, nil) }
            Self.words = []
            Self.syncs = []
            Self.done = 0
            let spec = tb_NewPtr(8, false, true)
            #expect(tb_MakeVoiceSpec(Int32(bitPattern: 0x6761_6C61), 20, spec) == 0) // Victoria
            let chp = tb_NewPtr(4, false, true)
            #expect(tb_NewSpeechChannel(spec, chp) == 0)
            let ch = rd32(chp)
            #expect(tb_SetSpeechInfo(ch, Int32(bitPattern: 0x7764_6362), native_register(Self.wordProc, "speechd word", 0)) == 0)
            #expect(tb_SetSpeechInfo(ch, Int32(bitPattern: 0x7379_6362), native_register(Self.syncProc, "speechd sync", 0)) == 0)
            #expect(tb_SetSpeechInfo(ch, Int32(bitPattern: 0x646E_6362), native_register(Self.doneProc, "speechd done", 0)) == 0)
            let said = "Hello there, [[rate 220]]world. [[sync 0x61626364]]Done."
            let text = tb_NewPtr(128, false, true)
            for (i, b) in said.utf8.enumerated() { wr8(text + UInt32(i), b) }
            func wait() {
                let until = Date().addingTimeInterval(20)
                while tb_SpeechBusy() != 0 && Date() < until { usleep(5000) }
            }
            #expect(tb_SpeakText(ch, text, UInt32(said.utf8.count)) == 0)
            wait()
            #expect(tb_SpeechBusy() == 0)
            #expect(Self.done == 1)
            #expect(Self.words.map(\.0) == [0, 6, 25, 51] && Self.words.map(\.1) == [5, 6, 6, 5], "\(Self.words)")
            #expect(Self.syncs == [0x6162_6364], "\(Self.syncs)")
            // A stopped utterance, then another: one end, the second's.
            Self.done = 0
            Self.words = []
            #expect(tb_SpeakText(ch, text, UInt32(said.utf8.count)) == 0)
            #expect(tb_StopSpeech(ch) == 0)
            #expect(tb_SpeakText(ch, text, 5) == 0)
            wait()
            #expect(Self.done == 1) // the second's; the stopped one says nothing
            #expect(Self.words.last.map { $0.0 == 0 && $0.1 == 5 } ?? false)
            // A voice of its own (eSpeak NG's whisper), on a channel of its own.
            #expect(tb_MakeVoiceSpec(Int32(bitPattern: 0x6761_6C61), 21, spec) == 0) // Whisper
            #expect(tb_NewSpeechChannel(spec, chp) == 0)
            let ch2 = rd32(chp)
            #expect(tb_SetSpeechInfo(ch2, Int32(bitPattern: 0x646E_6362), native_register(Self.doneProc, "speechd done 2", 0)) == 0)
            Self.done = 0
            #expect(tb_SpeakText(ch2, text, 5) == 0)
            wait()
            #expect(Self.done == 1)
            #expect(tb_DisposeSpeechChannel(ch2) == 0)
            #expect(tb_DisposeSpeechChannel(ch) == 0)
        }
    }
}

import BlueBoxHost
import Foundation
import Testing

/// The compatibility matrix (Compatibility.swift): its tables, the rows a
/// program gets, the doc made from it, hints, and compatibility reports.
@Suite(.trackedBlocks) struct CompatibilityMatrix {
    static let root = URL(fileURLWithPath: #filePath).deletingLastPathComponent().deletingLastPathComponent()
        .deletingLastPathComponent()

    /// docs/OPTIONS.md is made from the matrix; regenerate it with
    /// .build/release/bluebox compat-matrix --markdown > docs/OPTIONS.md
    @Test func docIsCurrent() throws {
        let doc = try String(contentsOf: Self.root.appendingPathComponent("docs/OPTIONS.md"), encoding: .utf8)
        #expect(doc == compatibilityMarkdown(),
                "docs/OPTIONS.md is out of date: .build/release/bluebox compat-matrix --markdown > docs/OPTIONS.md")
    }

    /// Every known... table in the sources is one of the matrix's (a table
    /// added on another branch is registered in compatibilityTables).
    @Test func everyTableIsInTheMatrix() throws {
        let fm = FileManager.default
        let sources = Self.root.appendingPathComponent("Sources")
        var declared: Set<String> = []
        let pattern = try NSRegularExpression(pattern: #"^(?:public\s+)?let\s+(known[A-Z]\w*)\s*:"#, options: .anchorsMatchLines)
        for case let url as URL in fm.enumerator(at: sources, includingPropertiesForKeys: nil)! where url.pathExtension == "swift" {
            let text = try String(contentsOf: url, encoding: .utf8)
            for m in pattern.matches(in: text, range: NSRange(text.startIndex..., in: text)) {
                declared.insert(String(text[Range(m.range(at: 1), in: text)!]))
            }
        }
        let registered = Set(compatibilityTables.map(\.name))
        #expect(declared.contains("knownDepthRequirements"))
        #expect(declared.subtracting(registered).isEmpty,
                "tables not in compatibilityTables (Sources/BlueBoxHost/Compatibility.swift): \(declared.subtracting(registered).sorted())")
    }

    /// Every row names its program and why, for an option the matrix knows,
    /// and no program has two rows for one option with the same key.
    @Test func rowsAreComplete() {
        let options = Set(compatOptions.map(\.name))
        var seen: Set<String> = []
        for r in compatibilityMatrix {
            #expect(!r.program.isEmpty, "a \(r.option) row for \(r.identity) has no program name")
            #expect(!r.why.isEmpty, "the \(r.option) row for \(r.program) has no reason")
            #expect(options.contains(r.option), "\(r.program): no option \(r.option) in compatOptions")
            #expect(seen.insert("\(r.identity) \(r.option)").inserted, "\(r.program): two \(r.option) rows")
        }
        #expect(compatibilityMatrix.count >= 30)
    }

    /// The QuickTime version a program sees, as Gestalt's 'qtim' says it
    /// (1.0 to Blue Box's 4.1.2), and Beyond The Wall's projectors, whose
    /// check refuses a version with a bug-fix digit, get 2.5.
    /// System versions: 6.0 to 9.2.2, and Mac OS X's in BCD (10.1 is 0x1010).
    @Test func systemVersions() {
        #expect(systemVersionValue("9.2.2") == 0x0922 && systemVersionValue("7.5") == 0x0750)
        #expect(systemVersionValue("10.1") == 0x1010 && systemVersionValue("10.4.9") == 0x1049)
        #expect(systemVersionValue("10.5") == nil && systemVersionValue("9.3") == nil && systemVersionValue("5.0") == nil)
    }

    @Test func quickTimeVersions() {
        #expect(quickTimeVersionValue("2.5") == 0x0250_8000)
        #expect(quickTimeVersionValue("4.1.2") == 0x0412_8000)
        #expect(quickTimeVersionValue("3.0") == 0x0300_8000)
        #expect(quickTimeVersionValue("4.2") == nil && quickTimeVersionValue("0.9") == nil)
        #expect(quickTimeVersionValue("x") == nil)
        let wall = ProgramIdentity(creator: 0x504A_3933, name: "Wall4")
        #expect(lookup(knownQuickTimeVersions, wall)?.value == "2.5")
        #expect(lookup(knownQuickTimeVersions, ProgramIdentity(creator: 0x504A_3933, name: "Other Projector")) == nil)
    }

    @Test func versionRanges() {
        #expect(parseVersion("1.1") == 0x0110)
        #expect(parseVersion("1.0.2") == 0x0102)
        #expect(parseVersion("10.2") == 0x1020)
        #expect(parseVersion("x") == nil)
        #expect(versionString(0x0110) == "1.1")
        #expect(versionString(0x0101) == "1.0.1")
        #expect(versionString(0x1020) == "10.2")
        let any = VersionRange.any, one: VersionRange = "1.1", span: VersionRange = "1.0-1.2", up: VersionRange = "2.0-"
        #expect(any.contains(nil) && any.contains(0x0300))
        #expect(one.contains(0x0110) && !one.contains(0x0100) && !one.contains(nil))
        #expect(span.contains(0x0100) && span.contains(0x0115) && span.contains(0x0120) && !span.contains(0x0121))
        #expect(up.contains(0x0200) && up.contains(0x0900) && !up.contains(0x0199))
        #expect([one.text, span.text, up.text, any.text] == ["1.1", "1.0-1.2", "2.0-", "any"])
        #expect(VersionRange(text: "1.2-1.0") == nil)
    }

    /// A table keyed by creator alone (as rows were written before
    /// versions) still compiles, and the narrowest key that fits wins.
    @Test func narrowestKeyWins() {
        let table: [ProgramKey: Known<String>] = [
            0x5445_5354: "plus",
            ProgramKey(0x5445_5354, versions: "2.0-"): Known("se", program: "Test 2", why: "later"),
            ProgramKey(0x5445_5354, versions: "2.1"): Known("classic", program: "Test 2.1", why: "only 2.1"),
            ProgramKey(0x5445_5354, name: "Test Editor"): Known("ii", program: "Test Editor", why: "by name"),
        ]
        func pick(_ v: UInt16?, name: String = "Test") -> String? {
            lookup(table, ProgramIdentity(creator: 0x5445_5354, name: name, version: v))?.value
        }
        #expect(pick(nil) == "plus")
        #expect(pick(0x0100) == "plus")
        #expect(pick(0x0200) == "se")
        #expect(pick(0x0210) == "classic")
        #expect(pick(nil, name: "test editor") == "ii")
        #expect(lookup(table, ProgramIdentity(creator: 0x4F54_4852)) == nil)
    }

    /// Spectre 1.1 (1.1d16, its 'vers' 1 reading 01 01, or any other 1.x
    /// Spe2) gets its depth and its 640x480 screen; Spectre Supreme (2.0.4,
    /// 2.0.5), a Spe2 without 'vers' and Spectre 1.0 ('Spec') only their
    /// depth; the Talking Moose by its desk accessory.
    @Test func programsGetTheirRows() {
        for v: UInt16 in [0x0100, 0x0101, 0x0110, 0x0199] {
            let spectre11 = knownRows(for: ProgramIdentity(creator: 0x5370_6532, version: v))
            #expect(Set(spectre11.map(\.option)) == ["depth", "screen"])
            #expect(spectre11.first { $0.option == "screen" }?.value == "640x480")
        }
        for v: UInt16? in [0x0200, 0x0204, 0x0205, nil] {
            #expect(knownRows(for: ProgramIdentity(creator: 0x5370_6532, version: v)).map(\.option) == ["depth"])
        }
        #expect(knownRows(for: ProgramIdentity(creator: 0x5370_6563, version: 0x0100)).map(\.option) == ["depth"])
        #expect(lookup(knownScreenRequirements, ProgramIdentity(creator: 0x5370_6532, version: 0x0101))?.program
                == "Spectre 1.1 (1.1d16)")
        let moose = knownRows(for: ProgramIdentity(creator: 0x444D_4F56, type: 0x6466_696C, deskAccessories: ["Talking Moose"]))
        #expect(Set(moose.map { "\($0.option) \($0.value)" }) == ["depth 1", "cpu 68000"])
        #expect(knownRows(for: ProgramIdentity(creator: 0x4341_5350)).map(\.value) == ["32"])
        // MazeWars has no creator of its own: known by its name, and only so.
        #expect(knownRows(for: ProgramIdentity(creator: 0x3F3F_3F3F, name: "MazeWars")).map(\.value) == ["plus"])
        #expect(knownRows(for: ProgramIdentity(creator: 0x3F3F_3F3F, name: "Other")).isEmpty)
        #expect(requiredDepth(program: ProgramIdentity(creator: 0x506F_C450), over: nil) == 8)
        #expect(requiredDepth(program: ProgramIdentity(creator: 0x506F_C450), over: 4) == nil)
        // Sierra's AGI interpreter: the 1987 builds (Leisure Suit Larry 1,
        // King's Quest, Space Quest) the compact Mac's screen, one bit deep;
        // the 1988 ones (King's Quest III ...) 16 colours, which they draw
        // only on a screen in slot space, as in 32-bit mode.
        for creator: UInt32 in [0x454D_4F4C, 0x454D_4F31, 0x454D_4F53] {
            #expect(Set(knownRows(for: ProgramIdentity(creator: creator)).map { "\($0.option) \($0.value)" })
                    == ["screen 512x342", "depth 1"])
            #expect(requiredDepth(program: ProgramIdentity(creator: creator), over: nil) == 1)
        }
        for creator: UInt32 in [0x454D_4F32, 0x454D_4F33, 0x454D_4F50, 0x454D_4F56] {
            let p = ProgramIdentity(creator: creator)
            #expect(Set(knownRows(for: p).map { "\($0.option) \($0.value)" }) == ["depth 4", "addressing 32"])
            #expect(requiredDepth(program: p, over: nil) == 4 && requiredDepth(program: p, over: 8) == 4)
            #expect(requiredDepth(program: p, over: 1) == nil && requiredDepth(program: p, over: 4) == nil)
            #expect(lookup(knownAddressing, p)?.value == 32)
        }
        // Chrystar Demo: 256 colours, and a screen no taller than its table of rows
        let chrystar = knownRows(for: ProgramIdentity(creator: 0x4352_5953))
        #expect(Set(chrystar.map { "\($0.option) \($0.value)" }) == ["depth 8", "screen 640x480"])
        #expect(knownRows(for: ProgramIdentity(creator: 0x4441_574B)).map { "\($0.option) \($0.value)" }
                == ["machine plus"]) // Blind Watchmaker
        // Pararena 1.x: accurate timing on whatever Mac the run is, its
        // default speed waiting for nothing; Pararena 2 ('RenA') waits for
        // the tick itself and gets nothing.
        #expect(knownRows(for: ProgramIdentity(creator: 0x7364_3231, version: 0x0130)).map { "\($0.option) \($0.value)" }
                == ["timing accurate"])
        #expect(knownRows(for: ProgramIdentity(creator: 0x5265_6E41)).isEmpty)
        let toyBox = knownRows(for: ProgramIdentity(creator: 0x3F3F_3F3F, name: "ToyBox 1.01"))
        #expect(Set(toyBox.map { "\($0.option) \($0.value)" }) == ["depth 8", "screen 640x480"])
        #expect(knownRows(for: ProgramIdentity(creator: 0x3F3F_3F3F, name: "Other")).isEmpty)
    }

    @Test func hintsNameTheCommand() {
        #expect(optionCommand(app: "/x/Prince of Persia", option: "depth", value: "8")
                == "bluebox set \"Prince of Persia\" depth 8")
        #expect(optionCommand(app: "Glypha", option: "machine", value: "se") == "bluebox run Glypha --machine se")
        #expect(optionHint(app: "a/Spectre", option: "depth", value: "8", why: "it asked for depth 8 at 32")
                == "it asked for depth 8 at 32; try `bluebox set Spectre depth 8`")
    }

    static func report(option: String? = "depth", value: String? = "8", what: String = "") -> CompatReport {
        CompatReport(program: ProgramIdentity(creator: 0x506F_C450, name: "Prince of Persia", version: 0x0100),
                     name: "Prince of Persia", option: option, value: value, reason: "asks for 256 colours",
                     blueBoxVersion: "1.0", options: [.init(name: "depth", value: "8", from: "matrix")],
                     lastStop: nil, hint: "it asked for depth 8 at 32; try `bluebox set \"Prince of Persia\" depth 8`")
    }

    /// A report makes the row an importer adds, and back from its JSON.
    @Test func reportMakesARow() throws {
        let r = Self.report()
        #expect(r.creator == "PoƒP" && r.creatorCode == "506FC450" && r.version == "1.0")
        let row = try #require(r.row)
        #expect(row.hasPrefix("// knownDepthRequirements\n"))
        #expect(row.contains("ProgramKey(0x506F_C450, versions: \"1.0\"): DepthRequirement(allowed: [8], preferred: 8, "
                             + "program: \"Prince of Persia\", why: \"asks for 256 colours\"),"))
        let back = try JSONDecoder().decode(CompatReport.self, from: Data(r.json.utf8))
        #expect(back == r)
        #expect(compatRowSource(report: back) == row)
        #expect(Self.report(option: nil, value: nil).row == nil)
    }

    /// The new-issue URL: the form, each field by its id, encoded, nothing
    /// longer than GitHub takes, and no paths.
    @Test func issueURL() throws {
        let url = compatIssueURL(Self.report(), whatHappened: "It quit at once & said \"256\".")
        let parts = try #require(URLComponents(url: url, resolvingAgainstBaseURL: false))
        #expect(parts.host == "github.com" && parts.path == "/zenwheel/bluebox/issues/new")
        let q = Dictionary((parts.queryItems ?? []).map { ($0.name, $0.value ?? "") }, uniquingKeysWith: { a, _ in a })
        #expect(q["template"] == "compat-report.yml" && q["labels"] == "compat-report")
        #expect(q["creator"] == "PoƒP" && q["option"] == "depth" && q["value"] == "8" && q["version"] == "1.0")
        #expect(q["what-happened"] == "It quit at once & said \"256\".")
        #expect(q["title"] == "Prince of Persia 1.0 needs depth 8")
        let json = try JSONDecoder().decode(CompatReport.self, from: Data(try #require(q["report-json"]).utf8))
        #expect(json.creatorCode == "506FC450")
        #expect(!url.absoluteString.contains("+") && !url.absoluteString.contains("/Users/"))
        let long = compatIssueURL(Self.report(), whatHappened: String(repeating: "ƒ long story ", count: 2000))
        #expect(long.absoluteString.count <= compatReportURLLimit)
        #expect(URLComponents(url: long, resolvingAgainstBaseURL: false)?.queryItems?.contains { $0.name == "report-json" } == true)
    }

    /// scripts/compat-reports.sh on a saved sample of `gh issue list
    /// --json number,title,body`: grouped, the issue form's edits taken,
    /// with the row (here the report's own, no bluebox given).
    @Test func reportsScriptGroups() throws {
        guard FileManager.default.isExecutableFile(atPath: "/opt/homebrew/bin/jq")
                || FileManager.default.isExecutableFile(atPath: "/usr/bin/jq") else { return }
        let json = Self.report().json
        func body(_ fields: String) -> String { fields + "### Report (JSON)\n\n```json\n\(json)\n```\n" }
        let issues: [[String: Any]] = [
            ["number": 3, "title": "a", "body": body("### Option\n\n_No response_\n\n")],
            ["number": 5, "title": "b", "body": body("### Why\n\nsame here\n\n")],
            ["number": 8, "title": "c", "body": body("### Option\n\ndepth\n\n### Value\n\n4\n\n")],
            ["number": 9, "title": "d", "body": "no report here"],
        ]
        let dir = testTempRoot.appendingPathComponent("compat-reports-\(getpid())")
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }
        let sample = dir.appendingPathComponent("issues.json")
        try JSONSerialization.data(withJSONObject: issues).write(to: sample)
        let p = Process()
        p.executableURL = URL(fileURLWithPath: "/bin/sh")
        p.arguments = [Self.root.appendingPathComponent("scripts/compat-reports.sh").path, "--from", sample.path]
        var env = ProcessInfo.processInfo.environment
        env["BLUEBOX"] = dir.appendingPathComponent("no-bluebox").path
        env["PATH"] = "/opt/homebrew/bin:/usr/bin:/bin"
        p.environment = env
        let out = Pipe()
        p.standardOutput = out
        try p.run()
        let text = String(decoding: out.fileHandleForReading.readToEndRetrying(), as: UTF8.self)
        p.waitUntilExit()
        #expect(p.terminationStatus == 0)
        #expect(text.contains("2 reports (#3, #5): Prince of Persia [PoƒP] 1.0: depth 8"), "\(text)")
        #expect(text.contains("why: same here"))
        #expect(text.contains("1 report (#8): Prince of Persia [PoƒP] 1.0: depth 4"))
        #expect(text.contains("ProgramKey(0x506F_C450, versions: \"1.0\"): DepthRequirement"))
        #expect(!text.contains("#9"))
    }
}

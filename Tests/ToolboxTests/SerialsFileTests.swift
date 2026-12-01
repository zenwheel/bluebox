import BlueBoxHost
import Foundation
import Testing

/// The user's serials file (Serials.swift): its rows, the one a program
/// gets, and where it is looked for.  Only made-up values, in files of
/// the tests' own.
@Suite(.trackedBlocks) struct SerialsFile {
    @Test func rowsAreRead() {
        var skipped: [Int] = []
        let rows = parseSerials("""
            # a comment
            DIM2\t2.0\t-\tname=Pat Q\torganization=Home\tserial=FAKE-1
            -\tany\tEscapePPC\tname=Pat Q\tEnter code=FAKE-2
            DIM2\tnot a version\t-\tserial=x
            ABCD\tany\t-
            0x0A0B0C0D\t1.0-1.2\t-\tfield3=FAKE-3

            """, skipped: &skipped)
        #expect(rows.count == 3)
        #expect(skipped == [4, 5])
        #expect(rows[0].creator == 0x4449_4D32 && rows[0].versions == "2.0" && rows[0].name == nil)
        #expect(rows[0].answers.map(\.label) == ["name", "organization", "serial"])
        #expect(rows[0].answers[2].text == "FAKE-1")
        #expect(rows[1].creator == nil && rows[1].name == "EscapePPC")
        #expect(rows[1].answers[1].label == "Enter code")
        #expect(rows[2].creator == 0x0A0B_0C0D && rows[2].versions == "1.0-1.2")
    }

    /// The best row: an exact version over any, a creator over a name.
    @Test func theBestRowFits() {
        var skipped: [Int] = []
        let rows = parseSerials("""
            DIM2\tany\t-\tserial=ANY
            DIM2\t2.0\t-\tserial=TWO
            -\tany\tAdobe Dimensions\tserial=BYNAME
            """, skipped: &skipped)
        let two = ProgramIdentity(creator: 0x4449_4D32, name: "Adobe Dimensions", version: parseVersion("2.0"))
        let one = ProgramIdentity(creator: 0x4449_4D32, name: "Adobe Dimensions", version: parseVersion("1.0"))
        let other = ProgramIdentity(creator: 0x5858_5858, name: "adobe dimensions")
        let none = ProgramIdentity(creator: 0x5858_5858, name: "Something")
        #expect(serialRow(rows, for: two)?.answers.first?.text == "TWO")
        #expect(serialRow(rows, for: one)?.answers.first?.text == "ANY")
        #expect(serialRow(rows, for: other)?.answers.first?.text == "BYNAME")
        #expect(serialRow(rows, for: none) == nil)
        #expect(serialsKey(two) == "DIM2\t2.0\tAdobe Dimensions")
        #expect(serialsKey(other) == "XXXX\tany\tadobe dimensions")
        #expect(creatorText(0x0000_0001) == "0x00000001")
    }

    @Test func itsPathIsTheUsersOrNamed() {
        #expect(serialsPath(environment: ["HOME": "/h"]) == "/h/VAM/serials.tsv")
        #expect(serialsPath(environment: ["HOME": "/h", "BLUEBOX_SERIALS": "/s/x.tsv"]) == "/s/x.tsv")
        #expect(serialsPath(environment: ["HOME": "/h", "BLUEBOX_SERIALS": ""]) == nil)
    }
}

import CCore
import CPU68K
import CPUPPC
import Foundation
import ForkStore
import Testing
import Toolbox

extension BlueBox {
    /// The JITs' persistent translation cache: blocks found by their code
    /// wherever it loads, checked against it, and made ahead of time.
    @Suite struct JITCache {
        // (Away from where the JIT's self-tests make and drop blocks again
        // and again, which leaves those addresses to the interpreter.)
        static let codeAt: UInt32 = 0x5400_0000
        static let movedTo: UInt32 = 0x5403_4560
        static let movedAgain: UInt32 = 0x5408_1238
        static let returnAt: UInt32 = 0x5400_F000

        /// mflr r31; li r3,0; li r4,10; mtctr r4; bl sub; bdnz .-4; mflr r5;
        /// mtlr r31; blr; nop; sub: addi r3,r3,step; blr.  r3 = 10 * step,
        /// r5 the address after the bl (a return address: the block's own).
        static func ppcCode(step: UInt32 = 3) -> [UInt32] {
            [0x7FE8_02A6, 0x3860_0000, 0x3880_000A, 0x7C89_03A6, 0x4800_0019, 0x4200_FFFC, 0x7CA8_02A6,
             0x7FE8_03A6, 0x4E80_0020, 0x6000_0000, 0x3863_0000 | step, 0x4E80_0020]
        }

        struct PPCRun {
            var r3: UInt32, r5: UInt32
            var translated: UInt64, fromCache: UInt64, moved: UInt64
        }

        func runPPC(_ code: [UInt32], at: UInt32) -> PPCRun {
            for (i, w) in code.enumerated() { wr32(at + UInt32(i * 4), w) }
            wr32(Self.returnAt, PPC_NATIVE_OP)
            var before = ppc_jit_stats()
            ppc_jit_get_stats(&before)
            var c = ppc_cpu()
            ppc_init(&c)
            c.native = { c, _ in c?.pointee.halted = true }
            c.pc = at
            c.lr = Self.returnAt
            _ = ppc_run(&c, 1000)
            var after = ppc_jit_stats()
            ppc_jit_get_stats(&after)
            let r3 = withUnsafeBytes(of: c.gpr) { $0.load(fromByteOffset: 3 * 4, as: UInt32.self) }
            let r5 = withUnsafeBytes(of: c.gpr) { $0.load(fromByteOffset: 5 * 4, as: UInt32.self) }
            return PPCRun(r3: r3, r5: r5, translated: after.translated - before.translated,
                          fromCache: after.from_cache - before.from_cache, moved: after.cache_moved - before.cache_moved)
        }

        /// The cache opened afresh from its file, nothing translated in memory.
        func reopenPPC(_ dir: String) {
            ppc_jit_flush()
            ppc_jit_enable(true, dir, "test-ppc.bbjit")
        }

        /// A block translated at one address is used at another: the code
        /// loaded elsewhere (a fragment in another place in the heap), its
        /// own address in the translation (the return address bl sets) put
        /// right for where it is now.  The first time it is found elsewhere
        /// it is translated there and compared, which finds where its
        /// address went; from then on it is used anywhere.
        @Test func powerPCBlocksAreFoundWhereverTheCodeLoads() throws {
            guard ppc_jit_available() else { return }
            bootMachine()
            let dir = tempDir().path
            defer { ppc_jit_flush(); ppc_jit_enable(false, nil, nil) }
            reopenPPC(dir)
            let first = runPPC(Self.ppcCode(), at: Self.codeAt)
            #expect(first.r3 == 30 && first.r5 == Self.codeAt + 20)
            #expect(first.translated > 0)
            reopenPPC(dir)
            let compared = runPPC(Self.ppcCode(), at: Self.movedTo)
            #expect(compared.r3 == 30 && compared.r5 == Self.movedTo + 20)
            #expect(compared.translated == first.translated && compared.fromCache == 0)
            reopenPPC(dir)
            let moved = runPPC(Self.ppcCode(), at: Self.movedAgain)
            #expect(moved.r3 == 30 && moved.r5 == Self.movedAgain + 20, "r3 \(moved.r3) r5 \(String(moved.r5, radix: 16))")
            #expect(moved.translated == 0 && moved.fromCache == first.translated && moved.moved == moved.fromCache,
                    "translated \(moved.translated), from the cache \(moved.fromCache) (\(moved.moved) moved)")
            // Back where it was first: the first record, as it was.
            reopenPPC(dir)
            let back = runPPC(Self.ppcCode(), at: Self.codeAt)
            #expect(back.r3 == 30 && back.r5 == Self.codeAt + 20 && back.translated == 0)
        }

        /// A record is used only where the guest code is the same: a block
        /// whose code changed is translated again.
        @Test func staleGuestCodeIsNotUsed() {
            guard ppc_jit_available() else { return }
            bootMachine()
            let dir = tempDir().path
            defer { ppc_jit_flush(); ppc_jit_enable(false, nil, nil) }
            reopenPPC(dir)
            _ = runPPC(Self.ppcCode(step: 3), at: Self.codeAt)
            reopenPPC(dir)
            let changed = runPPC(Self.ppcCode(step: 5), at: Self.codeAt)
            #expect(changed.r3 == 50)
            #expect(changed.translated >= 1 && changed.fromCache >= 1)
        }

        /// Blocks made ahead of time (ppc_jit_pretranslate, as bluebox
        /// pretranslate makes them) are what the run uses.
        @Test func aheadOfTimeBlocksAreUsed() {
            guard ppc_jit_available() else { return }
            bootMachine()
            let dir = tempDir().path
            defer { ppc_jit_flush(); ppc_jit_enable(false, nil, nil) }
            reopenPPC(dir)
            let code = Self.ppcCode()
            for (i, w) in code.enumerated() { wr32(Self.codeAt + UInt32(i * 4), w) }
            var made = 0
            for i in 0..<code.count {
                var ninsn: UInt32 = 0
                if ppc_jit_pretranslate(Self.codeAt + UInt32(i * 4), &ninsn) > 0 && ninsn > 0 { made += 1 }
            }
            #expect(made >= 4)
            reopenPPC(dir)
            let run = runPPC(code, at: Self.movedTo)
            #expect(run.r3 == 30 && run.translated == 0 && run.fromCache > 0)
        }

        /// 68k: MOVEQ #0,D0; MOVEQ #9,D1; loop: BSR.S sub; DBRA D1,loop;
        /// LEA (0,PC),A2 (the code's own address + 12); BRA *; sub: ADDQ.L #3,D0; RTS.
        static let m68kCode: [UInt16] = [0x7000, 0x7209, 0x610A, 0x51C9, 0xFFFC, 0x45FA, 0x0000, 0x60FE,
                                          0x5680, 0x4E75]

        @Test func m68kBlocksAreFoundWhereverTheCodeLoads() {
            guard cpu_jit_available() else { return }
            bootMachine()
            let dir = tempDir().path
            defer { cpu_jit_flush(); cpu_jit_enable(false, nil, nil) }
            var results: [(UInt32, UInt32, UInt64, UInt64)] = []
            for at in [Self.codeAt, Self.movedTo, Self.movedAgain] {
                cpu_jit_flush()
                cpu_jit_enable(true, dir, "test-68k.bbjit")
                for (i, w) in Self.m68kCode.enumerated() { wr16(at + UInt32(i * 2), w) }
                var before = cpu_jit_stats()
                cpu_jit_get_stats(&before)
                var c = cpu68k()
                cpu_init(&c)
                c.model = 68040
                c.pc = at
                _ = cpu_run(&c, 200)
                var after = cpu_jit_stats()
                cpu_jit_get_stats(&after)
                results.append((c.d.0, c.a.2, after.translated - before.translated, after.from_cache - before.from_cache))
            }
            #expect(results[0].0 == 30 && results[0].1 == Self.codeAt + 0x0C)
            #expect(results[1].0 == 30 && results[1].1 == Self.movedTo + 0x0C)
            #expect(results[2].0 == 30 && results[2].1 == Self.movedAgain + 0x0C)
            // Translated, compared (the first time elsewhere), then found.
            #expect(results[0].2 > 0 && results[1].2 == results[0].2 && results[2].2 == 0 && results[2].3 == results[0].2,
                    "translated \(results.map(\.2)), from the cache \(results.map(\.3))")
        }

        /// The cache file is named after the program, not where it is.
        @Test func theCacheFileFollowsTheApplication() throws {
            var names: [String] = []
            for (folder, file) in [("one", "Game"), ("two", "Game"), ("one", "Other")] {
                let dir = tempDir().appendingPathComponent(folder)
                try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
                let path = dir.appendingPathComponent(file).path
                var fork = buildFork([TestResource(type: "CODE", id: 0, data: [0, 0, 0, 0])])
                var f = mac_file()
                fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
                var err = [CChar](repeating: 0, count: 256)
                #expect(appledouble_write(path, &f, &err, err.count))
                var out = [CChar](repeating: 0, count: 32)
                machine_jit_cache_name(path, &out, out.count)
                names.append(String(cString: out))
            }
            #expect(names[0] == names[1] && names[0] != names[2])
        }

        /// A 68k application translated ahead of time from its jump table
        /// (bluebox pretranslate), then run from another folder: its
        /// blocks come from the cache.
        @Test func m68kApplicationTranslatedAheadOfTime() throws {
            guard cpu_jit_available() else { return }
            let cache = tempDir().path
            defer { machine_set_jit(false, nil); cpu_jit_flush() }
            // The routine above, ending in _ExitToShell instead of BRA *.
            var body = Self.m68kCode
            body[7] = 0xA9F4
            let code1 = cat(be16(0), be16(1), body.flatMap { be16(Int($0)) })
            let jt = cat(be16(0), be16(0x3F3C), be16(1), be16(0xA9F0))
            let code0 = cat(be32(40), be32(256), be32(8), be32(32), jt)
            let size = cat(be16(0x0080), be32(0x80000), be32(0x80000))
            var fork = buildFork([TestResource(type: "CODE", id: 0, data: code0),
                                  TestResource(type: "CODE", id: 1, data: code1),
                                  TestResource(type: "SIZE", id: -1, data: size)])
            var paths: [String] = []
            for folder in ["first", "moved"] {
                let dir = tempDir().appendingPathComponent(folder)
                try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
                let path = dir.appendingPathComponent("AOT Test").path
                var f = mac_file()
                fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
                var err = [CChar](repeating: 0, count: 256)
                #expect(appledouble_write(path, &f, &err, err.count))
                paths.append(path)
            }
            bootMachine()
            #expect(machine_set_jit(true, cache))
            var err = [CChar](repeating: 0, count: 256)
            #expect(machine_launch(paths[0], &err, err.count), "\(String(cString: err))")
            var summary = [CChar](repeating: 0, count: 256)
            #expect(machine_pretranslate(&summary, summary.count))
            let line = String(cString: summary)
            let blocks = Int(line.dropFirst("68k: ".count).prefix { $0.isNumber }) ?? 0
            #expect(line.hasPrefix("68k: ") && blocks >= 5, "\(line)")

            bootMachine()
            #expect(machine_set_jit(true, cache))
            #expect(machine_launch(paths[1], &err, err.count), "\(String(cString: err))")
            var before = cpu_jit_stats()
            cpu_jit_get_stats(&before)
            _ = machine_run(10_000)
            var after = cpu_jit_stats()
            cpu_jit_get_stats(&after)
            // All but the jump table's entry (a JMP to where the segment is
            // this time) come from the cache.
            #expect(after.from_cache - before.from_cache >= 5, "from the cache \(after.from_cache - before.from_cache)")
            #expect(after.translated - before.translated <= 2, "translated \(after.translated - before.translated)")
        }

        /// The cache file's index: records written past it are read when
        /// the file is opened; a big file's are found through it; a record
        /// cut short at the end is dropped.
        @Test func theCacheFileKeepsItsRecords() throws {
            let dir = tempDir().path
            let name = "records.bbjit"
            let build: UInt64 = 0x1234_5678_9ABC
            let n = 5000
            func add(_ c: OpaquePointer, _ i: Int) {
                let guest = be32(UInt32(i))
                let body = (0..<8).flatMap { be32(UInt32(i * 8 + $0)) }
                guest.withUnsafeBufferPointer { g in
                    body.withUnsafeBufferPointer { b in
                        var r = jit_cache_rec(key: UInt64(i) &* 0x9E37_79B9_7F4A_7C15, pc: UInt32(i * 4), ninsn: 1,
                                              guest_len: 4, flags: 0, body_len: UInt32(body.count),
                                              guest: g.baseAddress, body: b.baseAddress)
                        jit_cache_add(c, &r)
                    }
                }
            }
            func found(_ c: OpaquePointer, _ i: Int) -> Bool {
                guard let r = jit_cache_next(c, UInt64(i) &* 0x9E37_79B9_7F4A_7C15, nil) else { return false }
                return r.pointee.pc == UInt32(i * 4) && r.pointee.body_len == 32 && r.pointee.body[3] == UInt8((i * 8) & 0xFF)
            }
            var c = try #require(jit_cache_open(dir, name, build))
            for i in 0..<n { add(c, i) }
            jit_cache_close(c) // (writes the index)
            #expect(FileManager.default.fileExists(atPath: dir + "/" + name + ".idx"))
            c = try #require(jit_cache_open(dir, name, build))
            #expect((0..<n).allSatisfy { found(c, $0) })
            add(c, n) // past the index's end
            jit_cache_close(c)
            // A record cut short.
            let handle = try FileHandle(forWritingTo: URL(fileURLWithPath: dir + "/" + name))
            handle.seekToEndOfFile()
            handle.write(Data([0x42, 0x4C, 0x4B, 0x32, 1, 2, 3]))
            handle.closeFile()
            c = try #require(jit_cache_open(dir, name, build))
            #expect(found(c, 0) && found(c, n - 1) && found(c, n) && !found(c, n + 1))
            var records: UInt64 = 0, bytes: UInt64 = 0
            jit_cache_counts(c, &records, &bytes)
            #expect(records == UInt64(n + 1))
            jit_cache_close(c)
            let size = try FileManager.default.attributesOfItem(atPath: dir + "/" + name)[.size] as? UInt64
            #expect(size == bytes)
            // Another translator's build reads nothing.
            c = try #require(jit_cache_open(dir, name, build + 1))
            #expect(!found(c, 0))
            jit_cache_close(c)
        }
    }
}

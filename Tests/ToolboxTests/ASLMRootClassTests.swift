import CCore
import CPU68K
import CPUPPC
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// The Shared Library Manager's root classes (aslm_coll.c), for 68k and PowerPC code:
    /// made through their constructors and NewObject and called through their vtables as
    /// code built with Apple's headers calls them, slots and fields as Apple's 2.0 manager
    /// has them.
    @Suite(.serialized) struct ASLMRootClasses {
        /// A run with a client of the manager for one processor's code.
        struct Env {
            let ppc: Bool
            let client: UInt32
            let pool: UInt32

            init(ppc: Bool) {
                launchTestApp()
                self.ppc = ppc
                var client: UInt32 = 0
                if ppc {
                    _ = cfm_ppc_cpu()
                    let root = rd32(rd32(ppc_data_export("__gSLMGlobal")) + 0x10)
                    let v = tb_NewPtr(4, true, true), frame = tb_NewPtr(0x90, true, true)
                    var a: [UInt32] = [root, v, frame, 0, 0, 0, 0]
                    _ = ppc_call(rd32(rd32(root) + 0x74), &a, 7)
                    client = rd32(v)
                } else {
                    let stack = tb_NewPtr(65536, false, true)
                    g_cpu!.pointee.a.7 = stack + 65536 - 16
                    aslm_prepare68()
                    let root = rd32(rd32(rd32(0x2B6) + 0x10C) + 0x10)
                    let v = tb_NewPtr(4, true, true)
                    var a: [UInt32] = [root, v, 0, 0, 0, 0, 0]
                    _ = aslm_call68(rd32(rd32(root) + 0x9C), 7, &a)
                    client = rd32(v)
                }
                self.client = client
                // A TStandardPool of the client's, NewObject's.
                let err = tb_NewPtr(2, true, true)
                var a: [UInt32] = [client, Env.cString("!$stdp"), err, 0]
                let fn = rd32(rd32(client) + 0x24)
                pool = ppc ? ppc_call(fn, &a, 4) : aslm_call68(fn, 4, &a)
            }

            static func cString(_ s: String) -> UInt32 {
                let p = tb_NewPtr(Int32(s.utf8.count + 1), true, true)
                for (i, b) in s.utf8.enumerated() { wr8(p + UInt32(i), b) }
                return p
            }

            func call(_ fn: UInt32, _ args: [UInt32]) -> UInt32 {
                var a = args
                return ppc ? ppc_call(fn, &a, Int32(a.count)) : aslm_call68(fn, Int32(a.count), &a)
            }

            /// A virtual method by its slot.
            func m(_ obj: UInt32, _ slot: UInt32, _ args: [UInt32] = []) -> UInt32 {
                call(rd32(rd32(obj) + 4 * slot), [obj] + args)
            }

            /// Room from the pool (its Allocate, slot 9).
            func room(_ size: UInt32) -> UInt32 { m(pool, 9, [size]) }

            /// An object of a root class made by one of its constructors (its place in the
            /// export table, as a constructor stub numbers it).
            func make(_ id: String, size: UInt32, ctor: Int32 = 1, _ args: [UInt32] = []) -> UInt32 {
                let obj = room(size)
                _ = call(aslm_root_export(id, 1, ctor, ppc), [obj] + args)
                return obj
            }

            func newObject(_ id: String) -> UInt32 {
                let err = tb_NewPtr(2, true, true)
                return m(client, 9, [Env.cString(id), err, 0])
            }

            /// A routine of the processor's code: 68k words, or PowerPC words and its vector.
            func routine(_ words68: [UInt16], _ wordsPPC: [UInt32]) -> UInt32 {
                if ppc {
                    let code = tb_NewPtr(Int32(wordsPPC.count * 4), true, true)
                    for (i, w) in wordsPPC.enumerated() { wr32(code + UInt32(4 * i), w) }
                    let tv = tb_NewPtr(8, true, true)
                    wr32(tv, code)
                    return tv
                }
                let code = tb_NewPtr(Int32(words68.count * 2), true, true)
                for (i, w) in words68.enumerated() { wr16(code + UInt32(2 * i), w) }
                return code
            }

            /// An operation's proc: the operation put in its parameter's log (+0 the count,
            /// the operations after).
            var logProc: UInt32 {
                routine([0x206F, 0x0004, 0x2268, 0x0008, 0x2011, 0x5291, 0xE588, 0x2388, 0x0804, 0x4E75],
                        [0x8083_0008, 0x80A4_0000, 0x38C5_0001, 0x90C4_0000, 0x54A5_103A, 0x7CA5_2214, 0x9065_0004,
                         0x4E80_0020])
            }

            func items(_ coll: UInt32) -> [UInt32] {
                let it = m(coll, 9, [0])
                var out: [UInt32] = []
                while out.count < 1000 {
                    let x = m(it, 10)
                    if x == 0 { break }
                    out.append(x)
                }
                _ = m(it, 1, [1])
                return out
            }
        }

        @Test(arguments: [false, true]) func aSimpleListKeepsItsItems(ppc: Bool) {
            let e = Env(ppc: ppc)
            #expect(e.pool != 0)
            let list = e.make("!$slst", size: 32, ctor: 3, [e.pool])
            #expect(rd32(list + 0x1C) == e.pool) // its links' pool
            #expect(e.m(list, 37, [0x100]) == 0 && e.m(list, 37, [0x200]) == 0) // AddLast
            #expect(e.m(list, 36, [0x50]) == 0) // AddFirst
            #expect(e.m(list, 10, [0x300]) == 0) // Add
            #expect(rd32(list + 8) == 4)
            #expect(e.m(list, 32) == 0x50 && e.m(list, 33) == 0x300) // First, Last
            #expect(Int16(truncatingIfNeeded: e.m(list, 12, [0x300])) == -3134) // AddUnique: there
            #expect(e.items(list) == [0x50, 0x100, 0x200, 0x300])
            #expect(e.m(list, 18, [0x200]) & 0xFF == 1 && e.m(list, 18, [0x999]) & 0xFF == 0) // Member
            #expect(e.m(list, 19, [2]) == 0x200) // At
            // An iterator: RemoveCurrent takes out what Next gave.
            let it = e.m(list, 9, [0])
            #expect(e.m(it, 10) == 0x50 && e.m(it, 10) == 0x100)
            #expect(e.m(it, 12) & 0xFF == 1 && rd32(list + 8) == 3)
            #expect(e.m(it, 10) == 0x200 && e.m(it, 10) == 0x300 && e.m(it, 10) == 0)
            #expect(e.m(it, 11) & 0xFF == 1) // IterationComplete
            _ = e.m(it, 9) // Reset
            #expect(e.m(it, 10) == 0x50)
            _ = e.m(it, 1, [1])
            // A match object: its key compared with the items.
            let match = e.make("!$pmob", size: 20, ctor: 3, [0x200, 0, 0, 0])
            #expect(e.m(list, 17, [match]) == 0x200) // Member(match)
            #expect(e.m(list, 15, [match]) == 0x200 && rd32(list + 8) == 2) // Remove(match)
            #expect(e.m(list, 16, [0x50]) & 0xFF == 1) // Remove(item)
            #expect(e.m(list, 34) == 0x300 && rd32(list + 8) == 0) // RemoveFirst
            // DeleteAll frees items of a pool with operator delete.
            let blocks = rd32(e.pool + 0x30)
            for _ in 0..<3 { _ = e.m(list, 37, [e.room(12)]) }
            #expect(rd32(e.pool + 0x30) == blocks + 6) // three items, three links
            _ = e.m(list, 14, [0])
            #expect(rd32(list + 8) == 0 && rd32(e.pool + 0x30) == blocks)
            _ = e.m(list, 1, [1]) // its destructor, its room freed
            #expect(rd32(e.pool + 0x30) == blocks - 1)
            // NewObject makes one: a list of links only (no pool), as Apple's.
            let bare = e.newObject("!$slst")
            #expect(bare != 0 && rd32(bare + 0x1C) == 0)
            #expect(Int16(truncatingIfNeeded: e.m(bare, 37, [1])) == -3126)
            let link = e.room(8)
            wr32(link + 4, 0x77)
            _ = e.m(bare, 31, [link]) // AddLastLink
            #expect(e.m(bare, 26) == link && e.m(bare, 32) == 0x77 && e.m(bare, 28) == link)
        }

        @Test(arguments: [false, true]) func aPriorityListKeepsItsOrder(ppc: Bool) {
            let e = Env(ppc: ppc)
            let list = e.make("!$plst", size: 32, ctor: 3, [e.pool])
            for (item, pri) in [(0xA, 5), (0xB, 1), (0xC, 5), (0xD, 9)] as [(UInt32, UInt32)] {
                #expect(e.m(list, 39, [item, pri]) == 0)
            }
            _ = e.m(list, 36, [0xE]) // AddFirst: priority 0
            _ = e.m(list, 37, [0xF]) // AddLast: the lowest
            #expect(e.items(list) == [0xE, 0xB, 0xA, 0xC, 0xD, 0xF])
        }

        @Test(arguments: [false, true]) func aHashListFindsItsItems(ppc: Bool) {
            let e = Env(ppc: ppc)
            let hl = e.newObject("!$hsls")
            #expect(hl != 0 && rd32(hl + 0x20) == 103 && e.m(hl, 2) & 0xFF == 1)
            for i in 1...300 { #expect(e.m(hl, 10, [UInt32(i * 16)]) == 0) }
            #expect(rd32(hl + 8) == 300)
            #expect(e.m(hl, 18, [160]) & 0xFF == 1 && e.m(hl, 18, [161]) & 0xFF == 0)
            #expect(Int16(truncatingIfNeeded: e.m(hl, 12, [160])) == -3134)
            #expect(e.m(hl, 16, [160]) & 0xFF == 1 && rd32(hl + 8) == 299)
            #expect(Set(e.items(hl)).count == 299)
            // Grow: the next prime, everything found again.
            #expect(e.m(hl, 22, [500]) == 0 && rd32(hl + 0x20) == 503)
            #expect(e.m(hl, 18, [4800]) & 0xFF == 1 && e.items(hl).count == 299)
            let stats = e.room(20)
            _ = e.m(hl, 23, [stats])
            #expect(rd32(stats) + rd32(stats + 4) + rd32(stats + 8) == 503)
            #expect(e.m(hl, 25, [97]) & 0xFF == 1 && e.m(hl, 25, [91]) & 0xFF == 0 && e.m(hl, 26, [7]) == 13)
            // An iterator with a match object walks the match's bucket alone.
            let match = e.make("!$pmob", size: 20, ctor: 3, [4800, 0, 0, 0])
            let it = e.make("!$hsit", size: 36, ctor: 3, [hl, match])
            #expect(e.m(it, 10) == 4800 && e.m(it, 10) == 0 && e.m(it, 11) & 0xFF == 1)
            // A hash object of a proc (item >> 4), on a list of 7 (13) buckets.
            let hashProc = e.routine([0x202F, 0x0004, 0xE888, 0x4E75], [0x5463_E13E, 0x4E80_0020])
            let hash = e.make("!$phob", size: 8, ctor: 3, [hashProc])
            #expect(e.m(hash, 9, [0x50]) == 5)
            let small = e.make("!$hsls", size: ppc ? 48 : 46, ctor: 4, [hash, 7, e.pool])
            #expect(rd32(small + 0x20) == 13 && rd32(small + 0x14) == hash)
            for i in 1...26 { _ = e.m(small, 10, [UInt32(i << 4)]) }
            #expect(e.m(small, 18, [25 << 4]) & 0xFF == 1 && e.items(small).count == 26)
            _ = e.m(small, 13) // RemoveAll
            #expect(rd32(small + 8) == 0 && e.items(small).isEmpty)
        }

        @Test(arguments: [false, true]) func schedulersRunOperations(ppc: Bool) {
            let e = Env(ppc: ppc)
            let log = e.room(64)
            for k in 0..<16 { wr32(log + UInt32(4 * k), 0) }
            let proc = e.logProc
            let ops = (0..<3).map { _ in e.make("!$oper", size: 28, ctor: 5, [proc, log]) }
            #expect(rd32(ops[0] + 0x10) == ops[0] && rd32(ops[0] + 0x14) == 0x7FFF_FFFF)
            // A priority scheduler keeps them, by priority, until Execute.
            let sched = e.newObject("!$prsk")
            for (op, pri) in zip(ops, [3, 1, 2] as [UInt32]) {
                wr32(op + 0x14, pri)
                _ = e.m(sched, 13, [op])
            }
            #expect(rd32(log) == 0 && e.m(sched, 12) & 0xFF == 0)
            _ = e.m(sched, 14)
            #expect(rd32(log) == 3 && rd32(log + 4) == ops[1] && rd32(log + 8) == ops[2] && rd32(log + 12) == ops[0])
            #expect(e.m(sched, 12) & 0xFF == 1)
            // Cancelled, it doesn't run.
            _ = e.m(sched, 13, [ops[0]])
            #expect(e.m(sched, 9, [ops[0]]) & 0xFF == 1)
            _ = e.m(sched, 14)
            #expect(rd32(log) == 3)
            // An immediate serial scheduler runs one at once.
            let serial = e.make("!$srsk", size: 44, ctor: 3, [1])
            _ = e.m(serial, 13, [ops[2]])
            #expect(rd32(log) == 4 && rd32(log + 16) == ops[2])
            // A task scheduler's run at task time.
            let task = e.newObject("!$task")
            _ = e.m(task, 13, [ops[1]])
            #expect(rd32(log) == 4)
            aslm_task_time()
            #expect(rd32(log) == 5 && rd32(log + 20) == ops[1])
            _ = e.m(task, 1, [1])
            _ = e.m(sched, 1, [1])
        }

        @Test(arguments: [false, true]) func notifiersSemaphoresAndTDynamic(ppc: Bool) {
            let e = Env(ppc: ppc)
            let cells = e.room(12)
            let proc = e.routine([0x206F, 0x0004, 0x20AF, 0x0008, 0x216F, 0x000C, 0x0004, 0x216F, 0x0010, 0x0008, 0x4E75],
                                 [0x9083_0000, 0x90A3_0004, 0x90C3_0008, 0x4E80_0020])
            let n = e.make("!$pnot", size: 16, ctor: 3, [proc, cells])
            _ = e.m(n, 9, [0xFFFF_FFFF, 5, 0x1234])
            #expect(rd32(cells) == 0xFFFF_FFFF && rd32(cells + 4) == 5 && rd32(cells + 8) == 0x1234)
            let sem = e.make("!$sema", size: 8)
            _ = e.m(sem, 9)
            #expect(e.m(sem, 11) & 0xFF == 1 && rd16(sem + 6) == 2)
            _ = e.m(sem, 10)
            #expect(rd16(sem + 6) == 1)
            // TDynamic's methods: IsValid, and the object's address in hex.
            let buf = e.room(16)
            #expect(e.m(sem, 2) & 0xFF == 1 && e.m(sem, 6, [buf]) == buf)
            #expect(rd8(buf) != 0)
            // A list is a TCollection, TDynamic's; not a TScheduler.
            let list = e.newObject("!$slst")
            let err = tb_NewPtr(2, true, true)
            #expect(e.m(e.client, 14, [list, Env.cString("!$coll"), err]) == list)
            #expect(e.m(e.client, 14, [list, Env.cString("!$sked"), err]) == 0)
            #expect(e.m(e.client, 13, [Env.cString("!$plst"), Env.cString("!$coll")]) == 0)
        }

        /// A client's own data (TLibraryManager +$8C, +$90), and system mode (+$60, +$64).
        @Test(arguments: [false, true]) func aClientKeepsItsData(ppc: Bool) {
            let e = Env(ppc: ppc)
            #expect(e.m(e.client, 0x90 / 4, [3]) == 0)
            #expect(e.m(e.client, 0x8C / 4, [3, 0xCAFE]) == 0 && e.m(e.client, 0x8C / 4, [0, 7]) == 0)
            #expect(e.m(e.client, 0x90 / 4, [3]) == 0xCAFE && e.m(e.client, 0x90 / 4, [0]) == 7)
            #expect(e.m(e.client, 0x60 / 4) & 0xFF == 0 && e.m(e.client, 0x60 / 4) & 0xFF == 1)
            #expect(e.m(e.client, 0x64 / 4) & 0xFF == 1 && e.m(e.client, 0x64 / 4) & 0xFF == 0)
            let out = tb_NewPtr(4, true, true)
            #expect(e.m(e.client, 0x80 / 4, [0x42, 16, out]) == 0 && rd32(out) != 0)
            let block = rd32(out)
            #expect(Int16(truncatingIfNeeded: e.m(e.client, 0x80 / 4, [0x42, 16, out])) == -3134 && rd32(out) == block)
        }
    }
}

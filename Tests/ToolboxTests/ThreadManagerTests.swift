import CCore
import CPU68K
import Foundation
import Testing
import Toolbox

extension BlueBox {
    @Suite struct ThreadManager {
        init() { bootMachine() }

        func code(_ words: [UInt16]) -> UInt32 {
            let p = tb_NewPtr(Int32(words.count * 2), false, false)
            for (i, w) in words.enumerated() { wr16(p + UInt32(i * 2), w) }
            return p
        }

        func hi(_ v: UInt32) -> UInt16 { UInt16(v >> 16) }
        func lo(_ v: UInt32) -> UInt16 { UInt16(v & 0xFFFF) }

        /// YieldToAnyThread: YieldToThread(kNoThreadID), its result dropped.
        let yield: [UInt16] = [0x4267, 0x42A7, 0x303C, 0x0205, 0xABF2, 0x548F]

        /// A cooperative thread runs when the application thread yields, yields
        /// back, runs again, and its entry routine's result reaches threadResult.
        @Test func cooperativeThreadsTakeTurns() {
            let stack = tb_NewPtr(65536, false, true)
            g_cpu!.pointee.a.7 = stack + 65536 - 16
            let vars = tb_NewPtr(24, false, true) // made, result, step1, step2, main
            let made = vars, result = vars + 4, step1 = vars + 8, step2 = vars + 12, main = vars + 16
            // pascal void *entry(void *param)
            let entry = code(
                [0x23FC, 0, 1, hi(step1), lo(step1)] // MOVE.L #1,step1
                    + yield
                    + [0x23FC, 0, 2, hi(step2), lo(step2)] // MOVE.L #2,step2
                    + [0x205F, 0x588F, 0x2EBC, 0x0000, 0x1234, 0x4ED0]) // return $1234
            let app = code(
                [0x4267, 0x2F3C, 0, 1, 0x4879, hi(entry), lo(entry), 0x42A7, 0x42A7, 0x42A7,
                 0x4879, hi(result), lo(result), 0x4879, hi(made), lo(made),
                 0x303C, 0x0E03, 0xABF2, 0x548F] // NewThread(cooperative, entry, nil, 0, 0, &result, &made)
                    + yield // the thread runs to its first yield
                    + [0x2039, hi(step1), lo(step1), 0x23C0, hi(main), lo(main)] // main := step1
                    + yield // the thread finishes
                    + [0x4E75])
            guest_call(app)
            #expect(rd32(made) > 2)
            #expect(rd32(main) == 1)      // the thread had run once when the application resumed
            #expect(rd32(step2) == 2)     // and ran on when it yielded again
            #expect(rd32(result) == 0x1234)
            let state = tb_NewPtr(4, false, true)
            #expect(tb_GetThreadState(Int32(bitPattern: rd32(made)), state) == -618) // gone: threadNotFoundErr
            #expect(tb_GetCurrentThread(state) == 0 && rd32(state) == 2) // back in the application thread
        }

        /// A thread disposed of by another while it waits has its host
        /// thread leave, rather than wait for good.
        @Test func aDisposedWaitingThreadsHostThreadLeaves() {
            let stack = tb_NewPtr(65536, false, true)
            g_cpu!.pointee.a.7 = stack + 65536 - 16
            let made = tb_NewPtr(4, false, true)
            let entry = code(yield + [0x60F2]) // loop { YieldToAnyThread }
            let app = code(
                [0x4267, 0x2F3C, 0, 1, 0x4879, hi(entry), lo(entry), 0x42A7, 0x42A7, 0x42A7,
                 0x42A7, 0x4879, hi(made), lo(made),
                 0x303C, 0x0E03, 0xABF2, 0x548F] // NewThread(cooperative, entry, nil, 0, 0, nil, &made)
                    + yield // the thread runs to its yield
                    + [0x4E75])
            #expect(threads_host_running() == 0) // none left from another machine
            guest_call(app)
            #expect(threads_host_running() == 1)
            #expect(tb_DisposeThread(Int32(bitPattern: rd32(made)), 0, 0) == 0)
            let until = Date().addingTimeInterval(5)
            while threads_host_running() != 0 && Date() < until { usleep(1000) }
            #expect(threads_host_running() == 0)
        }

        /// NewThread's arguments pushed for the given style and entry, the
        /// thread's ID to `made`, then the call (its OSErr dropped).
        func newThread(_ style: UInt16, _ entry: UInt32, made: UInt32) -> [UInt16] {
            [0x4267, 0x2F3C, 0, style, 0x4879, hi(entry), lo(entry), 0x42A7, 0x42A7, 0x42A7, 0x42A7,
             0x4879, hi(made), lo(made), 0x303C, 0x0E03, 0xABF2, 0x548F]
        }
        /// ADDQ.L #1,counter; BRA.S to it: a loop that never yields.
        func spin(_ counter: UInt32) -> [UInt16] { [0x52B9, hi(counter), lo(counter), 0x60F8] }
        /// SetThreadScheduler(proc).
        func setScheduler(_ proc: UInt32) -> [UInt16] {
            [0x4267, 0x2F3C, hi(proc), lo(proc), 0x303C, 0x0209, 0xABF2, 0x548F]
        }

        /// The application's code run at its own level, as a program's is
        /// (not in a call from native code), for n of its instructions.
        func runApp(_ words: [UInt16], _ n: UInt64) {
            let stack = tb_NewPtr(65536, false, true)
            g_cpu!.pointee.a.7 = stack + 65536 - 16
            g_cpu!.pointee.pc = code(words)
            g_cpu!.pointee.halted = false
            _ = machine_run(n)
        }

        func dispose(_ made: UInt32...) {
            for m in made where rd32(m) != 0 { _ = tb_DisposeThread(Int32(bitPattern: rd32(m)), 0, 0) }
            let until = Date().addingTimeInterval(5)
            while threads_host_running() != 0 && Date() < until { usleep(1000) }
        }

        /// A 68k program's preemptive thread gets the processor at the end
        /// of the application thread's time slice although neither ever
        /// yields, and gives it back at the end of its own; the custom
        /// scheduler is asked at each preemption, told which cooperative
        /// thread was interrupted.
        @Test func preemptiveThreadsAreTimeSliced() {
            let vars = tb_NewPtr(16, false, true)
            let made = vars, main = vars + 4, pre = vars + 8, interrupted = vars + 12
            // pascal ThreadID sched(SchedulerInfoRecPtr): notes InterruptedCoopThreadID, answers kNoThreadID
            let sched = code([0x206F, 0x0004, 0x4AA8, 0x000C, 0x6706, 0x23E8, 0x000C, hi(interrupted), lo(interrupted),
                              0x42AF, 0x0008, 0x225F, 0x588F, 0x4ED1])
            runApp(setScheduler(sched) + newThread(2, code(spin(pre)), made: made) + spin(main), 3_000_000)
            #expect(rd32(made) > 2)
            #expect(rd32(main) > 100_000)
            #expect(rd32(pre) > 100_000)
            #expect(rd32(interrupted) == 2) // the application's thread
            let current = tb_NewPtr(4, false, true)
            #expect(tb_GetCurrentThread(current) == 0 && rd32(current) == 2)
            _ = tb_SetThreadScheduler(0)
            dispose(made)
        }

        /// A preemptive thread interrupting a cooperative one gives the
        /// processor back to it, never to another cooperative thread: a
        /// cooperative thread ready all along gets no turn, as no one yields.
        @Test func anInterruptedCooperativeThreadComesBackFirst() {
            let vars = tb_NewPtr(24, false, true)
            let madeP = vars, madeC = vars + 4, main = vars + 8, pre = vars + 12, coop = vars + 16
            runApp(newThread(1, code(spin(coop)), made: madeC) + newThread(2, code(spin(pre)), made: madeP) + spin(main),
                   3_000_000)
            #expect(rd32(main) > 100_000)
            #expect(rd32(pre) > 100_000)
            #expect(rd32(coop) == 0)
            dispose(madeP, madeC)
        }

        /// No preemption in a critical section: the preemptive thread had
        /// not run when the application left it, and runs after.
        @Test func criticalSectionsHoldPreemptionOff() {
            let vars = tb_NewPtr(20, false, true)
            let made = vars, main = vars + 4, pre = vars + 8, seen = vars + 12
            let begin: [UInt16] = [0x4267, 0x303C, 0x000B, 0xABF2, 0x548F]
            let end: [UInt16] = [0x4267, 0x303C, 0x000C, 0xABF2, 0x548F]
            runApp(newThread(2, code(spin(pre)), made: made) + begin
                    + [0x2E3C, 0x0004, 0x93E0, 0x52B9, hi(main), lo(main), 0x5387, 0x66F6] // 300,000 times round
                    + [0x23F9, hi(pre), lo(pre), hi(seen), lo(seen)] + end + spin(main), 3_000_000)
            #expect(rd32(main) > 300_000)
            #expect(rd32(seen) == 0)
            #expect(rd32(pre) > 0)
            dispose(made)
        }

        /// A custom scheduler chooses the thread a yield goes to: told the
        /// current thread and the Thread Manager's suggestion, it answers
        /// the second thread made, which runs before the first.  It is
        /// asked again as each thread ends.
        @Test func theCustomSchedulerChoosesTheNextThread() {
            let stack = tb_NewPtr(65536, false, true)
            g_cpu!.pointee.a.7 = stack + 65536 - 16
            let vars = tb_NewPtr(40, false, true)
            let madeA = vars, madeB = vars + 4, flagA = vars + 8, flagB = vars + 12, seenA = vars + 16
            let calls = vars + 20, cur = vars + 24, sug = vars + 28, intr = vars + 32
            wr32(intr, 0xFFFF_FFFF)
            let ret: [UInt16] = [0x205F, 0x588F, 0x2EBC, 0x0000, 0x0000, 0x4ED0]
            let entryA = code([0x23FC, 0, 1, hi(flagA), lo(flagA)] + ret)
            let entryB = code([0x23F9, hi(flagA), lo(flagA), hi(seenA), lo(seenA), 0x23FC, 0, 1, hi(flagB), lo(flagB)] + ret)
            // pascal ThreadID sched(SchedulerInfoRecPtr): the first call's record noted; answers B
            let sched = code([0x52B9, hi(calls), lo(calls), 0x0CB9, 0, 1, hi(calls), lo(calls), 0x6616,
                              0x206F, 0x0004, 0x23E8, 0x0004, hi(cur), lo(cur), 0x23E8, 0x0008, hi(sug), lo(sug),
                              0x23E8, 0x000C, hi(intr), lo(intr),
                              0x2F79, hi(madeB), lo(madeB), 0x0008, 0x225F, 0x588F, 0x4ED1])
            guest_call(code(newThread(1, entryA, made: madeA) + newThread(1, entryB, made: madeB) + setScheduler(sched)
                            + yield + yield + yield + setScheduler(0) + [0x4E75]))
            #expect(rd32(flagA) == 1 && rd32(flagB) == 1)
            #expect(rd32(seenA) == 0) // B ran first
            // asked at the three yields and as each thread ended
            #expect(rd32(calls) == 5)
            #expect(rd32(cur) == 2 && rd32(sug) == rd32(madeA) && rd32(intr) == 0)
        }

        /// PowerPC code has no preemptive threads (ThreadsLib refuses them);
        /// cooperative ones, and a 68k program's preemptive ones, are made.
        @Test func powerPCCodeHasNoPreemptiveThreads() {
            let made = tb_NewPtr(4, false, true)
            let entry = code([0x4E75])
            let was = g_ppc_mode
            g_ppc_mode = true
            #expect(tb_NewThread(2, entry, 0, 0, 0, 0, made) == -50)
            #expect(rd32(made) == 0)
            #expect(tb_CreateThreadPool(2, 1, 0) == -50)
            g_ppc_mode = was
            #expect(tb_NewThread(2, entry, 0, 0, 1, 0, made) == 0) // kNewSuspend
            #expect(rd32(made) > 2)
            dispose(made)
        }

        /// With no other thread ready, yielding returns to the caller at once.
        @Test func yieldingAloneReturns() {
            let stack = tb_NewPtr(65536, false, true)
            g_cpu!.pointee.a.7 = stack + 65536 - 16
            let out = tb_NewPtr(4, false, true)
            guest_call(code(yield + [0x23FC, 0, 7, hi(out), lo(out), 0x4E75]))
            #expect(rd32(out) == 7)
        }
    }
}

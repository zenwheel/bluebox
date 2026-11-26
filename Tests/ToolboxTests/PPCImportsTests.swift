import CCore
import CPUPPC
import ForkStore
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// Library calls PowerPC programs import that have no 68k trap of their
    /// own: the Slot Manager's answers, the Sound Converter, StdCLib's
    /// descriptors, Core Foundation's strings and odds and ends.
    @Suite struct PowerPCImports {
        /// Call an export with its arguments in r3 on; r3 after.
        @discardableResult
        func call(_ name: String, _ args: [UInt32]) -> UInt32 {
            withUnsafeMutableBytes(of: &g_ppc.gpr) { gpr in
                for (i, a) in args.enumerated() { gpr.storeBytes(of: a, toByteOffset: (3 + i) * 4, as: UInt32.self) }
            }
            guard let fn = cfm_export_fn(name) else {
                Issue.record("no export \(name)")
                return 0
            }
            fn(&g_ppc)
            return withUnsafeBytes(of: g_ppc.gpr) { $0.load(fromByteOffset: 12, as: UInt32.self) }
        }

        func result16(_ name: String, _ args: [UInt32]) -> Int16 { Int16(truncatingIfNeeded: call(name, args)) }

        func bytes(_ b: [UInt8]) -> UInt32 {
            let p = tb_NewPtr(Int32(max(b.count, 1)), false, true)
            for (i, x) in b.enumerated() { wr8(p + UInt32(i), x) }
            return p
        }

        func cstr(_ s: String) -> UInt32 { bytes(Array(s.utf8) + [0]) }

        func read(_ p: UInt32, _ n: Int) -> [UInt8] { (0..<n).map { rd8(p + UInt32($0)) } }

        /// A PowerPC program's asynchronous PB call that finishes at once
        /// runs its completion routine before it returns, as a Mac's File
        /// Manager did when the disk needed no waiting (MacGLQuake's GUSI
        /// doesn't wait otherwise). A call the completion routine makes
        /// waits for the interrupt pump, its ioResult in progress till then.
        @Test func asyncCallsRunTheirCompletion() {
            bootMachine()
            let stack = tb_NewPtr(65536, false, true)
            g_cpu!.pointee.a.7 = stack + 65536 - 16
            let flag = tb_NewPtr(4, false, true)
            func code(_ words: [UInt16]) -> UInt32 { bytes(words.flatMap { [UInt8($0 >> 8), UInt8($0 & 0xFF)] }) }
            func newPB(_ completion: UInt32) -> UInt32 {
                let pb = tb_NewPtr(Int32(IOParam_SIZEOF), false, true)
                wr32(pb + UInt32(IOParam_ioCompletion_off), completion)
                wr16(pb + UInt32(IOParam_ioRefNum_off), UInt16(bitPattern: -1000)) // no such file
                wr16(pb + UInt32(IOParam_ioResult_off), 1)
                return pb
            }
            // ADDQ.W #1,flag+2; RTS
            let pb2 = newPB(code([0x5279, UInt16((flag + 2) >> 16), UInt16((flag + 2) & 0xFFFF), 0x4E75]))
            // MOVE.W D0,flag; ADDQ.W #1,flag+2; MOVEA.L #pb2,A0; _Read,ASYNC; RTS
            let pb = newPB(code([0x33C0, UInt16(flag >> 16), UInt16(flag & 0xFFFF),
                                 0x5279, UInt16((flag + 2) >> 16), UInt16((flag + 2) & 0xFFFF),
                                 0x207C, UInt16(pb2 >> 16), UInt16(pb2 & 0xFFFF), 0xA402, 0x4E75]))
            #expect(result16("PBReadAsync", [pb]) == -51) // rfNumErr
            #expect(rd16(flag + 2) == 1 && Int16(bitPattern: rd16(flag)) == -51)
            #expect(Int16(bitPattern: rd16(pb + UInt32(IOParam_ioResult_off))) == -51)
            #expect(rd16(pb2 + UInt32(IOParam_ioResult_off)) == 1) // the completion's own call goes on
            time_pump()
            #expect(rd16(flag + 2) == 2)
            #expect(Int16(bitPattern: rd16(pb2 + UInt32(IOParam_ioResult_off))) == -51)
            wr16(pb + UInt32(IOParam_ioResult_off), 1)
            #expect(result16("PBReadSync", [pb]) == -51)
            #expect(Int16(bitPattern: rd16(pb + UInt32(IOParam_ioResult_off))) == -51)
            time_pump()
            #expect(rd16(flag + 2) == 2) // a synchronous call has no completion
        }

        // MARK: Code Fragment Manager and Mixed Mode

        /// An import slot of a routine is set to its vector, not added to what
        /// the container had in it: an XCMD saved after it was prepared on the
        /// author's machine holds that machine's old addresses (Bob's Bricks,
        /// QuickFiles, EasyMail, ...).  A data import still takes an addend.
        @Test func routineImportSlotsAreSetNotAddedTo() {
            bootMachine()
            cfm_reset()
            _ = cfm_ppc_cpu()
            let clean = rd32(cfm_prepare_container(importContainer("GetCurrentProcess", cls: 2)))
            let stale = rd32(cfm_prepare_container(importContainer("GetCurrentProcess", cls: 2, stale: 0x1AFB8)))
            #expect(clean != 0 && stale == clean)
        }

        /// A routine descriptor an XCMD's tool saved after preparing it in
        /// memory has stale addresses in procDescriptor and the container's
        /// offset in the reserved word after it: the call still reaches the
        /// code (HyperCard stacks' PowerPC XCMDs: Bob's Bricks, Weather or Not?).
        @Test func staleRoutineDescriptorFindsItsContainer() {
            bootMachine()
            cfm_reset()
            _ = cfm_ppc_cpu()
            func be32(_ v: UInt32) -> [UInt8] { [UInt8(v >> 24), UInt8((v >> 16) & 0xFF), UInt8((v >> 8) & 0xFF), UInt8(v & 0xFF)] }
            func be16(_ v: UInt16) -> [UInt8] { [UInt8(v >> 8), UInt8(v & 0xFF)] }
            // The descriptor: one PowerPC routine, relative, needs preparing,
            // procDescriptor stale, the container's offset (32) in reserved2.
            let rdBytes = be16(0xAAFE) + [7, 0] + be32(0x00AE9FA0) + [0, 0] + be16(0)
                + be32(0x30) + [0, 1] + be16(7) + be32(0x00AF588C) + be32(32) + be32(0) + sevenPEF()
            let rd = bytes(rdBytes)
            #expect(mm_call(rd, 0, nil, 0) == 7)
            #expect(mm_call(rd, 0, nil, 0) == 7)                                            // and again, once prepared
        }

        /// A descriptor whose PowerPC record, marked as needing preparing,
        /// points at another descriptor (the code resource's own, with the
        /// container after it) goes on to that one's routine (WebWhacker's
        /// fat CDEF stub copies such a descriptor over itself).
        @Test func descriptorPreparingAnotherDescriptor() {
            bootMachine()
            cfm_reset()
            _ = cfm_ppc_cpu()
            func be32(_ v: UInt32) -> [UInt8] { [UInt8(v >> 24), UInt8((v >> 16) & 0xFF), UInt8((v >> 8) & 0xFF), UInt8(v & 0xFF)] }
            func be16(_ v: UInt16) -> [UInt8] { [UInt8(v >> 8), UInt8(v & 0xFF)] }
            // The inner one: one PowerPC routine, relative, needs preparing, native, its container after it.
            let inner = be16(0xAAFE) + [7, 0] + be32(0) + [0, 0] + be16(0)
                + be32(0x30) + [0, 1] + be16(7) + be32(0x20) + be32(0) + be32(0) + sevenPEF()
            // The outer one: its PowerPC record, relative and needing preparing, at the inner.
            let outer = be16(0xAAFE) + [7, 0] + be32(0) + [0, 0] + be16(0)
                + be32(0x30) + [0, 1] + be16(3) + be32(0x40) + be32(0) + be32(0)
            let rd = bytes(outer + [UInt8](repeating: 0, count: 0x40 - outer.count) + inner)
            #expect(mm_call(rd, 0, nil, 0) == 7)
        }

        /// A PEF: code (li r3,7; blr), a data section holding main's vector,
        /// and a loader section that relocates the vector (RelocTVector8).
        func sevenPEF() -> [UInt8] {
            func be32(_ v: UInt32) -> [UInt8] { [UInt8(v >> 24), UInt8((v >> 16) & 0xFF), UInt8((v >> 8) & 0xFF), UInt8(v & 0xFF)] }
            func be16(_ v: UInt16) -> [UInt8] { [UInt8(v >> 8), UInt8(v & 0xFF)] }
            var loader = be32(1) + be32(0) + be32(UInt32(bitPattern: -1)) + be32(0) + be32(UInt32(bitPattern: -1)) + be32(0)
            loader += be32(0) + be32(0) + be32(1) + be32(68) + be32(72) + be32(72) + be32(0) + be32(0)
            loader += be16(1) + be16(0) + be32(1) + be32(0)                                 // relocations for section 1
            loader += be16(0x4600) + be16(0)                                                // RelocTVector8, once
            loader += be32(0)                                                               // one empty hash slot
            let codeOff: UInt32 = 40 + 3 * 28, dataOff = codeOff + 8, loaderOff = dataOff + 8
            var pef = Array("Joy!peffpwpc".utf8) + be32(1) + be32(0) + be32(0) + be32(0) + be32(0) + be16(3) + be16(2) + be32(0)
            pef += be32(UInt32(bitPattern: -1)) + be32(0) + be32(8) + be32(8) + be32(8) + be32(codeOff) + [0, 1, 2, 0]
            pef += be32(UInt32(bitPattern: -1)) + be32(0) + be32(8) + be32(8) + be32(8) + be32(dataOff) + [1, 1, 2, 0]
            pef += be32(UInt32(bitPattern: -1)) + be32(0) + be32(0) + be32(0) + be32(UInt32(loader.count)) + be32(loaderOff) + [4, 1, 0, 0]
            pef += be32(0x3860_0007) + be32(0x4E80_0020) + be32(0) + be32(0) + loader
            return pef
        }

        /// A PEF container in guest memory: one 8-byte data section whose
        /// first word is relocated by one import (of class cls) from
        /// InterfaceLib, and main at the data section's start.
        func importContainer(_ symbol: String, cls: UInt8, library: String = "InterfaceLib", weak: Bool = false,
                             stale: UInt32 = 0) -> UInt32 {
            bytes(importPEF(symbol, cls: cls, library: library, weak: weak, stale: stale))
        }

        /// The container importContainer puts in guest memory.
        func importPEF(_ symbol: String, cls: UInt8, library: String = "InterfaceLib", weak: Bool = false,
                       stale: UInt32 = 0) -> [UInt8] {
            func be32(_ v: UInt32) -> [UInt8] { [UInt8(v >> 24), UInt8((v >> 16) & 0xFF), UInt8((v >> 8) & 0xFF), UInt8(v & 0xFF)] }
            func be16(_ v: UInt16) -> [UInt8] { [UInt8(v >> 8), UInt8(v & 0xFF)] }
            let strings = Array(library.utf8) + [0] + Array(symbol.utf8) + [0]
            var loader = be32(0) + be32(0) + be32(UInt32(bitPattern: -1)) + be32(0) + be32(UInt32(bitPattern: -1)) + be32(0)
            let stringsOff = UInt32(56 + 24 + 4 + 12 + 4)
            let hashOff = (stringsOff + UInt32(strings.count) + 3) & ~3
            loader += be32(1) + be32(1) + be32(1) + be32(56 + 24 + 4 + 12) + be32(stringsOff) + be32(hashOff) + be32(0) + be32(0)
            loader += be32(0) + be32(0) + be32(0) + be32(1) + be32(0) + [weak ? 0x40 : 0, 0] + be16(0) // the library
            loader += be32(UInt32(cls) << 24 | UInt32(library.utf8.count + 1))             // the symbol
            loader += be16(0) + be16(0) + be32(1) + be32(0)                                 // relocations for section 0
            loader += be16(0x6000) + be16(0)                                                // RelocSmByImport 0
            loader += strings
            while loader.count < Int(hashOff) { loader.append(0) }
            loader += be32(0)                                                               // one empty hash slot
            let dataOff = UInt32(40 + 2 * 28), loaderOff = dataOff + 8
            var pef = Array("Joy!peffpwpc".utf8) + be32(1) + be32(0) + be32(0) + be32(0) + be32(0) + be16(2) + be16(1) + be32(0)
            pef += be32(UInt32(bitPattern: -1)) + be32(0) + be32(8) + be32(8) + be32(8) + be32(dataOff) + [1, 1, 0, 0]
            pef += be32(UInt32(bitPattern: -1)) + be32(0) + be32(0) + be32(0) + be32(UInt32(loader.count)) + be32(loaderOff) + [4, 1, 0, 0]
            pef += be32(stale) + be32(0) + loader
            return pef
        }

        /// CFM binds an import by its name: a routine a program imports as
        /// data (Hardwood Solitaire II's GetCurrentProcess) is still the
        /// routine's transition vector, not a block of zeros to call.
        @Test func routineImportedAsDataIsItsTransitionVector() {
            bootMachine()
            _ = cfm_ppc_cpu()
            let main = cfm_prepare_container(importContainer("GetCurrentProcess", cls: 1))
            #expect(main != 0)
            let tv = rd32(main)
            #expect(tv != 0 && rd32(tv) != 0)
            #expect(tv == rd32(cfm_prepare_container(importContainer("GetCurrentProcess", cls: 2))))
        }

        /// A library's symbols follow the library's before it even when its
        /// header says they start at 0, as SmalltalkAgents' linker wrote
        /// them (Pictodexer: STRuntime's 130 after InterfaceLib's one).
        @Test func overlappingLibrarySymbolsFollowOn() {
            bootMachine()
            cfm_reset()
            _ = cfm_ppc_cpu()
            func be32(_ v: UInt32) -> [UInt8] { [UInt8(v >> 24), UInt8((v >> 16) & 0xFF), UInt8((v >> 8) & 0xFF), UInt8(v & 0xFF)] }
            func be16(_ v: UInt16) -> [UInt8] { [UInt8(v >> 8), UInt8(v & 0xFF)] }
            let strings = Array("InterfaceLib".utf8) + [0] + Array("GetCurrentProcess".utf8) + [0] + Array("TickCount".utf8) + [0]
            let stringsOff: UInt32 = 128, hashOff = (stringsOff + UInt32(strings.count) + 3) & ~3
            var loader = be32(0) + be32(0) + be32(UInt32(bitPattern: -1)) + be32(0) + be32(UInt32(bitPattern: -1)) + be32(0)
            loader += be32(2) + be32(2) + be32(1) + be32(124) + be32(stringsOff) + be32(hashOff) + be32(0) + be32(0)
            loader += be32(0) + be32(0) + be32(0) + be32(1) + be32(0) + [0, 0] + be16(0) // InterfaceLib: symbol 0
            loader += be32(0) + be32(0) + be32(0) + be32(1) + be32(0) + [0, 0] + be16(0) // again, "from 0": symbol 1
            loader += be32(2 << 24 | 13) + be32(2 << 24 | 31)
            loader += be16(0) + be16(0) + be32(2) + be32(0)                                 // relocations for section 0
            loader += be16(0x6000) + be16(0x6001)                                           // by import 0, by import 1
            loader += strings
            while loader.count < Int(hashOff) { loader.append(0) }
            loader += be32(0)
            let dataOff = UInt32(40 + 2 * 28), loaderOff = dataOff + 8
            var pef = Array("Joy!peffpwpc".utf8) + be32(1) + be32(0) + be32(0) + be32(0) + be32(0) + be16(2) + be16(1) + be32(0)
            pef += be32(UInt32(bitPattern: -1)) + be32(0) + be32(8) + be32(8) + be32(8) + be32(dataOff) + [1, 1, 0, 0]
            pef += be32(UInt32(bitPattern: -1)) + be32(0) + be32(0) + be32(0) + be32(UInt32(loader.count)) + be32(loaderOff) + [4, 1, 0, 0]
            pef += [UInt8](repeating: 0, count: 8) + loader
            let data = cfm_prepare_container(bytes(pef))
            #expect(data != 0)
            #expect(rd32(data) != 0 && rd32(data + 4) != 0)
            #expect(rd32(data) != rd32(data + 4))
        }

        /// A fragment in memory (a code resource) has its code and data
        /// where they are in (a copy of) the container, the bytes between
        /// them in reach: FutureBASIC^3's runtime keeps its glue and
        /// variables there.
        @Test func memoryFragmentKeepsItsLayout() {
            bootMachine()
            cfm_reset() // no fragments left from another test at the same address
            _ = cfm_ppc_cpu()
            func be32(_ v: UInt32) -> [UInt8] { [UInt8(v >> 24), UInt8((v >> 16) & 0xFF), UInt8((v >> 8) & 0xFF), UInt8(v & 0xFF)] }
            func be16(_ v: UInt16) -> [UInt8] { [UInt8(v >> 8), UInt8(v & 0xFF)] }
            func section(_ size: UInt32, _ off: UInt32, _ kind: UInt8) -> [UInt8] {
                be32(UInt32(bitPattern: -1)) + be32(0) + be32(size) + be32(size) + be32(size) + be32(off) + [kind, 1, 0, 0]
            }
            // The data section's first word: the code section's address (RelocBySectC).
            var loader = be32(1) + be32(0) + be32(UInt32(bitPattern: -1)) + be32(0) + be32(UInt32(bitPattern: -1)) + be32(0)
            loader += be32(0) + be32(0) + be32(1) + be32(68) + be32(72) + be32(72) + be32(0) + be32(0)
            loader += be16(1) + be16(0) + be32(1) + be32(0) + be16(0x4000) + be16(0) + be32(0)
            var pef = Array("Joy!peffpwpc".utf8) + be32(1) + be32(0) + be32(0) + be32(0) + be32(0) + be16(3) + be16(2) + be32(0)
            pef += section(8, 124, 0) + section(8, 140, 1) + section(UInt32(loader.count), 148, 4)
            pef += be32(0x6000_0000) + be32(0x6000_0000) + be32(0xCAFE_BABE) + be32(0x1234_5678) + be32(0) + be32(0) + loader
            let container = bytes(pef)
            let main = cfm_prepare_container(container)
            #expect(main != 0)
            let code = rd32(main)
            #expect(code != 0 && rd32(code) == 0x6000_0000 && rd32(code + 8) == 0xCAFE_BABE)
            #expect(main == code + 16) // the data section where the container has it
            #expect(rd32(container + 140) == 0)  // the code resource itself unchanged
        }

        /// Pattern-initialized data is unpacked; pattern data that does not
        /// decode (ListenDo!'s has an opcode 6) makes the fragment damaged
        /// rather than leaving the rest of its section zero.
        @Test func patternDataThatDoesNotDecodeIsDamage() {
            bootMachine()
            cfm_reset()
            _ = cfm_ppc_cpu()
            func be32(_ v: UInt32) -> [UInt8] { [UInt8(v >> 24), UInt8((v >> 16) & 0xFF), UInt8((v >> 8) & 0xFF), UInt8(v & 0xFF)] }
            func be16(_ v: UInt16) -> [UInt8] { [UInt8(v >> 8), UInt8(v & 0xFF)] }
            func container(_ pattern: [UInt8]) -> UInt32 {
                func section(_ total: UInt32, _ packed: UInt32, _ off: UInt32, _ kind: UInt8) -> [UInt8] {
                    be32(UInt32(bitPattern: -1)) + be32(0) + be32(total) + be32(total) + be32(packed) + be32(off) + [kind, 1, 0, 0]
                }
                var loader = be32(1) + be32(0) + be32(UInt32(bitPattern: -1)) + be32(0) + be32(UInt32(bitPattern: -1)) + be32(0)
                loader += be32(0) + be32(0) + be32(0) + be32(56) + be32(56) + be32(56) + be32(0) + be32(0)
                var pef = Array("Joy!peffpwpc".utf8) + be32(1) + be32(0) + be32(0) + be32(0) + be32(0) + be16(3) + be16(2) + be32(0)
                pef += section(8, 8, 124, 0) + section(12, UInt32(pattern.count), 132, 2) + section(UInt32(loader.count), UInt32(loader.count), 148, 4)
                pef += be32(0x6000_0000) + be32(0x6000_0000) + pattern + [UInt8](repeating: 0, count: 16 - pattern.count) + loader
                return bytes(pef)
            }
            // Four zeros, then the block 11 22 33 44 twice (its repeat count before it).
            let good = cfm_prepare_container(container([0x04, 0x44, 0x01, 0x11, 0x22, 0x33, 0x44]))
            #expect(good != 0 && rd32(good + 4) == 0x1122_3344 && rd32(good + 8) == 0x1122_3344)
            #expect(cfm_prepare_container(container([0x04, 0xC8, 0x11, 0x22, 0x33, 0x44])) == 0)
        }

        /// A call through a missing weak import (a transition vector of 0)
        /// stops naming the import, found from the cross-TOC glue's slot.
        @Test func nilCallNamesTheWeakImport() {
            bootMachine()
            cfm_reset() // no fragments left from another test at the same address
            _ = cfm_ppc_cpu()
            let toc = cfm_prepare_container(importContainer("Q3IsInitialized", cls: 2, library: "NoSuchLib", weak: true))
            #expect(toc != 0 && rd32(toc) == 0)
            // lwz r12,0(r2); stw r2,20(r1); lwz r0,0(r12); lwz r2,4(r12); mtctr r0; bctr
            let words: [UInt32] = [0x8182_0000, 0x9041_0014, 0x800C_0000, 0x804C_0004, 0x7C09_03A6, 0x4E80_0420]
            let glue = bytes(words.flatMap { [UInt8($0 >> 24), UInt8(($0 >> 16) & 0xFF), UInt8(($0 >> 8) & 0xFF), UInt8($0 & 0xFF)] })
            let stack = tb_NewPtr(4096, false, true)
            withUnsafeMutableBytes(of: &g_ppc.gpr) { gpr in
                gpr.storeBytes(of: stack + 2048, toByteOffset: 4, as: UInt32.self)
                gpr.storeBytes(of: toc, toByteOffset: 8, as: UInt32.self)
            }
            wr32(0, 0) // low memory, as a program finds it
            wr32(4, 0)
            g_ppc.pc = glue
            g_ppc.halted = false
            _ = ppc_run(&g_ppc, 20)
            let reason = withUnsafeBytes(of: g_ppc.halt_reason) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
            #expect(reason.hasPrefix("illegal PowerPC instruction 00000000 at 00000000"))
            #expect(reason.hasSuffix(": weak Q3IsInitialized from NoSuchLib, not there"))
        }

        /// The same call made where location 0 points somewhere (as it does
        /// for a program: zeros of its own) stops a word into those zeros,
        /// and is named from the glue the bl before the return address
        /// called (Drive Setup's StandardInternalAboutBox, before it was
        /// there); a pointer glue's call says it went through a nil pointer.
        @Test func nilCallThroughLocationZeroNamesTheWeakImport() {
            bootMachine()
            cfm_reset()
            _ = cfm_ppc_cpu()
            let toc = cfm_prepare_container(importContainer("Q3IsInitialized", cls: 2, library: "NoSuchLib", weak: true))
            #expect(toc != 0 && rd32(toc) == 0)
            func code(_ words: [UInt32]) -> UInt32 {
                bytes(words.flatMap { [UInt8($0 >> 24), UInt8(($0 >> 16) & 0xFF), UInt8(($0 >> 8) & 0xFF), UInt8($0 & 0xFF)] })
            }
            func run(_ start: UInt32, r12: UInt32 = 0) -> String {
                let stack = tb_NewPtr(4096, false, true)
                withUnsafeMutableBytes(of: &g_ppc.gpr) { gpr in
                    gpr.storeBytes(of: stack + 2048, toByteOffset: 4, as: UInt32.self)
                    gpr.storeBytes(of: toc, toByteOffset: 8, as: UInt32.self)
                    gpr.storeBytes(of: r12, toByteOffset: 48, as: UInt32.self)
                }
                g_ppc.pc = start
                g_ppc.halted = false
                _ = ppc_run(&g_ppc, 20)
                return withUnsafeBytes(of: g_ppc.halt_reason) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
            }
            let nilTarget = rd32(0)
            #expect(nilTarget != 0)
            wr32(nilTarget, nilTarget + 16) // as cfm_launch leaves it
            // bl +8 (over a nop) to the cross-TOC glue
            let glue: [UInt32] = [0x8182_0000, 0x9041_0014, 0x800C_0000, 0x804C_0004, 0x7C09_03A6, 0x4E80_0420]
            let caller = code([0x4800_0009, 0x6000_0000] + glue)
            let reason = run(caller)
            #expect(reason.hasPrefix(String(format: "illegal PowerPC instruction 00000000 at %08X", nilTarget + 4)))
            #expect(reason.hasSuffix(": weak Q3IsInitialized from NoSuchLib, not there"))
            // bl to a pointer glue (lwz r0,0(r12); stw r2,20(r1); mtctr r0; lwz r2,4(r12); bctr), r12 = 0
            let ptrGlue: [UInt32] = [0x800C_0000, 0x9041_0014, 0x7C09_03A6, 0x804C_0004, 0x4E80_0420]
            #expect(run(code([0x4800_0009, 0x6000_0000] + ptrGlue)).hasSuffix(": a call through a nil routine pointer"))
        }

        /// A Toolbox call goes over the stack below the caller's, as Mixed
        /// Mode's and the routine's own frames did on a Mac: a local the
        /// program never set reads zeros, not what its own code left there
        /// (MacMidas joined such a Str255 to a title and, when the byte left
        /// there was large, ran over its return address).  Only so far.
        @Test func aToolboxCallLeavesTheStackBelowClear() {
            bootMachine()
            cfm_reset()
            #expect(cfm_ppc_cpu())
            guard let fn = cfm_export_fn("TickCount") else {
                Issue.record("no export TickCount")
                return
            }
            let tv = cfm_native_tvector(fn, "TickCount")
            let r1 = g_ppc.gpr.1
            for a in (r1 - 4096)..<r1 { wr8(a, 0xAA) }
            _ = ppc_call(tv, nil, 0)
            let sp = (r1 - 512) & ~15 // ppc_call's frame, where the call is made from
            #expect(((sp - 1024)..<sp).allSatisfy { rd8($0) == 0 })
            #expect(rd8(sp - 1025) == 0xAA)
            #expect(rd8(sp + 8) == 0xAA) // the caller's frame is its own
        }

        /// Mac OS 8.5 and 9's own libraries are there for a program that
        /// links to them weakly: QuickEditor and Earthcast take the Dialog
        /// Manager's 8.5 calls from MacDialogsLib once Appearance 1.1 is
        /// there, and called nil when it bound them to 0.  A routine they
        /// lack is still 0.
        @Test func weakImportsFromMacOS9LibrariesBind() {
            bootMachine()
            for (library, symbol) in [("MacDialogsLib", "SetDialogTimeout"), ("MacDialogsLib", "AppendDialogItemList"),
                                      ("ColorPickerLib", "PickColor"), ("LocalesLib", "LocaleRefFromLangOrRegionCode"),
                                      ("Math64Lib", "S64Add"), ("UnicodeUtilitiesLib", "UCCompareText"),
                                      ("ATSUnicodeLib", "ATSUCreateStyle")] {
                cfm_reset()
                _ = cfm_ppc_cpu()
                let toc = cfm_prepare_container(importContainer(symbol, cls: 2, library: library, weak: true))
                #expect(toc != 0 && rd32(toc) != 0, "\(symbol) from \(library)")
            }
            cfm_reset()
            _ = cfm_ppc_cpu()
            let toc = cfm_prepare_container(importContainer("NoSuchDialogCall", cls: 2, library: "MacDialogsLib", weak: true))
            #expect(toc != 0 && rd32(toc) == 0)
        }

        /// ProcessMgrSupport is there, and GetCurrentProcessFragContext gives
        /// the context the init blocks name (WebTen's libraries ask it).
        @Test func processMgrSupportGivesTheContext() {
            bootMachine()
            cfm_reset()
            _ = cfm_ppc_cpu()
            let toc = cfm_prepare_container(importContainer("GetCurrentProcessFragContext", cls: 2, library: "ProcessMgrSupport"))
            #expect(toc != 0 && rd32(toc) != 0)
            #expect(call("GetCurrentProcessFragContext", []) == 1)
        }

        /// OpenGLMemory, installed with OpenGL: Tomb Raider Chronicles
        /// calls glmSetMode first thing.  Blocks come from the heap the
        /// mode names, are counted, realloc keeps their contents, and the
        /// mode can't change once one is out.
        @Test func openGLMemoryAllocates() {
            bootMachine()
            cfm_reset()
            _ = cfm_ppc_cpu()
            let toc = cfm_prepare_container(importContainer("glmSetMode", cls: 2, library: "OpenGLMemory", weak: true))
            #expect(toc != 0)
            if hostgl_available() { #expect(rd32(toc) != 0) }
            glm_reset() // nothing out from another test
            svcCall("glmSetMode", 3)                              // GLM_APPLICATION_HEAP_MODE
            #expect(svcCall("glmGetError") == 0)
            svcCall("glmSetMode", 9)
            #expect(svcCall("glmGetError") == 1)                  // GLM_INVALID_ENUM, cleared once read
            #expect(svcCall("glmGetError") == 0)
            let p = svcCall("glmCalloc", 4, 25)
            #expect(p != 0 && rd32(p) == 0 && rd32(p + 96) == 0)
            #expect(svcCall("glmGetInteger", 3) == 100)           // GLM_CURRENT_MEMORY
            svcCall("glmSetUInt", p, 4, 2, 1, 0xDEAD_BEEF)        // 4 a row, 2 rows, 1 skipped between
            #expect(rd32(p) == 0xDEAD_BEEF && rd32(p + 12) == 0xDEAD_BEEF && rd32(p + 16) == 0)
            #expect(rd32(p + 20) == 0xDEAD_BEEF && rd32(p + 32) == 0xDEAD_BEEF && rd32(p + 36) == 0)
            let q = svcCall("glmRealloc", p, 400)
            #expect(q != 0 && rd32(q) == 0xDEAD_BEEF && rd32(q + 32) == 0xDEAD_BEEF)
            #expect(svcCall("glmGetInteger", 3) == 400 && svcCall("glmGetInteger", 4) >= 400)
            svcCall("glmSetMode", 2)
            #expect(svcCall("glmGetError") == 3)                  // GLM_INVALID_OPERATION: blocks are out
            let v = svcCall("glmVecAlloc", 33)
            #expect(v != 0 && v & 15 == 0)
            svcCall("glmFree", q)
            svcCall("glmVecFree", v)
            #expect(svcCall("glmGetInteger", 3) == 0)
            svcCall("glmFree", 0x1234)
            #expect(svcCall("glmGetError") == 2)                  // GLM_INVALID_VALUE: not one of GLM's
            glm_reset()
        }

        /// A strong import from a library that isn't anywhere (a NOVA
        /// saverlet's "NOVA Library (PPC)", inside NOVA itself) stops,
        /// when called, naming the library rather than the routine.
        @Test func callFromAMissingLibraryNamesIt() {
            bootMachine()
            cfm_reset()
            _ = cfm_ppc_cpu()
            let toc = cfm_prepare_container(importContainer("SaverInitialize", cls: 2, library: "NOVA Library (PPC)"))
            #expect(toc != 0 && rd32(toc) != 0)
            // lwz r12,0(r2); stw r2,20(r1); lwz r0,0(r12); lwz r2,4(r12); mtctr r0; bctr
            let words: [UInt32] = [0x8182_0000, 0x9041_0014, 0x800C_0000, 0x804C_0004, 0x7C09_03A6, 0x4E80_0420]
            let glue = bytes(words.flatMap { [UInt8($0 >> 24), UInt8(($0 >> 16) & 0xFF), UInt8(($0 >> 8) & 0xFF), UInt8($0 & 0xFF)] })
            let stack = tb_NewPtr(4096, false, true)
            withUnsafeMutableBytes(of: &g_ppc.gpr) { gpr in
                gpr.storeBytes(of: stack + 2048, toByteOffset: 4, as: UInt32.self)
                gpr.storeBytes(of: toc, toByteOffset: 8, as: UInt32.self)
            }
            g_ppc.pc = glue
            g_ppc.halted = false
            _ = ppc_run(&g_ppc, 20)
            let reason = withUnsafeBytes(of: g_ppc.halt_reason) { String(cString: $0.bindMemory(to: CChar.self).baseAddress!) }
            #expect(reason == "library not found: NOVA Library (PPC) (for SaverInitialize)")
        }

        /// A file of PowerPC code: a 'cfrg' 0 naming one fragment (usage 1
        /// an application's, 0 a library's), the whole data fork.
        func writeFragmentFile(_ path: String, type: String, usage: UInt8, name: String, pef: [UInt8],
                               libraryDirectory: [UInt8]? = nil) {
            var member = cat(Array("pwpc".utf8), [0, 0, 0, 0], be32(0), be32(0), be32(0),
                             be16(libraryDirectory == nil ? 0 : 128), [usage, 1],
                             be32(0), be32(0), be32(0), be32(0))
            let size = (member.count + 2 + 1 + name.utf8.count + 3) & ~3
            member += be16(size) + [UInt8(name.utf8.count)] + Array(name.utf8)
            while member.count < size { member.append(0) }
            let cfrg = cat(be32(0), be32(0), be32(1), be32(0), be32(0), be32(0), be32(0), be32(1), member)
            var resources = [TestResource(type: "cfrg", id: 0, data: cfrg)]
            if let alias = libraryDirectory { resources.append(TestResource(type: "alis", id: 128, data: alias)) }
            writeFile(path, type: type, fork: buildFork(resources), data: pef)
        }

        func writeFile(_ path: String, type: String, flags: UInt16 = 0, fork: [UInt8], data: [UInt8]) {
            var fork = fork
            var data = data
            var f = mac_file()
            var err = [CChar](repeating: 0, count: 256)
            data.withUnsafeMutableBufferPointer { f.data = $0.baseAddress; f.data_len = $0.count }
            fork.withUnsafeMutableBufferPointer { f.rsrc = $0.baseAddress; f.rsrc_len = $0.count }
            withUnsafeMutableBytes(of: &f.finder_info) { $0.copyBytes(from: Array((type + "test").utf8) + be16(Int(flags))) }
            f.has_finder_info = true
            #expect(appledouble_write(path, &f, &err, err.count))
        }

        /// An alias record (host memory) for a host path.
        func aliasRecord(_ host: String) -> [UInt8] {
            let out = tb_NewPtr(4, true, false)
            #expect(alias_new_for_host(host, out) == 0)
            let h = rd32(out), rec = rd32(h)
            return (0..<Int(tb_GetHandleSize(h))).map { rd8(rec + UInt32($0)) }
        }

        /// The library one exporting Hello, li r3,7; blr.
        var helloLibrary: [UInt8] {
            var loader = be32(UInt32(bitPattern: -1)) + be32(0) + be32(UInt32(bitPattern: -1)) + be32(0)
            loader += be32(UInt32(bitPattern: -1)) + be32(0) + be32(0) + be32(0) + be32(0)
            loader += be32(56) + be32(56) + be32(64) + be32(0) + be32(1)
            loader += Array("Hello".utf8) + [0, 0, 0]                                     // the strings
            loader += be32(1 << 18)                                                         // one hash slot
            loader += be32(5 << 16)                                                         // the key: length 5
            loader += be32(0) + be32(0) + be16(0) + [0, 0]                                  // code, offset 0, section 0
            let codeOff = UInt32(40 + 2 * 28), loaderOff = codeOff + 8
            var pef = Array("Joy!peffpwpc".utf8) + be32(1) + be32(0) + be32(0) + be32(0) + be32(0) + be16(2) + be16(1) + be32(0)
            pef += be32(UInt32(bitPattern: -1)) + be32(0) + be32(8) + be32(8) + be32(8) + be32(codeOff) + [0, 1, 2, 0]
            pef += be32(UInt32(bitPattern: -1)) + be32(0) + be32(0) + be32(0) + be32(UInt32(loader.count)) + be32(loaderOff) + [4, 1, 0, 0]
            return pef + be32(0x3860_0007) + be32(0x4E80_0020) + loader
        }

        /// The Code Fragment Manager follows an alias to a library in the
        /// application's folder, and finds one in the library directory its
        /// 'cfrg' names by an alias resource.
        @Test func librariesThroughAliases() {
            bootMachine()
            let root = tempDir()
            // Three folders down from the one above (the folders beside the
            // application's are searched two deep without an alias).
            let elsewhere = root.appendingPathComponent("Elsewhere/Deeper/Still"), app = root.appendingPathComponent("App")
            try? FileManager.default.createDirectory(at: elsewhere, withIntermediateDirectories: true)
            try? FileManager.default.createDirectory(at: app, withIntermediateDirectories: true)
            let lib = elsewhere.appendingPathComponent("Hello Lib").path
            writeFragmentFile(lib, type: "shlb", usage: 0, name: "Hello Lib", pef: helloLibrary)
            let appPEF = importPEF("Hello", cls: 2, library: "Hello Lib")
            let tool = app.appendingPathComponent("Tool").path
            var err = [CChar](repeating: 0, count: 256)
            var found: UInt32 = 0
            writeFragmentFile(tool, type: "APPL", usage: 1, name: "Tool", pef: appPEF)
            #expect(cfm_launch(tool, &err, err.count))
            #expect(!cfm_symbol_code("Hello", &found))
            // An alias file (isAlias, type 'shlb') beside the application.
            let alias = app.appendingPathComponent("Hello Lib alias").path
            writeFile(alias, type: "shlb", flags: 0x8000,
                      fork: buildFork([TestResource(type: "alis", id: 0, data: aliasRecord(lib))]), data: [])
            #expect(cfm_launch(tool, &err, err.count))
            #expect(cfm_symbol_code("Hello", &found))
            try? FileManager.default.removeItem(atPath: alias)
            try? FileManager.default.removeItem(atPath: app.appendingPathComponent("._Hello Lib alias").path)
            // The library directory.
            writeFragmentFile(tool, type: "APPL", usage: 1, name: "Tool", pef: appPEF,
                              libraryDirectory: aliasRecord(elsewhere.path))
            #expect(cfm_launch(tool, &err, err.count))
            #expect(cfm_symbol_code("Hello", &found))
        }

        /// A library a program's package keeps in the folders above its own
        /// (Unity DS-1's utilities, a FlavorSavers saver's host) is found
        /// there, where its installer would have put it in the Extensions
        /// folder; one three folders up is not.
        @Test func aLibraryInThePackageAboveIsFound() {
            bootMachine()
            let libPEF = helloLibrary
            let appPEF = importPEF("Hello", cls: 2, library: "Package Lib")
            let root = tempDir()
            let deep = root.appendingPathComponent("Package/Utilities/Tool")
            try? FileManager.default.createDirectory(at: deep, withIntermediateDirectories: true)
            writeFragmentFile(deep.appendingPathComponent("Tool").path, type: "APPL", usage: 1, name: "Tool", pef: appPEF)
            var err = [CChar](repeating: 0, count: 256)
            var found: UInt32 = 0
            for (at, expected) in [("", false), ("Package", true), ("Package/Utilities", true)] {
                let lib = root.appendingPathComponent(at).appendingPathComponent("Package Lib").path
                writeFragmentFile(lib, type: "shlb", usage: 0, name: "Package Lib", pef: libPEF)
                #expect(cfm_launch(deep.appendingPathComponent("Tool").path, &err, err.count))
                #expect(cfm_symbol_code("Hello", &found) == expected, "the library in \(at)")
                try? FileManager.default.removeItem(atPath: lib)
                try? FileManager.default.removeItem(atPath: (lib as NSString).deletingLastPathComponent + "/._Package Lib")
            }
        }

        /// A library in a folder beside the application's is found
        /// (PatchDance's "ToolBox 3.0", which its Read Me says to put next to
        /// the application), and its file is the program's to open: its init
        /// routine opens its resources.  Folders two deep beside it are
        /// searched (QuarkXPress's "Items for System Folder"), three are
        /// not, nor a folder beside the one above.
        @Test func aLibraryInAFolderBesideIsFoundAndOpened() {
            launchTestApp() // the File Manager set up, as a run has it
            let appPEF = importPEF("Hello", cls: 2, library: "Beside Lib")
            let root = tempDir()
            let app = root.appendingPathComponent("Package/Program/App")
            try? FileManager.default.createDirectory(at: app, withIntermediateDirectories: true)
            let tool = app.appendingPathComponent("Tool").path
            writeFragmentFile(tool, type: "APPL", usage: 1, name: "Tool", pef: appPEF)
            var err = [CChar](repeating: 0, count: 256)
            var found: UInt32 = 0
            for (at, expected) in [("Package/Program/ToolBox", true), ("Package/Program/Items/Place in Extensions", true),
                                   ("Package/Program/Items/Deeper/Still", false), ("Package/Other", false)] {
                let dir = root.appendingPathComponent(at)
                try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
                let lib = dir.appendingPathComponent("Beside Lib").path
                writeFragmentFile(lib, type: "shlb", usage: 0, name: "Beside Lib", pef: helloLibrary)
                #expect(cfm_launch(tool, &err, err.count))
                #expect(cfm_symbol_code("Hello", &found) == expected, "the library in \(at)")
                if expected {
                    let spec = tb_NewPtr(Int32(FSSpec_SIZEOF), true, true)
                    fm_spec_for_path(lib, spec)
                    let rn = tb_FSpOpenResFile(spec, 1)
                    #expect(rn > 0, "ResErr \(resErr())")
                    if rn > 0 { tb_CloseResFile(rn) }
                }
                try? FileManager.default.removeItem(at: dir)
            }
        }

        /// Mixed Mode calls a PowerPC routine with r12 at its transition
        /// vector, as a call through a pointer has it: Hardwood Solitaire
        /// II's trap patches read where to go on from their vectors.
        @Test func mixedModeCallsWithTheVectorInR12() {
            bootMachine()
            _ = cfm_ppc_cpu()
            // or r3,r12,r12; blr
            let code = bytes([0x7D, 0x83, 0x63, 0x78, 0x4E, 0x80, 0x00, 0x20])
            let tv = bytes([0, 0, 0, 0, 0, 0, 0, 0])
            wr32(tv, code)
            #expect(ppc_call(tv, nil, 0) == tv)
        }

        /// CallUniversalProc to a PowerPC routine moves every argument down
        /// two registers, however many the procInfo counts: Amadeus II
        /// passes its plug-ins a sixth (where to keep their data) under a
        /// procInfo for five, as the Mixed Mode it was written on allowed.
        @Test func callUniversalProcPassesEveryArgument() {
            bootMachine()
            _ = cfm_ppc_cpu()
            let tv = bytes([0, 0, 0, 0, 0, 0, 0, 0])
            wr32(tv, bytes([0x4E, 0x80, 0x00, 0x20])) // blr
            // A descriptor of one PowerPC routine taking six longs (Pascal).
            let rd = bytes([0xAA, 0xFE, 7, 0] + [UInt8](repeating: 0, count: 8 + 20))
            wr32(rd + 12, 0x3FFC0)
            wr8(rd + 17, 1) // kPowerPCISA
            wr32(rd + 20, tv)
            call("CallUniversalProc", [rd, 0xFFC0, 1, 2, 3, 4, 5, 6])
            #expect(g_ppc.pc == rd32(tv) && g_ppc.gpr.12 == tv)
            #expect([g_ppc.gpr.3, g_ppc.gpr.4, g_ppc.gpr.5, g_ppc.gpr.6, g_ppc.gpr.7, g_ppc.gpr.8] == [1, 2, 3, 4, 5, 6])
        }

        /// A descriptor whose PowerPC routine is itself a descriptor (List
        /// Files wraps its user item's UPP again) calls that one's routine.
        @Test func descriptorOfADescriptorCallsTheInnerRoutine() {
            bootMachine()
            _ = cfm_ppc_cpu()
            let tv = bytes([0, 0, 0, 0, 0, 0, 0, 0])
            wr32(tv, bytes([0x4E, 0x80, 0x00, 0x20])) // blr
            func descriptor(_ proc: UInt32) -> UInt32 {
                let rd = bytes([0xAA, 0xFE, 7, 0] + [UInt8](repeating: 0, count: 8 + 20))
                wr32(rd + 12, 0x2C0)
                wr8(rd + 17, 1) // kPowerPCISA
                wr32(rd + 20, proc)
                return rd
            }
            let outer = descriptor(descriptor(tv))
            call("CallUniversalProc", [outer, 0x2C0, 7, 8])
            #expect(g_ppc.pc == rd32(tv) && g_ppc.gpr.12 == tv)
            #expect(g_ppc.gpr.3 == 7 && g_ppc.gpr.4 == 8)
        }

        // MARK: Slot Manager

        /// SpBlock: spResult 0, spsPointer 4, spParamData 24, spRefNum 38,
        /// spCategory 40, spCType 42, spDrvrSW 44, spDrvrHW 46, spTBMask 48,
        /// spSlot 49, spID 50, spExtDev 51.
        /// GetHandleSize and GetPtrSize answer 0 for a bad handle or pointer,
        /// MemError the reason (the 68k trap's D0 has the result code).
        @Test func sizesOfBadHandlesAreZero() {
            bootMachine()
            #expect(call("GetHandleSize", [0]) == 0 && result16("MemError", []) == -109) // nilHandleErr
            let h = tb_NewHandle(24, false, false)
            #expect(call("GetHandleSize", [h]) == 24 && result16("MemError", []) == 0)
            tb_EmptyHandle(h)
            #expect(call("GetHandleSize", [h]) == 0)
            #expect(call("GetPtrSize", [0]) == 0 && call("GetPtrSize", [tb_NewPtr(10, false, false)]) == 10)
        }

        /// The Telephone Manager's library is there, as in the System file
        /// since 7.5, with no telephone tools: InitTEL says so (GeoPort
        /// Audio puts that in its alert), nothing makes a terminal, and
        /// calls on a terminal, number or call say the handle is bad.
        @Test func telephoneManagerHasNoTools() {
            bootMachine()
            cfm_reset()
            _ = cfm_ppc_cpu()
            let toc = cfm_prepare_container(importContainer("InitTEL", cls: 2, library: "TelephoneLib", weak: false))
            #expect(toc != 0 && rd32(toc) != 0)
            #expect(result16("InitTEL", []) == 8) // telNoTools
            #expect(result16("TELGetTELVersion", []) == 3)
            #expect(result16("TELGetProcID", [bytes([0])]) == -1)
            let err = tb_NewPtr(2, false, true)
            #expect(call("TELNewWithResult", [0, 0, 0, 0, err]) == 0)
            #expect(Int16(bitPattern: rd16(err)) == -10110 && result16("TELGetTelNewErr", []) == -10110) // telBadProcID
            let out = tb_NewPtr(4, false, true)
            wr32(out, 0x1234)
            #expect(result16("TELDNLookupByIndex", [0, 0, 0, 1, out]) == -10001 && rd32(out) == 0) // telBadTermErr
            #expect(result16("TELGetDNInfo", [0]) == -10002 && result16("TELDialDigits", [0, 0]) == -10003)
            #expect(call("TELCountDNs", [0, 0, 0]) == 0)
        }

        @Test func slotManagerFindsTheBuiltInVideo() {
            bootMachine()
            let spb = tb_NewPtr(56, false, true)
            wr16(spb + 40, 3) // catDisplay
            wr16(spb + 42, 1) // typeVideo
            wr16(spb + 44, 1) // drSwApple
            wr8(spb + 48, 1)  // any DrvrHW
            #expect(result16("SGetTypeSRsrc", [spb]) == 0)
            #expect(rd8(spb + 49) == 0 && rd8(spb + 50) == 0x80)
            let gd = rd32(rd32(UInt32(LM_MainDevice)))
            #expect(rd16(spb + 38) == rd16(gd + UInt32(GDevice_gdRefNum_off)))
            let video = rd32(spb + 4)
            #expect(result16("SGetTypeSRsrc", [spb]) == -344) // smNoMoresRsrcs: the only one

            // The name, and the 8-bit mode's parameters at the screen's size.
            wr32(spb + 4, video)
            wr8(spb + 50, 2) // sRsrcName
            #expect(result16("SGetCString", [spb]) == 0)
            let name = rd32(spb)
            #expect(String(decoding: read(name, 27), as: UTF8.self) == "Display_Video_Apple_BlueBox")
            wr8(spb + 50, 0x83)
            #expect(result16("SFindStruct", [spb]) == 0)
            let mode = rd32(spb + 4)
            wr8(spb + 50, 1) // mVidParams
            #expect(result16("SGetBlock", [spb]) == 0)
            let vp = rd32(spb)
            #expect(rd16(vp + 32) == 8)                     // vpPixelSize
            #expect(Int(rd16(vp + 12)) == Int(g_screen_width))  // vpBounds.right
            #expect(Int(rd16(vp + 10)) == Int(g_screen_height)) // vpBounds.bottom
            wr32(spb + 4, mode)
            wr8(spb + 50, 4) // mDevType: clutType
            #expect(result16("SReadWord", [spb]) == 0 && rd32(spb) == 0)
            wr8(spb + 50, 0x42)
            #expect(result16("SFindStruct", [spb]) == -330) // smBadRefId

            // Every sResource in turn (fnext): the board, the video, no more.
            let all = tb_NewPtr(56, false, true)
            wr32(all + 24, 4)
            var found = [UInt8]()
            while result16("SGetSRsrc", [all]) == 0 { found.append(rd8(all + 50)) }
            #expect(found == [1, 0x80])
            #expect(slot_manager(0x16, all) == 0) // SRsrcInfo on the last one found
        }

        // MARK: Sound Converter

        /// SoundComponentData: flags, format, numChannels, sampleSize, sampleRate, ...
        func soundFormat(_ format: String, channels: UInt16, bits: UInt16, rate: UInt32, flags: UInt32 = 0) -> UInt32 {
            let p = tb_NewPtr(28, false, true)
            wr32(p, flags)
            wr32(p + 4, fourCC(format))
            wr16(p + 8, channels)
            wr16(p + 10, bits)
            wr32(p + 12, rate << 16)
            return p
        }

        func open(_ input: UInt32, _ output: UInt32) -> (Int16, UInt32) {
            let scp = tb_NewPtr(4, false, true)
            let err = result16("SoundConverterOpen", [input, output, scp])
            return (err, rd32(scp))
        }

        @Test func soundConverterResamplesAndWidens() {
            bootMachine()
            let (err, sc) = open(soundFormat("raw ", channels: 1, bits: 8, rate: 11025),
                                 soundFormat("twos", channels: 2, bits: 16, rate: 22050))
            #expect(err == 0 && sc != 0)
            let sizes = tb_NewPtr(12, false, true)
            #expect(result16("SoundConverterGetBufferSizes", [sc, 100, sizes, sizes + 4, sizes + 8]) == 0)
            #expect(rd32(sizes) == 100 && rd32(sizes + 4) == 100)
            #expect(rd32(sizes + 8) >= 200 * 4)
            #expect(result16("SoundConverterBeginConversion", [sc]) == 0)

            // A ramp: offset binary 128, 129, ... is 0, 256, 512 ... as 16 bits.
            let input = bytes((0..<100).map { UInt8(128 + $0) })
            let out = tb_NewPtr(Int32(rd32(sizes + 8)), false, true)
            let counts = tb_NewPtr(8, false, true)
            #expect(result16("SoundConverterConvertBuffer", [sc, input, 100, out, counts, counts + 4]) == 0)
            let frames = Int(rd32(counts))
            #expect(frames >= 197 && frames <= 200)
            #expect(Int(rd32(counts + 4)) == frames * 4)
            func sample(_ i: Int, _ ch: Int) -> Int16 { Int16(bitPattern: rd16(out + UInt32(i * 4 + ch * 2))) }
            #expect(sample(0, 0) == 0 && sample(0, 1) == 0)
            #expect(sample(1, 0) == 128 && sample(1, 1) == 128) // halfway between 0 and 256
            #expect(sample(2, 0) == 256)
            // The next buffer carries on from the last sample of this one.
            #expect(result16("SoundConverterConvertBuffer", [sc, input, 100, out, counts, counts + 4]) == 0)
            #expect(Int(rd32(counts)) + frames >= 396 && Int(rd32(counts)) + frames <= 400)
            #expect(result16("SoundConverterEndConversion", [sc, out, counts, counts + 4]) == 0)
            #expect(rd32(counts) == 0)
            #expect(result16("SoundConverterClose", [sc]) == 0)
            #expect(result16("SoundConverterClose", [sc]) == -50)
        }

        @Test func soundConverterSwapsAndDecodes() {
            bootMachine()
            // Little-endian to big-endian at the same rate: the bytes swapped.
            var (err, sc) = open(soundFormat("sowt", channels: 1, bits: 16, rate: 22050),
                                 soundFormat("twos", channels: 1, bits: 16, rate: 22050))
            #expect(err == 0)
            let out = tb_NewPtr(256, false, true)
            let counts = tb_NewPtr(8, false, true)
            #expect(result16("SoundConverterConvertBuffer", [sc, bytes([0x34, 0x12, 0xFF, 0x7F]), 2, out, counts, counts + 4]) == 0)
            #expect(rd32(counts) == 2 && read(out, 4) == [0x12, 0x34, 0x7F, 0xFF])

            // IMA 4:1: a frame is a 34-byte packet of 64 samples; silence stays silent.
            (err, sc) = open(soundFormat("ima4", channels: 1, bits: 16, rate: 22050),
                             soundFormat("twos", channels: 1, bits: 16, rate: 22050))
            #expect(err == 0)
            let sizes = tb_NewPtr(12, false, true)
            #expect(result16("SoundConverterGetBufferSizes", [sc, 100, sizes, sizes + 4, sizes + 8]) == 0)
            #expect(rd32(sizes) == 2 && rd32(sizes + 4) == 68 && rd32(sizes + 8) == 256)
            #expect(result16("SoundConverterConvertBuffer", [sc, bytes([UInt8](repeating: 0, count: 34)), 1, out, counts, counts + 4]) == 0)
            #expect(rd32(counts) == 64 && read(out, 128).allSatisfy { $0 == 0 })

            // Compressed output isn't made.
            (err, sc) = open(soundFormat("twos", channels: 1, bits: 16, rate: 22050),
                             soundFormat("ima4", channels: 1, bits: 16, rate: 22050))
            #expect(err == -206 && sc == 0) // badFormat
        }

        @Test func parseSndHeaderDescribesTheSound() {
            bootMachine()
            let snd = SoundManager.snd(samples: 10)
            let h = tb_NewHandle(Int32(snd.count), false, true)
            for (i, b) in snd.enumerated() { wr8(rd32(h) + UInt32(i), b) }
            let info = tb_NewPtr(28, false, true), out = tb_NewPtr(8, false, true)
            #expect(result16("ParseSndHeader", [h, info, out, out + 4]) == 0)
            #expect(rd32(info + 4) == fourCC("raw ") && rd16(info + 8) == 1 && rd16(info + 10) == 8)
            #expect(rd32(info + 12) == 0x56EE_8BA3)
            #expect(rd32(out) == 10 && rd32(out + 4) == 20 + 22)
        }

        // MARK: StdCLib

        @Test func stdCLibReadsAndWritesFiles() throws {
            let dir = launchTestApp()
            let errno = ppc_data_export("errno")
            let fd = call("open", [cstr("Notes"), 0x102]) // O_CREAT | O_RDWR
            #expect(Int32(bitPattern: fd) >= 3)
            let text = cstr("hello world")
            #expect(call("write", [fd, text, 11]) == 11)
            #expect(call("lseek", [fd, 6, 0]) == 6)
            let buf = tb_NewPtr(16, false, true)
            #expect(call("read", [fd, buf, 16]) == 5)
            #expect(String(decoding: read(buf, 5), as: UTF8.self) == "world")
            #expect(call("lseek", [fd, 0, 2]) == 11)
            #expect(call("read", [fd, buf, 16]) == 0) // at the end
            #expect(call("close", [fd]) == 0)
            #expect(Int32(bitPattern: call("close", [fd])) == -1 && rd32(errno) == 9) // EBADF
            let host = try String(contentsOf: dir.appendingPathComponent("Notes"), encoding: .utf8)
            #expect(host == "hello world")

            // Appending, and a file that isn't there.
            let fd2 = call("open", [cstr("Notes"), 0x9]) // O_WRONLY | O_APPEND
            #expect(call("write", [fd2, cstr("!"), 1]) == 1)
            #expect(call("close", [fd2]) == 0)
            #expect(try String(contentsOf: dir.appendingPathComponent("Notes"), encoding: .utf8) == "hello world!")
            #expect(Int32(bitPattern: call("open", [cstr("Missing"), 0])) == -1 && rd32(errno) == 2) // ENOENT
            // The console takes what's written and has nothing to read.
            #expect(call("write", [1, text, 5]) == 5 && call("read", [0, buf, 4]) == 0)
            #expect(Int32(bitPattern: call("lseek", [1, 0, 0])) == -1 && rd32(errno) == 22) // EINVAL, as MPW's console
        }

        // MARK: Core Foundation

        @Test func cfStringsFromBytes() {
            bootMachine()
            func chars(_ s: UInt32) -> [UInt16] {
                let n = call("CFStringGetLength", [s])
                let buf = tb_NewPtr(Int32(n * 2 + 2), false, true)
                call("CFStringGetCharacters", [s, 0, n, buf])
                return (0..<Int(n)).map { rd16(buf + UInt32($0 * 2)) }
            }
            let cafe = call("CFStringCreateWithCString", [0, bytes([0x43, 0x61, 0x66, 0x8E, 0]), 0]) // MacRoman é
            #expect(chars(cafe) == [0x43, 0x61, 0x66, 0xE9])
            let euro = call("CFStringCreateWithBytes", [0, bytes([0xE2, 0x82, 0xAC]), 3, 0x0800_0100, 0]) // UTF-8
            #expect(chars(euro) == [0x20AC])
            #expect(call("CFStringCreateWithBytes", [0, bytes([0xC3]), 1, 0x0800_0100, 0]) == 0) // cut short
            let units = bytes([0, 0x41, 0, 0x42])
            let nocopy = call("CFStringCreateWithCharactersNoCopy", [0, units, 2, 0])
            #expect(chars(nocopy) == [0x41, 0x42])
            // A range of the characters.
            let buf = tb_NewPtr(8, false, true)
            call("CFStringGetCharacters", [cafe, 1, 2, buf])
            #expect(rd16(buf) == 0x61 && rd16(buf + 2) == 0x66)

            // CFSTR: one string a literal, kept through CFRelease.
            let literal = cstr("Snake")
            let k = call("__CFStringMakeConstantString", [literal])
            #expect(k != 0 && call("__CFStringMakeConstantString", [literal]) == k)
            call("CFRelease", [k])
            #expect(chars(k).count == 5)
            let url = call("CFURLCreateWithFileSystemPath", [0, k, 1, 0])
            #expect(url != 0)
            #expect(call("CFBundleCreate", [0, url]) == 0)
            call("CFRelease", [url])
            call("CFRelease", [cafe])
        }

        // MARK: Odds and ends

        @Test func validDateAndFormatOrder() {
            bootMachine()
            // LongDateRec: era, year, month, day, hour, minute, second ...
            let d = tb_NewPtr(28, false, true)
            for (i, v) in [0, 2024, 2, 30, 12, 0, 0].enumerated() { wr16(d + UInt32(i * 2), UInt16(v)) }
            let secs = tb_NewPtr(8, false, true)
            #expect(result16("ValidDate", [d, 0x7F, secs]) == 3) // dayField
            wr16(d + 6, 29)
            #expect(result16("ValidDate", [d, 0x7F, secs]) == -1)
            #expect(rd32(secs + 4) != 0)
            wr16(d + 2, 2050)
            #expect(result16("ValidDate", [d, 0x8000_007F, secs]) == 1) // smallDateBit: past 2040

            // Left-to-right runs keep their order.
            let order = tb_NewPtr(8, false, true)
            call("GetFormatOrder", [order, 1, 4, 0, 0, 0])
            #expect((0..<4).map { rd16(order + UInt32($0 * 2)) } == [1, 2, 3, 4])
        }

        @Test func cursorDevicesAreTheProgramsOwn() {
            bootMachine()
            let p = tb_NewPtr(4, false, true)
            #expect(result16("CrsrDevNextDevice", [p]) == 0 && rd32(p) == 0)
            #expect(result16("CrsrDevNewDevice", [p]) == 0)
            let dev = rd32(p)
            #expect(dev != 0 && rd8(dev + 25) == 1) // one button
            #expect(result16("CrsrDevUnitsPerInch", [dev, 200 << 16]) == 0 && rd32(dev + 20) == 200 << 16)
            #expect(result16("CrsrDevSetButtons", [dev, 3]) == 0 && rd8(dev + 25) == 3)
            #expect(result16("CrsrDevButtons", [dev, 1]) == 0 && rd8(dev + 27) == 1)
            wr32(p, 0)
            #expect(result16("CrsrDevNextDevice", [p]) == 0 && rd32(p) == dev)
            #expect(result16("CrsrDevNextDevice", [p]) == 0 && rd32(p) == 0)
            #expect(result16("CrsrDevDisposeDevice", [dev]) == 0)
            #expect(result16("CrsrDevNextDevice", [p]) == 0 && rd32(p) == 0)
        }

        /// LMGetEventQueue and the other queue headers' getters take no
        /// argument and answer the header's address; copying the header to
        /// wherever r3 pointed overwrote Director 5's score in Squark.
        @Test func queueHeaderGettersAnswerTheirAddress() {
            bootMachine()
            let p = bytes([UInt8](repeating: 0xA5, count: 16))
            #expect(call("LMGetEventQueue", [p]) == 0x14A)
            #expect(call("LMGetVBLQueue", [p]) == 0x160)
            #expect(call("LMGetVCBQHdr", [p]) == 0x356)
            #expect(read(p, 16) == [UInt8](repeating: 0xA5, count: 16))
            // A Point still comes back through the pointer.
            wr32(0x828, 0x0012_0034)
            call("LMGetMTemp", [p])
            #expect(rd32(p) == 0x0012_0034)
        }

        /// Microseconds follows the machine's clock, as Ticks does: in a
        /// headless run that is the instructions executed (Director 5 paces
        /// its frames by Microseconds and Lingo's timer by Ticks).
        @Test func microsecondsFollowTheMachinesClock() {
            bootMachine()
            let p = tb_NewPtr(8, false, true)
            func micros() -> UInt64 {
                call("Microseconds", [p])
                return UInt64(rd32(p)) << 32 | UInt64(rd32(p + 4))
            }
            let before = micros()
            #expect(before <= machine_time_ns() / 1000 && machine_time_ns() / 1000 - before < 1000)
            g_cpu!.pointee.icount += 10_000_000 // a second of instructions
            let after = micros()
            #expect(after - before >= 1_000_000 && after - before < 1_010_000)
        }
    }
}

import CCore
import CPUPPC
import Foundation
import Testing
import Toolbox

extension BlueBox {
    /// What Mac OS 8 and 9's PowerPC Finders import that nothing else does
    /// (M21 phase 3, finder_ppc.c): Mac OS 8's "Memory Manager" heaps, the
    /// Process Manager's, Resource Manager's and Icon Utilities' private
    /// calls under PrivateInterfaceLib's names, and the Translation
    /// Manager's Finder half.
    @Suite struct FinderPPC {
        @Test func theMemoryManagerLibrary() {
            Rest.boot()
            #expect(cfm_answers_library("Memory Manager", 0, 0))
            let name = tb_NewPtr(32, false, true)
            for (i, ch) in "Finder Object Heap".utf8.enumerated() { wr8(name + UInt32(i), ch) }
            let heap = Rest.call("MMNewHeap", [2, 0x10000, 0x10000, name])
            #expect(heap != 0)
            let a = Rest.call("MMAllocateClearIn", [0x47C, heap])
            #expect(a != 0 && tb_GetPtrSize(a) == 0x47C)
            #expect((0..<0x47C).allSatisfy { rd8(a + UInt32($0)) == 0 })
            let b = Rest.call("MMAllocateIn", [0x8E, heap])
            #expect(b != 0 && b != a)
            let free = tb_NewPtr(4, false, true), largest = tb_NewPtr(4, false, true)
            #expect(Rest.signed("MMGetFreeSpace", [heap, free, largest]) == 0)
            #expect(rd32(free) > 0 && rd32(largest) > 0 && rd32(largest) <= rd32(free))
            Rest.call("MMFree", [a])
            #expect(rd16(0x220) == 0) // MemErr
            Rest.call("MMFree", [b])
            // not a heap of ours
            #expect(Rest.call("MMAllocateIn", [16, name]) == 0)
        }

        @Test func theProcessManagersCalls() {
            Rest.boot()
            #expect(Rest.signed("RequestVolumeNotification", [0x1234, 0]) == 0)
            #expect(Rest.signed("DeclineVolumeNotification", [0x1234, 1]) == -50)
            #expect(Rest.signed("DeclineVolumeNotification", [0x1234, 0]) == 0)
            let grow = tb_NewPtr(4, false, true), free = tb_NewPtr(4, false, true)
            #expect(Rest.signed("SysZoneFloatSizes", [0, free]) == 0)
            #expect(rd32(free) > 0)
            #expect(Rest.signed("SysZoneFloatSizes", [grow, 0]) == 0)
            #expect(Rest.signed("AddAppleMenuItem", [0, 0, 0, 0, 0, 0, 0]) == 0)
            #expect(finder_apple_menu_items() > 0)
            #expect(Rest.signed("DeleteAppleMenuItem", [0]) == 0)
            #expect(finder_apple_menu_items() == 0)
            // Over the desktop no layer: the Finder takes the current one.
            let layer = tb_NewPtr(4, false, true)
            wr32(layer, 0xDEAD)
            #expect(Rest.signed("FindLayer", [0x0200_0200, layer]) == 0 && rd32(layer) == 0)
        }

        @Test func theIconDeviceAndOverrides() {
            Rest.boot()
            let out = tb_NewPtr(4, false, true)
            #expect(Rest.signed("GetIconDevice", [out]) == 0 && rd32(out) == 0)
            #expect(Rest.signed("SetIconDevice", [0x5000]) == 0)
            #expect(Rest.signed("GetIconDevice", [out]) == 0 && rd32(out) == 0x5000)
            #expect(Rest.signed("SetIconDevice", [0]) == 0)
            let map = rd32(0xA50) // TopMapHndl
            #expect(Rest.call("GetOverrideAttributes", [map]) == 0)
            #expect(Rest.signed("SetOverrideAttributes", [map, 0x8]) == 0)
            #expect(Rest.call("GetOverrideAttributes", [map]) == 0x8)
            #expect(Rest.signed("SetOverrideAttributes", [map, 0]) == 0)
            #expect(Rest.call("GetOverrideAttributes", [map]) == 0)
        }

        /// A resource file opened below the System file's map: found after
        /// everything else, and closed as any.
        @Test func aResourceFileUnderTheSystemMap() {
            launchTestApp()
            cfm_reset()
            _ = cfm_ppc_cpu()
            let spec = tb_NewPtr(70, false, true)
            let name = tb_NewPtr(32, false, true)
            for (i, ch) in "\u{8}Under Me".utf8.enumerated() { wr8(name + UInt32(i), ch) }
            _ = tb_FSMakeFSSpec(0, 0, name, spec)
            tb_FSpCreateResFile(spec, 0x3F3F_3F3F, 0x3F3F_3F3F, 0)
            let cur = tb_CurResFile()
            let rn = Int16(truncatingIfNeeded: Rest.call("OpenResFileUnderSystemMap", [spec, 1]))
            #expect(rn > 0)
            #expect(tb_CurResFile() == cur)
            // the last map in the chain
            var last: UInt32 = 0
            var h = rd32(0xA50)
            while h != 0 { last = h; h = rd32(rd32(h) + 16) }
            #expect(Int16(bitPattern: rd16(rd32(last) + 20)) == rn)
            #expect(Rest.signed("CloseResFileUnderSystemMap", [UInt32(UInt16(bitPattern: rn))]) == 0)
            #expect(Rest.signed("ResolveIDConflicts", [UInt32(UInt16(bitPattern: rn))]) == 0)
        }

        @Test func theTranslationManagersFinderHalf() {
            Rest.boot()
            let g = Rest.call("GetTranslatorMgrGlobalsLocation")
            #expect(g != 0 && rd32(g) != 0 && rd32(rd32(g) + 0x28) == 1) // Translation Choices on
            #expect(Rest.call("GetTranslatorMgrGlobalsLocation") == g)
            #expect(Rest.signed("RebuildAllTranslationLists") == 0)
            #expect(Rest.call("IsOpenableTypeListValid", [0, 0]) == 0)
            #expect(Rest.signed("GetOpenableTypeList", [0, 0, 0, 0, 0, 0, 0]) == -50) // no name, no list (EasyOpenTests has the rest)
            #expect(Rest.signed("WeveBeenToThisTreeBefore", [0xFFFF]) == 0)
        }

        /// Mac OS 9's Finder's own libraries: the Toolbox's notices, packages
        /// (none on Blue Box's volumes) and the memory that can be held.
        @Test func macOS9sLibraries() {
            Rest.boot()
            for lib in ["FontObjects", "ToolboxUtils", "DesktopItemsLib"] { #expect(cfm_answers_library(lib, 0, 0)) }
            #expect(Rest.signed("RegisterToolboxListener", [0x1000, 0x7666_6E74, 0]) == 0) // 'vfnt'
            #expect(Rest.signed("RegisterToolboxListener", [0x1000, 0x7468_6D65, 0]) == 0) // 'thme'
            #expect(Rest.signed("UnregisterToolboxListener", [0x1000, 0x7666_6E74]) == 0)
            let inside = tb_NewPtr(2, false, true)
            wr8(inside, 1)
            #expect(Rest.signed("DI_IsContainedInPackage", [0, inside]) == 0 && rd8(inside) == 0)
            #expect(Rest.signed("DI_GetPackageInformation", [0, inside, 0, 0]) != 0)
            #expect(Rest.signed("VM_GetHoldableBytes") > 0)
        }

        /// OSDispatch $75: a process's partition and what of it is in use
        /// (About This Computer's bars).
        @Test func aProcesssMemoryUse() {
            launchTestApp()
            let psn = tb_NewPtr(8, false, true), size = tb_NewPtr(4, false, true), used = tb_NewPtr(4, false, true)
            #expect(tb_GetCurrentProcess(psn) == 0)
            #expect(tb_GetProcessMemoryUse(psn, size, used) == 0)
            #expect(rd32(size) > 0 && rd32(used) > 0 && rd32(used) < rd32(size))
            wr32(psn, 1); wr32(psn + 4, 99999)
            #expect(tb_GetProcessMemoryUse(psn, size, used) == -600)
        }

        /// FragGetAppLocator(cfrg, spec, &locator, &member): Get Info sizes
        /// an application's code from the older FragmentLocator it fills
        /// (where, fileSpec, offset, length) for the 'cfrg' member of usage
        /// kApplicationCFrag.
        @Test func anApplicationsFragmentLocator() {
            Rest.boot()
            func member(usage: UInt8, where w: UInt8, offset: UInt32, length: UInt32) -> [UInt8] {
                var m = Array("pwpc".utf8) + [0, 0, 0, 0] + be32(0) + be32(0) + be32(0) + [0, 0]
                m += [usage, w] + be32(offset) + be32(length) + be32(0) + [0, 0] + [0, 0]
                m += be16(44) + [1, 0x41] // memberSize, name "A"
                return m
            }
            let lib = member(usage: 0, where: 1, offset: 0, length: 0x100)
            let app = member(usage: 1, where: 1, offset: 0x2000, length: 0x41000)
            let res = [UInt8](repeating: 0, count: 28) + be32(2) + lib + app
            let cfrg = tb_NewPtr(Int32(res.count), false, true)
            for (i, b) in res.enumerated() { wr8(cfrg + UInt32(i), b) }
            let spec = tb_NewPtr(70, false, true), loc = tb_NewPtr(16, false, true), out = tb_NewPtr(4, false, true)
            #expect(Rest.signed("FragGetAppLocator", [cfrg, spec, loc, out]) == 0)
            #expect(rd32(loc) == 1 && rd32(loc + 4) == spec) // kDataForkCFragLocator, the file
            #expect(rd32(loc + 8) == 0x2000 && rd32(loc + 12) == 0x41000)
            #expect(rd32(out) == cfrg + 32 + UInt32(lib.count)) // the member
            // a 'cfrg' of libraries alone: no application's fragment
            let only = tb_NewPtr(Int32(32 + lib.count), false, true)
            for (i, b) in ([UInt8](repeating: 0, count: 28) + be32(1) + lib).enumerated() { wr8(only + UInt32(i), b) }
            #expect(Rest.signed("FragGetAppLocator", [only, spec, loc, out]) == -2801)
        }

        /// OSDispatch $74 and $75 for Mac OS 9's About This Computer: the
        /// largest unused block (with the default stack, which the Finder
        /// takes off) and the system process's memory, which with the
        /// largest unused block makes up the machine's memory in a Finder's
        /// run (the Finder's partition being the system's there).
        @Test func aboutThisComputersMemory() {
            launchTestApp()
            g_is_finder = true
            defer { g_is_finder = false }
            let sys = tb_NewPtr(8, false, true)
            wr32(sys, 0); wr32(sys + 4, 1) // kSystemProcess
            let size = tb_NewPtr(4, false, true), used = tb_NewPtr(4, false, true)
            let stack = rd32(UInt32(LM_DefltStack))
            let unused = UInt32(bitPattern: tb_TempMaxMem(0))
            #expect(UInt32(bitPattern: tb_LargestUnusedBlock()) == unused + stack)
            #expect(tb_GetProcessMemoryUse(sys, size, used) == 0)
            let ram = gestalt_value(fourCC("ram "), 0)
            #expect(rd32(size) + unused + process_other_partitions() == ram)
            #expect(rd32(used) > 0 && rd32(used) <= rd32(size))
            #expect(gestalt_value(fourCC("rram"), 0) == ram) // Built-in Memory
        }

        /// About This Computer's "Mac OS 9.2.2": Mac OS 8.1's Finder sets
        /// CurMap to 0 with LMSetCurMap and calls Get1Resource for the
        /// System file's 'vers' 1, which says the version Gestalt does.
        @Test func theSystemsVersion() {
            launchTestApp()
            let saved = tb_CurResFile()
            defer { tb_UseResFile(saved) }
            wr16(UInt32(LM_CurMap), 0)
            let h = tb_Get1Resource(Int32(bitPattern: fourCC("vers")), 1)
            #expect(h != 0)
            guard h != 0 else { return }
            let sysv = gestalt_value(fourCC("sysv"), 0)
            #expect(UInt32(rd16(rd32(h))) == sysv)
            let short = (0..<Int(rd8(rd32(h) + 6))).map { Character(UnicodeScalar(rd8(rd32(h) + 7 + UInt32($0)))) }
            let want = sysv & 0xF != 0
                ? "\(sysv >> 8 & 0xF).\(sysv >> 4 & 0xF).\(sysv & 0xF)" : "\(sysv >> 8 & 0xF).\(sysv >> 4 & 0xF)"
            #expect(String(short) == want)
            // and it follows a change of 'sysv'
            gestalt_set(fourCC("sysv"), 0x0810)
            system_vers_refresh()
            #expect(rd16(rd32(h)) == 0x0810)
            #expect(rd8(rd32(h) + 6) == 3) // "8.1"
            gestalt_set(fourCC("sysv"), sysv)
            system_vers_refresh()
        }

        @Test func theDesktopsPrivateTrapCalls() {
            launchTestApp()
            #expect(tb_DMDesktopClick(0) == 0)
            tb_ScriptUtilAE(2, 0)
        }
    }
}

extension BlueBox.FinderPPC {
    /// BLUEBOX_FINDERS: Apple's Finders to run (a colon-separated list of
    /// AppleDouble data files, the user's own copies; Apple's software is
    /// not in the repository, so without it this does nothing).  Each runs
    /// as the system's Finder, makes its desktop and settles into its event
    /// loop: no stop, no update left undrawn (Mac OS 9's draws its desktop
    /// icons over DMDrawDesktopRegion, which once asked for them again for
    /// ever).
    @Test func applesFindersReachTheirDesktop() {
        guard let list = ProcessInfo.processInfo.environment["BLUEBOX_FINDERS"] else { return }
        for path in list.split(separator: ":").map(String.init) where !path.isEmpty {
            bootMachine()
            machine_set_prefer_ppc(true) // Mac OS 8's are fat: their PowerPC code
            defer { machine_set_prefer_ppc(false) }
            var err = [CChar](repeating: 0, count: 256)
            guard machine_launch(path, &err, err.count) else {
                Issue.record("\(path): \(String(cString: err))")
                continue
            }
            #expect(machine_is_finder(), "\(path)")
            machine_set_instruction_limit(g_cpu!.pointee.icount + 150_000_000)
            _ = machine_run(200_000_000)
            machine_set_instruction_limit(0)
            let why = String(cString: machine_halt_reason())
            // in its event loop, not lost in a routine called from the
            // Toolbox (Mac OS 8.0's PPCInform completion, once)
            #expect(why.isEmpty || (why.contains("instruction limit") && !why.contains("call from")), "\(path): \(why)")
            let desk = wm_desk_window()
            #expect(desk != 0, "\(path)")
            let ev = tb_NewPtr(Int32(EventRecord_SIZEOF), false, true)
            #expect(tb_CheckUpdate(ev) == 0, "\(path): an update for \(String(rd32(ev + 2), radix: 16)) left undrawn")
        }
    }
}

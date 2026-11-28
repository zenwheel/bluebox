// Closures for the procedures the Toolbox calls.  Each make...UPP gives a
// UPP whose C procedure is one thunk for the kind, with the closure as the
// slot's context (BBSetCallbackContext); the thunk finds it with
// BBCallbackContext.  releaseClosure(of:) lets the closure go; the UPP is
// then disposed of as in C (DisposeModalFilterUPP ...).
//
//     let filter = makeModalFilterUPP { dialog, event, item in ... }
//     ModalDialog(filter, &hit)

import BlueBoxSDK

final class ClosureBox<F> {
    let body: F
    init(_ body: F) { self.body = body }
}

@inline(__always)
func attach<F>(_ upp: OpaquePointer?, _ body: F) -> OpaquePointer? {
    guard let upp else { return nil }
    BBSetCallbackContext(UnsafeRawPointer(upp), Unmanaged.passRetained(ClosureBox(body)).toOpaque())
    return upp
}

/// The closure of the procedure being called (read at the thunk's start).
@inline(__always)
func current<F>(_: F.Type) -> F? {
    guard let ctx = BBCallbackContext() else { return nil }
    return Unmanaged<ClosureBox<F>>.fromOpaque(ctx).takeUnretainedValue().body
}

/// A Boolean for C, whichever way the importer brings it in (UInt8 in a
/// procedure pointer's type, Bool or DarwinBoolean elsewhere).
@inline(__always) func boolean(_ b: Bool) -> UInt8 { b ? 1 : 0 }
@inline(__always) func boolean(_ b: Bool) -> Bool { b }
@inline(__always) func bool(_ b: UInt8) -> Bool { b != 0 }
@inline(__always) func bool(_ b: Bool) -> Bool { b }

/// The closure a make...UPP gave `upp` let go (dispose of the UPP after).
public func releaseClosure(of upp: OpaquePointer?) {
    guard let upp, let ctx = BBGetCallbackContext(UnsafeRawPointer(upp)) else { return }
    BBSetCallbackContext(UnsafeRawPointer(upp), nil)
    Unmanaged<AnyObject>.fromOpaque(ctx).release()
}

// MARK: - Dialogs, controls, files

public typealias ModalFilterClosure = (DialogPtr?, UnsafeMutablePointer<EventRecord>?, UnsafeMutablePointer<Int16>?) -> Bool
public func makeModalFilterUPP(_ body: @escaping ModalFilterClosure) -> ModalFilterUPP? {
    attach(NewModalFilterUPP { d, e, i in boolean(current(ModalFilterClosure.self)?(d, e, i) ?? false) }, body)
}

public typealias ControlActionClosure = (ControlHandle?, Int16) -> Void
public func makeControlActionUPP(_ body: @escaping ControlActionClosure) -> ControlActionUPP? {
    attach(NewControlActionUPP { c, part in current(ControlActionClosure.self)?(c, part) }, body)
}

public typealias UserItemClosure = (DialogPtr?, Int16) -> Void
public func makeUserItemUPP(_ body: @escaping UserItemClosure) -> UserItemUPP? {
    attach(NewUserItemUPP { d, item in current(UserItemClosure.self)?(d, item) }, body)
}

public typealias PItemClosure = (DialogPtr?, Int16) -> Void
public func makePItemUPP(_ body: @escaping PItemClosure) -> PItemUPP? {
    attach(NewPItemUPP { d, item in current(PItemClosure.self)?(d, item) }, body)
}

public typealias PDlgInitClosure = (THPrint?) -> TPPrDlg?
public func makePDlgInitUPP(_ body: @escaping PDlgInitClosure) -> PDlgInitUPP? {
    attach(NewPDlgInitUPP { h in current(PDlgInitClosure.self)?(h) ?? nil }, body)
}

public typealias FileFilterClosure = (UnsafeMutablePointer<CInfoPBRec>?) -> Bool
public func makeFileFilterUPP(_ body: @escaping FileFilterClosure) -> FileFilterUPP? {
    attach(NewFileFilterUPP { pb in boolean(current(FileFilterClosure.self)?(pb) ?? false) }, body)
}

public typealias FileFilterYDClosure = (UnsafeMutablePointer<CInfoPBRec>?, UnsafeMutableRawPointer?) -> Bool
public func makeFileFilterYDUPP(_ body: @escaping FileFilterYDClosure) -> FileFilterYDUPP? {
    attach(NewFileFilterYDUPP { pb, yd in boolean(current(FileFilterYDClosure.self)?(pb, yd) ?? false) }, body)
}

public typealias DlgHookYDClosure = (Int16, DialogRef?, UnsafeMutableRawPointer?) -> Int16
public func makeDlgHookYDUPP(_ body: @escaping DlgHookYDClosure) -> DlgHookYDUPP? {
    attach(NewDlgHookYDUPP { item, d, yd in current(DlgHookYDClosure.self)?(item, d, yd) ?? item }, body)
}

public typealias ModalFilterYDClosure = (DialogRef?, UnsafeMutablePointer<EventRecord>?, UnsafeMutablePointer<Int16>?, UnsafeMutableRawPointer?) -> Bool
public func makeModalFilterYDUPP(_ body: @escaping ModalFilterYDClosure) -> ModalFilterYDUPP? {
    attach(NewModalFilterYDUPP { d, e, i, yd in boolean(current(ModalFilterYDClosure.self)?(d, e, i, yd) ?? false) }, body)
}

public typealias ActivateYDClosure = (DialogRef?, Int16, Bool, UnsafeMutableRawPointer?) -> Void
public func makeActivateYDUPP(_ body: @escaping ActivateYDClosure) -> ActivateYDUPP? {
    attach(NewActivateYDUPP { d, item, on, yd in current(ActivateYDClosure.self)?(d, item, bool(on), yd) }, body)
}

// MARK: - Apple events and Navigation Services

public typealias AEEventHandlerClosure = (UnsafePointer<AEDesc>?, UnsafeMutablePointer<AEDesc>?, SRefCon?) -> OSErr
public func makeAEEventHandlerUPP(_ body: @escaping AEEventHandlerClosure) -> AEEventHandlerUPP? {
    attach(NewAEEventHandlerUPP { e, r, c in current(AEEventHandlerClosure.self)?(e, r, c) ?? OSErr(errAEEventNotHandled) }, body)
}

public typealias AEIdleClosure = (UnsafeMutablePointer<EventRecord>?, UnsafeMutablePointer<Int32>?, UnsafeMutablePointer<RgnHandle?>?) -> Bool
public func makeAEIdleUPP(_ body: @escaping AEIdleClosure) -> AEIdleUPP? {
    attach(NewAEIdleUPP { e, s, r in boolean(current(AEIdleClosure.self)?(e, s, r) ?? false) }, body)
}

public typealias AEFilterClosure = (UnsafeMutablePointer<EventRecord>?, Int32, Int32, UnsafePointer<AEDesc>?) -> Bool
public func makeAEFilterUPP(_ body: @escaping AEFilterClosure) -> AEFilterUPP? {
    attach(NewAEFilterUPP { e, r, t, s in boolean(current(AEFilterClosure.self)?(e, r, t, s) ?? false) }, body)
}

public typealias NavEventClosure = (UInt32, UnsafeMutablePointer<NavCBRec>?, SRefCon?) -> Void
public func makeNavEventUPP(_ body: @escaping NavEventClosure) -> NavEventUPP? {
    attach(NewNavEventUPP { s, p, u in current(NavEventClosure.self)?(s, p, u) }, body)
}

public typealias NavObjectFilterClosure = (UnsafeMutablePointer<AEDesc>?, UnsafePointer<NavFileOrFolderInfo>?, SRefCon?, Int16) -> Bool
public func makeNavObjectFilterUPP(_ body: @escaping NavObjectFilterClosure) -> NavObjectFilterUPP? {
    attach(NewNavObjectFilterUPP { i, f, u, m in boolean(current(NavObjectFilterClosure.self)?(i, f, u, m) ?? true) }, body)
}

public typealias NavPreviewClosure = (UnsafeMutablePointer<NavCBRec>?, SRefCon?) -> Bool
public func makeNavPreviewUPP(_ body: @escaping NavPreviewClosure) -> NavPreviewUPP? {
    attach(NewNavPreviewUPP { p, u in boolean(current(NavPreviewClosure.self)?(p, u) ?? false) }, body)
}

// MARK: - Sound and the scrap

public typealias SndCallBackClosure = (SndChannelPtr?, UnsafeMutablePointer<SndCommand>?) -> Void
public func makeSndCallBackUPP(_ body: @escaping SndCallBackClosure) -> SndCallBackUPP? {
    attach(NewSndCallBackUPP { c, cmd in current(SndCallBackClosure.self)?(c, cmd) }, body)
}

public typealias SndDoubleBackClosure = (SndChannelPtr?, SndDoubleBufferPtr?) -> Void
public func makeSndDoubleBackUPP(_ body: @escaping SndDoubleBackClosure) -> SndDoubleBackUPP? {
    attach(NewSndDoubleBackUPP { c, b in current(SndDoubleBackClosure.self)?(c, b) }, body)
}

public typealias FilePlayCompletionClosure = (SndChannelPtr?) -> Void
public func makeFilePlayCompletionUPP(_ body: @escaping FilePlayCompletionClosure) -> FilePlayCompletionUPP? {
    attach(NewFilePlayCompletionUPP { c in current(FilePlayCompletionClosure.self)?(c) }, body)
}

public typealias SndModifierClosure = (SndChannelPtr?, UnsafeMutablePointer<SndCommand>?, UnsafeMutablePointer<ModifierStub>?) -> Bool
public func makeSndModifierUPP(_ body: @escaping SndModifierClosure) -> SndModifierUPP? {
    attach(NewSndModifierUPP { c, cmd, m in boolean(current(SndModifierClosure.self)?(c, cmd, m) ?? false) }, body)
}

public typealias ScrapPromiseKeeperClosure = (ScrapRef?, ScrapFlavorType, UnsafeMutableRawPointer?) -> OSStatus
public func makeScrapPromiseKeeperUPP(_ body: @escaping ScrapPromiseKeeperClosure) -> ScrapPromiseKeeperUPP? {
    attach(NewScrapPromiseKeeperUPP { s, t, u in current(ScrapPromiseKeeperClosure.self)?(s, t, u) ?? OSStatus(noTypeErr) }, body)
}

// MARK: - Definition procedures

public typealias WindowDefClosure = (Int16, WindowRef?, Int16, Int) -> Int
public func makeWindowDefUPP(_ body: @escaping WindowDefClosure) -> WindowDefUPP? {
    attach(NewWindowDefUPP { v, w, m, p in current(WindowDefClosure.self)?(v, w, m, p) ?? 0 }, body)
}

public typealias ControlDefClosure = (Int16, ControlRef?, Int16, Int) -> Int
public func makeControlDefUPP(_ body: @escaping ControlDefClosure) -> ControlDefUPP? {
    attach(NewControlDefUPP { v, c, m, p in current(ControlDefClosure.self)?(v, c, m, p) ?? 0 }, body)
}

public typealias MenuDefClosure = (Int16, MenuRef?, UnsafeMutablePointer<Rect>?, Point, UnsafeMutablePointer<Int16>?) -> Void
public func makeMenuDefUPP(_ body: @escaping MenuDefClosure) -> MenuDefUPP? {
    attach(NewMenuDefUPP { m, menu, r, p, i in current(MenuDefClosure.self)?(m, menu, r, p, i) }, body)
}

public typealias ListDefClosure = (Int16, Bool, UnsafeMutablePointer<Rect>?, Cell, Int16, Int16, ListHandle?) -> Void
public func makeListDefUPP(_ body: @escaping ListDefClosure) -> ListDefUPP? {
    attach(NewListDefUPP { m, s, r, c, o, l, h in current(ListDefClosure.self)?(m, bool(s), r, c, o, l, h) }, body)
}

// Suspending a running program: what the program's process, the shell and
// their menus share.
//
// A program suspended (Suspend in its application menu, the shell's
// Suspend button) has its machine held still (machine_pause)
// and its windows dimmed and inert, each with Resume and Hide buttons
// over it.  The shell and the programs it launched tell each other with
// distributed notifications, sent at once even to an application in the
// background: the shell asks a program by its process ID, and a program
// says when it is suspended or resumed.

#if canImport(AppKit)
import AppKit
import Toolbox

public enum SuspendNotice {
    /// Shell to program: object the program's process ID, userInfo
    /// ["suspend": Bool].
    public static let request = Notification.Name("local.bluebox.suspend.request")
    /// Program to shell: object its process ID, userInfo ["suspended": Bool].
    public static let state = Notification.Name("local.bluebox.suspend.state")

    public static func ask(pid: Int32, suspend: Bool) {
        DistributedNotificationCenter.default().postNotificationName(
            request, object: String(pid), userInfo: ["suspend": suspend], deliverImmediately: true)
    }

    public static func tell(suspended: Bool) {
        DistributedNotificationCenter.default().postNotificationName(
            state, object: String(getpid()), userInfo: ["suspended": suspended], deliverImmediately: true)
    }

    /// What a state notice says: whose, and whether it is suspended.
    public static func parse(_ note: Notification) -> (pid: Int32, suspended: Bool)? {
        guard let object = note.object as? String, let pid = Int32(object),
              let suspended = note.userInfo?["suspended"] as? Bool else { return nil }
        return (pid, suspended)
    }
}

/// A program whose window came up behind the others asks the shell, which
/// started it and may be the active app, to bring it forward: macOS lets an
/// app take the front only from the active one, and asking Launch Services
/// would bring up the shell, whose bundle the program shares.
public enum FrontNotice {
    /// Program to shell: object its process ID.
    public static let request = Notification.Name("local.bluebox.front.request")

    public static func ask() {
        DistributedNotificationCenter.default().postNotificationName(
            request, object: String(getpid()), userInfo: nil, deliverImmediately: true)
    }
}

/// What a key does in a program's process (the key monitor's and the
/// screen window's first look at a key-down).
public enum HostKey: Equatable {
    /// To the classic program, as a Mac delivered it.
    case classic
    /// Command-Option-Q: Force Quit, for a program that ignores Command-Q.
    case forceQuit
    /// Command-Q while suspended: resume and ask the program to quit.
    case quit
    /// Command-H and Command-Option-H: Hide and Hide Others, unless the
    /// running program's menu bar has a Command-H item of its own (Replace
    /// in many), which then gets both, as MenuKey finds it with Option held.
    case hide, hideOthers
    /// Control-Option-Command-H: Hibernate, running or suspended, for a
    /// program that hides the menu bar or never lets the host's menus be
    /// reached (a game reading the keyboard itself).  Always the host's.
    case hibernate
    /// Control-Option-Command-S: make a save point, the program going on;
    /// Control-Option-Command-R: back to the latest (SavePoint.swift).
    /// The host's always, as Hibernate's.
    case savePoint, restoreSavePoint
    /// Control-Option-Command-D: the programmer's switch, into MacsBug,
    /// when the Debug menu is there (debuggerEnabled).  The host's then.
    case debugger
    /// Anything else while suspended: nothing.
    case ignore

    /// Hibernate's key, as its menu item shows it.  Classic programs' keys
    /// are Command, Command-Shift or Command-Option (Control only from Mac
    /// OS 8's 'xmnu', and all three together hardly ever), and macOS's
    /// Control-Option-Command keys (contrast, invert, shut down) leave H.
    public static let hibernateKey = "h"
    public static let hibernateModifiers: NSEvent.ModifierFlags = [.control, .option, .command]
    /// The save points' keys, with Hibernate's modifiers: S and R are no
    /// macOS Control-Option-Command key either.
    public static let savePointKey = "s"
    public static let restoreKey = "r"
    /// The debugger's key, with Hibernate's modifiers (no macOS key either),
    /// and whether it is the host's in this run.
    public static let debuggerKey = "d"
    nonisolated(unsafe) public static var debuggerEnabled = false

    /// `programHas`: whether the program's current menu bar has an item
    /// with Command and this key, asked as the key comes, since programs
    /// change their menus.  One that takes a Command key without a menu
    /// item can't be told, and loses Command-H to Hide.
    public static func classify(_ flags: NSEvent.ModifierFlags, _ key: String?, suspended: Bool,
                                programHas: (Character) -> Bool = programHasCommandKey) -> HostKey {
        let mods = flags.intersection([.command, .option, .control, .shift])
        if mods == hibernateModifiers {
            switch key?.lowercased() {
            case hibernateKey: return .hibernate
            case savePointKey: return .savePoint
            case restoreKey: return .restoreSavePoint
            case debuggerKey where debuggerEnabled: return .debugger
            default: break
            }
        }
        if key?.lowercased() == "q" {
            if mods == [.command, .option] { return .forceQuit }
            if mods == [.command] && suspended { return .quit }
        }
        if key?.lowercased() == "h" && (mods == [.command] || mods == [.command, .option])
            && (suspended || !programHas("h")) {
            return mods == [.command] ? .hide : .hideOthers
        }
        return suspended ? .ignore : .classic
    }

    /// Whether the classic program's menu bar has a Command-`key` item.
    public static func programHasCommandKey(_ key: Character) -> Bool {
        guard let c = key.asciiValue else { return false }
        return machine_menu_bar_has_command_key(Int32(c))
    }
}

/// The application menu's end: Suspend (Resume when suspended) and
/// Hibernate (Control-Option-Command-H), then Quit, with Option Force Quit (Command-Option-Q) in its
/// place.  Quit asks the classic program to quit, resuming it first.
@MainActor public enum HostQuitItems {
    /// Make Save Point and Restore Save Point, after Hibernate.
    public struct SavePointItems {
        public var save: Selector
        public var restore: Selector
        public var saving: HibernateAvailability
        public var restoring: HibernateAvailability
        public init(save: Selector, restore: Selector, saving: HibernateAvailability, restoring: HibernateAvailability) {
            self.save = save
            self.restore = restore
            self.saving = saving
            self.restoring = restoring
        }
    }

    public static func items(title: String, suspended: Bool, target: AnyObject, quit: Selector, suspend: Selector,
                             forceQuit: Selector, hibernate: Selector? = nil,
                             hibernation: HibernateAvailability = .available, savePoints: SavePointItems? = nil,
                             quitKeys: Bool = true) -> [NSMenuItem] {
        let verb = suspended ? "Resume" : "Suspend"
        let toggle = NSMenuItem(title: "\(verb) \(title)", action: suspend, keyEquivalent: "")
        toggle.target = target
        var top = [toggle]
        if let hibernate {
            // Its key shown (the key monitor acts on it: HostKey.hibernate),
            // but not in a status item's menu, which shows none.
            let item = NSMenuItem(title: "Hibernate \(title)", action: hibernate,
                                  keyEquivalent: quitKeys ? HostKey.hibernateKey : "")
            item.keyEquivalentModifierMask = HostKey.hibernateModifiers
            item.target = target
            show(hibernation, on: item)
            top.append(item)
        }
        if let sp = savePoints {
            let save = NSMenuItem(title: "Make Save Point", action: sp.save, keyEquivalent: quitKeys ? HostKey.savePointKey : "")
            save.keyEquivalentModifierMask = HostKey.hibernateModifiers
            save.target = target
            show(sp.saving, on: save, otherwise: savePointHelp)
            let restore = NSMenuItem(title: "Restore Save Point", action: sp.restore,
                                     keyEquivalent: quitKeys ? HostKey.restoreKey : "")
            restore.keyEquivalentModifierMask = HostKey.hibernateModifiers
            restore.target = target
            show(sp.restoring, on: restore, otherwise: restoreHelp)
            top += [save, restore]
        }
        let quitItem = NSMenuItem(title: "Quit \(title)", action: quit, keyEquivalent: quitKeys ? "q" : "")
        quitItem.target = target
        guard quitKeys else { return top + [quitItem] }
        let force = NSMenuItem(title: "Force Quit \(title)", action: forceQuit, keyEquivalent: "q")
        force.keyEquivalentModifierMask = [.command, .option]
        force.isAlternate = true
        force.target = target
        return top + [.separator(), quitItem, force]
    }

    /// Hibernate enabled or not, its reason the tooltip, wherever it is in
    /// the menu (the menus these are in enable their items themselves).
    public static func update(_ menu: NSMenu?, hibernate: Selector, _ availability: HibernateAvailability) {
        guard let menu else { return }
        for item in menu.items {
            if item.action == hibernate { show(availability, on: item) }
            if let sub = item.submenu { update(sub, hibernate: hibernate, availability) }
        }
    }

    /// Make Save Point and Restore Save Point enabled or not, with why not.
    public static func update(_ menu: NSMenu?, save: Selector, restore: Selector, saving: HibernateAvailability,
                              restoring: HibernateAvailability) {
        guard let menu else { return }
        for item in menu.items {
            if item.action == save { show(saving, on: item, otherwise: savePointHelp) }
            if item.action == restore { show(restoring, on: item, otherwise: restoreHelp) }
            if let sub = item.submenu { update(sub, save: save, restore: restore, saving: saving, restoring: restoring) }
        }
    }

    static let savePointHelp = "Save where it is now and go on playing; Restore Save Point comes back here"
    static let restoreHelp = "Go back to the latest save point, leaving what happened since"

    static func show(_ availability: HibernateAvailability, on item: NSMenuItem,
                     otherwise help: String = "Save it to disk and quit; opening it again resumes it where it was") {
        item.isEnabled = availability.enabled
        item.toolTip = availability.reason ?? help
    }
}

/// The application menu's Hide, Hide Others and Show All, above Suspend
/// and Quit, as a Mac application's.  Command-H and Command-Option-H hide
/// (HostKey.classify) unless the program has a Command-H item, which gets
/// them; the keys show only when they hide.
@MainActor public enum HostHideItems {
    public static func items(title: String, programHasH: Bool = HostKey.programHasCommandKey("h")) -> [NSMenuItem] {
        let hide = NSMenuItem(title: "Hide \(title)", action: #selector(NSApplication.hide(_:)), keyEquivalent: "h")
        let others = NSMenuItem(title: "Hide Others", action: #selector(NSApplication.hideOtherApplications(_:)),
                                keyEquivalent: "h")
        others.keyEquivalentModifierMask = [.command, .option]
        let all = NSMenuItem(title: "Show All", action: #selector(NSApplication.unhideAllApplications(_:)),
                             keyEquivalent: "")
        let out = [hide, others, all, NSMenuItem.separator()]
        showKeys(out, programHasH: programHasH)
        return out
    }

    /// Hide's and Hide Others' keys shown, or not, as the program's menus
    /// now are (a menu opened in the window mode, whose menu bar stays).
    public static func update(_ menu: NSMenu?, programHasH: Bool = HostKey.programHasCommandKey("h")) {
        guard let menu else { return }
        showKeys(menu.items, programHasH: programHasH)
    }

    static func showKeys(_ items: [NSMenuItem], programHasH: Bool) {
        for item in items {
            if item.action == #selector(NSApplication.hide(_:))
                || item.action == #selector(NSApplication.hideOtherApplications(_:)) {
                item.keyEquivalent = programHasH ? "" : "h"
            }
        }
    }
}

/// The shell's status item: its section of suspended programs, each of
/// which resumes it when chosen (representedObject: the path).
@MainActor public enum SuspendedMenuSection {
    public static func items(_ paths: [String], target: AnyObject, resume: Selector) -> [NSMenuItem] {
        guard !paths.isEmpty else { return [] }
        let header = NSMenuItem(title: "Suspended", action: nil, keyEquivalent: "")
        header.isEnabled = false
        var out = [header]
        for path in paths {
            let item = NSMenuItem(title: (path as NSString).lastPathComponent, action: resume, keyEquivalent: "")
            item.target = target
            item.representedObject = path
            item.toolTip = "Resume it"
            out.append(item)
        }
        out.append(.separator())
        return out
    }
}

/// The status item's section of hibernated programs, each of which resumes
/// it when chosen (representedObject: the path), its tooltip when it
/// hibernated.
@MainActor public enum HibernatedMenuSection {
    public static func items(_ programs: [(path: String, title: String, at: Date)], target: AnyObject,
                             resume: Selector) -> [NSMenuItem] {
        guard !programs.isEmpty else { return [] }
        let header = NSMenuItem(title: "Hibernated", action: nil, keyEquivalent: "")
        header.isEnabled = false
        var out = [header]
        for p in programs {
            let item = NSMenuItem(title: p.title, action: resume, keyEquivalent: "")
            item.target = target
            item.representedObject = p.path
            item.toolTip = SnapshotFile.label(p.at) + "; resume it"
            out.append(item)
        }
        out.append(.separator())
        return out
    }
}

/// Over each window of a suspended program: the window greyed and taking
/// no clicks, with Resume, Hibernate (when the host offers it) and Hide
/// (the whole application) in the middle when the window has room for
/// them.
public final class SuspendedOverlay: NSView {
    public let resumeButton: NSButton
    public let hibernateButton: NSButton
    public let hideButton: NSButton
    private let panel = NSVisualEffectView()

    public init(frame: NSRect, resume: @escaping () -> Void, hibernate: (() -> Void)? = nil,
                hide: @escaping () -> Void) {
        resumeButton = ClosureButton(title: "Resume", action: resume)
        hibernateButton = ClosureButton(title: "Hibernate", action: hibernate ?? {})
        hibernateButton.isHidden = hibernate == nil
        hideButton = ClosureButton(title: "Hide", action: hide)
        super.init(frame: frame)
        autoresizingMask = [.width, .height]
        wantsLayer = true
        layer?.backgroundColor = NSColor.gray.withAlphaComponent(0.55).cgColor
        panel.material = .hudWindow
        panel.blendingMode = .withinWindow
        panel.state = .active
        panel.wantsLayer = true
        panel.layer?.cornerRadius = 10
        let label = NSTextField(labelWithString: "Suspended")
        label.font = .boldSystemFont(ofSize: NSFont.systemFontSize)
        let stack = NSStackView(views: [label, resumeButton, hibernateButton, hideButton])
        stack.orientation = .vertical
        stack.spacing = 8
        stack.edgeInsets = NSEdgeInsets(top: 12, left: 16, bottom: 12, right: 16)
        stack.translatesAutoresizingMaskIntoConstraints = false
        resumeButton.widthAnchor.constraint(equalTo: hideButton.widthAnchor).isActive = true
        hibernateButton.widthAnchor.constraint(equalTo: hideButton.widthAnchor).isActive = true
        resumeButton.widthAnchor.constraint(greaterThanOrEqualToConstant: 80).isActive = true
        panel.addSubview(stack)
        panel.translatesAutoresizingMaskIntoConstraints = false
        addSubview(panel)
        NSLayoutConstraint.activate([
            stack.leadingAnchor.constraint(equalTo: panel.leadingAnchor),
            stack.trailingAnchor.constraint(equalTo: panel.trailingAnchor),
            stack.topAnchor.constraint(equalTo: panel.topAnchor),
            stack.bottomAnchor.constraint(equalTo: panel.bottomAnchor),
            panel.centerXAnchor.constraint(equalTo: centerXAnchor),
            panel.centerYAnchor.constraint(equalTo: centerYAnchor),
        ])
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    /// Hibernate enabled or not, with why not as its tooltip.
    public func show(_ availability: HibernateAvailability) {
        hibernateButton.isEnabled = availability.enabled
        hibernateButton.toolTip = availability.reason ?? "Save it to disk and quit; opening it again resumes it where it was"
    }

    public override func layout() {
        super.layout()
        // A window too small for the buttons (a palette) is only greyed.
        let fits = panel.fittingSize
        panel.isHidden = fits.width > bounds.width || fits.height > bounds.height
    }

    // Inert: the clicks stop here, and the window's cursor is the arrow.
    public override func mouseDown(with event: NSEvent) {}
    public override func mouseUp(with event: NSEvent) {}
    public override func mouseDragged(with event: NSEvent) {}
    public override func rightMouseDown(with event: NSEvent) {}
    public override func otherMouseDown(with event: NSEvent) {}
    public override func scrollWheel(with event: NSEvent) {}
    public override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }
    public override func resetCursorRects() { addCursorRect(bounds, cursor: .arrow) }
}

/// A push button that runs a closure.
final class ClosureButton: NSButton {
    private var run: () -> Void = {}

    convenience init(title: String, action: @escaping () -> Void) {
        self.init(frame: .zero)
        self.title = title
        bezelStyle = .rounded
        setButtonType(.momentaryPushIn)
        run = action
        target = self
        self.action = #selector(fire(_:))
    }

    @objc private func fire(_ sender: Any?) { run() }
}
#endif

// The accessory view the host's file panels show a program's own Standard
// File items in (Sources/BlueBoxShell/HostWindow.swift), built here as the
// panel builds it, with no panel shown.

#if canImport(AppKit) // the shell's windows and scripting are AppKit's
import AppKit
import Foundation
import Testing
@testable import BlueBoxShell
import Toolbox

/// An item as Standard File gives the host: the pop-up of a save panel of
/// our own (ConvertMovieToFile's "Export:", MoviePlayer's Export).
private func popupItem(_ label: String, _ choices: [String], value: Int16) -> machine_file_item {
    var it = machine_file_item()
    it.item = 1
    it.kind = Int32(MACHINE_ITEM_POPUP)
    it.enabled = true
    it.visible = true
    it.rect = mprect(top: 0, left: 0, bottom: 20, right: 300)
    it.value = value
    withUnsafeMutableBytes(of: &it.title) { raw in
        for (i, b) in label.utf8.enumerated() { raw[i] = b }
    }
    withUnsafeMutableBytes(of: &it.choices) { raw in
        for (i, b) in choices.joined(separator: "\n").utf8.enumerated() { raw[i] = b }
    }
    return it
}

private func popups(in view: NSView) -> [NSPopUpButton] {
    view.subviews.flatMap { ($0 as? NSPopUpButton).map { [$0] } ?? popups(in: $0) }
}

@Suite(.serialized) @MainActor final class FilePanelTests {
    /// The program's pop-up has room in the panel's accessory view, with
    /// its label and items, the program's choice selected, and a choice
    /// going to the program's dialog (its item number, through chose(_:)).
    /// The stack it goes in once shrank it to nothing: no pop-up showed.
    @Test func exportPopupShows() throws {
        let choices = ["Movie to AIFF", "Movie to Picture", "Movie to QuickTime Movie", "Movie to Wave"]
        let stack = try #require(fileAccessory(items: [popupItem("Export:", choices, value: 3)], disks: nil, panel: nil))
        #expect(stack.frame.width >= 300 && stack.frame.height >= 20)
        let items = try #require(stack.arrangedSubviews.first as? ClassicItemsView)
        #expect(items.frame.width >= 300 && items.frame.height >= 20)
        let p = try #require(popups(in: items).first)
        #expect(p.itemTitles == choices)
        #expect(p.indexOfSelectedItem == 2)
        #expect(p.tag == 1 && p.action == #selector(ClassicItemsView.chose(_:)) && p.target === items)
        // laid out on screen: the pop-up itself has a size inside the view
        let shown = p.convert(p.bounds, to: stack)
        #expect(shown.width > 100 && shown.height > 10 && stack.bounds.contains(shown.insetBy(dx: 1, dy: 1)))
        let label = items.subviews.compactMap { $0 as? NSStackView }.first?.views.compactMap { $0 as? NSTextField }.first
        #expect(label?.stringValue == "Export:")
    }

    /// Nothing to show: no accessory view.
    @Test func noItemsNoAccessory() {
        #expect(fileAccessory(items: [], disks: nil, panel: nil) == nil)
    }
}
#endif

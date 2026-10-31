import AppKit
import SwiftUI
import XCTest

@testable import SenderCore

@MainActor
final class ManagerWindowLayoutTests: XCTestCase {
    func testHostedManagerContentDoesNotSetTheWindowMinimum() {
        let inherited = NSHostingController(rootView: EmptyView()).sizingOptions

        XCTAssertFalse(
            ManagerWindowLayout.hostingSizingOptions(from: inherited).contains(.minSize),
            "a hosted sidebar or detail page must not raise the manager's fixed minimum")
    }

    func testSavedManagerFrameIsClampedToTheCurrentVisibleScreen() {
        let visible = NSRect(x: 0, y: 25, width: 1_440, height: 875)
        let saved = NSRect(x: -300, y: -100, width: 1_900, height: 1_100)

        XCTAssertEqual(
            ManagerWindowLayout.clampedFrame(saved, to: visible),
            visible,
            "an oversized, off-screen autosaved frame must be wholly visible")
    }
}

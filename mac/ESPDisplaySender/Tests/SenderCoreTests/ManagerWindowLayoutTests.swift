import AppKit
import CoreGraphics
import CoreVideo
import SenderProtocol
import SwiftUI
import XCTest

@testable import SenderCore

@MainActor
final class ManagerWindowLayoutTests: XCTestCase {
    func testOffscreenManagerKeepsItsHostedContentAndScrollersInsideTheWindow() throws {
        let manager = makeCrowdedManager()
        defer {
            manager.preview.clearFrame()
            manager.setPreviewVisible(false)
        }
        XCTAssertEqual(
            manager.selectedPanel?.captureStatus,
            .suspended(
                "Previewing on this Mac. The device is offline, so nothing "
                    + "is being sent to it yet."),
            "the fixture must exercise the long status shown for an offline preview")

        for size in [NSSize(width: 885, height: 850), NSSize(width: 540, height: 360)] {
            let fixture = makeWindow(manager: manager, contentSize: size)
            defer { fixture.window.close() }
            layout(fixture.window)
            let captureSize = ProcessInfo.processInfo.environment[
                "ESPDISP_MANAGER_GEOMETRY_CAPTURE_SIZE"
            ] ?? "885x850"
            if captureSize == "\(Int(size.width))x\(Int(size.height))" {
                try writeOffscreenRender(of: fixture.window, named: "manager-offscreen.png")
            }

            guard let geometry = measure(fixture) else {
                XCTFail("could not identify manager geometry:\n\(hierarchy(try XCTUnwrap(fixture.window.contentView)))")
                continue
            }
            try writeGeometry(geometry, requestedSize: size)
            XCTAssertEqual(
                geometry.hostingFrame, geometry.contentBounds,
                "the hosting view must fill the manager content bounds at \(size)")
            XCTAssertGreaterThanOrEqual(
                geometry.contentBounds.height,
                ManagerWindowLayout.minimumContentSize.height,
                "the manager must expand before NavigationSplitView's fitting height exceeds "
                    + "the titlebar-safe content area at \(size):\n\(geometry)")
            XCTAssertTrue(
                geometry.sidebarScrollFrame.isInside(geometry.contentBounds),
                "the sidebar scroll view must fit inside the window at \(size):\n\(geometry)")
            XCTAssertTrue(
                geometry.footerFrame.isInside(geometry.contentBounds),
                "the sidebar footer must fit inside the window at \(size):\n\(geometry)")
            XCTAssertTrue(
                geometry.detailScrollFrame.isInside(geometry.contentBounds),
                "the detail Form scroll view must fit inside the window at \(size):\n\(geometry)")
            XCTAssertLessThanOrEqual(
                geometry.detailScrollFrame.maxY, geometry.contentLayoutRect.maxY,
                "the detail scroll view must stay below the titlebar-safe content area at \(size):\n\(geometry)")

        }
    }

    func testSavedManagerFrameIsClampedToTheCurrentVisibleScreen() {
        let visible = NSRect(x: 0, y: 25, width: 1_440, height: 875)
        let saved = NSRect(x: -300, y: -100, width: 1_900, height: 1_100)

        XCTAssertEqual(
            ManagerWindowLayout.clampedFrame(saved, to: visible),
            visible,
            "an oversized, off-screen autosaved frame must be wholly visible")
    }

    private func makeCrowdedManager() -> PanelManager {
        let screenDevices = makeUnpluggedScreenController()
        let panels = (0..<20).map { index -> PanelSnapshot in
            var panel = PanelSnapshot(
                serviceName: "panel-\(index)",
                displayName: index == 0 ? "Selected Preview Device" : "Panel \(index)")
            panel.address = "192.168.1.\(index + 10)"
            panel.discovered = true
            panel.lastSeen = Date()
            panel.geometry = PanelGeometry(width: 466, height: 466)
            panel.capabilitiesRaw = DeviceProtocol.Capabilities.brightness
                .union(.brightnessLevel).union(.rotate).union(.restart).rawValue
            panel.source = .display("Mac screen")
            panel.captureStatus = .streaming
            return panel
        }
        let manager = PanelManager(
            previewPanels: panels, savedNetworkNames: [], usbSerialPorts: [],
            screenDevices: screenDevices)
        manager.serialIODisabled = true
        manager.setPreviewVisible(true)
        manager.preview.accept(
            image: previewImage(), landscape: true, from: panels[0].serviceName)
        return manager
    }

    private func makeUnpluggedScreenController() -> ScreenDeviceController {
        final class Screens {
            var attached: [AttachedScreen]

            init(_ attached: [AttachedScreen]) {
                self.attached = attached
            }
        }
        final class Cover: ScreenCoverPresenting {
            func cover(_ screen: AttachedScreen, rotation: Int) {}
            func present(_ frame: CVPixelBuffer) {}
            func clear() {}
            func remove() {}
            func reassert() {}
        }
        final class Feed: ScreenDeviceFeed {
            var failure: String?

            func start(
                region: RegionSpec, geometry: PanelGeometry, rotation: Int, fps: Int,
                onFrame: @escaping @MainActor (CVPixelBuffer) -> Void
            ) async -> String? { nil }
            func move(to region: RegionSpec) async -> Bool { true }
            func stop() async {}
        }

        let screen = AttachedScreen(
            displayID: 42,
            identity: ScreenIdentity(vendor: 1, model: 2, serial: 3, uuid: nil),
            name: "Test Mac screen",
            pixelWidth: 1_920,
            pixelHeight: 1_080,
            frame: .zero,
            maximumFPS: 60,
            hasMenuBar: false)
        let screens = Screens([screen])
        let controller = ScreenDeviceController(
            storeURL: nil,
            live: false,
            readScreens: { screens.attached },
            makeCover: { _ in Cover() },
            makeFeed: { Feed() })
        controller.reconcile()
        controller.use(screen.identity.key)
        screens.attached = []
        controller.reconcile()
        return controller
    }

    private func previewImage() -> CGImage {
        let colorSpace = CGColorSpaceCreateDeviceRGB()
        let context = CGContext(
            data: nil, width: 1_920, height: 1_080, bitsPerComponent: 8,
            bytesPerRow: 1_920 * 4, space: colorSpace,
            bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
        context.setFillColor(NSColor.systemOrange.cgColor)
        context.fill(CGRect(x: 0, y: 0, width: 1_920, height: 1_080))
        return context.makeImage()!
    }

    private func makeWindow(
        manager: PanelManager, contentSize: NSSize
    ) -> (window: NSWindow, controller: NSHostingController<ManagerView>) {
        let controller = NSHostingController(rootView: ManagerView(manager: manager))
        controller.sizingOptions = ManagerWindowLayout.hostingSizingOptions(
            from: controller.sizingOptions)
        let window = NSWindow(contentViewController: controller)
        window.title = AppIdentity.displayName
        window.setContentSize(contentSize)
        window.contentMinSize = ManagerWindowLayout.minimumContentSize
        window.styleMask = [
            .titled, .closable, .miniaturizable, .resizable, .fullSizeContentView,
        ]
        window.toolbarStyle = .unifiedCompact
        window.titleVisibility = .visible
        window.titlebarAppearsTransparent = true
        window.titlebarSeparatorStyle = .none
        return (window, controller)
    }

    private func layout(_ window: NSWindow) {
        window.layoutIfNeeded()
        window.contentView?.layoutSubtreeIfNeeded()
        RunLoop.main.run(until: Date(timeIntervalSinceNow: 0.2))
        window.layoutIfNeeded()
        window.contentView?.layoutSubtreeIfNeeded()
    }

    private struct Geometry: CustomStringConvertible {
        let contentBounds: NSRect
        let contentLayoutRect: NSRect
        let hostingFrame: NSRect
        let sidebarScrollFrame: NSRect
        let footerFrame: NSRect
        let detailScrollFrame: NSRect
        let hierarchy: String

        var description: String {
            """
            content bounds: \(contentBounds)
            content layout rect: \(contentLayoutRect)
            hosting frame: \(hostingFrame)
            sidebar scroll: \(sidebarScrollFrame)
            footer: \(footerFrame)
            detail scroll: \(detailScrollFrame)
            hierarchy:
            \(hierarchy)
            """
        }
    }

    private func measure(
        _ fixture: (window: NSWindow, controller: NSHostingController<ManagerView>)
    ) -> Geometry? {
        guard let root = fixture.window.contentView else { return nil }
        let views = descendants(of: root)
        let sidebarScroll = views.first {
            String(describing: type(of: $0)).contains("ListCoreScrollView")
        }
        let detailScroll = views.first {
            String(describing: type(of: $0)).contains("HostingScrollView")
        }
        let sidebarMaxX = sidebarScroll.map { frameInWindow($0).maxX } ?? 0
        let footerButtons = views.filter {
            let frame = frameInWindow($0)
            return String(describing: type(of: $0)).contains("SwiftUIAppKitButton")
                && frame.minX < sidebarMaxX
                && frame.width <= 30
                && frame.height <= 24
        }
        guard
            let sidebarScroll,
            let detailScroll,
            footerButtons.count >= 2
        else { return nil }
        return Geometry(
            contentBounds: root.bounds,
            contentLayoutRect: fixture.window.contentLayoutRect,
            hostingFrame: fixture.controller.view.frame,
            sidebarScrollFrame: frameInWindow(sidebarScroll),
            footerFrame: footerButtons.map(frameInWindow).reduce(into: .null) {
                $0 = $0.union($1)
            },
            detailScrollFrame: frameInWindow(detailScroll),
            hierarchy: hierarchy(root))
    }

    private func descendants(of view: NSView) -> [NSView] {
        [view] + view.subviews.flatMap(descendants(of:))
    }

    private func frameInWindow(_ view: NSView) -> NSRect {
        view.convert(view.bounds, to: nil)
    }

    private func hierarchy(_ view: NSView, depth: Int = 0) -> String {
        let prefix = String(repeating: "  ", count: depth)
        let identifier = view.accessibilityIdentifier().first.map { " id=\($0)" } ?? ""
        let line = "\(prefix)\(String(describing: type(of: view))) \(frameInWindow(view))\(identifier)"
        return ([line] + view.subviews.map { hierarchy($0, depth: depth + 1) })
            .joined(separator: "\n")
    }

    private func writeOffscreenRender(of window: NSWindow, named name: String) throws {
        guard let directory = ProcessInfo.processInfo.environment["ESPDISP_MANAGER_GEOMETRY_CAPTURE_DIR"],
              let content = window.contentView
        else { return }
        let output = URL(fileURLWithPath: directory, isDirectory: true)
        try FileManager.default.createDirectory(at: output, withIntermediateDirectories: true)
        content.displayIfNeeded()
        let representation = try XCTUnwrap(
            content.bitmapImageRepForCachingDisplay(in: content.bounds))
        content.cacheDisplay(in: content.bounds, to: representation)
        let png = try XCTUnwrap(representation.representation(using: .png, properties: [:]))
        let outputName = ProcessInfo.processInfo.environment[
            "ESPDISP_MANAGER_GEOMETRY_CAPTURE_NAME"
        ] ?? name
        try png.write(to: output.appendingPathComponent(outputName), options: .atomic)
    }

    private func writeGeometry(_ geometry: Geometry, requestedSize: NSSize) throws {
        guard let directory = ProcessInfo.processInfo.environment["ESPDISP_MANAGER_GEOMETRY_CAPTURE_DIR"]
        else { return }
        let output = URL(fileURLWithPath: directory, isDirectory: true)
        try FileManager.default.createDirectory(at: output, withIntermediateDirectories: true)
        let line = "requested content size: \(requestedSize)\n\(geometry)\n\n"
        let file = output.appendingPathComponent("manager-geometry.txt")
        if FileManager.default.fileExists(atPath: file.path) {
            let handle = try FileHandle(forWritingTo: file)
            try handle.seekToEnd()
            try handle.write(contentsOf: Data(line.utf8))
            try handle.close()
        } else {
            try Data(line.utf8).write(to: file, options: .atomic)
        }
    }
}

private extension NSRect {
    func isInside(_ outer: NSRect, tolerance: CGFloat = 0.5) -> Bool {
        minX >= outer.minX - tolerance
            && minY >= outer.minY - tolerance
            && maxX <= outer.maxX + tolerance
            && maxY <= outer.maxY + tolerance
    }
}

import AppKit
import SenderProtocol

/// The marquee: an aspect-locked rectangle the user drags and resizes over their
/// screen to choose what the panel shows.
///
/// The window is exactly the rectangle, and **this class moves it, not AppKit**.
/// That combination is deliberate and took three attempts to get right:
///
///  - Letting AppKit drag the window (`isMovableByWindowBackground`) can never
///    reach the top of the screen. AppKit refuses to place any window over the
///    menu bar and pushes it down by the menu bar's height - measured at 33pt,
///    and applied for every style mask, borderless included. The outline could
///    not reach the top even though the captured region could.
///  - A full-screen overlay with the rectangle drawn inside it fixed the
///    position, but swallowed every click on the rest of the screen and could
///    only ever cover one display.
///
/// Handling the drag here sidesteps both. `setFrame` goes through
/// `constrainFrameRect`, which this window declines, so the rectangle reaches the
/// very top; the window is only as big as the rectangle, so everything else on
/// screen stays clickable; and because the frame is in global coordinates it can
/// be dragged onto any display.
///
/// The window is excluded from capture (`sharingType = .none`), or it would
/// photograph its own outline onto the panel.
@MainActor
final class RegionSelector: NSObject {
    /// Called whenever the user moves or resizes the marquee.
    var onChange: ((RegionSpec) -> Void)?
    /// Return pressed, or the rectangle otherwise accepted.
    var onConfirm: (() -> Void)?
    /// Escape pressed: the caller should put back whatever was in force before.
    var onCancel: (() -> Void)?
    /// A preset button on the marquee: resize to this multiple of the panel.
    var onScale: ((Int) -> Void)?
    /// The rotate button on the marquee: swap the rectangle's sides.
    var onRotate: (() -> Void)?
    /// False for rectangular glass, where the panel's rotation decides the
    /// rectangle's shape and a free rotate would only letterbox the frame.
    var allowsRotate = true
    /// A round panel still captures a square bounding region, but its marquee,
    /// handles, and hit testing follow the circle inscribed in that square.
    var isRound = false {
        didSet { view?.isRound = isRound }
    }
    /// Screens the rectangle may not be dragged onto: those covered by a Mac
    /// screen used as a device.
    var excludedDisplays: Set<String> = []

    /// Which preset the current region matches, highlighted on the overlay.
    /// The manager sets it because matching needs the panel's geometry, which
    /// the selector deliberately does not hold.
    var activeScale: Int? {
        didSet { view?.activeScale = activeScale }
    }

    /// Readable so tests can assert configuration; only this class sets it.
    private(set) var window: NSWindow?
    /// The region currently framed.
    private(set) var region: RegionSpec?

    private var view: MarqueeView?
    /// A separate control bar when the marquee cannot safely hold its actions.
    private var actionWindow: NSWindow?
    /// True while this class is placing the window, so its own frame changes are
    /// not mistaken for the user dragging.
    private var isApplying = false

    var isVisible: Bool { window?.isVisible ?? false }

    func show(_ region: RegionSpec) {
        _ = makeWindowIfNeeded()
        apply(region)
        // Key, so Return and Escape reach it. Clicking the manager window hands
        // focus back, and the Done button there still works either way.
        window?.makeKeyAndOrderFront(nil)
    }

    func hide() {
        window?.orderOut(nil)
        actionWindow?.orderOut(nil)
    }

    /// Frame a region without the user's involvement - used by the preset
    /// buttons, which change the rectangle from outside.
    func apply(_ region: RegionSpec) {
        guard let screen = DisplayCapture.screen(named: region.display) else { return }
        let window = makeWindowIfNeeded()
        let clamped = Self.constrainedRegion(
            region, isRound: isRound, to: screen.frame.size)
        self.region = clamped
        isApplying = true
        window.setFrame(
            Self.globalFrame(for: clamped, onScreenWithFrame: screen.frame),
            display: true)
        isApplying = false
        updateActionWindow(
            for: Self.globalFrame(for: clamped, onScreenWithFrame: screen.frame),
            visibleFrame: screen.visibleFrame)
        view?.aspect = CGSize(width: clamped.width, height: clamped.height)
        view?.sizeLabel = clamped.sizeDescription
        // Rotating a square swaps two equal sides; hide the button rather than
        // offer one that visibly does nothing.
        view?.includeRotate = allowsRotate && abs(clamped.width - clamped.height) > 0.5
        view?.activeScale = activeScale
    }

    // MARK: coordinate spaces
    //
    // A region is points down from its display's top-left. An NSWindow frame is
    // points up from the bottom-left of the whole desktop. Both directions are
    // pure and tested, because a flip error here silently frames the wrong strip
    // of screen rather than failing.

    nonisolated static func globalFrame(
        for region: RegionSpec, onScreenWithFrame screenFrame: CGRect
    ) -> CGRect {
        CGRect(
            x: screenFrame.minX + region.x,
            y: screenFrame.maxY - region.y - region.height,
            width: region.width,
            height: region.height)
    }

    nonisolated static func region(
        for frame: CGRect, display: String, screenFrame: CGRect
    ) -> RegionSpec {
        RegionSpec(
            display: display,
            x: frame.minX - screenFrame.minX,
            y: screenFrame.maxY - frame.maxY,
            width: frame.width,
            height: frame.height)
    }

    /// The capture remains a square around a round panel. When a legacy region
    /// is not square, retain the content shared by both axes rather than grow
    /// it into a different capture or leave an oval marquee.
    nonisolated static func squareRegion(_ region: RegionSpec) -> RegionSpec {
        region.squareInscribed()
    }

    /// Apply the round-panel square invariant before fitting a region to its
    /// display. The subsequent clamp scales both axes by one factor, preserving
    /// the square even when it reaches a screen edge.
    nonisolated static func constrainedRegion(
        _ region: RegionSpec, isRound: Bool, to displaySize: CGSize
    ) -> RegionSpec {
        let shaped = isRound ? squareRegion(region) : region
        return shaped.clamped(to: displaySize)
    }

    /// A circle is always drawn in the largest centred square in the marquee.
    /// This is a drawing and hit-test backstop for an old non-square window
    /// frame, while `constrainedRegion` keeps the actual capture square.
    nonisolated static func circleBounds(in bounds: CGRect) -> CGRect {
        let side = min(bounds.width, bounds.height)
        return CGRect(
            x: bounds.midX - side / 2, y: bounds.midY - side / 2,
            width: side, height: side)
    }

    // MARK: hit zones
    //
    // One classifier answers three questions that must never disagree: what a
    // click does, which cursor is shown, and where the corner brackets are drawn.
    // When these were computed separately the buttons were drawn but not
    // clickable, so they are derived from a single set of rectangles now.

    enum Corner: Equatable { case bottomLeft, bottomRight, topLeft, topRight }
    enum Edge: Equatable { case left, right, top, bottom }

    /// Something the user can drag to resize, as opposed to move.
    enum Handle: Equatable {
        case corner(Corner)
        case edge(Edge)
    }

    enum Zone: Equatable {
        case done
        case cancel
        /// Resize the rectangle to a preset multiple of the panel.
        case scale(Int)
        /// Swap the rectangle's sides.
        case rotate
        case handle(Handle)
        /// Anywhere else: a drag here moves the rectangle.
        case interior
        /// The square capture bounds outside a round panel's visible glass.
        case outside
    }

    /// How far from a corner still counts as that corner. The drawn brackets use
    /// the same value, so the brackets trace the grab area exactly.
    nonisolated static let cornerZone: CGFloat = 22
    /// The band along each side that resizes rather than moves. Deliberately
    /// narrower than the corner zone: an edge drag is the less common intent, and
    /// a wide band would eat into the area used for moving.
    nonisolated static let edgeBand: CGFloat = 8

    /// Every draggable rectangle, in priority order - corners before edges, so a
    /// corner is never mistaken for the two sides that meet there.
    nonisolated static func zoneRects(
        in bounds: CGRect, isRound: Bool = false
    ) -> [(zone: Zone, rect: CGRect)] {
        if isRound {
            let circle = circleBounds(in: bounds)
            let diameter = circle.width
            let radius = diameter / 2
            let size = min(cornerZone, diameter / 4)
            guard radius > 0, size > 0 else { return [] }
            let center = CGPoint(x: circle.midX, y: circle.midY)
            func rect(_ point: CGPoint) -> CGRect {
                CGRect(
                    x: point.x - size / 2, y: point.y - size / 2,
                    width: size, height: size)
            }
            return [
                (.handle(.edge(.left)), rect(CGPoint(x: center.x - radius, y: center.y))),
                (.handle(.edge(.right)), rect(CGPoint(x: center.x + radius, y: center.y))),
                (.handle(.edge(.bottom)), rect(CGPoint(x: center.x, y: center.y - radius))),
                (.handle(.edge(.top)), rect(CGPoint(x: center.x, y: center.y + radius))),
            ]
        }
        // Clamped to a third of each side so the zones cannot overlap on a small
        // rectangle, which would make one side unreachable.
        let corner = min(cornerZone, bounds.width / 3, bounds.height / 3)
        let band = min(edgeBand, bounds.width / 3, bounds.height / 3)
        guard corner > 0, band > 0 else { return [] }

        var out: [(zone: Zone, rect: CGRect)] = [
            (.handle(.corner(.bottomLeft)), CGRect(
                x: bounds.minX, y: bounds.minY, width: corner, height: corner)),
            (.handle(.corner(.bottomRight)), CGRect(
                x: bounds.maxX - corner, y: bounds.minY,
                width: corner, height: corner)),
            (.handle(.corner(.topLeft)), CGRect(
                x: bounds.minX, y: bounds.maxY - corner,
                width: corner, height: corner)),
            (.handle(.corner(.topRight)), CGRect(
                x: bounds.maxX - corner, y: bounds.maxY - corner,
                width: corner, height: corner)),
        ]

        // Sides start where the corner zones end, so they never overlap.
        let sideHeight = bounds.height - corner * 2
        if sideHeight > 0 {
            out.append((.handle(.edge(.left)), CGRect(
                x: bounds.minX, y: bounds.minY + corner,
                width: band, height: sideHeight)))
            out.append((.handle(.edge(.right)), CGRect(
                x: bounds.maxX - band, y: bounds.minY + corner,
                width: band, height: sideHeight)))
        }
        let sideWidth = bounds.width - corner * 2
        if sideWidth > 0 {
            out.append((.handle(.edge(.bottom)), CGRect(
                x: bounds.minX + corner, y: bounds.minY,
                width: sideWidth, height: band)))
            out.append((.handle(.edge(.top)), CGRect(
                x: bounds.minX + corner, y: bounds.maxY - band,
                width: sideWidth, height: band)))
        }
        return out
    }

    /// What the point at `p` means. Buttons win over handles, because a click on
    /// Done sitting near an edge must still be Done.
    nonisolated static func zone(
        at p: CGPoint, in bounds: CGRect, includeRotate: Bool = true,
        isRound: Bool = false
    ) -> Zone {
        if !isRound {
            if let zones = actionZones(in: bounds) {
                if zones.done.contains(p) { return .done }
                if zones.cancel.contains(p) { return .cancel }
            }
            if let presets = presetZones(in: bounds, includeRotate: includeRotate) {
                for entry in presets where entry.rect.contains(p) {
                    return entry.zone
                }
            }
        }
        for entry in zoneRects(in: bounds, isRound: isRound) where entry.rect.contains(p) {
            return entry.zone
        }
        if isRound, !outlinePath(in: bounds, isRound: true).contains(p) {
            return .outside
        }
        return .interior
    }

    /// Whether the marquee window itself should consume this point. A round
    /// view is still backed by a rectangular NSView, so this prevents its
    /// transparent corners from blocking the app beneath them.
    nonisolated static func acceptsHit(
        at p: CGPoint, in bounds: CGRect, includeRotate: Bool = true,
        isRound: Bool = false
    ) -> Bool {
        guard bounds.contains(p) else { return false }
        return zone(
            at: p, in: bounds, includeRotate: includeRotate, isRound: isRound
        ) != .outside
    }

    /// The visible outline. Keeping its construction here makes drawing and
    /// tests use the exact same path instead of parallel circle decisions.
    nonisolated static func outlinePath(
        in bounds: CGRect, isRound: Bool
    ) -> NSBezierPath {
        isRound
            ? NSBezierPath(ovalIn: circleBounds(in: bounds))
            : NSBezierPath(rect: bounds)
    }

    /// A nearly transparent fill makes the borderless window accept mouse input
    /// through its interior. Round panels fill only the visible circle, so no
    /// rectangular wash appears behind the marquee.
    nonisolated static func interactionFillPath(
        in bounds: CGRect, isRound: Bool
    ) -> NSBezierPath {
        outlinePath(in: bounds, isRound: isRound)
    }

    /// What the pointer should look like at a point.
    ///
    /// Kept as a value rather than an `NSCursor` so it is pure and testable: the
    /// view turns it into a cursor, and nothing else decides.
    enum PointerStyle: Equatable {
        /// Over the interior, which drags the whole rectangle.
        case move
        /// Over a button, where a resize cursor would be a lie.
        case arrow
        case resize(NSCursor.FrameResizePosition)
    }

    nonisolated static func pointerStyle(
        at p: CGPoint, in bounds: CGRect, includeRotate: Bool = true,
        isRound: Bool = false
    ) -> PointerStyle {
        switch zone(at: p, in: bounds, includeRotate: includeRotate, isRound: isRound) {
        case .done, .cancel, .scale, .rotate: .arrow
        case .handle(let handle): .resize(cursorPosition(for: handle))
        case .interior: .move
        case .outside: .arrow
        }
    }

    /// The system cursor for a handle.
    ///
    /// `NSCursor.frameResize(position:directions:)` is the current API for
    /// resizing a rectangular frame and is what supplies the diagonal corner
    /// cursors; the older `resizeLeftRight` and `resizeUpDown` are deprecated in
    /// favour of it, and its header points at `columnResize`/`rowResize` for
    /// dividers instead. Available from macOS 15, and this app targets 26.
    ///
    /// The view is not flipped, so `.top` here is the visual top of the screen and
    /// matches the zone rectangle at `maxY`.
    nonisolated static func cursorPosition(
        for handle: Handle
    ) -> NSCursor.FrameResizePosition {
        switch handle {
        case .corner(.topLeft): .topLeft
        case .corner(.topRight): .topRight
        case .corner(.bottomLeft): .bottomLeft
        case .corner(.bottomRight): .bottomRight
        case .edge(.left): .left
        case .edge(.right): .right
        case .edge(.top): .top
        case .edge(.bottom): .bottom
        }
    }

    /// The point that stays still while a corner is dragged: the opposite corner.
    nonisolated static func anchor(for corner: Corner, in frame: CGRect) -> CGPoint {
        switch corner {
        case .bottomLeft: CGPoint(x: frame.maxX, y: frame.maxY)
        case .bottomRight: CGPoint(x: frame.minX, y: frame.maxY)
        case .topLeft: CGPoint(x: frame.maxX, y: frame.minY)
        case .topRight: CGPoint(x: frame.minX, y: frame.minY)
        }
    }

    /// A resize, locked to the panel's shape.
    ///
    /// The lock is why an edge drag cannot simply move that one side: changing
    /// width alone would break the aspect ratio. Instead the opposite side
    /// anchors and the rectangle grows about the perpendicular centre line, so
    /// dragging the left edge keeps the right edge and the vertical centre still.
    /// That reads as stretching the side you grabbed while the shape holds.
    nonisolated static func resized(
        _ start: CGRect, handle: Handle, towards mouse: CGPoint, aspect: CGSize,
        isRound: Bool = false
    ) -> CGRect {
        let ratio: CGFloat = isRound
            ? 1
            : aspect.height / max(aspect.width, 1)
        // A FIXED 172-point floor, which is one panel-worth on the original panel
        // and less than that on a bigger one. Not threaded from the panel's
        // advertised geometry, unlike the preset sizes: `aspect` here is the
        // region's own current size rather than the panel's, so there is nothing
        // in scope to derive it from, and the cost of a floor that is too low is
        // that a user can frame fewer points than the panel has pixels and get an
        // upscale. That is a thing someone may want, so it does not justify
        // plumbing geometry through the selector to forbid.
        let minWidth = Double(min(PixelConvert.width, PixelConvert.height))

        switch handle {
        case .corner(let corner):
            let anchor = anchor(for: corner, in: start)
            let width = max(minWidth, abs(mouse.x - anchor.x))
            let height = width * ratio
            return CGRect(
                x: mouse.x >= anchor.x ? anchor.x : anchor.x - width,
                y: mouse.y >= anchor.y ? anchor.y : anchor.y - height,
                width: width, height: height)

        case .edge(.left), .edge(.right):
            let anchorX = handle == .edge(.left) ? start.maxX : start.minX
            let width = max(minWidth, abs(mouse.x - anchorX))
            let height = width * ratio
            return CGRect(
                x: mouse.x >= anchorX ? anchorX : anchorX - width,
                y: start.midY - height / 2,
                width: width, height: height)

        case .edge(.top), .edge(.bottom):
            let anchorY = handle == .edge(.top) ? start.minY : start.maxY
            // Driven through width, so the ratio is applied in one place only.
            let width = max(minWidth, abs(mouse.y - anchorY) / max(ratio, 0.0001))
            let height = width * ratio
            return CGRect(
                x: start.midX - width / 2,
                y: mouse.y >= anchorY ? anchorY : anchorY - height,
                width: width, height: height)
        }
    }

    /// Where the Done and Cancel buttons sit inside the rectangle, or nil when it
    /// is too small to hold them.
    ///
    /// Shared by drawing and hit testing so the two cannot disagree - a button
    /// drawn in one place and clickable in another is worse than no button.
    nonisolated static func actionZones(
        in bounds: CGRect
    ) -> (done: CGRect, cancel: CGRect)? {
        let height: CGFloat = 22
        let width: CGFloat = 82
        let gap: CGFloat = 6
        let total = width * 2 + gap
        guard bounds.width >= total + 16, bounds.height >= height + 40 else {
            return nil
        }
        let y = bounds.minY + 10
        let left = bounds.midX - total / 2
        return (
            done: CGRect(x: left, y: y, width: width, height: height),
            cancel: CGRect(x: left + width + gap, y: y, width: width, height: height)
        )
    }

    /// A location for Done and Cancel outside a marquee that cannot expose its
    /// own controls. The control bar stays fully within the screen's visible
    /// frame, so a Dock or screen edge cannot cover it.
    struct ExternalActionPlacement: Equatable {
        enum Side: Equatable { case below, above, right, left }
        let side: Side
        let frame: CGRect
    }

    private nonisolated static let externalActionSize = CGSize(width: 170, height: 22)
    private nonisolated static let externalActionGap: CGFloat = 8

    nonisolated static func needsExternalActions(
        for frame: CGRect, visibleFrame: CGRect
    ) -> Bool {
        let bounds = CGRect(origin: .zero, size: frame.size)
        guard let zones = actionZones(in: bounds) else { return true }
        let internalFrame = zones.done.union(zones.cancel)
            .offsetBy(dx: frame.minX, dy: frame.minY)
        return !visibleFrame.contains(internalFrame)
    }

    nonisolated static func externalActionPlacement(
        for frame: CGRect, visibleFrame: CGRect
    ) -> ExternalActionPlacement? {
        let size = externalActionSize
        guard visibleFrame.width >= size.width, visibleFrame.height >= size.height else {
            return nil
        }
        func centered(_ midpoint: CGFloat, length: CGFloat, in frame: CGRect) -> CGFloat {
            min(max(midpoint - length / 2, frame.minX), frame.maxX - length)
        }
        let x = centered(frame.midX, length: size.width, in: visibleFrame)
        let y = centered(frame.midY, length: size.height, in: visibleFrame)
        let candidates: [(ExternalActionPlacement.Side, CGRect)] = [
            (.below, CGRect(
                x: x, y: frame.minY - externalActionGap - size.height,
                width: size.width, height: size.height)),
            (.above, CGRect(
                x: x, y: frame.maxY + externalActionGap,
                width: size.width, height: size.height)),
            (.right, CGRect(
                x: frame.maxX + externalActionGap, y: y,
                width: size.width, height: size.height)),
            (.left, CGRect(
                x: frame.minX - externalActionGap - size.width, y: y,
                width: size.width, height: size.height)),
        ]
        if let candidate = candidates.first(where: {
            visibleFrame.contains($0.1) && !$0.1.intersects(frame)
        }) {
            return .init(side: candidate.0, frame: candidate.1)
        }

        // On a very constrained desktop, being clickable matters more than
        // preserving a gap that does not physically fit.
        return .init(
            side: .below,
            frame: CGRect(x: x, y: visibleFrame.minY, width: size.width, height: size.height))
    }

    /// The scale presets and rotate, in a row above Done/Cancel, or nil when the
    /// rectangle cannot hold them. They live here rather than in the manager
    /// window because adjusting a region you cannot see is meaningless - these
    /// buttons only exist while the marquee is on screen showing their effect.
    ///
    /// `includeRotate` is false for a square rectangle: rotating one swaps two
    /// equal sides, and a button that visibly does nothing reads as broken.
    ///
    /// Same shared-geometry discipline as actionZones: drawing and hit testing
    /// take these rects from one place, so a button cannot be drawn where it is
    /// not clickable.
    nonisolated static func presetZones(
        in bounds: CGRect, includeRotate: Bool
    ) -> [(zone: Zone, rect: CGRect)]? {
        guard let actions = actionZones(in: bounds) else { return nil }
        let height: CGFloat = 22
        let scaleWidth: CGFloat = 40
        let rotateWidth: CGFloat = 64
        let gap: CGFloat = 6
        let scales = RegionSpec.scalePresets
        var total = CGFloat(scales.count) * scaleWidth
            + CGFloat(scales.count - 1) * gap
        if includeRotate { total += gap + rotateWidth }
        // The row sits above Done/Cancel; both rows plus the size label above
        // must fit, or neither preset row nor a clipped half of it is shown.
        let y = actions.done.maxY + gap
        guard bounds.width >= total + 16, bounds.maxY - y >= height + 40 else {
            return nil
        }
        var x = bounds.midX - total / 2
        var out: [(zone: Zone, rect: CGRect)] = []
        for scale in scales {
            out.append((.scale(scale), CGRect(
                x: x, y: y, width: scaleWidth, height: height)))
            x += scaleWidth + gap
        }
        if includeRotate {
            out.append((.rotate, CGRect(
                x: x, y: y, width: rotateWidth, height: height)))
        }
        return out
    }

    private func makeWindowIfNeeded() -> NSWindow {
        if let window { return window }
        let window = MarqueeWindow(
            contentRect: NSRect(x: 0, y: 0, width: 172, height: 320),
            styleMask: [.borderless], backing: .buffered, defer: false)
        window.isOpaque = false
        window.backgroundColor = .clear
        window.hasShadow = false
        // Every move is ours, through setFrame, so AppKit must not also drag it.
        window.isMovable = false
        window.isMovableByWindowBackground = false
        window.level = .floating
        window.sharingType = .none
        // Without this the view's tracking area gets no mouseMoved, so the cursor
        // would only change when crossing into the window rather than when moving
        // from the interior onto a handle.
        window.acceptsMouseMovedEvents = true
        window.collectionBehavior = [.canJoinAllSpaces, .stationary]

        let view = MarqueeView(frame: NSRect(x: 0, y: 0, width: 172, height: 320))
        view.onDragTo = { [weak self] frame in self?.userMoved(to: frame) }
        view.onConfirm = { [weak self] in self?.onConfirm?() }
        view.onCancel = { [weak self] in self?.onCancel?() }
        view.onScale = { [weak self] scale in self?.onScale?(scale) }
        view.onRotate = { [weak self] in self?.onRotate?() }
        view.currentFrame = { [weak self] in self?.window?.frame ?? .zero }
        view.isRound = isRound
        window.contentView = view
        self.view = view
        self.window = window
        return window
    }

    private func makeActionWindowIfNeeded() -> NSWindow {
        if let actionWindow { return actionWindow }
        let frame = CGRect(origin: .zero, size: Self.externalActionSize)
        let window = MarqueeWindow(
            contentRect: frame, styleMask: [.borderless], backing: .buffered,
            defer: false)
        window.isOpaque = false
        window.backgroundColor = .clear
        window.hasShadow = true
        window.isMovable = false
        window.level = .floating
        window.sharingType = .none
        window.collectionBehavior = [.canJoinAllSpaces, .stationary]

        let view = MarqueeActionsView(frame: frame)
        view.onConfirm = { [weak self] in self?.onConfirm?() }
        view.onCancel = { [weak self] in self?.onCancel?() }
        window.contentView = view
        actionWindow = window
        return window
    }

    private func updateActionWindow(for frame: CGRect, visibleFrame: CGRect) {
        guard !isRound,
              Self.needsExternalActions(for: frame, visibleFrame: visibleFrame),
              let placement = Self.externalActionPlacement(
                for: frame, visibleFrame: visibleFrame)
        else {
            actionWindow?.orderOut(nil)
            return
        }
        let window = makeActionWindowIfNeeded()
        window.setFrame(placement.frame, display: true)
        window.orderFront(nil)
    }

    /// The user dragged or resized. Place the window, re-home the region to
    /// whichever display now holds it, and report.
    private func userMoved(to proposed: CGRect) {
        guard !isApplying, let window else { return }

        // Whichever screen holds the rectangle's centre owns it, so dragging onto
        // a second display simply re-homes the region there instead of leaving an
        // out-of-bounds rectangle on the old one.
        let centre = CGPoint(x: proposed.midX, y: proposed.midY)
        guard let proposedScreen = NSScreen.screens.first(where: { $0.frame.contains(centre) })
            ?? NSScreen.main,
            let id = proposedScreen.deviceDescription[
                NSDeviceDescriptionKey("NSScreenNumber")] as? CGDirectDisplayID,
            let proposedName = DisplayCapture.currentName(for: id),
            // A screen used as a device is covered, and a region on it would
            // capture its own picture: the rectangle stays on the screen it
            // was on instead of crossing onto one.
            let name = ScreenDeviceFeedback.regionHost(
                proposed: proposedName, current: region?.display, covered: excludedDisplays),
            let screen = name == proposedName
                ? proposedScreen : DisplayCapture.screen(named: name)
        else { return }

        let raw = Self.region(
            for: proposed, display: name, screenFrame: screen.frame)
        let clamped = Self.constrainedRegion(
            raw, isRound: isRound, to: screen.frame.size)
        region = clamped

        // Only the clamped rectangle can be captured, so the outline is snapped
        // to it rather than left hanging over an edge showing something that is
        // not what gets sent.
        isApplying = true
        window.setFrame(
            Self.globalFrame(for: clamped, onScreenWithFrame: screen.frame),
            display: true)
        isApplying = false
        updateActionWindow(
            for: Self.globalFrame(for: clamped, onScreenWithFrame: screen.frame),
            visibleFrame: screen.visibleFrame)

        view?.aspect = CGSize(width: clamped.width, height: clamped.height)
        view?.sizeLabel = clamped.sizeDescription
        onChange?(clamped)
    }
}

/// A window that goes exactly where it is put.
///
/// AppKit's default `constrainFrameRect` refuses to let a window cover the menu
/// bar and pushes it down instead. The menu bar strip is a perfectly reasonable
/// thing to capture, so the constraint is declined.
private final class MarqueeWindow: NSWindow {
    override func constrainFrameRect(_ frameRect: NSRect, to screen: NSScreen?) -> NSRect {
        frameRect
    }

    /// Borderless windows do not accept key events by default, and Return and
    /// Escape have to reach the marquee.
    override var canBecomeKey: Bool { true }
}

/// Done and Cancel outside a constrained marquee. Its own small window leaves
/// the selected rectangle exactly equal to the pixels being captured.
private final class MarqueeActionsView: NSView {
    private static let buttonWidth: CGFloat = 82
    private static let buttonGap: CGFloat = 6

    var onConfirm: (() -> Void)?
    var onCancel: (() -> Void)?

    private var doneRect: CGRect {
        CGRect(x: bounds.minX, y: bounds.minY, width: Self.buttonWidth, height: bounds.height)
    }

    private var cancelRect: CGRect {
        CGRect(
            x: doneRect.maxX + Self.buttonGap, y: bounds.minY,
            width: Self.buttonWidth, height: bounds.height)
    }

    override func mouseDown(with event: NSEvent) {
        let point = convert(event.locationInWindow, from: nil)
        if doneRect.contains(point) {
            onConfirm?()
        } else if cancelRect.contains(point) {
            onCancel?()
        }
    }

    override func draw(_ dirtyRect: NSRect) {
        drawButton("Done  ⏎", in: doneRect, prominent: true)
        drawButton("Cancel  ⎋", in: cancelRect, prominent: false)
    }

    private func drawButton(_ title: String, in rect: CGRect, prominent: Bool) {
        let background = prominent
            ? NSColor.controlAccentColor.withAlphaComponent(0.95)
            : NSColor.black.withAlphaComponent(0.78)
        background.setFill()
        NSBezierPath(roundedRect: rect, xRadius: 6, yRadius: 6).fill()
        NSColor.white.withAlphaComponent(0.25).setStroke()
        let edge = NSBezierPath(
            roundedRect: rect.insetBy(dx: 0.5, dy: 0.5), xRadius: 6, yRadius: 6)
        edge.lineWidth = 1
        edge.stroke()

        let string = NSAttributedString(string: title, attributes: [
            .font: NSFont.systemFont(ofSize: 11, weight: .medium),
            .foregroundColor: NSColor.white,
        ])
        let size = string.size()
        string.draw(at: NSPoint(
            x: rect.midX - size.width / 2,
            y: rect.midY - size.height / 2))
    }
}

/// Draws the rectangle and turns mouse and key events into requests to move it.
///
/// The view is the whole window, so the rectangle is simply its bounds. Grab
/// zones sit *inside* the corners, which keeps the window exactly the size of the
/// region - anything larger would block clicks on screen for no reason.
private final class MarqueeView: NSView {
    private static let bracketThickness: CGFloat = 4
    private static let lineWidth: CGFloat = 2

    /// Asks for a new global frame. The selector decides what actually happens.
    var onDragTo: ((CGRect) -> Void)?
    var onConfirm: (() -> Void)?
    var onCancel: (() -> Void)?
    var onScale: ((Int) -> Void)?
    var onRotate: (() -> Void)?
    /// The window's current global frame, supplied by the selector.
    var currentFrame: (() -> CGRect)?

    var aspect: CGSize = CGSize(width: 172, height: 320)
    var sizeLabel: String = "" {
        didSet { needsDisplay = true }
    }
    /// Preset the current size matches, drawn highlighted.
    var activeScale: Int? {
        didSet { needsDisplay = true }
    }
    /// False for a square rectangle, whose rotation would be a visible no-op.
    var includeRotate: Bool = true {
        didSet { needsDisplay = true }
    }
    var isRound: Bool = false {
        didSet { needsDisplay = true }
    }

    private enum Grab {
        case move
        case resize(RegionSelector.Handle)
    }

    private var grab: Grab?
    private var dragStartMouse: CGPoint = .zero
    private var dragStartFrame: CGRect = .zero
    private var tracking: NSTrackingArea?

    override var isFlipped: Bool { false }
    override var acceptsFirstResponder: Bool { true }

    override func hitTest(_ point: NSPoint) -> NSView? {
        RegionSelector.acceptsHit(
            at: point, in: bounds, includeRotate: includeRotate, isRound: isRound)
            ? self
            : nil
    }

    override func mouseDown(with event: NSEvent) {
        let local = convert(event.locationInWindow, from: nil)
        // Global mouse position, because the window moves out from under a
        // window-relative coordinate mid-drag.
        dragStartMouse = NSEvent.mouseLocation
        dragStartFrame = currentFrame?() ?? .zero

        switch RegionSelector.zone(
            at: local, in: bounds, includeRotate: includeRotate, isRound: isRound
        ) {
        case .done:
            grab = nil
            onConfirm?()
        case .cancel:
            grab = nil
            onCancel?()
        case .scale(let scale):
            grab = nil
            onScale?(scale)
        case .rotate:
            grab = nil
            onRotate?()
        case .handle(let handle):
            grab = .resize(handle)
        case .interior:
            grab = .move
            Self.move.dragging.set()
        case .outside:
            grab = nil
        }
    }

    override func mouseDragged(with event: NSEvent) {
        guard let grab else { return }
        let mouse = NSEvent.mouseLocation
        switch grab {
        case .move:
            let delta = CGPoint(
                x: mouse.x - dragStartMouse.x, y: mouse.y - dragStartMouse.y)
            onDragTo?(dragStartFrame.offsetBy(dx: delta.x, dy: delta.y))
        case .resize(let handle):
            onDragTo?(RegionSelector.resized(
                dragStartFrame, handle: handle, towards: mouse, aspect: aspect,
                isRound: isRound))
        }
    }

    // MARK: cursors

    /// A tracking area rather than cursor rectangles, because the interior is not
    /// a rectangle - it is the bounds minus eight handle bands minus two buttons.
    /// Decomposing that into non-overlapping cursor rects is fiddly and would let
    /// the pointer and the click drift apart; asking the classifier per point
    /// cannot.
    override func updateTrackingAreas() {
        super.updateTrackingAreas()
        if let tracking { removeTrackingArea(tracking) }
        let area = NSTrackingArea(
            rect: bounds,
            options: [.activeAlways, .mouseEnteredAndExited, .mouseMoved,
                      .cursorUpdate],
            owner: self, userInfo: nil)
        addTrackingArea(area)
        tracking = area
    }

    /// Sent when the pointer enters the area.
    override func cursorUpdate(with event: NSEvent) {
        applyCursor(at: convert(event.locationInWindow, from: nil))
    }

    /// Sent as it moves within the area - `cursorUpdate` alone only fires at the
    /// boundary, which would leave the wrong cursor showing after crossing from
    /// the interior onto a handle.
    override func mouseMoved(with event: NSEvent) {
        applyCursor(at: convert(event.locationInWindow, from: nil))
    }

    override func mouseExited(with event: NSEvent) {
        NSCursor.arrow.set()
    }

    private func applyCursor(at point: CGPoint) {
        // Not during a drag: the pointer regularly leaves the rectangle while
        // resizing, and the cursor should stay as the handle that is in hand.
        guard grab == nil else { return }
        Self.cursor(for: RegionSelector.pointerStyle(
            at: point, in: bounds, includeRotate: includeRotate, isRound: isRound)).set()
    }

    private static func cursor(for style: RegionSelector.PointerStyle) -> NSCursor {
        switch style {
        case .arrow: NSCursor.arrow
        case .move: move.atRest
        case .resize(let position):
            NSCursor.frameResize(position: position, directions: .all)
        }
    }

    /// The interior's cursor, and its counterpart while actually dragging.
    ///
    /// The system move cursor has no grabbed variant, so with the real artwork
    /// both are the same. The hand fallback does have one, and open-then-closed is
    /// the long-standing way macOS shows something being carried.
    private struct MoveCursors {
        let atRest: NSCursor
        let dragging: NSCursor
    }

    /// The four-way move cursor.
    ///
    /// `NSCursor` has no public four-way cursor, and the private `_moveCursor`
    /// exists in the runtime but raises when called - and `responds(to:)` returns
    /// true for it, so guarding on that is not enough to make it safe. The system
    /// ships the artwork on disk instead, so it is loaded from there, falling back
    /// to the open hand and fist should that undocumented path ever move.
    ///
    /// Its hotspot is the centre of a 24x24 image, so the question of whether
    /// `hotSpot` is measured from the top or the bottom does not arise.
    private static let move: MoveCursors = {
        let directory = "/System/Library/Frameworks/ApplicationServices.framework"
            + "/Frameworks/HIServices.framework/Versions/A/Resources/cursors/move"
        guard let image = NSImage(contentsOfFile: "\(directory)/cursor.pdf") else {
            return MoveCursors(atRest: .openHand, dragging: .closedHand)
        }
        let info = NSDictionary(contentsOfFile: "\(directory)/info.plist")
        let hotSpot = CGPoint(
            x: (info?["hotx"] as? NSNumber)?.doubleValue ?? image.size.width / 2,
            y: (info?["hoty"] as? NSNumber)?.doubleValue ?? image.size.height / 2)
        let cursor = NSCursor(image: image, hotSpot: hotSpot)
        return MoveCursors(atRest: cursor, dragging: cursor)
    }()

    /// The zones are proportional to the rectangle, so resizing moves them.
    override func setFrameSize(_ newSize: NSSize) {
        super.setFrameSize(newSize)
        needsDisplay = true
    }

    override func mouseUp(with event: NSEvent) {
        grab = nil
        // Released: back to whatever is under the pointer now, which after a
        // resize is often a different handle than the one just let go of.
        applyCursor(at: convert(event.locationInWindow, from: nil))
    }

    override func keyDown(with event: NSEvent) {
        switch event.keyCode {
        case 53: onCancel?()          // Escape
        case 36, 76: onConfirm?()     // Return, keypad Enter
        default: super.keyDown(with: event)
        }
    }

    override func draw(_ dirtyRect: NSRect) {
        let accent = NSColor.controlAccentColor

        // A wash over the interactive shape, kept just barely above invisible.
        //
        // This is not decoration. A borderless, non-opaque window receives no
        // clicks where its pixels are fully transparent, so an empty interior
        // made the middle of the marquee un-draggable and only its drawn border
        // responded. 1% is imperceptible but still lands on a non-zero alpha in
        // the backing store, which is all the window server needs; taking it to
        // zero would make the centre stop accepting clicks again.
        accent.withAlphaComponent(0.01).setFill()
        RegionSelector.interactionFillPath(in: bounds, isRound: isRound).fill()

        let outlineBounds = bounds.insetBy(dx: Self.lineWidth, dy: Self.lineWidth)

        // A dark hairline inside the accent stroke, so the outline reads over
        // light and dark content alike.
        NSColor.black.withAlphaComponent(0.5).setStroke()
        let inner = RegionSelector.outlinePath(
            in: outlineBounds, isRound: isRound)
        inner.lineWidth = 1
        inner.stroke()

        accent.setStroke()
        let border = RegionSelector.outlinePath(
            in: bounds.insetBy(dx: Self.lineWidth / 2, dy: Self.lineWidth / 2),
            isRound: isRound)
        border.lineWidth = Self.lineWidth
        border.stroke()

        if isRound {
            drawRoundHandles(accent)
        } else {
            drawCornerBrackets(accent)
        }
        drawSizeLabel()
        drawActions()
    }

    /// Thick L-shaped brackets sitting flush with the rectangle's edge, directly
    /// over the border and twice its thickness.
    ///
    /// Overlapping the border is deliberate: the brackets thicken the corners of
    /// the same line rather than forming a second, inset line, which is what
    /// makes them read as grabbable corners instead of extra ornament. What made
    /// them invisible originally was thickness alone - at the border's own weight
    /// they added a single point in an identical colour.
    ///
    /// The arm length is the corner grab size, clamped exactly as the hit zones
    /// are, so each bracket traces the two outer sides of the square that
    /// actually responds to a corner drag.
    private func drawCornerBrackets(_ accent: NSColor) {
        accent.setFill()
        let thickness = Self.bracketThickness
        let length = min(
            RegionSelector.cornerZone, bounds.width / 3, bounds.height / 3)

        for corner in [
            CGPoint(x: bounds.minX, y: bounds.minY),
            CGPoint(x: bounds.maxX, y: bounds.minY),
            CGPoint(x: bounds.minX, y: bounds.maxY),
            CGPoint(x: bounds.maxX, y: bounds.maxY),
        ] {
            let atLeft = corner.x == bounds.minX
            let atBottom = corner.y == bounds.minY
            // Horizontal arm, growing inward from the corner.
            NSRect(
                x: atLeft ? corner.x : corner.x - length,
                y: atBottom ? corner.y : corner.y - thickness,
                width: length, height: thickness).fill()
            // Vertical arm.
            NSRect(
                x: atLeft ? corner.x : corner.x - thickness,
                y: atBottom ? corner.y : corner.y - length,
                width: thickness, height: length).fill()
        }
    }

    /// Four grips sit at the cardinal points of the visible circle. They match
    /// the round hit zones rather than advertising rectangular corners that do
    /// not belong to the panel's glass.
    private func drawRoundHandles(_ accent: NSColor) {
        accent.setFill()
        let circle = RegionSelector.circleBounds(in: bounds)
        let diameter = circle.width
        let radius = diameter / 2
        let size = min(10, max(4, diameter / 18))
        let center = CGPoint(x: circle.midX, y: circle.midY)
        for point in [
            CGPoint(x: center.x - radius, y: center.y),
            CGPoint(x: center.x + radius, y: center.y),
            CGPoint(x: center.x, y: center.y - radius),
            CGPoint(x: center.x, y: center.y + radius),
        ] {
            NSBezierPath(ovalIn: CGRect(
                x: point.x - size / 2, y: point.y - size / 2,
                width: size, height: size)).fill()
        }
    }

    private func drawSizeLabel() {
        guard !sizeLabel.isEmpty else { return }
        let string = NSAttributedString(string: sizeLabel, attributes: [
            .font: NSFont.monospacedDigitSystemFont(ofSize: 11, weight: .regular),
            .foregroundColor: NSColor.white,
        ])
        let size = string.size()
        guard size.width + 12 <= bounds.width else { return }
        let badge = NSRect(
            x: bounds.midX - size.width / 2 - 6,
            y: bounds.maxY - size.height - 12,
            width: size.width + 12, height: size.height + 4)
        if isRound {
            let circle = RegionSelector.outlinePath(in: bounds, isRound: true)
            let corners = [
                CGPoint(x: badge.minX, y: badge.minY),
                CGPoint(x: badge.maxX, y: badge.minY),
                CGPoint(x: badge.minX, y: badge.maxY),
                CGPoint(x: badge.maxX, y: badge.maxY),
            ]
            guard corners.allSatisfy(circle.contains) else { return }
        }
        NSColor.black.withAlphaComponent(0.7).setFill()
        NSBezierPath(roundedRect: badge, xRadius: 4, yRadius: 4).fill()
        string.draw(at: NSPoint(x: badge.minX + 6, y: badge.minY + 2))
    }

    /// Real buttons, from the same geometry `mouseDown` hit-tests.
    private func drawActions() {
        // The manager window exposes these actions too. Keeping them off the
        // circular marquee avoids drawing rectangular controls in its corners.
        guard !isRound else { return }
        guard let zones = RegionSelector.actionZones(in: bounds) else { return }
        drawButton("Done  ⏎", in: zones.done, prominent: true)
        drawButton("Cancel  ⎋", in: zones.cancel, prominent: false)

        // The scale presets and rotate are duplicated in the manager window
        // for when this rectangle is too constrained to expose its controls.
        guard let presets = RegionSelector.presetZones(
            in: bounds, includeRotate: includeRotate) else { return }
        for entry in presets {
            switch entry.zone {
            case .scale(let scale):
                drawButton("\(scale)×", in: entry.rect,
                           prominent: scale == activeScale)
            case .rotate:
                drawButton("Rotate", in: entry.rect, prominent: false)
            default:
                break
            }
        }
    }

    private func drawButton(_ title: String, in rect: CGRect, prominent: Bool) {
        let background = prominent
            ? NSColor.controlAccentColor.withAlphaComponent(0.95)
            : NSColor.black.withAlphaComponent(0.7)
        background.setFill()
        NSBezierPath(roundedRect: rect, xRadius: 6, yRadius: 6).fill()
        NSColor.white.withAlphaComponent(0.25).setStroke()
        let edge = NSBezierPath(
            roundedRect: rect.insetBy(dx: 0.5, dy: 0.5), xRadius: 6, yRadius: 6)
        edge.lineWidth = 1
        edge.stroke()

        let string = NSAttributedString(string: title, attributes: [
            .font: NSFont.systemFont(ofSize: 11, weight: .medium),
            .foregroundColor: NSColor.white,
        ])
        let size = string.size()
        string.draw(at: NSPoint(
            x: rect.midX - size.width / 2,
            y: rect.midY - size.height / 2))
    }
}

import CoreGraphics
import Foundation
import SenderProtocol

extension RegionSpec {
    /// The square capture area inscribed in this region, preserving the content
    /// shared by both axes. Round glass always uses this square raster.
    func squareInscribed() -> RegionSpec {
        guard width > 0, height > 0 else { return self }
        let side = min(width, height)
        return RegionSpec(
            display: display,
            x: x + (width - side) / 2,
            y: y + (height - side) / 2,
            width: side,
            height: side)
    }

    /// Multipliers the UI offers as presets.
    ///
    /// 1x is the panel's own pixel size, so the capture is sent untouched -
    /// every point on screen becomes exactly one pixel on the panel. Higher
    /// multipliers frame more of the screen and let ScreenCaptureKit scale it
    /// down, trading sharpness for coverage.
    static let scalePresets = [1, 2, 3]

    /// The panel's own geometry at a multiplier, in points.
    ///
    /// Square panels (width == height) return the same size regardless of
    /// `landscape`, which is correct: isLandscape (width > height on the
    /// region) will always be false for a square.
    static func panelSize(
        geometry: PanelGeometry, scale: Int, landscape: Bool
    ) -> CGSize {
        let short = Double(geometry.width * scale)
        let long = Double(geometry.height * scale)
        if geometry.width == geometry.height {
            return CGSize(width: short, height: long)
        }
        return landscape
            ? CGSize(width: long, height: short)
            : CGSize(width: short, height: long)
    }

    /// A panel-shaped region at `scale`, centred on a display of `displaySize`.
    ///
    /// Centred because the selector has to appear somewhere the user will
    /// actually see it; a rectangle placed at the origin lands under the menu
    /// bar in the corner of the screen.
    static func centered(
        on display: String, geometry: PanelGeometry, scale: Int, landscape: Bool,
        in displaySize: CGSize
    ) -> RegionSpec {
        let size = panelSize(geometry: geometry, scale: scale, landscape: landscape)
        let spec = RegionSpec(
            display: display,
            x: (displaySize.width - size.width) / 2,
            y: (displaySize.height - size.height) / 2,
            width: size.width,
            height: size.height)
        return spec.clamped(to: displaySize)
    }

    /// Whether this region streams landscape frames to a panel of `geometry`:
    /// frames are the panel's native shape, turned on their side at 90 and 270.
    /// Every other panel is taller than wide, so there a wide region is a
    /// landscape one; the 96x54 ST7735 is natively wide, so there a wide region
    /// is its native frame and a tall one the turned frame.
    func streamsLandscape(on geometry: PanelGeometry) -> Bool {
        guard geometry.width != geometry.height else { return false }
        return isLandscape != (geometry.width > geometry.height)
    }

    /// This region resized to a multiplier, keeping its centre where it is.
    ///
    /// Keeping the centre is what makes the preset buttons feel like a zoom
    /// rather than a jump: whatever the user had framed stays framed.
    func scaled(
        to scale: Int, geometry: PanelGeometry, in displaySize: CGSize
    ) -> RegionSpec {
        let size = Self.panelSize(
            geometry: geometry, scale: scale,
            landscape: streamsLandscape(on: geometry))
        let centerX = x + width / 2
        let centerY = y + height / 2
        let resized = RegionSpec(
            display: display,
            x: centerX - size.width / 2,
            y: centerY - size.height / 2,
            width: size.width,
            height: size.height)
        return resized.clamped(to: displaySize)
    }

    /// This region turned on its side, keeping its centre.
    func rotated(in displaySize: CGSize) -> RegionSpec {
        let centerX = x + width / 2
        let centerY = y + height / 2
        let swapped = RegionSpec(
            display: display,
            x: centerX - height / 2,
            y: centerY - width / 2,
            width: height,
            height: width)
        return swapped.clamped(to: displaySize)
    }

    /// Which preset this region currently matches, if any, so the UI can show
    /// the active one. Compared with a tolerance because a drag lands on
    /// fractional points.
    func matchingScale(geometry: PanelGeometry) -> Int? {
        Self.scalePresets.first { scale in
            let size = Self.panelSize(
                geometry: geometry, scale: scale,
                landscape: streamsLandscape(on: geometry))
            return abs(size.width - width) < 1 && abs(size.height - height) < 1
        }
    }

    /// Whether this region has the shape the panel advertises.
    ///
    /// A stored region can predate discovery of `res` and therefore carry the
    /// 172x320 fallback shape. Reusing that rectangle after the panel has said it
    /// is square would bypass the geometry-aware starting path and lock every
    /// subsequent marquee drag to the stale aspect.
    func matchesAspect(of geometry: PanelGeometry) -> Bool {
        guard width > 0, height > 0 else { return false }
        let panel = Self.panelSize(
            geometry: geometry, scale: 1, landscape: streamsLandscape(on: geometry))
        return abs(width / height - panel.width / panel.height) < 0.001
    }

    /// Replace a stale fallback-shaped region with the panel's reported shape,
    /// preserving both its preset scale and the content under its centre.
    func realigned(to geometry: PanelGeometry) -> RegionSpec {
        guard !matchesAspect(of: geometry) else { return self }
        let scale = matchingScale(geometry: .panel172x320) ?? 1
        let size = Self.panelSize(
            geometry: geometry, scale: scale, landscape: isLandscape)
        let centerX = x + width / 2
        let centerY = y + height / 2
        return RegionSpec(
            display: display,
            x: centerX - size.width / 2,
            y: centerY - size.height / 2,
            width: size.width,
            height: size.height)
    }
}

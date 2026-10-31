import XCTest

@testable import SenderCore

final class GameDataWriteAvailabilityTests: XCTestCase {
    func testExplainsEveryDisabledWriteState() {
        XCTAssertEqual(
            GameDataWriteAvailability.unavailableReason(
                isBusy: true, hasSelectedFiles: true, filesFit: true, usbConnected: true),
            "Finish the current task before writing.")
        XCTAssertEqual(
            GameDataWriteAvailability.unavailableReason(
                isBusy: false, hasSelectedFiles: false, filesFit: true, usbConnected: true),
            "Select at least one game file to write.")
        XCTAssertEqual(
            GameDataWriteAvailability.unavailableReason(
                isBusy: false, hasSelectedFiles: true, filesFit: false, usbConnected: true),
            "The selected game files do not fit on this device.")
        XCTAssertEqual(
            GameDataWriteAvailability.unavailableReason(
                isBusy: false, hasSelectedFiles: true, filesFit: true, usbConnected: false),
            "Connect this device over USB to write game data.")
    }

    func testAllowsWriteWhenEveryRequirementIsMet() {
        XCTAssertNil(
            GameDataWriteAvailability.unavailableReason(
                isBusy: false, hasSelectedFiles: true, filesFit: true, usbConnected: true))
    }
}

import XCTest

@testable import SenderCore
@testable import SenderProtocol

/// Persistence used to round-trip the whole `PanelSnapshot`, so a restart
/// restored week-old RSSI, uptime, heap and pacing as if they were current, and
/// restored a `paused` flag that no live session honoured. These tests pin the
/// boundary between what is durable and what has to come from the device.
final class PanelPersistenceTests: XCTestCase {

    // MARK: helpers

    /// A snapshot with every field set to something non-default, so any field
    /// that leaks into persistence shows up as a changed value rather than
    /// coincidentally matching the default.
    private func populatedSnapshot() -> PanelSnapshot {
        var snapshot = PanelSnapshot(
            serviceName: "studio-display",
            displayName: "Studio Display",
            dateAdded: Date(timeIntervalSince1970: 1_690_000_000),
            hardwareID: "esp32c6-a1b2c3d4",
            address: "192.168.1.42",
            usbHardwareID: "288485a1b2c3",
            discovered: true,
            lastSeen: Date(timeIntervalSince1970: 1_700_000_000),
            lastHeartbeatAt: Date(timeIntervalSince1970: 1_700_000_050),
            rssi: -52,
            displayFPS: 39.8,
            framesSent: 128_440,
            sendErrors: 7,
            diffPercent: 18,
            framesShown: 128_397,
            framesDropped: 43,
            freeHeap: 186_624,
            spacingMicros: 200,
            firmwareVersion: "1.1.0",
            chip: "esp32s3",
            target: "s3-185",
            currentSSID: "Studio WiFi",
            frameProtocolVersion: 2,
            controlProtocolVersion: 3,
            capabilitiesRaw: 0x6F,
            uptimeSeconds: 93_840,
            brightness: 255,
            brightnessHigh: true,
            flipped: true,
            sleeping: true,
            idle: true,
            paused: true,
            sourceDescription: "Tiny Monitor",
            lastError: "gave up reaching this display")
        snapshot.geometry = .panel172x320
        snapshot.profile = "st7789"
        snapshot.partition = "default-8m"
        return snapshot
    }

    /// Asserts a snapshot carries no device-reported readings.
    private func assertNoTelemetry(
        _ panel: PanelSnapshot, file: StaticString = #filePath, line: UInt = #line
    ) {
        XCTAssertFalse(panel.discovered, "discovered", file: file, line: line)
        XCTAssertNil(panel.lastHeartbeatAt, "lastHeartbeatAt", file: file, line: line)
        XCTAssertNil(panel.rssi, "rssi", file: file, line: line)
        XCTAssertEqual(panel.displayFPS, 0, "displayFPS", file: file, line: line)
        XCTAssertEqual(panel.framesSent, 0, "framesSent", file: file, line: line)
        XCTAssertEqual(panel.sendErrors, 0, "sendErrors", file: file, line: line)
        XCTAssertEqual(panel.diffPercent, 0, "diffPercent", file: file, line: line)
        XCTAssertEqual(panel.framesShown, 0, "framesShown", file: file, line: line)
        XCTAssertEqual(panel.framesDropped, 0, "framesDropped", file: file, line: line)
        XCTAssertEqual(panel.freeHeap, 0, "freeHeap", file: file, line: line)
        XCTAssertEqual(panel.spacingMicros, 0, "spacingMicros", file: file, line: line)
        XCTAssertNil(panel.firmwareVersion, "firmwareVersion", file: file, line: line)
        XCTAssertNil(panel.currentSSID, "currentSSID", file: file, line: line)
        XCTAssertNil(panel.frameProtocolVersion, "frameProtocolVersion", file: file, line: line)
        XCTAssertNil(panel.controlProtocolVersion, "controlProtocolVersion", file: file, line: line)
        XCTAssertEqual(panel.uptimeSeconds, 0, "uptimeSeconds", file: file, line: line)
        XCTAssertEqual(panel.brightness, 0, "brightness", file: file, line: line)
        XCTAssertFalse(panel.flipped, "flipped", file: file, line: line)
        XCTAssertFalse(panel.sleeping, "sleeping", file: file, line: line)
        XCTAssertFalse(panel.idle, "idle", file: file, line: line)
        XCTAssertFalse(panel.paused, "paused", file: file, line: line)
        XCTAssertEqual(panel.sourceDescription, "Automatic", "sourceDescription",
                       file: file, line: line)
        XCTAssertNil(panel.lastError, "lastError", file: file, line: line)
    }

    // MARK: projection

    func testPersistedRecordKeepsIdentityAndSettings() {
        let record = PersistedPanel(snapshot: populatedSnapshot())

        XCTAssertEqual(record.serviceName, "studio-display")
        XCTAssertEqual(record.displayName, "Studio Display")
        XCTAssertEqual(record.dateAdded, Date(timeIntervalSince1970: 1_690_000_000))
        XCTAssertEqual(record.hardwareID, "esp32c6-a1b2c3d4")
        XCTAssertEqual(record.usbHardwareID, "288485a1b2c3")
        XCTAssertEqual(record.address, "192.168.1.42")
        XCTAssertEqual(record.lastSeen, Date(timeIntervalSince1970: 1_700_000_000))
        XCTAssertEqual(record.geometry, .panel172x320)
        XCTAssertEqual(record.chip, "esp32s3")
        XCTAssertEqual(record.target, "s3-185")
        XCTAssertEqual(record.profile, "st7789")
        XCTAssertEqual(record.partition, "default-8m")
        XCTAssertEqual(record.capabilitiesRaw, 0x6F)
    }

    func testRestoredSnapshotHasNoTelemetry() {
        let restored = PersistedPanel(snapshot: populatedSnapshot()).snapshot

        XCTAssertEqual(restored.serviceName, "studio-display")
        XCTAssertEqual(restored.displayName, "Studio Display")
        XCTAssertEqual(restored.dateAdded, Date(timeIntervalSince1970: 1_690_000_000))
        XCTAssertEqual(restored.hardwareID, "esp32c6-a1b2c3d4")
        XCTAssertEqual(restored.usbHardwareID, "288485a1b2c3")
        XCTAssertEqual(restored.address, "192.168.1.42")
        XCTAssertEqual(restored.lastSeen, Date(timeIntervalSince1970: 1_700_000_000))
        XCTAssertEqual(restored.geometry, .panel172x320)
        XCTAssertEqual(restored.chip, "esp32s3")
        XCTAssertEqual(restored.target, "s3-185")
        XCTAssertEqual(restored.profile, "st7789")
        XCTAssertEqual(restored.partition, "default-8m")
        XCTAssertEqual(restored.capabilitiesRaw, 0x6F)
        assertNoTelemetry(restored)
    }

    /// A restored panel must read as offline even though `lastSeen` survives,
    /// because `isOnline` keys off the heartbeat and nothing has arrived yet.
    func testRestoredSnapshotReadsOffline() {
        var snapshot = populatedSnapshot()
        snapshot.lastSeen = Date()
        snapshot.lastHeartbeatAt = Date()
        XCTAssertTrue(snapshot.isOnline)

        let restored = PersistedPanel(snapshot: snapshot).snapshot
        XCTAssertFalse(restored.isOnline)
        XCTAssertEqual(
            restored.deviceListStatus(
                asOf: Date(),
                connectedViaUSB: false),
            .offline)
    }

    // MARK: encoding

    func testJSONRoundTripPreservesRecord() throws {
        let record = PersistedPanel(snapshot: populatedSnapshot())
        let data = try JSONEncoder.espDisplay.encode([record])
        let decoded = try JSONDecoder.espDisplay.decode([PersistedPanel].self, from: data)

        XCTAssertEqual(decoded, [record])
    }

    func testEncodedRecordOmitsTelemetryKeys() throws {
        let data = try JSONEncoder.espDisplay.encode(
            [PersistedPanel(snapshot: populatedSnapshot())])
        let json = try XCTUnwrap(String(data: data, encoding: .utf8))

        for key in ["rssi", "uptimeSeconds", "freeHeap", "spacingMicros", "displayFPS",
                    "framesSent", "framesShown", "framesDropped", "sendErrors",
                    "diffPercent", "brightness", "brightnessHigh", "flipped", "sleeping",
                    "idle", "paused", "discovered", "lastHeartbeatAt", "firmwareVersion",
                    "currentSSID", "networkConnected", "networkReportedAt", "announcedSSID", "announcedAt", "lastReplyAt", "frameProtocolVersion",
                    "controlProtocolVersion", "sourceDescription", "lastError",
                    // A port is where a board is plugged in, never part of it.
                    "usbPort"] {
            XCTAssertFalse(json.contains("\"\(key)\""), "\(key) reached disk")
        }
        for key in ["serviceName", "displayName", "dateAdded", "hardwareID", "usbHardwareID",
                    "address", "lastSeen", "geometry", "chip", "target", "profile",
                    "partition", "capabilitiesRaw"] {
            XCTAssertTrue(json.contains("\"\(key)\""), "\(key) missing from disk")
        }
    }

    func testExactRememberedRegionSizeRecoversGeometry() throws {
        let legacy = """
            [{
              "displayName": "travel-display",
              "serviceName": "travel-display",
              "source": {
                "region": {
                  "display": "Built-in Retina Display",
                  "x": 10,
                  "y": 20,
                  "width": 344,
                  "height": 640
                }
              }
            }]
            """
        let record = try XCTUnwrap(JSONDecoder.espDisplay.decode(
            [PersistedPanel].self, from: XCTUnwrap(legacy.data(using: .utf8))).first)

        XCTAssertEqual(record.geometry, nil)
        XCTAssertEqual(record.snapshot.geometry, .panel172x320)
    }

    func testProfileDerivesRetainedGeometryAndRoundness() throws {
        let legacy = """
            [{
              "displayName": "round-display",
              "profile": "co5300",
              "serviceName": "round-display",
              "source": {
                "region": {
                  "display": "Built-in Retina Display",
                  "x": 10,
                  "y": 20,
                  "width": 480,
                  "height": 240
                }
              }
            }]
            """
        let record = try XCTUnwrap(JSONDecoder.espDisplay.decode(
            [PersistedPanel].self, from: XCTUnwrap(legacy.data(using: .utf8))).first)

        let restored = record.snapshot
        XCTAssertEqual(restored.geometry, PanelGeometry(width: 466, height: 466))
        XCTAssertEqual(restored.previewShape, .circle)
        XCTAssertEqual(restored.source.region?.width, 240)
        XCTAssertEqual(restored.source.region?.height, 240)
        XCTAssertEqual(restored.source.region?.x, 130)

        let migrated = PersistedPanel(snapshot: restored)
        XCTAssertEqual(migrated.geometry, PanelGeometry(width: 466, height: 466))
        XCTAssertEqual(migrated.source?.region?.width, 240)
        XCTAssertEqual(migrated.source?.region?.height, 240)
        XCTAssertTrue(DeviceProtocol.Capabilities(
            rawValue: migrated.capabilitiesRaw ?? 0).contains(.roundDisplay))
    }

    func testExplicitNoScreenSurvivesPersistenceAndBlocksGeometryRecovery() {
        var snapshot = populatedSnapshot()
        snapshot.geometry = nil
        snapshot.reportedNoScreen = true

        let record = PersistedPanel(snapshot: snapshot)
        let restored = record.snapshot

        XCTAssertEqual(record.reportedNoScreen, true)
        XCTAssertTrue(restored.reportedNoScreen)
        XCTAssertTrue(restored.hasNoScreen)
        XCTAssertNil(restored.geometry)
    }

    // MARK: migration

    /// Files written before the split hold the full snapshot. Unknown keys are
    /// ignored on decode, so they load without a migration step and the stale
    /// readings they carry are dropped rather than restored.
    func testLegacyFullSnapshotFileLoadsWithoutTelemetry() throws {
        let legacy = """
            [
              {
                "address" : "192.168.1.42",
                "brightness" : 255,
                "brightnessHigh" : true,
                "capabilitiesRaw" : 111,
                "controlProtocolVersion" : 3,
                "diffPercent" : 18,
                "discovered" : true,
                "displayFPS" : 39.799999999999997,
                "displayName" : "Studio Display",
                "firmwareVersion" : "1.1.0",
                "flipped" : true,
                "frameProtocolVersion" : 2,
                "framesDropped" : 43,
                "framesSent" : 128440,
                "framesShown" : 128397,
                "freeHeap" : 186624,
                "geometry" : { "width" : 172, "height" : 320 },
                "hardwareID" : "esp32c6-a1b2c3d4",
                "idle" : true,
                "lastHeartbeatAt" : "2023-11-14T22:14:10Z",
                "lastSeen" : "2023-11-14T22:13:20Z",
                "paused" : true,
                "rssi" : -52,
                "sendErrors" : 7,
                "serviceName" : "studio-display",
                "sleeping" : true,
                "sourceDescription" : "Tiny Monitor",
                "spacingMicros" : 200,
                "uptimeSeconds" : 93840,
                "usbPort" : "/dev/cu.usbserial-A1B2C3D4"
              }
            ]
            """
        let records = try JSONDecoder.espDisplay.decode(
            [PersistedPanel].self, from: XCTUnwrap(legacy.data(using: .utf8)))

        XCTAssertEqual(records.count, 1)
        let restored = try XCTUnwrap(records.first).snapshot
        XCTAssertEqual(restored.serviceName, "studio-display")
        XCTAssertEqual(restored.displayName, "Studio Display")
        XCTAssertEqual(restored.dateAdded, restored.lastSeen)
        XCTAssertEqual(restored.hardwareID, "esp32c6-a1b2c3d4")
        XCTAssertNil(restored.usbHardwareID)
        // The old file's port path is read past, not kept: re-saving drops it.
        let resaved = try XCTUnwrap(String(
            data: JSONEncoder.espDisplay.encode(records), encoding: .utf8))
        XCTAssertFalse(resaved.contains("usbPort"), resaved)
        XCTAssertEqual(restored.address, "192.168.1.42")
        XCTAssertEqual(restored.lastSeen, Date(timeIntervalSince1970: 1_700_000_000))
        XCTAssertEqual(restored.geometry, .panel172x320)
        assertNoTelemetry(restored)
    }

    /// A record written by a panel that was never reached over USB or WiFi has
    /// no optional fields at all; those files must still load.
    func testMinimalRecordLoads() throws {
        let minimal = """
            [{ "displayName" : "travel-display", "serviceName" : "travel-display" }]
            """
        let records = try JSONDecoder.espDisplay.decode(
            [PersistedPanel].self, from: XCTUnwrap(minimal.data(using: .utf8)))

        let restored = try XCTUnwrap(records.first).snapshot
        XCTAssertEqual(restored.serviceName, "travel-display")
        XCTAssertEqual(restored.displayName, "travel-display")
        XCTAssertEqual(restored.dateAdded, .distantPast)
        XCTAssertNil(restored.hardwareID)
        XCTAssertNil(restored.usbHardwareID)
        XCTAssertNil(restored.address)
        XCTAssertNil(restored.lastSeen)
        assertNoTelemetry(restored)
    }
}

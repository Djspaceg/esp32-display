import XCTest

@testable import SenderCore
@testable import SenderProtocol

/// The app-side half of a firmware update: what a password has to be, where it is
/// kept, what a chosen bundle is said to mean, and when the control is offered at
/// all.
///
/// NOTHING HERE TOUCHES THE LOGIN KEYCHAIN, and that is not incidental. `swift
/// test` runs unsigned binaries, so a test that reached the real keychain would
/// either prompt or leave items behind on the machine running it. Every test uses
/// `InMemoryOTAPasswordStore` through the same protocol the app uses, so what is
/// exercised is the contract rather than a mock of it.
@MainActor
final class FirmwareUpdateTests: XCTestCase {

    // MARK: - password policy

    /// The bounds are the panel's, mirrored from `otapolicy::verifyPassword`, so
    /// the boundaries themselves are what matter: 7 is refused and 8 is accepted
    /// because that is where the firmware's floor is.
    func testPasswordLengthBoundsMatchTheFirmware() {
        XCTAssertEqual(OTAPasswordPolicy.minimumBytes, 8)
        XCTAssertEqual(OTAPasswordPolicy.maximumBytes, 64)

        XCTAssertEqual(
            OTAPasswordPolicy.judge(String(repeating: "a", count: 7)),
            .tooShort(bytes: 7))
        XCTAssertEqual(
            OTAPasswordPolicy.judge(String(repeating: "a", count: 8)), .accept)
        XCTAssertEqual(
            OTAPasswordPolicy.judge(String(repeating: "a", count: 64)), .accept)
        XCTAssertEqual(
            OTAPasswordPolicy.judge(String(repeating: "a", count: 65)),
            .tooLong(bytes: 65))
        XCTAssertEqual(OTAPasswordPolicy.judge(""), .tooShort(bytes: 0))
    }

    /// BYTES, NOT CHARACTERS. "pässwörd" is 8 grapheme clusters and 10 UTF-8
    /// bytes, and 10 is what the panel measures - so a policy counting characters
    /// would refuse a password the panel accepts. This is the same distinction
    /// `check_password_policy` draws in tools/espdisp.py.
    func testMultiByteUTF8IsMeasuredInBytes() {
        let short = "pässwörd"
        XCTAssertEqual(short.count, 8)
        XCTAssertEqual(short.utf8.count, 10)
        XCTAssertEqual(OTAPasswordPolicy.judge(short), .accept)

        // Four characters, and eight bytes: too short to a character count,
        // exactly at the floor to a byte count. The panel would accept it.
        let fourEmoji = "🔒🔒"
        XCTAssertEqual(fourEmoji.count, 2)
        XCTAssertEqual(fourEmoji.utf8.count, 8)
        XCTAssertEqual(OTAPasswordPolicy.judge(fourEmoji), .accept)

        // And the other way: 33 characters is under the ceiling, but 66 bytes is
        // over it.
        let wide = String(repeating: "ö", count: 33)
        XCTAssertEqual(wide.count, 33)
        XCTAssertEqual(wide.utf8.count, 66)
        XCTAssertEqual(OTAPasswordPolicy.judge(wide), .tooLong(bytes: 66))
    }

    /// A 0x00 refused for the reason ota_policy.h documents: every layer below
    /// the panel's OTA treats the password as a C string, so it would be stored
    /// cut short at that byte.
    func testEmbeddedNulIsRefused() {
        let password = "abcd\u{0}efghij"
        XCTAssertEqual(password.utf8.count, 11, "long enough on length alone")
        XCTAssertEqual(OTAPasswordPolicy.judge(password), .embeddedNul)
    }

    /// The NUL check comes first, so the answer names the disqualifying property
    /// rather than a length that was never going to be the stored length. Same
    /// ordering as the firmware.
    func testEmbeddedNulIsReportedBeforeLength() {
        // Three bytes, one of them zero: too short AND unstorable. The zero wins.
        XCTAssertEqual(OTAPasswordPolicy.judge("a\u{0}b"), .embeddedNul)
    }

    func testEveryRefusalExplainsItselfAndAcceptanceDoesNot() {
        XCTAssertNil(OTAPasswordPolicy.explain(.accept))
        let messages = [
            OTAPasswordPolicy.explain(.tooShort(bytes: 7)),
            OTAPasswordPolicy.explain(.tooLong(bytes: 65)),
            OTAPasswordPolicy.explain(.embeddedNul),
        ]
        XCTAssertEqual(messages.compactMap { $0 }.count, 3)
        XCTAssertEqual(Set(messages.compactMap { $0 }).count, 3, "each says its own thing")
        // Distinctness is not enough on its own: three messages can differ from
        // each other and still describe the wrong property, which is what a
        // mutation of the NUL message showed. Each one is matched on the thing it
        // is supposed to be about.
        XCTAssertTrue(
            OTAPasswordPolicy.explain(.embeddedNul)?.contains("zero byte") == true,
            "got: \(OTAPasswordPolicy.explain(.embeddedNul) ?? "nil")")
        // The numbers in the message are the panel's bounds, so a change to one
        // without the other is visible.
        XCTAssertTrue(
            OTAPasswordPolicy.explain(.tooShort(bytes: 7))?.contains("at least 8 bytes") == true)
        XCTAssertTrue(
            OTAPasswordPolicy.explain(.tooLong(bytes: 65))?.contains("at most 64 bytes") == true)
    }

    // MARK: - the password store

    func testStoreRoundTripsAndForgets() throws {
        let store = InMemoryOTAPasswordStore()
        XCTAssertNil(store.password(forHardwareID: "020000123456"))

        try store.store("a-real-password", forHardwareID: "020000123456")
        XCTAssertEqual(store.password(forHardwareID: "020000123456"), "a-real-password")

        // Storing again replaces rather than duplicating, which is the bug the
        // keychain implementation's update-then-add exists to avoid.
        try store.store("a-second-password", forHardwareID: "020000123456")
        XCTAssertEqual(store.password(forHardwareID: "020000123456"), "a-second-password")

        try store.remove(forHardwareID: "020000123456")
        XCTAssertNil(store.password(forHardwareID: "020000123456"))
        // Removing what is not there is the outcome the caller asked for.
        XCTAssertNoThrow(try store.remove(forHardwareID: "020000123456"))
    }

    func testStoreKeepsPanelsApart() throws {
        let store = InMemoryOTAPasswordStore()
        try store.store("first", forHardwareID: "020000111111")
        try store.store("second", forHardwareID: "020000222222")

        XCTAssertEqual(store.password(forHardwareID: "020000111111"), "first")
        XCTAssertEqual(store.password(forHardwareID: "020000222222"), "second")
        try store.remove(forHardwareID: "020000111111")
        XCTAssertEqual(store.password(forHardwareID: "020000222222"), "second")
    }

    /// THE REASON THE KEY IS THE HARDWARE ID. A rename changes the Bonjour
    /// service name and the display name; the EINF device ID does not move. Keyed
    /// on the name, the password would be lost the first time anyone renamed a
    /// panel, and the next update would silently ask for it again.
    func testPasswordSurvivesARename() throws {
        let store = InMemoryOTAPasswordStore()
        var panel = Self.panel(serviceName: "espdisplay", hardwareID: "020000123456")
        let manager = Self.manager([panel], store: store)
        _ = manager.setRememberedOTAPassword("a-real-password", for: "020000123456")

        // The same board comes back under a new service name, as it does after a
        // USB rename.
        panel.serviceName = "espdisplay-9050"
        panel.displayName = "espdisplay-9050"
        let renamed = Self.manager([panel], store: store)

        XCTAssertEqual(
            renamed.rememberedOTAPassword(for: "020000123456"), "a-real-password",
            "the password is filed under the hardware ID, not the service name")
    }

    /// The keychain's own account key, asserted at the level the app controls it:
    /// the manager looks a password up by the hardware ID it was given and by
    /// nothing else, so a panel that reports a different ID gets no password.
    func testAPanelWithADifferentHardwareIDGetsNoPassword() {
        let store = InMemoryOTAPasswordStore(["020000123456": "a-real-password"])
        let manager = Self.manager(
            [Self.panel(serviceName: "espdisplay", hardwareID: "0200009999FF")],
            store: store)

        XCTAssertNil(manager.rememberedOTAPassword(for: "0200009999FF"))
        XCTAssertEqual(
            manager.rememberedOTAPassword(for: "020000123456"), "a-real-password")
    }

    /// WiFi and OTA passwords now share one item under the permanent app
    /// identifier. The hardware ID remains only the OTA map key inside it.
    func testKeychainCredentialRecordUsesTheNewAppIdentity() {
        XCTAssertEqual(
            KeychainOTAPasswordStore.service,
            AppIdentity.credentialsService)
        XCTAssertEqual(KeychainOTAPasswordStore.account, "credentials-v1")
    }

    func testUntickingRememberForgetsTheStoredPassword() {
        let store = InMemoryOTAPasswordStore(["020000123456": "a-real-password"])
        let manager = Self.manager(
            [Self.panel(serviceName: "espdisplay", hardwareID: "020000123456")],
            store: store)

        XCTAssertNil(manager.setRememberedOTAPassword(nil, for: "020000123456"))
        XCTAssertNil(store.password(forHardwareID: "020000123456"))
    }

    /// A store that will not write is reported rather than swallowed, and the
    /// message is the store's own.
    func testAStoreThatRefusesIsReported() {
        let store = InMemoryOTAPasswordStore()
        store.writesFail = true
        let manager = Self.manager(
            [Self.panel(serviceName: "espdisplay", hardwareID: "020000123456")],
            store: store)

        let failure = manager.setRememberedOTAPassword("a-real-password", for: "020000123456")
        XCTAssertNotNil(failure)
        XCTAssertTrue(failure?.contains("Keychain") == true, "got: \(failure ?? "nil")")
    }

    // MARK: - setting/clearing the password over USB
    //
    // The serial round trip itself needs hardware and is verified manually
    // against a board; what is tested here is what happens on either side of
    // it: an invalid password never reaches the serial layer at all, and a
    // successful set/clear keeps the Keychain copy in sync with what was
    // just sent. `WifiConfigUI.setOTAPassword`/`clearOTAPassword` fail with
    // "No board found" in this environment (no USB device is attached to a
    // test run), which is itself useful signal - it proves validation ran
    // and failed the way an unreachable panel fails, not the way a rejected
    // password fails.

    /// An invalid password is refused before any serial command is built, so
    /// a typo costs nothing and never restarts a panel that was never going
    /// to accept it.
    func testSetOTAPasswordRefusesAnInvalidPasswordBeforeAnySerialWrite() {
        let manager = Self.manager(
            [Self.panel(serviceName: "espdisplay", hardwareID: "020000123456")])
        manager.register(Self.session(name: "espdisplay"))

        manager.setOTAPassword("short", remember: true, for: "espdisplay")

        XCTAssertEqual(manager.operationOutcome?.kind, .failure)
        XCTAssertEqual(manager.operationOutcome?.title, "Invalid OTA password")
        XCTAssertTrue(
            manager.operationOutcome?.message.contains("at least 8 bytes") == true,
            "got: \(manager.operationOutcome?.message ?? "nil")")
        // Nothing was remembered for a password that was never sent.
        XCTAssertNil(manager.rememberedOTAPassword(for: "020000123456"))
    }

    /// A valid password reaches the serial layer - which fails here for lack
    /// of hardware, not for lack of validity - and the failure is reported
    /// through the same outcome alert as every other USB action, not through
    /// the "Invalid OTA password" title that a rejected password gets.
    func testSetOTAPasswordWithAValidPasswordReachesTheSerialLayer() {
        let manager = Self.manager(
            [Self.panel(serviceName: "espdisplay", hardwareID: "020000123456")])
        manager.register(Self.session(name: "espdisplay"))

        manager.setOTAPassword("a-real-password", remember: true, for: "espdisplay")

        XCTAssertEqual(manager.operationOutcome?.kind, .failure)
        XCTAssertNotEqual(manager.operationOutcome?.title, "Invalid OTA password")
        // No USB device answered, so nothing was actually set - and nothing
        // should have been remembered for a password that never reached the
        // panel.
        XCTAssertNil(manager.rememberedOTAPassword(for: "020000123456"))
    }

    /// A panel not known to the manager is a no-op rather than a crash - the
    /// same defensive stance `rename`/`clearOTAPassword` take for an
    /// unrecognised service name.
    func testSetAndClearOTAPasswordIgnoreAnUnknownPanel() {
        let manager = Self.manager()
        manager.setOTAPassword("a-real-password", remember: true, for: "ghost")
        manager.clearOTAPassword(for: "ghost")
        XCTAssertNil(manager.operationOutcome)
    }

    // MARK: - readiness
    //
    // Which panels are offered an update at all, and the wording of the refusal,
    // are in PanelManagerTests with the rest of the capability gating.

    func testReadinessGathersEverythingAPushNeeds() throws {
        let manager = Self.manager([
            Self.panel(
                serviceName: "espdisplay",
                hardwareID: "020000123456",
                capabilities: .ota),
        ])
        let session = Self.session(name: "espdisplay")
        manager.register(session)
        manager.noteDiscovery([Self.device("espdisplay", chip: "esp32c6")])
        manager.update(
            .info(try Self.info(
                name: "espdisplay", deviceID: [2, 0, 0, 0x12, 0x34, 0x56],
                capabilities: .ota, firmware: "1.1.0")),
            for: "espdisplay")

        // No socket has been opened - `run()` is never called here - so the
        // address is not resolved, and the readiness check says so instead of
        // guessing.
        guard case .notReady(let reason) =
            manager.firmwareUpdateReadiness("espdisplay")
        else { return XCTFail("an unresolved address cannot be ready") }
        XCTAssertTrue(reason.contains("address"), "got: \(reason)")
        XCTAssertNil(manager.beginFirmwareUpdate("espdisplay"))
        // And the refusal reaches the user through the same alert as every other
        // device action rather than being dropped.
        XCTAssertEqual(manager.operationOutcome?.kind, .failure)
    }

    /// The two facts a push needs beyond a reachable panel, and the order the
    /// readiness check asks for them in.
    ///
    /// Both of these are defensive: a panel that advertises capabilities has
    /// reported an EINF, and an EINF carries the device ID and the firmware
    /// version in the same packet, so neither can be missing on a panel that got
    /// this far in practice. They are still checked, because the update flow needs
    /// a key to file the password under and a version to compare a bundle
    /// against, and "cannot" is a better answer than a blank. What the test pins
    /// is the contract of the function rather than a route through the UI - the
    /// same stance FEAT-003 took about `discovery_seconds(0)`.
    func testReadinessNeedsAHardwareIDAndAVersion() {
        var noID = Self.panel(
            serviceName: "espdisplay", hardwareID: "020000123456", capabilities: .ota)
        noID.hardwareID = nil
        let withoutID = Self.manager([noID])
        withoutID.register(Self.session(name: "espdisplay"))
        guard case .notReady(let idReason) =
            withoutID.firmwareUpdateReadiness("espdisplay")
        else { return XCTFail("no hardware ID means nowhere to keep the password") }
        XCTAssertEqual(idReason, "Connect this device by USB so it can be identified.")

        var noVersion = Self.panel(
            serviceName: "espdisplay", hardwareID: "020000123456", capabilities: .ota)
        noVersion.firmwareVersion = nil
        let withoutVersion = Self.manager([noVersion])
        withoutVersion.register(Self.session(name: "espdisplay"))
        guard case .notReady(let versionReason) =
            withoutVersion.firmwareUpdateReadiness("espdisplay")
        else { return XCTFail("no version means nothing to compare against") }
        XCTAssertTrue(versionReason.contains("firmware version"), "got: \(versionReason)")
        XCTAssertNotEqual(idReason, versionReason, "two facts, two answers")
    }

    /// THE STALE ADDRESS HAZARD. `PanelSnapshot.address` is persisted, so a panel
    /// record loaded from disk carries whatever IP it had last time. An update is
    /// sent to an address directly rather than through the streaming socket, so
    /// taking that one would mean pushing two megabytes of firmware at whatever
    /// now holds it. The readiness check reads the LIVE session's resolved address
    /// and nothing else, which is why a panel with a remembered address but no
    /// resolved socket is still not ready.
    func testARememberedAddressIsNotGoodEnough() throws {
        var panel = Self.panel(
            serviceName: "espdisplay", hardwareID: "020000123456", capabilities: .ota)
        panel.address = "192.168.1.120"
        let manager = Self.manager([panel])
        manager.register(Self.session(name: "espdisplay"))

        XCTAssertEqual(manager.panels.first?.address, "192.168.1.120")
        guard case .notReady(let reason) =
            manager.firmwareUpdateReadiness("espdisplay")
        else {
            return XCTFail("a persisted address must not stand in for a resolved one")
        }
        XCTAssertTrue(reason.contains("address"), "got: \(reason)")
    }

    /// A panel with no CAP_OTA is refused with the actionable reason, through the
    /// readiness check as well as through the button's disabled state, so the two
    /// cannot disagree.
    func testReadinessRefusesAPanelWithoutOTA() throws {
        let manager = Self.manager([
            Self.panel(
                serviceName: "espdisplay",
                hardwareID: "020000123456",
                capabilities: .restart),
        ])
        manager.register(Self.session(name: "espdisplay"))
        manager.update(
            .info(try Self.info(
                name: "espdisplay", deviceID: [2, 0, 0, 0x12, 0x34, 0x56],
                capabilities: .restart)),
            for: "espdisplay")

        guard case .notReady(let reason) =
            manager.firmwareUpdateReadiness("espdisplay")
        else { return XCTFail("a panel without CAP_OTA is not ready") }
        XCTAssertEqual(
            reason,
            "Wireless updating needs WiFi and an active OTA password. "
                + "Connect over USB to set one.")
    }

    func testReadinessCarriesDiscoveryTargetWithoutPersistingIt() throws {
        var panel = Self.panel(
            serviceName: "espdisplay",
            hardwareID: "020000123456",
            capabilities: .restart)
        panel.chip = "esp32s3"
        panel.target = "s3-185"
        panel.usbHardwareID = "020000123456"
        let manager = PanelManager(
            previewPanels: [panel],
            savedNetworkNames: [],
            usbSerialPorts: ["/dev/cu.usbmodem-1"])
        let identity = WifiConfigUI.usbIdentity(from:
            "CFGINFO ssid64= name64=ZXNwZGlzcGxheQ== id=020000123456 "
                + "connected=0 ip=0.0.0.0 rssi=0 flip=0 rot=0 auto=0 "
                + "effective=0 motion=1 bl=high pwr=on board=st77916 "
                + "profile=st77916 target=s3-185 chip=esp32s3 partition=8MB "
                + "bat=-1 ota=off ssid= bllevel=128 fw=1.5.0")
        manager.noteUSBIdentity(
            path: "/dev/cu.usbmodem-1",
            identity: identity,
            generation: manager.usbPathGeneration("/dev/cu.usbmodem-1"))

        guard case .ready(let target) = manager.firmwareUpdateReadiness("espdisplay")
        else { return XCTFail("the identity-matched USB target should be ready") }
        XCTAssertEqual(target.chip, "esp32s3")
        XCTAssertEqual(target.target, "s3-185")
        XCTAssertEqual(target.usbDevice?.target, "s3-185")
    }

    func testColdUSBReadinessWithIncompleteMetadataReadsTheBoardInDownloadMode() {
        var panel = Self.panel(
            serviceName: "espdisplay",
            hardwareID: "020000123456",
            capabilities: .restart)
        panel.firmwareVersion = nil
        panel.usbHardwareID = "020000123456"
        let path = "/dev/cu.usbmodem-1"
        let manager = PanelManager(
            previewPanels: [panel],
            savedNetworkNames: [],
            usbSerialPorts: [path])
        let incomplete = WifiConfigUI.usbIdentity(from:
            "CFGINFO name64=ZXNwZGlzcGxheQ== id=020000123456 "
                + "rot=0 pwr=on board=st77916 target=s3-185 chip=esp32s3 "
                + "fw=1.5.0")
        manager.noteUSBIdentity(
            path: path, identity: incomplete,
            generation: manager.usbPathGeneration(path))

        // Missing partition evidence no longer leaves the board unflashable:
        // it is read in download mode before the write, and what it did say
        // still names its family.
        guard case .ready(let target) = manager.firmwareUpdateReadiness("espdisplay")
        else { return XCTFail("an incompletely identified board must stay updatable") }
        XCTAssertTrue(target.usbIdentityFromEsptool)
        XCTAssertEqual(target.usbDevice?.path, path)
        XCTAssertEqual(target.target, "s3-185")
        XCTAssertEqual(target.profile, "st77916")
    }

    func testColdUSBReadinessAllowsVersionBootstrapWithCompleteMetadata() {
        var panel = Self.panel(
            serviceName: "espdisplay",
            hardwareID: "020000123456",
            capabilities: .restart)
        panel.firmwareVersion = nil
        panel.usbHardwareID = "020000123456"
        let path = "/dev/cu.usbmodem-1"
        let manager = PanelManager(
            previewPanels: [panel],
            savedNetworkNames: [],
            usbSerialPorts: [path])
        let identity = WifiConfigUI.usbIdentity(from:
            "CFGINFO name64=ZXNwZGlzcGxheQ== id=020000123456 "
                + "rot=0 pwr=on board=st77916 profile=st77916 "
                + "target=s3-185 chip=esp32s3 partition=8MB")
        manager.noteUSBIdentity(
            path: path, identity: identity,
            generation: manager.usbPathGeneration(path))

        XCTAssertTrue(
            manager.canPerform(.firmwareUpdate, for: "espdisplay"),
            "complete verified USB metadata is enough to bootstrap current firmware")
        guard case .ready(let target) =
            manager.firmwareUpdateReadiness("espdisplay")
        else {
            return XCTFail(
                "verified USB must permit installing firmware that adds version reporting")
        }
        XCTAssertEqual(target.transports, [.usb])
        XCTAssertNil(target.firmwareVersion)
        XCTAssertNil(target.address)
    }

    // MARK: - a self-identifying USB board is flashable on its own terms

    /// The board that provoked this rule: attached over USB, saying everything
    /// about itself, and previously unflashable because nothing had completed a
    /// CFGSHOW status probe for that path, so `verifiedUSBDevice(for:)` was nil
    /// and the control went grey. A bootloader write does not need the live
    /// runtime status a runtime control needs - the identity is read again over
    /// serial and independently out of esptool before anything is written - so
    /// the device's own report is enough to offer the update.
    func testEnumeratedUSBDeviceWithFullSelfReportIsOffered() {
        var panel = Self.panel(
            serviceName: "espdisplay",
            hardwareID: "a4cb8fdb3c24",
            capabilities: .restart)
        panel.firmwareVersion = nil
        let path = "/dev/cu.usbmodem-1"
        let manager = PanelManager(
            previewPanels: [panel],
            savedNetworkNames: [],
            usbSerialPorts: [path])
        // No serialStatus and no verifiedGeneration: enumerated and identified,
        // never status-probed. This is what the setup sheet's inspection leaves
        // behind, and what the user's attached 1.85 looked like.
        manager.noteUSBIdentity(
            path: path,
            name: "espdisplay",
            hardwareID: "a4cb8fdb3c24",
            target: "s3",
            board: "st77916",
            chip: "esp32s3",
            partition: "universal-8m-doom-saves-ota")
        XCTAssertNil(
            manager.verifiedUSBDevice(for: "espdisplay"),
            "the old rule's precondition must still be absent, or this proves nothing")

        XCTAssertNil(manager.firmwareUpdateUnavailableReason("espdisplay"))
        guard case .ready(let target) =
            manager.firmwareUpdateReadiness("espdisplay")
        else { return XCTFail("a fully self-identified USB board must be flashable") }
        XCTAssertEqual(target.transports, [.usb])
        XCTAssertEqual(target.hardwareID, "a4cb8fdb3c24")
        XCTAssertEqual(target.usbDevice?.path, path)
        XCTAssertEqual(target.usbPathGeneration, manager.usbPathGeneration(path))
        XCTAssertFalse(
            target.usbAllowsLegacyIdentity,
            "esptool's MAC must still be required to equal the reported ID")
        XCTAssertTrue(
            manager.canPerform(.firmwareUpdate, for: "espdisplay"),
            "the button gate and the readiness rule must agree")
    }

    /// The version the device reports is what the plan is labelled against, so
    /// upgrade, reinstall and downgrade stay meaningful for a USB-only board
    /// whose record never learned a version from discovery.
    func testUSBOnlyReadinessLabelsAgainstTheVersionTheDeviceReports() throws {
        var panel = Self.panel(
            serviceName: "espdisplay",
            hardwareID: "a4cb8fdb3c24",
            capabilities: .restart)
        panel.firmwareVersion = nil
        let path = "/dev/cu.usbmodem-1"
        let manager = PanelManager(
            previewPanels: [panel],
            savedNetworkNames: [],
            usbSerialPorts: [path])
        let identity = WifiConfigUI.usbIdentity(from:
            "CFGINFO name64=ZXNwZGlzcGxheQ== id=a4cb8fdb3c24 rot=0 pwr=on "
                + "board=st77916 profile=st77916 target=s3 chip=esp32s3 "
                + "partition=universal-8m-doom-saves-ota fw=1.5.0")
        manager.noteUSBIdentity(
            path: path, identity: identity,
            generation: manager.usbPathGeneration(path))

        guard case .ready(let target) =
            manager.firmwareUpdateReadiness("espdisplay")
        else { return XCTFail("a self-identified USB board must be flashable") }
        // The device said fw=1.5.0 and nothing else did, so this is the number
        // every revision in the sheet is compared against.
        XCTAssertEqual(target.firmwareVersion, "1.5.0")
        let installed = try XCTUnwrap(target.firmwareVersion)
        XCTAssertEqual(FirmwareVersion.compare("1.6.0", to: installed), .newer)
        XCTAssertEqual(FirmwareVersion.compare("1.5.0", to: installed), .same)
        XCTAssertEqual(FirmwareVersion.compare("1.4.0", to: installed), .older)
    }

    /// The safety half of the same rule, since a board on USB must never be left
    /// unflashable: a device that does not say all of what it is is still
    /// offered, and the write reads it in download mode and proves its MAC
    /// with esptool before anything is written.
    func testIncompletelyIdentifiedUSBDeviceIsUpdatedFromDownloadMode() {
        var panel = Self.panel(
            serviceName: "espdisplay",
            hardwareID: "a4cb8fdb3c24",
            capabilities: .restart)
        panel.firmwareVersion = nil
        let path = "/dev/cu.usbmodem-1"
        let manager = PanelManager(
            previewPanels: [panel],
            savedNetworkNames: [],
            usbSerialPorts: [path])
        // Everything but the partition, which is what the pre-write check
        // compares esptool's flash layout against.
        manager.noteUSBIdentity(
            path: path,
            name: "espdisplay",
            hardwareID: "a4cb8fdb3c24",
            target: "s3",
            board: "st77916",
            chip: "esp32s3")

        // Offered over USB all the same: the write reads the board in
        // download mode, and esptool's MAC must be this board's.
        XCTAssertNil(manager.firmwareUpdateUnavailableReason("espdisplay"))
        let target = manager.beginFirmwareUpdate("espdisplay")
        XCTAssertEqual(target?.usbIdentityFromEsptool, true)
        XCTAssertEqual(target?.usbDevice?.path, path)
        XCTAssertEqual(target?.target, "s3")
        XCTAssertNil(manager.operationOutcome)
        XCTAssertTrue(manager.canPerform(.firmwareUpdate, for: "espdisplay"))
    }

    /// A board with no identity of its own is never a write target, however
    /// complete the rest of its report is: there would be nothing for esptool's
    /// MAC to be checked against.
    func testUSBDeviceWithoutAHardwareIDIsRefused() {
        var panel = Self.panel(
            serviceName: "espdisplay",
            hardwareID: "a4cb8fdb3c24",
            capabilities: .restart)
        panel.firmwareVersion = nil
        let manager = PanelManager(
            previewPanels: [panel],
            savedNetworkNames: [],
            usbSerialPorts: ["/dev/cu.usbmodem-1"])
        manager.noteUSBIdentity(
            path: "/dev/cu.usbmodem-1",
            name: "espdisplay",
            hardwareID: nil,
            target: "s3",
            board: "st77916",
            chip: "esp32s3",
            partition: "universal-8m-doom-saves-ota")

        // Not even a candidate: it cannot be tied to this record, and it could
        // not be offered on its own terms either.
        XCTAssertNil(manager.usbUpdateDevice(for: "espdisplay"))
        XCTAssertNil(manager.usbFlashDevice(for: "espdisplay"))
        XCTAssertNotNil(
            manager.firmwareUpdateUnavailableReason("espdisplay"),
            "and the refusal is still a sentence, not a grey button")
    }

    /// Two boards answering to one identity is ambiguity, not a target.
    func testTwoUSBDevicesClaimingOneIdentityAreRefused() {
        var panel = Self.panel(
            serviceName: "espdisplay",
            hardwareID: "a4cb8fdb3c24",
            capabilities: .restart)
        panel.firmwareVersion = nil
        let manager = PanelManager(
            previewPanels: [panel],
            savedNetworkNames: [],
            usbSerialPorts: ["/dev/cu.usbmodem-1", "/dev/cu.usbmodem-2"])
        for path in ["/dev/cu.usbmodem-1", "/dev/cu.usbmodem-2"] {
            manager.noteUSBIdentity(
                path: path,
                name: "espdisplay",
                hardwareID: "a4cb8fdb3c24",
                target: "s3",
                board: "st77916",
                chip: "esp32s3",
                partition: "universal-8m-doom-saves-ota")
        }

        XCTAssertNil(manager.usbUpdateDevice(for: "espdisplay"))
        guard case .notReady = manager.firmwareUpdateReadiness("espdisplay")
        else { return XCTFail("two boards claiming one identity is not a target") }
    }

    func testPhysicalBoardProfilesMatchOnlyTheirExactTargets() {
        XCTAssertTrue(PanelManager.physicalBoard("st7789", isCompatibleWith: "c6"))
        XCTAssertTrue(PanelManager.physicalBoard("jd9853", isCompatibleWith: "c6"))
        XCTAssertTrue(PanelManager.physicalBoard("gc9107", isCompatibleWith: "s3-085"))
        XCTAssertTrue(
            PanelManager.physicalBoard("st7789-154", isCompatibleWith: "s3-154"))
        XCTAssertTrue(PanelManager.physicalBoard("co5300", isCompatibleWith: "s3-175"))
        XCTAssertTrue(PanelManager.physicalBoard("st77916", isCompatibleWith: "s3-185"))
        XCTAssertTrue(
            PanelManager.physicalBoard("st7703-4b", isCompatibleWith: "p4-4b"))

        // Each same-chip/profile mapping belongs only to its exact target.
        XCTAssertFalse(PanelManager.physicalBoard("gc9107", isCompatibleWith: "s3-154"))
        XCTAssertFalse(PanelManager.physicalBoard("gc9107", isCompatibleWith: "s3-175"))
        XCTAssertFalse(PanelManager.physicalBoard("gc9107", isCompatibleWith: "s3-185"))
        XCTAssertFalse(PanelManager.physicalBoard("st7789-154", isCompatibleWith: "c6"))
        XCTAssertFalse(PanelManager.physicalBoard("st7789-154", isCompatibleWith: "s3-085"))
        XCTAssertFalse(PanelManager.physicalBoard("st7789-154", isCompatibleWith: "s3-175"))
        XCTAssertFalse(PanelManager.physicalBoard("st7789-154", isCompatibleWith: "s3-185"))
        XCTAssertFalse(PanelManager.physicalBoard("co5300", isCompatibleWith: "s3-085"))
        XCTAssertFalse(PanelManager.physicalBoard("st77916", isCompatibleWith: "s3-085"))
        XCTAssertFalse(PanelManager.physicalBoard("co5300", isCompatibleWith: "s3-185"))
        XCTAssertFalse(PanelManager.physicalBoard("st77916", isCompatibleWith: "s3-175"))
        XCTAssertFalse(PanelManager.physicalBoard("st77916", isCompatibleWith: "esp32s3"))
        XCTAssertFalse(PanelManager.physicalBoard("st7703-4b", isCompatibleWith: "s3-185"))
        XCTAssertFalse(PanelManager.physicalBoard("st7703-4b", isCompatibleWith: "esp32p4"))
        XCTAssertFalse(PanelManager.physicalBoard("st77916", isCompatibleWith: "p4-4b"))
        XCTAssertFalse(PanelManager.physicalBoard("future", isCompatibleWith: "s3-185"))
    }

    func testUSBPartitionCompatibilityTreatsAnyMismatchAsAFullFlashMigration() {
        XCTAssertEqual(
            PanelManager.usbPartitionCompatibility(
                reported: "universal-8m-doom-saves-ota",
                required: "universal-8m-doom-saves-ota"),
            .exact)
        XCTAssertEqual(
            PanelManager.usbPartitionCompatibility(
                reported: "universal-8m-ota",
                required: "universal-8m-doom-saves-ota"),
            .fullFlashMigration(
                from: "universal-8m-ota", to: "universal-8m-doom-saves-ota"))
        XCTAssertEqual(
            PanelManager.usbPartitionCompatibility(
                reported: "universal-8m-doom-saves-ota",
                required: "universal-8m-ota"),
            .fullFlashMigration(
                from: "universal-8m-doom-saves-ota", to: "universal-8m-ota"))
        // The layouts before game_saves are migrated the same way.
        XCTAssertEqual(
            PanelManager.usbPartitionCompatibility(
                reported: "universal-8m-doom-ota",
                required: "universal-8m-doom-saves-ota"),
            .fullFlashMigration(
                from: "universal-8m-doom-ota", to: "universal-8m-doom-saves-ota"))
        XCTAssertEqual(
            PanelManager.usbPartitionCompatibility(
                reported: "p4-32m-ota", required: "p4-32m-saves-ota"),
            .fullFlashMigration(
                from: "p4-32m-ota", to: "p4-32m-saves-ota"))
    }

    /// A WiFi update writes only an app slot, so a bundle for another layout is
    /// refused over WiFi with a sentence that sends the user to USB.
    func testWiFiUpdateAcrossAPartitionLayoutChangeIsRefusedTowardUSB() throws {
        let plan = try XCTUnwrap(FirmwareUpdatePlan.wifiPartitionChange(
            reported: "universal-8m-doom-ota", required: "universal-8m-doom-saves-ota"))
        XCTAssertFalse(plan.canPush)
        XCTAssertEqual(plan.action, .blocked)
        XCTAssertEqual(plan.headline, "Update over USB: the partition layout changes")
        XCTAssertEqual(
            plan.detail,
            "This device uses partition layout universal-8m-doom-ota, and this "
                + "firmware needs universal-8m-doom-saves-ota. A WiFi update cannot "
                + "rewrite the partition table, so connect the device over USB and "
                + "update it there; that writes the new table and firmware together "
                + "without erasing saved settings.")
        XCTAssertEqual(
            FirmwareUpdatePlan.wifiPartitionChange(
                reported: "p4-32m-ota", required: "p4-32m-saves-ota")?.canPush,
            false)
        XCTAssertNil(FirmwareUpdatePlan.wifiPartitionChange(
            reported: "p4-32m-saves-ota", required: "p4-32m-saves-ota"))
        XCTAssertNil(FirmwareUpdatePlan.wifiPartitionChange(
            reported: nil, required: "p4-32m-saves-ota"))
        XCTAssertNil(FirmwareUpdatePlan.wifiPartitionChange(
            reported: "p4-32m-ota", required: nil))
    }

    func testUSBPartitionMigrationWarningNamesBothSchemesAndTheTableRewrite() {
        let notice = USBPartitionMigrationNotice(
            from: "universal-8m-ota",
            to: "universal-8m-doom-saves-ota")

        XCTAssertEqual(
            notice.planDetail,
            "This USB flash will rewrite the partition table from "
                + "universal-8m-ota to universal-8m-doom-saves-ota. It writes the "
                + "bootloader, partition table, boot_app0 and app together "
                + "without erasing saved settings.")
        XCTAssertEqual(
            notice.confirmationMessage,
            "This USB flash rewrites the partition table from universal-8m-ota "
                + "to universal-8m-doom-saves-ota. The bootloader, partition table, "
                + "boot_app0 and app will be written together after the board's "
                + "hardware ID, chip and MAC are re-verified. No whole-chip erase "
                + "is performed, so saved WiFi, name, settings and OTA password "
                + "remain.")
    }

    /// A USB downgrade to a table from before game_saves says the saves go.
    func testUSBMigrationBackToAPreGameSavesLayoutWarnsSavedGamesAreLost() {
        for (from, to) in [
            ("universal-8m-doom-saves-ota", "universal-8m-doom-ota"),
            ("p4-32m-saves-ota", "p4-32m-ota"),
        ] {
            let notice = USBPartitionMigrationNotice(from: from, to: to)
            XCTAssertTrue(notice.losesSavedGames, to)
            let note = "Saved games are lost: \(to) has no game_saves partition."
            XCTAssertTrue(notice.planDetail.hasSuffix(note), notice.planDetail)
            XCTAssertTrue(notice.confirmationMessage.hasSuffix(note))
        }
        XCTAssertFalse(USBPartitionMigrationNotice(
            from: "universal-8m-doom-ota", to: "universal-8m-doom-saves-ota"
        ).losesSavedGames)
    }

    func testUSBCompatibilityIdentityNamesTheExactFailedField() {
        let profiles = ["co5300", "st77916"]
        let requiredPartition = "universal-8m-doom-saves-ota"
        func issue(
            chip: String? = "esp32s3",
            profile: String? = "st77916",
            partition: String? = "universal-8m-doom-saves-ota",
            required: String? = requiredPartition
        ) -> PanelManager.USBCompatibilityIdentityIssue? {
            PanelManager.usbCompatibilityIdentityIssue(
                reportedChip: chip,
                reportedProfile: profile,
                reportedPartition: partition,
                expectedChip: "esp32s3",
                acceptedProfiles: profiles,
                requiredPartition: required)
        }

        XCTAssertNil(issue())
        XCTAssertEqual(issue(chip: nil), .missingChip(expected: "esp32s3"))
        XCTAssertEqual(
            issue(chip: "esp32c6"),
            .chipMismatch(reported: "esp32c6", expected: "esp32s3"))
        XCTAssertEqual(issue(profile: nil), .missingProfile(accepted: profiles))
        XCTAssertEqual(
            issue(profile: "gc9107"),
            .profileMismatch(reported: "gc9107", accepted: profiles))
        XCTAssertEqual(issue(partition: nil), .missingPartition)
        XCTAssertEqual(issue(required: nil), .bundlePartitionMissing)
        XCTAssertNil(
            PanelManager.usbCompatibilityIdentityIssue(
                reportedChip: nil,
                reportedProfile: nil,
                reportedPartition: nil,
                expectedChip: "esp32s3",
                acceptedProfiles: [],
                requiredPartition: nil),
            "legacy images without profile metadata keep their existing path")
    }

    func testReleaseNotesPresentationCopyAndOrdering() throws {
        let fixtureURL = URL(fileURLWithPath: #filePath)
            .deletingLastPathComponent()
            .deletingLastPathComponent()
            .appendingPathComponent("SenderProtocolTests", isDirectory: true)
            .appendingPathComponent("Fixtures", isDirectory: true)
            .appendingPathComponent("release-notes-from-espdisp-v3.espdispfw")
        let fixture = try FirmwareBundle.read(Data(contentsOf: fixtureURL))
        let fixturePresentation = FirmwareReleaseNotesPresentation.make(
            version: fixture.firmwareVersion, items: fixture.releaseNotes)
        XCTAssertEqual(
            fixturePresentation,
            .available(
                version: "1.4.2",
                items: ["Added generic fixture metadata.", "Fixed generic fixture ordering."]))
        XCTAssertEqual(
            fixturePresentation.accessibilityLabel,
            "Release notes for 1.4.2. Added generic fixture metadata. Fixed generic fixture ordering.")
        let fixturePlan = FirmwareUpdatePlan.make(
            fixture.availability(forTarget: "c6", chip: "esp32c6", panelVersion: "1.4.1"),
            chipConfirmed: true)
        XCTAssertEqual(fixturePlan.action, .update)
        XCTAssertTrue(fixturePlan.canPush, "release notes do not alter update eligibility")

        let available = FirmwareReleaseNotesPresentation.make(
            version: "1.4.2", items: ["Added first item.", "Fixed second item."])
        XCTAssertEqual(
            available,
            .available(version: "1.4.2", items: ["Added first item.", "Fixed second item."]))
        XCTAssertEqual(
            available.accessibilityLabel,
            "Release notes for 1.4.2. Added first item. Fixed second item.")
        XCTAssertNil(available.fallbackText)

        let literal = FirmwareReleaseNotesPresentation.make(
            version: "1.4.2", items: ["Added <literal> text."])
        XCTAssertEqual(literal, .available(version: "1.4.2", items: ["Added <literal> text."]))

        let unavailable = FirmwareReleaseNotesPresentation.make(version: "1.4.2", items: nil)
        XCTAssertEqual(unavailable, .unavailable)
        XCTAssertEqual(
            unavailable.fallbackText,
            "Release notes are unavailable in this older firmware bundle.")
        XCTAssertEqual(
            unavailable.accessibilityLabel,
            "Release notes unavailable. This older firmware bundle does not include release notes.")

        let empty = FirmwareReleaseNotesPresentation.make(version: "1.4.2", items: [])
        XCTAssertEqual(empty, .empty)
        XCTAssertEqual(empty.fallbackText, "No release notes were included in this firmware bundle.")
        XCTAssertEqual(
            empty.accessibilityLabel,
            "Release notes unavailable. No release notes were included in this firmware bundle.")
    }

    // MARK: - what a bundle means for a panel

    /// The ordinary case, and the one sentence that has to be right: the version
    /// the panel is on and the version it would go to.
    func testNewerBundleOffersAnUpgrade() throws {
        let plan = try Self.plan(bundleVersion: "1.3.0", panelVersion: "1.2.0")

        XCTAssertEqual(plan.action, .update)
        XCTAssertEqual(plan.verb, "Upgrade")
        XCTAssertTrue(plan.canPush)
        XCTAssertFalse(plan.isCautionary)
        XCTAssertTrue(plan.headline.hasPrefix("Upgrade to"), "got: \(plan.headline)")
        XCTAssertTrue(plan.headline.contains("1.3.0"), "got: \(plan.headline)")
        XCTAssertTrue(plan.detail.contains("1.2.0"), "got: \(plan.detail)")
    }

    func testSameVersionIsAReinstallNotAnUpdate() throws {
        let plan = try Self.plan(bundleVersion: "1.2.0", panelVersion: "1.2.0")

        XCTAssertEqual(plan.action, .reinstall)
        XCTAssertEqual(plan.verb, "Reinstall")
        XCTAssertTrue(plan.canPush, "reinstalling is a legitimate recovery move")
    }

    func testUnknownRunningVersionOffersCautionaryUSBInstall() throws {
        let bundle = try Self.bundle(version: "1.5.0", chips: ["esp32c6"])
        let compatibility = bundle.availability(
            forTarget: "c6",
            chip: "esp32c6",
            panelVersion: bundle.firmwareVersion)
        let plan = FirmwareUpdatePlan.makeForUnknownPanelVersion(
            compatibility,
            bundleVersion: bundle.firmwareVersion,
            chipConfirmed: true)

        XCTAssertEqual(plan.action, .uncertain)
        XCTAssertEqual(plan.verb, "Push")
        XCTAssertTrue(plan.canPush)
        XCTAssertTrue(plan.isCautionary)
        XCTAssertEqual(plan.headline, "Running version not reported")
        XCTAssertTrue(
            plan.detail.contains("does not report its version over USB"),
            "got: \(plan.detail)")
    }

    func testUnknownRunningVersionDoesNotBypassTargetMismatch() throws {
        let bundle = try Self.bundle(version: "1.5.0", chips: ["esp32c6"])
        let compatibility = bundle.availability(
            forTarget: "s3-185",
            chip: "esp32s3",
            panelVersion: bundle.firmwareVersion)
        let plan = FirmwareUpdatePlan.makeForUnknownPanelVersion(
            compatibility,
            bundleVersion: bundle.firmwareVersion,
            chipConfirmed: false)

        XCTAssertEqual(plan.action, .blocked)
        XCTAssertFalse(plan.canPush)
        XCTAssertTrue(
            plan.headline.contains("Nothing in this bundle"),
            "got: \(plan.headline)")
    }

    /// The case a boolean would get wrong. An older bundle is offered, because
    /// going back after a bad release is a real thing to want, but it is never
    /// called an update and its confirmation is the cautionary one.
    func testOlderBundleIsADowngradeAndSaysSo() throws {
        let plan = try Self.plan(bundleVersion: "1.1.0", panelVersion: "1.2.0")

        XCTAssertEqual(plan.action, .downgrade)
        XCTAssertEqual(plan.verb, "Downgrade")
        XCTAssertTrue(plan.canPush)
        XCTAssertTrue(plan.isCautionary)
        XCTAssertTrue(plan.detail.contains("downgrade"), "got: \(plan.detail)")
        XCTAssertFalse(
            plan.headline.lowercased().contains("update"),
            "a downgrade must not be labelled an update; got: \(plan.headline)")
    }

    func testIncomparableVersionsSayTheyCannotBeCompared() throws {
        let plan = try Self.plan(bundleVersion: "nightly-42", panelVersion: "1.2.0")

        XCTAssertEqual(plan.action, .uncertain)
        XCTAssertEqual(plan.verb, "Push")
        XCTAssertTrue(plan.canPush)
        XCTAssertTrue(plan.isCautionary)
        XCTAssertTrue(plan.detail.contains("nightly-42"), "got: \(plan.detail)")
        XCTAssertTrue(plan.detail.contains("1.2.0"), "got: \(plan.detail)")
    }

    /// The only genuinely wrong file: the panel said what it is and this bundle
    /// has nothing for it. Refused, and the message names both sides.
    func testNoImageForThisChipIsBlocked() throws {
        let bundle = try Self.bundle(version: "1.3.0", chips: ["esp32s3"])
        let plan = FirmwareUpdatePlan.make(
            bundle.availability(forChip: "esp32c6", panelVersion: "1.2.0"),
            chipConfirmed: true)

        XCTAssertEqual(plan.action, .blocked)
        XCTAssertFalse(plan.canPush)
        XCTAssertTrue(plan.detail.contains("esp32c6"), "got: \(plan.detail)")
        XCTAssertTrue(plan.detail.contains("esp32s3"), "got: \(plan.detail)")
    }

    /// An unknown chip is missing information, not a contradiction. The push is
    /// offered once an image is chosen by hand, with the caveat attached - and
    /// nil and the firmware's "unknown" token behave the same way.
    func testUnknownChipAsksForAnImageRatherThanRefusing() throws {
        let bundle = try Self.bundle(version: "1.3.0", chips: ["esp32c6", "esp32s3"])

        for reported in [nil, ServiceMetadata.unknownChip, ""] as [String?] {
            let plan = FirmwareUpdatePlan.make(
                bundle.availability(forChip: reported, panelVersion: "1.2.0"),
                chipConfirmed: false)
            XCTAssertEqual(plan.action, .chooseImage, "for chip \(reported ?? "nil")")
            XCTAssertFalse(plan.canPush, "nothing to push until an image is chosen")
            XCTAssertTrue(plan.detail.contains("esp32c6"), "got: \(plan.detail)")
            XCTAssertTrue(plan.detail.contains("esp32s3"), "got: \(plan.detail)")
        }

        // Once the user picks one, it becomes an ordinary verdict plus a warning.
        let chosen = FirmwareUpdatePlan.make(
            bundle.availability(forChip: "esp32c6", panelVersion: "1.2.0"),
            chipConfirmed: false)
        XCTAssertEqual(chosen.action, .update)
        XCTAssertTrue(chosen.canPush)
        XCTAssertTrue(
            chosen.detail.contains("exact target"), "got: \(chosen.detail)")
        XCTAssertTrue(
            chosen.detail.contains("independently reported chip"),
            "the warning has to require both identities; got: \(chosen.detail)")
    }

    /// The caveat appears only when the chip was NOT confirmed. Without this, a
    /// panel that reported its chip perfectly well would be warned about a
    /// guess nobody made.
    func testTwoS3TargetsAreSelectedExactlyAndChipLookupIsAmbiguous() throws {
        let bundle = try Self.bundle(
            version: "1.3.0", chips: ["esp32s3", "esp32s3"])

        XCTAssertEqual(bundle.targets, ["s3-175", "s3-185"])
        XCTAssertNil(bundle.image(forChip: "esp32s3"))
        let small = bundle.availability(
            forTarget: "s3-175", chip: "esp32s3", panelVersion: "1.2.0")
        let round = bundle.availability(
            forTarget: "s3-185", chip: "esp32s3", panelVersion: "1.2.0")
        XCTAssertEqual(small.image?.targets, ["s3-175"])
        XCTAssertEqual(round.image?.targets, ["s3-185"])
        XCTAssertNotEqual(
            bundle.payload(forTarget: "s3-175"),
            bundle.payload(forTarget: "s3-185"))
    }

    func testS3WithoutExactTargetIsBlockedAndTargetChipMustAgree() throws {
        let bundle = try Self.bundle(
            version: "1.3.0", chips: ["esp32s3", "esp32s3"])
        let missing = FirmwareUpdatePlan.make(
            bundle.availability(
                forTarget: nil, chip: "esp32s3", panelVersion: "1.2.0"),
            chipConfirmed: false)
        XCTAssertEqual(missing.action, .chooseImage)
        XCTAssertFalse(missing.canPush)
        XCTAssertTrue(missing.detail.contains("different screens"))

        let mismatch = FirmwareUpdatePlan.make(
            bundle.availability(
                forTarget: "s3-185", chip: "esp32c6", panelVersion: "1.2.0"),
            chipConfirmed: false)
        XCTAssertEqual(mismatch.action, .blocked)
        XCTAssertTrue(mismatch.headline.contains("disagree"))
    }

    func testP4UpdateRequiresMatchingExactTargetAndChip() throws {
        let bundle = try Self.bundle(version: "1.5.0", chips: ["esp32p4"])
        let matching = FirmwareUpdatePlan.make(
            bundle.availability(
                forTarget: "p4-4b", chip: "esp32p4", panelVersion: "1.4.2"),
            chipConfirmed: true)
        XCTAssertEqual(matching.action, .update)
        XCTAssertTrue(matching.canPush)

        let noTarget = FirmwareUpdatePlan.make(
            bundle.availability(
                forTarget: nil, chip: "esp32p4", panelVersion: "1.4.2"),
            chipConfirmed: false)
        XCTAssertEqual(noTarget.action, .chooseImage)
        XCTAssertFalse(noTarget.canPush)

        let wrongChip = FirmwareUpdatePlan.make(
            bundle.availability(
                forTarget: "p4-4b", chip: "esp32s3", panelVersion: "1.4.2"),
            chipConfirmed: false)
        XCTAssertEqual(wrongChip.action, .blocked)
        XCTAssertFalse(wrongChip.canPush)
    }

    func testConfirmedChipCarriesNoCaveat() throws {
        let plan = try Self.plan(bundleVersion: "1.3.0", panelVersion: "1.2.0")

        XCTAssertFalse(plan.detail.contains("chosen by hand"), "got: \(plan.detail)")
        XCTAssertFalse(
            plan.detail.contains("did not report which chip"), "got: \(plan.detail)")
    }

    /// All six answers are reachable and none of them says the same thing as
    /// another. This is the acceptance criterion for the sheet stated as a test:
    /// the point of the type is that the awkward cases are told apart.
    func testEveryVerdictIsDistinct() throws {
        let twoChip = try Self.bundle(version: "1.3.0", chips: ["esp32c6", "esp32s3"])
        let older = try Self.bundle(version: "1.1.0", chips: ["esp32c6"])
        let same = try Self.bundle(version: "1.2.0", chips: ["esp32c6"])
        let odd = try Self.bundle(version: "nightly-42", chips: ["esp32c6"])
        let wrong = try Self.bundle(version: "1.3.0", chips: ["esp32s3"])

        let plans = [
            FirmwareUpdatePlan.make(
                twoChip.availability(forChip: "esp32c6", panelVersion: "1.2.0"),
                chipConfirmed: true),
            FirmwareUpdatePlan.make(
                same.availability(forChip: "esp32c6", panelVersion: "1.2.0"),
                chipConfirmed: true),
            FirmwareUpdatePlan.make(
                older.availability(forChip: "esp32c6", panelVersion: "1.2.0"),
                chipConfirmed: true),
            FirmwareUpdatePlan.make(
                odd.availability(forChip: "esp32c6", panelVersion: "1.2.0"),
                chipConfirmed: true),
            FirmwareUpdatePlan.make(
                wrong.availability(forChip: "esp32c6", panelVersion: "1.2.0"),
                chipConfirmed: true),
            FirmwareUpdatePlan.make(
                twoChip.availability(forChip: nil, panelVersion: "1.2.0"),
                chipConfirmed: false),
        ]

        XCTAssertEqual(Set(plans.map(\.action)).count, 6, "six distinct actions")
        XCTAssertEqual(Set(plans.map(\.headline)).count, 6, "six distinct headlines")
        XCTAssertEqual(Set(plans.map(\.detail)).count, 6, "six distinct explanations")
        // Exactly two are refusals, and they are the two where no image can be
        // sent: the wrong file, and no chosen image.
        XCTAssertEqual(plans.filter { !$0.canPush }.count, 2)
    }

    /// A one-image bundle names its single chip in the singular, because "images
    /// for esp32c6" reads like there are several.
    func testSingleImageBundleIsDescribedInTheSingular() throws {
        let bundle = try Self.bundle(version: "1.3.0", chips: ["esp32c6"])
        let plan = FirmwareUpdatePlan.make(
            bundle.availability(forChip: nil, panelVersion: "1.2.0"),
            chipConfirmed: false)

        XCTAssertTrue(plan.detail.contains("an image for esp32c6"), "got: \(plan.detail)")
    }

    // MARK: - helpers

    private static func manager(
        _ panels: [PanelSnapshot] = [],
        store: OTAPasswordStoring = InMemoryOTAPasswordStore()
    ) -> PanelManager {
        PanelManager(
            previewPanels: panels, savedNetworkNames: [], usbSerialPorts: [],
            otaPasswords: store)
    }

    /// A session that is registered but never started: `DeviceSession.init` and
    /// `FrameSender.init` only store their arguments, and nothing here calls
    /// `run()`, so no socket is opened and no address is resolved.
    private static func session(name: String) -> DeviceSession {
        DeviceSession(
            name: name,
            sender: FrameSender(host: "127.0.0.1", port: 5568),
            source: .auto(defaultDisplay: ""),
            picker: nil,
            fps: 30)
    }

    private static func device(_ name: String, chip: String) -> DeviceBrowser.Device {
        DeviceBrowser.Device(
            name: name,
            endpoint: .hostPort(host: "127.0.0.1", port: 5568),
            metadata: ServiceMetadata(txtRecords: ["chip": chip]))
    }

    private static func panel(
        serviceName: String,
        hardwareID: String,
        capabilities: DeviceProtocol.Capabilities = .ota,
        heartbeatAt: Date = Date()
    ) -> PanelSnapshot {
        PanelSnapshot(
            serviceName: serviceName,
            displayName: serviceName,
            hardwareID: hardwareID,
            lastSeen: heartbeatAt,
            lastHeartbeatAt: heartbeatAt,
            firmwareVersion: "1.2.0",
            controlProtocolVersion: Int(DeviceProtocol.controlProtocolVersion),
            capabilitiesRaw: capabilities.rawValue)
    }

    /// A real `DeviceInfo`, built by encoding an EINF packet and parsing it, so
    /// these tests cannot drift from the wire format the firmware sends. Same
    /// shape as the helper in PanelManagerTests.
    private static func info(
        name: String,
        deviceID: [UInt8],
        capabilities: DeviceProtocol.Capabilities,
        controlProtocolVersion: UInt8 = DeviceProtocol.controlProtocolVersion,
        firmware: String = "1.2.0"
    ) throws -> DeviceProtocol.DeviceInfo {
        var packet = Data("EINF".utf8)
        packet.append(contentsOf: [
            DeviceProtocol.infoVersion,
            DeviceProtocol.frameProtocolVersion,
            controlProtocolVersion,
            0x11,
        ])
        packet.append(contentsOf: [
            UInt8(capabilities.rawValue & 0xFF),
            UInt8((capabilities.rawValue >> 8) & 0xFF),
            UInt8((capabilities.rawValue >> 16) & 0xFF),
            UInt8((capabilities.rawValue >> 24) & 0xFF),
        ])
        packet.append(contentsOf: [0x3C, 0x00, 0x00, 0x00])
        packet.append(contentsOf: [0xCC, 0xFF])
        packet.append(255)
        packet.append(UInt8(name.utf8.count))
        packet.append(UInt8(firmware.utf8.count))
        packet.append(contentsOf: deviceID)
        packet.append(contentsOf: name.utf8)
        packet.append(contentsOf: firmware.utf8)
        return try XCTUnwrap(DeviceProtocol.parseInfo(packet), "EINF vector is malformed")
    }

    private static func plan(
        bundleVersion: String, panelVersion: String, chip: String = "esp32c6"
    ) throws -> FirmwareUpdatePlan {
        let bundle = try Self.bundle(version: bundleVersion, chips: [chip])
        return FirmwareUpdatePlan.make(
            bundle.availability(forChip: chip, panelVersion: panelVersion),
            chipConfirmed: true)
    }

    /// The update path answers the same way for a generation-1 bundle.
    ///
    /// The point of reading both generations, stated as a test rather than left as
    /// a comment: a v1 file cannot bring up a blank board and is still a perfectly
    /// good OTA payload, and the person holding one may have no way to rebuild it.
    /// Nothing on this path asks about flash parts - it reads `payload(forChip:)`
    /// and the version - so every verdict has to come out identical.
    func testTheUpdatePathIsUnchangedByTheBundleGeneration() throws {
        for chipConfirmed in [true, false] {
            for (bundleVersion, panelVersion) in [
                ("1.3.0", "1.2.0"), ("1.2.0", "1.2.0"), ("1.1.0", "1.2.0"),
                ("1.3.0", "nightly"),
            ] {
                let new = try Self.bundle(version: bundleVersion, chips: ["esp32c6"])
                let old = try Self.bundle(
                    version: bundleVersion, chips: ["esp32c6"],
                    generation: FirmwareBundle.formatV1)
                XCTAssertEqual(old.format, 1)
                XCTAssertEqual(new.format, 3)
                XCTAssertEqual(
                    old.payload(forChip: "esp32c6"), new.payload(forChip: "esp32c6"),
                    "the OTA payload is the same bytes in both generations")
                let fromOld = FirmwareUpdatePlan.make(
                    old.availability(forChip: "esp32c6", panelVersion: panelVersion),
                    chipConfirmed: chipConfirmed)
                let fromNew = FirmwareUpdatePlan.make(
                    new.availability(forChip: "esp32c6", panelVersion: panelVersion),
                    chipConfirmed: chipConfirmed)
                XCTAssertEqual(
                    fromOld, fromNew,
                    "\(bundleVersion) over \(panelVersion) must read the same either way")
            }
        }
    }

    /// A valid bundle, assembled here rather than read from a fixture.
    ///
    /// Built through the real reader so the plan tests are working with a bundle
    /// that would actually be accepted from a file, and written by hand for the
    /// reason FirmwareBundleTests gives at length: a fixture agrees with whatever
    /// produced it.
    ///
    /// `generation` decides whether the file carries the parts a blank board needs.
    /// The default is the current generation, so these tests run against what the
    /// tool writes today; `testTheUpdatePathIsUnchangedByTheBundleGeneration` is
    /// what pins that an older file still answers the same questions.
    private static func bundle(
        version: String, chips: [String], generation: Int = FirmwareBundle.format
    ) throws -> FirmwareBundle {
        let payloads = chips.enumerated().map { index, chip in
            Data("image for \(chip) ".utf8) + Data(repeating: UInt8(index + 1), count: 8)
        }
        // The three parts a board with nothing on it needs, at the addresses
        // boards.txt and the core's upload recipe give them. Distinct per chip so a
        // reader that mixed two boards up could not pass.
        func parts(for chip: String) -> [(role: String, address: Int, payload: Data)] {
            [
                ("bootloader", chip == "esp32p4" ? 0x2000 : 0x0,
                 Data([0xE9]) + Data("\(chip) boot\n".utf8)),
                ("partitions", 0x8000, Data([0xAA, 0x50]) + Data("\(chip)\n".utf8)),
                ("boot_app0", 0xE000, Data("ota \(chip)\n".utf8)),
            ]
        }
        let exactTargets: [String] = {
            var s3Index = 0
            return chips.map { chip in
                if chip == "esp32p4" { return "p4-4b" }
                guard chip == "esp32s3" else { return "c6" }
                defer { s3Index += 1 }
                return s3Index == 0 ? "s3-175" : "s3-185"
            }
        }()
        var manifest: [String: Any] = [
            "format": generation,
            "firmware_version": version,
            "built_at": "2026-01-02T03:04:05Z",
            "source_commit": String(repeating: "a", count: 40),
            "source_dirty": false,
            "tool": "espdisp.py bundle",
            "images": zip(zip(chips, exactTargets), payloads).map { pair, payload in
                let (chip, target) = pair
                var entry: [String: Any] = [
                    "board": target,
                    "chip": chip,
                    "fqbn": "esp32:esp32:\(chip)",
                    "filename": "display_stream.ino.bin",
                    "offset": 0,
                    "bytes": payload.count,
                    "sha256": FirmwareBundle.sha256Hex(payload),
                ]
                if generation >= FirmwareBundle.format {
                    entry["targets"] = [target]
                }
                if generation != FirmwareBundle.formatV1 {
                    entry["app_address"] = 0x10000
                    entry["flash_parts"] = parts(for: chip).map { part in
                        [
                            "role": part.role,
                            "address": part.address,
                            "filename": "\(part.role).bin",
                            "offset": 0,
                            "bytes": part.payload.count,
                            "sha256": FirmwareBundle.sha256Hex(part.payload),
                        ] as [String: Any]
                    }
                }
                return entry
            },
        ]
        // The offsets are absolute from the start of the file, so the manifest
        // describes its own length: assign, re-encode, repeat until it stops
        // moving. The same solve tools/espdisp.py does when it writes one, over the
        // same payload order - each image, then that image's flash parts.
        var encodedLength = -1
        var encoded = Data()
        while true {
            encoded = try JSONSerialization.data(
                withJSONObject: manifest, options: [.sortedKeys])
            if encoded.count == encodedLength { break }
            encodedLength = encoded.count
            var cursor = FirmwareBundle.headerBytes + encoded.count
            var images = manifest["images"] as! [[String: Any]]
            for index in images.indices {
                images[index]["offset"] = cursor
                cursor += images[index]["bytes"] as! Int
                if var flashParts = images[index]["flash_parts"] as? [[String: Any]] {
                    for partIndex in flashParts.indices {
                        flashParts[partIndex]["offset"] = cursor
                        cursor += flashParts[partIndex]["bytes"] as! Int
                    }
                    images[index]["flash_parts"] = flashParts
                }
            }
            manifest["images"] = images
        }
        let lengthLine = Data(String(format: "%010d\n", encoded.count).utf8)
        let area = zip(chips, payloads).reduce(Data()) { area, pair in
            guard generation != FirmwareBundle.formatV1 else { return area + pair.1 }
            return parts(for: pair.0).reduce(area + pair.1) { $0 + $1.payload }
        }
        let file = (generation == FirmwareBundle.formatV1
            ? FirmwareBundle.magicV1
            : generation == FirmwareBundle.formatV2
                ? FirmwareBundle.magicV2
                : FirmwareBundle.magic)
            + lengthLine + encoded + area
        return try FirmwareBundle.read(file)
    }
}

final class KeychainCredentialVaultTests: XCTestCase {
    func testCombinedStoreKeepsWiFiAndOTAPasswordsInOneDataProtectionRecord() throws {
        let keychain = InMemoryGenericPasswordKeychain()
        let vault = KeychainCredentialVault(keychain: keychain)

        try vault.saveWiFiCredential(SavedWiFiCredential(ssid: "Studio", password: "wifi-pass"))
        try vault.storeOTAPassword("ota-pass", for: "020000123456")

        let record = try XCTUnwrap(
            keychain.data(
                service: KeychainCredentialVault.service,
                account: KeychainCredentialVault.account,
                in: .dataProtection))
        let payload = try JSONDecoder().decode(CredentialVaultPayload.self, from: record)
        XCTAssertEqual(payload.version, CredentialVaultPayload.currentVersion)
        XCTAssertEqual(payload.wifiPasswords, ["Studio": "wifi-pass"])
        XCTAssertEqual(payload.otaPasswords, ["020000123456": "ota-pass"])
        XCTAssertEqual(
            keychain.allRecords.filter { $0.service == KeychainCredentialVault.service }.count,
            1)
    }

    func testOneLoginCombinedRecordMovesOnlyAfterTheDataProtectionCopyVerifies() throws {
        let payload = CredentialVaultPayload(
            wifiPasswords: ["Studio": "wifi-pass"],
            otaPasswords: ["020000123456": "ota-pass"])
        let data = try JSONEncoder().encode(payload)
        let keychain = InMemoryGenericPasswordKeychain(records: [
            .init(
                service: KeychainCredentialVault.service,
                account: KeychainCredentialVault.account,
                data: data,
                store: .login),
        ])
        let vault = KeychainCredentialVault(keychain: keychain)

        try vault.prepareForLaunch()

        XCTAssertEqual(try vault.savedNetworkNames(), ["Studio"])
        XCTAssertEqual(try vault.otaPassword(for: "020000123456"), "ota-pass")
        XCTAssertEqual(
            try keychain.data(
                service: KeychainCredentialVault.service,
                account: KeychainCredentialVault.account,
                in: .dataProtection),
            data)
        XCTAssertNil(try keychain.data(
            service: KeychainCredentialVault.service,
            account: KeychainCredentialVault.account,
            in: .login))
    }

    func testFailedDataProtectionMovePreservesTheLoginRecord() throws {
        let payload = CredentialVaultPayload(wifiPasswords: ["Studio": "wifi-pass"])
        let data = try JSONEncoder().encode(payload)
        let keychain = InMemoryGenericPasswordKeychain(records: [
            .init(
                service: KeychainCredentialVault.service,
                account: KeychainCredentialVault.account,
                data: data,
                store: .login),
        ])
        keychain.failWritesForStore = .dataProtection
        let vault = KeychainCredentialVault(keychain: keychain)

        XCTAssertThrowsError(try vault.prepareForLaunch())
        XCTAssertEqual(
            try keychain.data(
                service: KeychainCredentialVault.service,
                account: KeychainCredentialVault.account,
                in: .login),
            data)
        XCTAssertNil(try keychain.data(
            service: KeychainCredentialVault.service,
            account: KeychainCredentialVault.account,
            in: .dataProtection))
    }

    func testFailedLoginRemovalPreservesTheLoginRecordAndRemovesTheNewCopy() throws {
        let payload = CredentialVaultPayload(wifiPasswords: ["Studio": "wifi-pass"])
        let data = try JSONEncoder().encode(payload)
        let keychain = InMemoryGenericPasswordKeychain(records: [
            .init(
                service: KeychainCredentialVault.service,
                account: KeychainCredentialVault.account,
                data: data,
                store: .login),
        ])
        keychain.failRemovalsForStore = .login
        let vault = KeychainCredentialVault(keychain: keychain)

        XCTAssertThrowsError(try vault.prepareForLaunch())
        XCTAssertEqual(
            try keychain.data(
                service: KeychainCredentialVault.service,
                account: KeychainCredentialVault.account,
                in: .login),
            data)
        XCTAssertNil(try keychain.data(
            service: KeychainCredentialVault.service,
            account: KeychainCredentialVault.account,
            in: .dataProtection))
    }

    func testFailedTransitionDoesNotReadTheLoginKeychainAgainThisLaunch() throws {
        let payload = CredentialVaultPayload(wifiPasswords: ["Studio": "wifi-pass"])
        let keychain = InMemoryGenericPasswordKeychain(records: [
            .init(
                service: KeychainCredentialVault.service,
                account: KeychainCredentialVault.account,
                data: try JSONEncoder().encode(payload),
                store: .login),
        ])
        keychain.failWritesForStore = .dataProtection
        let vault = KeychainCredentialVault(keychain: keychain)

        XCTAssertEqual(try vault.savedNetworkNames(), ["Studio"])
        XCTAssertEqual(try vault.savedNetworkNames(), ["Studio"])

        XCTAssertEqual(keychain.dataReadStores, [.dataProtection, .login])
    }

    func testFailedTransitionKeepsSavedNetworkNamesAvailableReadOnly() throws {
        let payload = CredentialVaultPayload(wifiPasswords: ["Studio": "wifi-pass"])
        let keychain = InMemoryGenericPasswordKeychain(records: [
            .init(
                service: KeychainCredentialVault.service,
                account: KeychainCredentialVault.account,
                data: try JSONEncoder().encode(payload),
                store: .login),
        ])
        keychain.failWritesForStore = .dataProtection
        let vault = KeychainCredentialVault(keychain: keychain)

        XCTAssertEqual(try vault.savedNetworkNames(), ["Studio"])
        XCTAssertThrowsError(try vault.saveWiFiCredential(
            SavedWiFiCredential(ssid: "Workshop", password: "new-pass")))
        XCTAssertEqual(keychain.dataReadStores, [.dataProtection, .login])
    }

    func testNormalLaunchReadsOnlyTheDataProtectionEntryOnce() throws {
        let payload = CredentialVaultPayload(
            wifiPasswords: ["Studio": "wifi-pass"],
            otaPasswords: ["020000123456": "ota-pass"])
        let keychain = InMemoryGenericPasswordKeychain(records: [
            .init(
                service: KeychainCredentialVault.service,
                account: KeychainCredentialVault.account,
                data: try JSONEncoder().encode(payload),
                store: .dataProtection),
        ])
        let vault = KeychainCredentialVault(keychain: keychain)

        try vault.prepareForLaunch()
        XCTAssertEqual(try vault.savedNetworkNames(), ["Studio"])
        XCTAssertEqual(try vault.otaPassword(for: "020000123456"), "ota-pass")
        XCTAssertEqual(keychain.dataReadStores, [.dataProtection])
    }
}

private final class InMemoryGenericPasswordKeychain: GenericPasswordKeychain {
    struct Record: Equatable {
        let service: String
        let account: String
        let data: Data
        let store: CredentialKeychainStore

        init(
            service: String,
            account: String,
            data: Data,
            store: CredentialKeychainStore = .login
        ) {
            self.service = service
            self.account = account
            self.data = data
            self.store = store
        }
    }

    private var storage: [String: Record] = [:]
    var failWritesForStore: CredentialKeychainStore?
    var failRemovalsForStore: CredentialKeychainStore?
    private(set) var dataReadStores: [CredentialKeychainStore] = []

    init(records: [Record] = []) {
        for record in records {
            storage[key(for: record.service, account: record.account, store: record.store)] = record
        }
    }

    var allRecords: [Record] {
        storage.values.sorted {
            ($0.store.rawValue, $0.service, $0.account)
                < ($1.store.rawValue, $1.service, $1.account)
        }
    }

    func data(
        service: String, account: String, in store: CredentialKeychainStore
    ) throws -> Data? {
        dataReadStores.append(store)
        return storage[key(for: service, account: account, store: store)]?.data
    }

    func write(
        data: Data, service: String, account: String, in store: CredentialKeychainStore
    ) throws {
        if store == failWritesForStore {
            throw KeychainCredentialVault.Failure.keychain(status: errSecParam)
        }
        storage[key(for: service, account: account, store: store)] = Record(
            service: service, account: account, data: data, store: store)
    }

    func remove(
        service: String, account: String, in store: CredentialKeychainStore
    ) throws {
        if store == failRemovalsForStore {
            throw KeychainCredentialVault.Failure.keychain(status: errSecIO)
        }
        storage[key(for: service, account: account, store: store)] = nil
    }

    private func key(
        for service: String, account: String, store: CredentialKeychainStore
    ) -> String {
        store.rawValue + "\u{0}" + service + "\u{0}" + account
    }
}

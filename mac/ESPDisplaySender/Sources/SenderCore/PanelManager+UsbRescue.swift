import Foundation
import SenderProtocol

extension PanelManager {

    // MARK: repairing a board that drops off USB

    /// The rescue image the app carries for a family, embedded by
    /// embed-firmware-bundle.sh from firmware-rescue/<family>/.
    nonisolated static func rescueImageDirectory(
        for family: UsbRescue.Family, in bundle: Bundle = .main
    ) -> URL? {
        bundle.resourceURL?.appendingPathComponent("rescue/\(family.key)", isDirectory: true)
    }

    func holdUSBProbes() {
        usbProbeHolds += 1
    }

    func releaseUSBProbes() {
        usbProbeHolds = max(0, usbProbeHolds - 1)
        guard usbProbeHolds == 0 else { return }
        refreshUSBPorts()
        identifyUSBPorts(usbSerialPorts)
    }

    /// Catch a board in its brief USB window and write the family's rescue
    /// image, then ask the rescue image what board it found.
    ///
    /// Background CFGSHOW probes are held for the whole run, so nothing but the
    /// waiting esptool opens the board.
    func rescueUSBBoard(
        family: UsbRescue.Family,
        carrier: String? = nil,
        choice: UsbRescuer.PortChoice = .init(),
        progress: @escaping @Sendable (UsbFlashEvent) -> Void
    ) async -> Result<UsbRescuer.RescuedBoard, WifiConfigUI.ConfigFailure> {
        // The CLI's carrier guard: a family whose image drives carrier pins
        // (P4) gets nothing written until one of its carriers is named.
        if GeneratedBoardCatalog.carrierEvidenceFamilies.contains(family.key),
           !(GeneratedBoardCatalog.expected[family.key]?.profiles ?? [])
               .contains(carrier ?? "") {
            return .failure(WifiConfigUI.ConfigFailure(
                title: "Choose the device first",
                message: "\(family.displayName) images drive the screen pins of "
                    + "whatever device they land on, so name which device this is "
                    + "before anything is written."))
        }
        let regions: [UsbRescue.Region]
        do {
            guard let directory = Self.rescueImageDirectory(for: family) else {
                throw UsbRescue.ImageError.missing(family: family.key, reason: "no resources")
            }
            regions = try UsbRescue.loadImage(family: family, directory: directory)
        } catch {
            return .failure(WifiConfigUI.ConfigFailure(
                title: "No rescue firmware", message: error.localizedDescription))
        }
        guard case .installed(let toolPath) = EsptoolInstallation.locate() else {
            return .failure(WifiConfigUI.ConfigFailure(
                title: "The esp32 core is not installed",
                message: "Repair uses the esptool included with the Arduino esp32 core."))
        }
        let work = URL(fileURLWithPath: NSTemporaryDirectory())
            .appendingPathComponent("espdisp-rescue-\(family.key)-" + UUID().uuidString)
        progress(.log(.app, "Rescue image for \(family.displayName): " + regions.map {
            "\($0.role)@\(EsptoolCommand.hexAddress($0.address))"
        }.joined(separator: ", ")))

        holdUSBProbes()
        defer { releaseUSBProbes() }
        // Off the main actor: the loop polls every 10 ms and stopping esptool
        // waits for its process group to go.
        let run = Task.detached { () -> Result<UsbRescuer.RescuedBoard, WifiConfigUI.ConfigFailure> in
            defer { try? FileManager.default.removeItem(at: work) }
            do {
                try FileManager.default.createDirectory(
                    at: work, withIntermediateDirectories: true)
                let spawn = try UsbRescuer.spawner(
                    family: family, regions: regions, work: work,
                    tool: EsptoolCommand.Tool(path: toolPath))
                let io = UsbRescuer.IO(
                    ports: { WifiConfigUI.candidatePorts() },
                    identify: { UsbRescuer.usbDevices() },
                    identifyPort: { UsbRescuer.usbDevice(forPort: $0) },
                    adopted: { choice.port },
                    adoptedGeneration: { choice.generation },
                    probeFlash: { port in
                        await Self.silentRescueFlash(
                            port: port, family: family, tool: EsptoolCommand.Tool(path: toolPath),
                            progress: progress)
                    },
                    spawn: spawn,
                    now: { ProcessInfo.processInfo.systemUptime },
                    sleep: { try? await Task.sleep(for: .seconds($0)) },
                    isCancelled: { Task.isCancelled })
                let port = try await UsbRescuer.run(
                    family: family, regions: regions, io: io, onProgress: progress)
                progress(.log(.app, "Done. The board is running the rescue image on \(port)."))
                guard var board = await UsbRescuer.readRescuedBoard(
                    port: port, family: family, onProgress: progress)
                else {
                    return .failure(WifiConfigUI.ConfigFailure(
                        title: "The rescue image did not answer",
                        message: "The rescue firmware was written to the board on \(port), "
                            + "but it did not say which board it is on."))
                }
                board.carrier = carrier
                progress(.phase(.rescue(.rescued(port: board.port))))
                return .success(board)
            } catch let failure as WifiConfigUI.ConfigFailure {
                return .failure(failure)
            } catch {
                return .failure(WifiConfigUI.ConfigFailure(
                    title: "Repair failed", message: error.localizedDescription))
            }
        }
        return await withTaskCancellationHandler {
            await run.value
        } onCancel: {
            run.cancel()
        }
    }

    /// Ask the flash chip of a board a rescue write failed on for its ID,
    /// read-only and without resetting it, and return what
    /// `EsptoolOutput.silentFlashChip` makes of it when two readings
    /// `UsbRescue.flashProbeRepeatDelay` apart are both blank: a flash still
    /// busy with an erase reads blank for a moment too. nil when the chip
    /// answered, or when `flash-id` could not run or took longer than
    /// `UsbRescue.flashProbeTimeout`, so the loop goes on as before.
    ///
    /// No reset afterwards: a hard reset would boot a board whose firmware
    /// drops off USB out of the download mode the next esptool reaches it in.
    nonisolated static func silentRescueFlash(
        port: String, family: UsbRescue.Family, tool: EsptoolCommand.Tool,
        progress: @escaping @Sendable (UsbFlashEvent) -> Void
    ) async -> String? {
        guard let command = try? EsptoolCommand.flashID(
            tool: tool, chip: family.chip, port: port, baud: family.baud,
            after: EsptoolCommand.noReset)
        else { return nil }
        func readOnce() async -> String? {
            await withTaskGroup(of: String??.self) { group in
                group.addTask {
                    guard let outcome = try? await EsptoolRunner.run(
                        command, onLine: { progress(.log(.esptool, $0)) })
                    else { return .some(nil) }
                    return .some(EsptoolOutput.silentFlashChip(in: outcome.output))
                }
                group.addTask {
                    try? await Task.sleep(for: .seconds(UsbRescue.flashProbeTimeout))
                    return nil
                }
                // The first to finish wins; cancelling the other stops esptool.
                let first = await group.next() ?? nil
                group.cancelAll()
                if first == nil {
                    progress(.log(.app, "esptool did not read the flash chip's ID within "
                        + "\(Int(UsbRescue.flashProbeTimeout)) s."))
                }
                return first ?? nil
            }
        }
        progress(.log(.app, "Asking the flash chip on \(port) for its ID."))
        return await UsbRescue.confirmedSilentFlash(read: readOnce) { seconds in
            progress(.log(.app, "No ID; asking once more."))
            try? await Task.sleep(for: .seconds(seconds))
        }
    }

    /// A kept recovery is over once its board answers with real firmware,
    /// whichever flow put it there: a recovery is never resumed onto a board
    /// that already works.
    func clearRecovery(ofBoardAnswering hardwareID: String) {
        guard let store = recoveryStore, let record = store.load(),
              UsbRecovery.isRecordedBoard(record, hardwareID: hardwareID)
        else { return }
        store.clear()
    }

    /// What answered on a recovered board's port when it was asked again.
    enum RecoveredBoardAnswer: Equatable, Sendable {
        /// The rescue image, as recorded.
        case rescue(UsbRescuer.RescuedBoard)
        /// Real firmware, from the recorded board: the recovery is done.
        case realFirmware(port: String, version: String)
        /// Another board answers there now: it is not touched.
        case otherBoard(port: String, hardwareID: String)
        /// Nothing that is this board.
        case silent

        enum Kind: Equatable {
            case rescue, realFirmware(String), otherBoard(String), silent
        }

        /// What a CFGSHOW answer on the recorded port is, for the board with
        /// this hardware ID (nil when the record never learned it).
        nonisolated static func kind(
            of identity: WifiConfigUI.USBIdentity?, expected: String?
        ) -> Kind {
            guard let identity, let answered = identity.hardwareID else { return .silent }
            if let expected, answered != ConfigCommands.canonicalHardwareID(expected) {
                return .otherBoard(answered)
            }
            if let version = identity.status?.firmwareVersion { return .realFirmware(version) }
            return .rescue
        }
    }

    /// Ask the board on `port` again what it is, for a recovery resumed after
    /// the rescue image was written. Only that port is opened.
    func rereadRecoveredBoard(
        port: String, family: UsbRescue.Family, carrier: String?, hardwareID: String?,
        progress: @escaping @Sendable (UsbFlashEvent) -> Void
    ) async -> RecoveredBoardAnswer {
        holdUSBProbes()
        defer { releaseUSBProbes() }
        let run = Task.detached { () -> RecoveredBoardAnswer in
            let read = await UsbRescuer.readRescuedBoard(
                port: port, family: family, attempts: 3, onProgress: progress)
            switch RecoveredBoardAnswer.kind(of: read?.identity, expected: hardwareID) {
            case .silent:
                return .silent
            case .otherBoard(let other):
                return .otherBoard(port: port, hardwareID: other)
            case .realFirmware(let version):
                return .realFirmware(port: port, version: version)
            case .rescue:
                guard var board = read else { return .silent }
                board.carrier = carrier
                progress(.phase(.rescue(.rescued(port: board.port))))
                return .rescue(board)
            }
        }
        return await withTaskCancellationHandler {
            await run.value
        } onCancel: {
            run.cancel()
        }
    }

    /// Send `CFGBOARD auto` to the rescue image, which removes only the stored
    /// board override, and read the board again.
    func clearRescueOverride(
        on board: UsbRescuer.RescuedBoard,
        progress: @escaping @Sendable (UsbFlashEvent) -> Void
    ) async -> Result<UsbRescuer.RescuedBoard, WifiConfigUI.ConfigFailure> {
        holdUSBProbes()
        defer { releaseUSBProbes() }
        let port = board.port
        let run = Task.detached { () -> Result<UsbRescuer.RescuedBoard, WifiConfigUI.ConfigFailure> in
            let log: WifiConfigUI.SerialLog = { source, text in progress(.log(source, text)) }
            if case .failure(let reason) = WifiConfigUI.sendCommand(
                UsbRescue.clearOverrideCommand, port: port, timeout: 3, log: log,
                acceptInfo: false) {
                return .failure(WifiConfigUI.ConfigFailure(
                    title: "Could not clear the stored device override", message: reason))
            }
            // The send itself cannot be interrupted; a Stop during it is
            // honoured here, and says what already happened.
            if Task.isCancelled {
                return .failure(WifiConfigUI.ConfigFailure(
                    title: "Stopped",
                    message: "The stored device override was cleared; the device was "
                        + "not read again."))
            }
            guard var reread = await UsbRescuer.readRescuedBoard(
                port: port, family: board.family, onProgress: progress)
            else {
                return .failure(WifiConfigUI.ConfigFailure(
                    title: "The rescue image did not answer",
                    message: "The override was cleared, but the device did not answer again."))
            }
            reread.carrier = board.carrier
            progress(.phase(.rescue(.rescued(port: reread.port))))
            return .success(reread)
        }
        return await withTaskCancellationHandler {
            await run.value
        } onCancel: {
            run.cancel()
        }
    }

    /// Why a rescued board gets no install offer.
    enum RepairInstallError: Error, LocalizedError, Equatable {
        case boardNotIdentified(family: String, profile: String?, target: String?)
        case carrierMismatch(chosen: String?, reported: String)

        var errorDescription: String? {
            switch self {
            case .boardNotIdentified(let family, let profile, let target):
                return "The rescue image could not identify this device (it reported "
                    + "profile \(profile ?? "none") and target \(target ?? "none")), so "
                    + "no firmware is installed. \(family) was chosen, but the chip "
                    + "family alone does not say which device this is."
            case .carrierMismatch(let chosen, let reported):
                guard let chosen else {
                    return "No device was named for this chip family, so no firmware is "
                        + "installed. The rescue image reports \(reported)."
                }
                return "You named \(chosen), but the rescue image reports \(reported), "
                    + "so no firmware is installed. Check which device this is, then "
                    + "repair it again naming that device."
            }
        }
    }

    /// Which bundled image a rescued board takes, from what the rescue image
    /// reported: the same resolver a USB update uses, so a board whose family,
    /// chip and profile are all known gets exactly its family's image.
    ///
    /// A board the rescue image's detector did not identify reports
    /// `profile=auto target=unknown` (variantToken and targetToken of an
    /// unknown variant). That is refused rather than guessed from the family
    /// the user chose: nothing then says which display the board drives, and
    /// the real firmware's own detection is what failed on it before.
    nonisolated static func repairInstallSelection(
        for board: UsbRescuer.RescuedBoard, releases: BundledFirmware.ReleaseSet
    ) throws -> BundledFirmware.UpdateResolution {
        func known(_ value: String?) -> String? {
            guard let value, !value.isEmpty, value != ServiceMetadata.unknownChip,
                  value != "auto"
            else { return nil }
            return value
        }
        let identity = board.identity
        guard let profile = known(identity.board), let target = known(identity.target) else {
            throw RepairInstallError.boardNotIdentified(
                family: board.family.displayName, profile: identity.board,
                target: identity.target)
        }
        // The CLI's carrier guard: a family whose image drives carrier pins
        // installs only onto the carrier the user named, and only when the
        // rescue image's own detection agrees.
        if GeneratedBoardCatalog.carrierEvidenceFamilies.contains(board.family.key),
           board.carrier != profile {
            throw RepairInstallError.carrierMismatch(
                chosen: board.carrier, reported: profile)
        }
        return try releases.resolveUpdate(
            family: target, chip: known(identity.chip) ?? board.family.chip,
            profile: profile, partition: known(identity.partition), transport: .usb)
    }

    /// Install the real firmware on a board the rescue image is running on,
    /// then wait for it to answer as that same board.
    ///
    /// The checks a USB update makes, in the same order: the rescue image's
    /// hardware ID, then esptool's chip and MAC, then the write, then CFGSHOW.
    /// No whole-chip erase, so saved WiFi, name and settings stay. Returns the
    /// port the board answered on.
    func installFirmwareAfterRepair(
        on board: UsbRescuer.RescuedBoard,
        progress: @escaping @Sendable (UsbFlashEvent) -> Void
    ) async -> Result<String, WifiConfigUI.ConfigFailure> {
        func fail(_ title: String, _ message: String) -> Result<String, WifiConfigUI.ConfigFailure> {
            .failure(WifiConfigUI.ConfigFailure(title: title, message: message))
        }
        guard let hardwareID = board.identity.hardwareID else {
            return fail("Could not identify this device",
                        "The rescue image did not report a hardware ID, so nothing was written.")
        }
        guard board.storedOverride == nil else {
            return fail("Clear the stored device override first",
                        "The real firmware would force \(board.storedOverride ?? "it") again at boot.")
        }
        guard case .ready(let releases) = BundledFirmware.load() else {
            return fail("No firmware in this copy of the app",
                        "The app was packaged without its firmware releases.")
        }
        let resolution: BundledFirmware.UpdateResolution
        do {
            resolution = try Self.repairInstallSelection(for: board, releases: releases)
        } catch {
            return fail("No firmware for this device", error.localizedDescription)
        }
        let target = resolution.canonicalTarget
        let bundle = resolution.selection.bundle
        guard let image = bundle.image(forTarget: target),
              let writes = bundle.flashPlan(forTarget: target)
        else {
            return fail("No firmware for this device",
                        "The bundled \(target) firmware has no complete USB image.")
        }
        guard case .installed(let toolPath) = EsptoolInstallation.locate() else {
            return fail("The esp32 core is not installed",
                        "Installing uses the esptool included with the Arduino esp32 core.")
        }
        let tool = EsptoolCommand.Tool(path: toolPath)
        let port = board.port

        holdUSBProbes()
        defer { releaseUSBProbes() }
        beginUSBFlash(hardwareID: hardwareID)
        var wroteFlash = false
        defer { finishUSBFlash(hardwareID: hardwareID, wroteFlash: wroteFlash) }

        progress(.log(.app, "Installing \(bundle.firmwareVersion) (\(target), "
            + "\(image.chip)) on \(port)."))
        progress(.phase(.findingBoard))
        let detection = await UsbOnboarder.detectChip(port: port, tool: tool, onProgress: progress)
        guard case .detected(let chip, let mac) = detection else {
            if case .failed(let reason) = detection {
                return fail("Could not read the USB board", reason)
            }
            return fail("Could not read the USB board", "esptool did not read the chip.")
        }
        guard ConfigCommands.canonicalHardwareID(mac) == hardwareID, chip == image.chip else {
            return fail("USB device mismatch",
                        "esptool read \(chip) \(mac ?? "with no MAC") on \(port), not the "
                            + "\(image.chip) \(hardwareID) the rescue image reported, so "
                            + "nothing was written.")
        }
        wroteFlash = true
        do {
            try await UsbOnboarder.flash(
                writes: writes, chip: chip, port: port, tool: tool, onProgress: progress)
        } catch let failure as WifiConfigUI.ConfigFailure {
            return .failure(failure)
        } catch {
            return fail("Flashing failed", error.localizedDescription)
        }
        switch await UsbOnboarder.settle(
            flashedPort: port, expectedHardwareID: hardwareID, onProgress: progress)
        {
        case .success(let settled):
            // The rescue image answers CFGSHOW with the same ID but never with
            // a firmware version, so a version is what proves the real one runs.
            guard settled.firmwareVersion != nil else {
                return fail("The board is still on the rescue firmware",
                            "It answered on \(settled.port) without a firmware version.")
            }
            progress(.log(.app, "The board answered on \(settled.port) running "
                + "\(settled.firmwareVersion ?? bundle.firmwareVersion)."))
            return .success(settled.port)
        case .failure(let failure) where failure.boardNotRecognised:
            // Installing the same firmware again ends the same way.
            return .failure(failure)
        case .failure(let failure):
            // Settle's own advice is to replug; a recovery's is Install Again,
            // which finds the board on USB and resets it there.
            progress(.log(.app, failure.message))
            return fail(failure.title,
                        "The real firmware was written, but the board did not answer as it "
                            + "in time. Press Install Again: the app finds the board on USB "
                            + "and esptool resets it there; nothing on the board needs "
                            + "touching.")
        }
    }
}

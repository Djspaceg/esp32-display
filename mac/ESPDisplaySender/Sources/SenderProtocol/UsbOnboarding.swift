import Foundation

/// Bringing a board that has never been on the network up over USB: every part of
/// it that is a decision rather than a process spawn or a serial write.
///
/// THE CHICKEN AND EGG THIS CLOSES. A panel becomes a sidebar entry by being
/// discovered on the network, and it can only join the network once it has
/// credentials, which until now could only be given to a panel that was already
/// selected in the sidebar. A board straight out of its box satisfies neither
/// half, so the only way in was the command line. This is the path that does not
/// need one: pick the USB device, let the app read the chip off the board, write
/// the firmware the app ships with, then hand it the WiFi credentials over the
/// same cable. The board reboots, joins, advertises `_espdisp._udp`, and the
/// discovery that already exists puts it in the sidebar.
///
/// Pure: no AppKit, no Process, no serial I/O and no clock. `UsbOnboarder` in
/// SenderCore owns all of that, and it asks these types what to do.
public enum UsbOnboarding {

    // MARK: - what the app knows

    /// What asking the board which chip it is has produced so far.
    ///
    /// Three-valued on purpose. "Not asked yet" and "asked and could not tell"
    /// lead to different words and different buttons, and collapsing them would
    /// mean either nagging about a failure that has not happened or hiding one
    /// that has.
    public enum ChipDetection: Equatable, Sendable {
        case notAttempted
        /// esptool answered. The MAC is nil when the output did not carry one.
        case detected(chip: String, mac: String?)
        /// It was asked and could not say, with esptool's own reason.
        case failed(reason: String)

        public var chip: String? {
            if case .detected(let chip, _) = self { return chip }
            return nil
        }
    }

    /// Whether the esp32 core's esptool could be found.
    ///
    /// Carries where it looked, because "install the esp32 core" is only
    /// actionable if the person can see that the app looked somewhere they do not
    /// keep it.
    public enum ToolAvailability: Equatable, Sendable {
        case installed(path: String)
        case missing(searched: [String])
    }

    /// What the board on the port said when asked to identify itself with
    /// CFGSHOW.
    ///
    /// This is how "adopt a board that already works" and "onboard a blank one"
    /// are told apart without asking the user which they are doing.
    public enum ExistingFirmware: Equatable, Sendable {
        case notChecked
        /// It answered, so it is already running display_stream. The name is empty
        /// when the board has not been given one. Current firmware also reports the
        /// station MAC as a stable hardware ID; older firmware leaves it nil.
        case answered(name: String, hardwareID: String? = nil)
        /// Nothing answered. A blank board looks like this - and so does a board
        /// running something else entirely, which is why this does not by itself
        /// authorise a write.
        case silent
    }

    /// What the user asked for. Both are legitimate, and which one is offered
    /// first is decided by `suggestedMode`.
    public enum Mode: String, Equatable, Sendable, CaseIterable, Identifiable {
        /// Write the firmware, then hand over the credentials. What a new board
        /// needs.
        case flashAndConfigure
        /// Leave the firmware alone and only hand over the credentials. What a
        /// board that already runs this firmware needs - moving it to a new
        /// network, or adopting one somebody else set up.
        case configureOnly

        public var id: String { rawValue }

        public var label: String {
            switch self {
            case .flashAndConfigure: return "Flash firmware and set up WiFi"
            case .configureOnly: return "Set up WiFi only"
            }
        }
    }

    /// Which mode to offer for a board that answered, or did not.
    ///
    /// A BOARD THAT ALREADY WORKS IS NOT RE-FLASHED BY DEFAULT. It answered
    /// CFGSHOW, so its firmware is fine and the thing it is missing is
    /// credentials; writing flash to fix a WiFi password would be a much larger
    /// action than the one asked for. Flashing stays one click away.
    ///
    /// A board that said nothing gets the flash offered, because that is what a
    /// blank board looks like - but nothing here writes anything on its own. The
    /// user confirms with the sheet's own button either way.
    public static func suggestedMode(for existing: ExistingFirmware) -> Mode {
        switch existing {
        case .answered(_, let hardwareID):
            return ConfigCommands.canonicalHardwareID(hardwareID) == nil
                ? .flashAndConfigure : .configureOnly
        case .silent, .notChecked: return .flashAndConfigure
        }
    }

    // MARK: - identifying without a restart

    /// How long a board that said nothing is given before it is asked again.
    ///
    /// Measured on an ESP32-P4-WIFI6-Touch-LCD-4B running 2.1.0: its first
    /// CFGSHOW answer came 3.3 s after an EN reset, inside the boot menu's
    /// countdown. A board the sheet catches just after a restart therefore
    /// answers the second readout, as does one whose line buffer held an
    /// earlier esptool's sync bytes (the first CFGSHOW's newline clears them).
    public static let bootAnswerDelay: TimeInterval = 4

    /// What identifying the board needs next.
    public enum IdentityStep: Equatable, Sendable {
        /// Nothing more to read: the readout identified the board, nothing still
        /// needs its chip, or there is no esptool to read it with.
        case done
        /// Ask CFGSHOW again over the same no-reset open, after this long.
        case askAgain(after: TimeInterval)
        /// Read the chip with esptool, which restarts the board on the way in
        /// (default-reset) and out (hard-reset).
        case restartToRead
    }

    /// Whether the sheet still needs esptool's chip read after a readout.
    ///
    /// A flash needs the chip, so this follows the mode the plan will run -
    /// `chosenMode` raised to a flash when the board answered without a
    /// hardware ID, as the sheet's effective mode is - and so does a board whose
    /// hardware ID nobody knows yet.
    public static func identityNeedsChip(
        after existing: ExistingFirmware, chosenMode: Mode, hardwareIDKnown: Bool
    ) -> Bool {
        if case .answered(_, let hardwareID) = existing,
           ConfigCommands.canonicalHardwareID(hardwareID) == nil {
            return true
        }
        return chosenMode == .flashAndConfigure || !hardwareIDKnown
    }

    /// The step after a readout.
    ///
    /// A RESTART IS THE LAST RESORT. esptool's chip read resets the board, and
    /// on a CH343P board that is a full reboot through its boot menu, so a
    /// board that did not identify itself is asked once more over its running
    /// firmware first: silent, or an answer without a hardware ID (current
    /// firmware's reply can lose its tail to another reader of the port). Only
    /// then is it restarted, and never without an esptool to do it with. A
    /// board that identified itself is restarted only when a flash needs its
    /// chip, and the flash restarts it anyway.
    public static func nextIdentityStep(
        after existing: ExistingFirmware, askedAgain: Bool, needsChip: Bool,
        toolInstalled: Bool
    ) -> IdentityStep {
        guard needsChip else { return .done }
        var identified = false
        if case .answered(_, let hardwareID) = existing {
            identified = ConfigCommands.canonicalHardwareID(hardwareID) != nil
        }
        if !identified, !askedAgain { return .askAgain(after: bootAnswerDelay) }
        return toolInstalled ? .restartToRead : .done
    }

    /// Where identifying the board has got to, for the sheet's Board row.
    public enum IdentityStage: Equatable, Sendable {
        case reading
        case waitingToAskAgain
        case restartingToRead

        public var statusText: String {
            switch self {
            case .reading:
                return "Reading…"
            case .waitingToAskAgain:
                return "No answer yet; asking again in a few seconds…"
            case .restartingToRead:
                return "Restarting the board to read its chip…"
            }
        }
    }

    /// The Board row for a board esptool read, saying when reading it meant
    /// restarting it, so a board seen rebooting has its reason on screen.
    public static func detectedDescription(
        chip: String, mac: String?, restartedToRead: Bool
    ) -> String {
        let read = mac.map { "\(chip) · \($0)" } ?? chip
        return restartedToRead ? read + " · restarted to read it" : read
    }

    /// Whether there is enough to send for the chosen network.
    ///
    /// A NETWORK NAME IS NOT A CREDENTIAL. The blank-password case is genuinely
    /// ambiguous - it means "the network is open" for one user and "I have not
    /// typed it yet" for another - so the sheet says which and this carries the
    /// answer, rather than the plan guessing from an empty string. `.keepCurrent`
    /// is a real choice too: re-flashing a board leaves its NVS alone, so the
    /// password already on it can still be the right one.
    public enum Credential: Equatable, Sendable {
        /// A network is named and its password has not been given yet.
        case incomplete
        case ready(ConfigCommands.PasswordChange)

        public var passwordChange: ConfigCommands.PasswordChange? {
            if case .ready(let change) = self { return change }
            return nil
        }
    }

    /// Everything the sheet knows at the moment the plan is asked for.
    public struct Request: Equatable, Sendable {
        /// The chosen serial port. Empty when none is chosen, which is a case
        /// rather than an assertion because an empty port must never reach
        /// esptool.
        public var port: String
        /// Every serial device currently enumerated, so "nothing is plugged in"
        /// and "nothing is picked" can be two different sentences.
        public var availablePorts: [String]
        public var mode: Mode
        public var tool: ToolAvailability
        /// The bundle to write, embedded or chosen. Nil when neither is available.
        public var bundle: FirmwareBundle?
        /// Exact firmware target selected for a flash. ESP32-C6 may resolve to
        /// `c6` automatically; same-chip S3 boards require an explicit choice.
        public var target: String?
        public var detection: ChipDetection
        public var existing: ExistingFirmware
        /// The network to join. Empty when none is chosen.
        public var ssid: String
        /// Whether the credential for that network is complete.
        public var credential: Credential
        /// Whether the app ships its own firmware catalog. When it does, a nil
        /// `bundle` means "not chosen for this board yet", not "nothing to write".
        public var shipsFirmware: Bool
        /// Board profiles the shipped firmware can be written to for the detected
        /// chip. Offered when the chip alone does not name the image (P4), so a
        /// board whose model is unknown is a choice rather than a dead end.
        public var boardChoices: [String]
        /// Whether a stable hardware ID is known - from CFGSHOW or esptool's MAC
        /// read - which every display record is keyed on.
        public var hardwareIDKnown: Bool
        /// A CFGSHOW or esptool read of this port is still running. Nothing
        /// starts over it: both would compete for the port.
        public var boardBeingRead: Bool
        /// Why the firmware the app would use could not be loaded, when it
        /// could not, so "no firmware" says the true reason.
        public var bundleProblem: String?
        /// The sidebar display this device already belongs to, when it does.
        public var alreadyAddedAs: String?
        /// The board model chosen in the sheet, when one is.
        public var chosenBoard: String?
        /// The firmware version the board reported over CFGSHOW, exactly as it
        /// reported it. Only names the direction of a flash; never refuses one.
        public var boardFirmwareVersion: String?
        /// The build the board reported (CFGINFO `src=`), which tells two
        /// builds of one version apart.
        public var boardFirmwareSource: FirmwareSourceIdentity?
        /// Why the loaded firmware's image for the detected chip could not be
        /// used, when it is listed but failed to verify.
        public var unavailableReason: String?

        public init(
            port: String,
            availablePorts: [String] = [],
            mode: Mode,
            tool: ToolAvailability,
            bundle: FirmwareBundle?,
            target: String? = nil,
            detection: ChipDetection,
            existing: ExistingFirmware,
            ssid: String,
            credential: Credential = .ready(.keepCurrent),
            shipsFirmware: Bool = false,
            boardChoices: [String] = [],
            hardwareIDKnown: Bool = true,
            boardBeingRead: Bool = false,
            bundleProblem: String? = nil,
            alreadyAddedAs: String? = nil,
            chosenBoard: String? = nil,
            boardFirmwareVersion: String? = nil,
            boardFirmwareSource: FirmwareSourceIdentity? = nil,
            unavailableReason: String? = nil
        ) {
            self.port = port
            self.availablePorts = availablePorts
            self.mode = mode
            self.tool = tool
            self.bundle = bundle
            self.target = target
            self.detection = detection
            self.existing = existing
            self.ssid = ssid
            self.credential = credential
            self.shipsFirmware = shipsFirmware
            self.boardChoices = boardChoices
            self.hardwareIDKnown = hardwareIDKnown
            self.boardBeingRead = boardBeingRead
            self.bundleProblem = bundleProblem
            self.alreadyAddedAs = alreadyAddedAs
            self.chosenBoard = chosenBoard
            self.boardFirmwareVersion = boardFirmwareVersion
            self.boardFirmwareSource = boardFirmwareSource
            self.unavailableReason = unavailableReason
        }
    }

    // MARK: - the serial half

    /// One configuration command to send over the cable after the flash.
    public struct ConfigStep: Equatable, Sendable {
        public enum Kind: String, Equatable, Sendable {
            case name
            case wifi
        }

        public let kind: Kind
        /// The line to write, already built by `ConfigCommands`.
        public let command: String
        /// What to say while it is in flight.
        public let label: String
    }

    /// The commands to send, in the order they must be sent.
    ///
    /// WIFI GOES LAST, and the ordering is the whole reason this is a function
    /// rather than two calls at a call site. Both handlers in
    /// display_stream.ino end the same way - `Serial.flush(); delay(200);
    /// ESP.restart()` (CFGWIFI at :762, CFGNAME at :797) - so each one costs a
    /// reboot and a wait for the USB CDC device to come back. Sending the name
    /// last would mean the final reboot is the one that renames, and the board
    /// would arrive on the network under the name, reboot, and arrive again;
    /// sending WiFi last means the last reboot is the one that joins, which is
    /// the event the sidebar is waiting for.
    ///
    /// An empty name produces no name step at all rather than a step that sets
    /// an empty name: the firmware would sanitise it to nothing and fall back to
    /// espdisplay-XXXX, so sending it would spend a reboot to achieve what not
    /// sending it achieves.
    public static func configurationSteps(
        name: String, ssid: String, password: ConfigCommands.PasswordChange
    ) -> [ConfigStep] {
        var steps: [ConfigStep] = []
        let trimmedName = name.trimmingCharacters(in: .whitespacesAndNewlines)
        if !trimmedName.isEmpty {
            steps.append(ConfigStep(
                kind: .name,
                command: ConfigCommands.setName(trimmedName),
                label: "Naming the device \"\(trimmedName)\"…"))
        }
        steps.append(ConfigStep(
            kind: .wifi,
            command: ConfigCommands.setWifi(ssid: ssid, password: password),
            label: "Sending the WiFi credentials…"))
        return steps
    }
}

/// What onboarding would do with what the app currently knows, in words, and how
/// far it can get.
///
/// The same shape as `FirmwareUpdatePlan` and for the same two reasons: a view
/// cannot be tested, and the awkward answers here have to be told apart. "This
/// bundle has no image for this chip" is the wrong file; "this bundle is an
/// over-the-air bundle" is the right file for a different job; "the chip could
/// not be read" is neither, it is a board that is not listening. Each one has a
/// different fix and none of them is "cannot add device".
///
/// A DEFINITE CONTRADICTION REFUSES; MISSING INFORMATION DOES NOT - the stance
/// `classify_ota_target` takes in tools/espdisp.py and `availability` takes in
/// FirmwareBundle. So a chip that has not been read yet is a step to take, while
/// a chip that has been read and has no image is a refusal.
public struct UsbOnboardingPlan: Equatable, Sendable {
    public enum Action: Equatable, Sendable {
        /// Ready: write the firmware and then hand over the credentials.
        case flash
        /// Ready: the board already runs this firmware, so only credentials.
        case configureOnly
        /// No USB device is chosen. First thing the sheet asks for.
        case chooseDevice
        /// No serial port is chosen and none is connected either, which is a
        /// different sentence: nothing to pick, rather than nothing picked.
        case connectDevice
        /// The chip has not been read yet. A step, not a problem.
        case detectChip
        /// It was read and could not be determined.
        case chipUnreadable
        /// No firmware bundle at all: the app shipped without one and none was
        /// chosen.
        case chooseBundle
        /// The chip is known and the app's own firmware covers it, but which
        /// board this is has to be chosen first (a P4 whose model it does not
        /// report).
        case chooseBoard
        /// The chip is known, but more than one exact target can use it.
        case chooseTarget
        /// The selected exact target is absent or belongs to another chip.
        case noImageForTarget
        /// The bundle has no image for the chip on the cable. The wrong file.
        case noImageForChip
        /// The bundle carries an image for this chip but cannot bring up a blank
        /// board - a generation-1, over-the-air-only file.
        case bundleIsOTAOnly
        /// The esp32 core's esptool is not installed, so nothing can be written.
        case esptoolMissing
        /// No network chosen, so the board would come up unable to join.
        case chooseNetwork
        /// A network is chosen and its password has not been given.
        case enterPassword
        /// Configure-only was asked for, the board never answered, and esptool -
        /// which would verify it before anything is sent - is not installed.
        case boardNotAnswering
        /// Ready otherwise, but no stable hardware ID is known to key the
        /// display's record on.
        case identifyBoard
        /// The board is still being read; starting now would race that read.
        case readingBoard
        /// The chosen device already has a display in the sidebar.
        case alreadyAdded
    }

    public let headline: String
    public let detail: String
    public let action: Action
    /// "Upgrade", "Reinstall" or "Downgrade" when a flash's direction against
    /// the board's reported version is known.
    public let direction: String?

    public init(
        headline: String, detail: String, action: Action, direction: String? = nil
    ) {
        self.headline = headline
        self.detail = detail
        self.action = action
        self.direction = direction
    }

    /// Whether the sheet's confirm button may do anything.
    public var canStart: Bool {
        switch action {
        case .flash, .configureOnly:
            return true
        case .chooseDevice, .connectDevice, .detectChip, .chipUnreadable,
             .chooseBundle, .chooseBoard, .chooseTarget, .noImageForTarget,
             .noImageForChip, .bundleIsOTAOnly, .esptoolMissing, .chooseNetwork,
             .enterPassword, .boardNotAnswering, .identifyBoard, .readingBoard,
             .alreadyAdded:
            return false
        }
    }

    /// The verb on the button, so it says what will happen rather than "OK" for
    /// both a flash and a WiFi change.
    public var verb: String {
        switch action {
        case .configureOnly: return "Set Up WiFi"
        case .flash: return "\(direction ?? "Flash") and Add"
        default: return "Flash and Add"
        }
    }

    /// Whether this is a write to flash rather than a configuration change, which
    /// is what makes the confirmation deliberate.
    public var writesFlash: Bool { action == .flash }

    /// Classify.
    ///
    /// A READY PLAN STILL NEEDS A HARDWARE ID, checked last so the more specific
    /// step is the one shown first, and checked here rather than as a separate
    /// condition on the sheet's button, where it disabled the button and said
    /// nothing.
    public static func make(_ request: UsbOnboarding.Request) -> UsbOnboardingPlan {
        if let name = request.alreadyAddedAs {
            return UsbOnboardingPlan(
                headline: "Already added as \"\(name)\"",
                detail: "This device is already in the sidebar. Select "
                    + "\"\(name)\" there to change its WiFi or its firmware, or "
                    + "choose another USB device here.",
                action: .alreadyAdded)
        }
        let plan = classify(request)
        guard plan.canStart else { return plan }
        if request.boardBeingRead {
            return UsbOnboardingPlan(
                headline: "Reading the device…",
                detail: "The device is being asked what it is. This takes a few "
                    + "seconds, and starting meanwhile would talk over it.",
                action: .readingBoard)
        }
        guard !request.hardwareIDKnown else { return plan }
        var detail = "Every device is recorded under its own hardware "
            + "ID, and neither the device's firmware nor esptool has reported one. "
        if case .failed(let reason) = request.detection {
            detail += "esptool could not read the device: \(reason) "
        }
        detail += "Press the refresh button (↻) beside the USB device to read it "
            + "again."
        return UsbOnboardingPlan(
            headline: "Read the device's hardware ID",
            detail: detail,
            action: .identifyBoard)
    }

    private static func classify(_ request: UsbOnboarding.Request) -> UsbOnboardingPlan {
        // A port first, whatever the mode: everything below it talks to a board.
        if request.port.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
            guard !request.availablePorts.isEmpty else {
                return UsbOnboardingPlan(
                    headline: "Connect the device",
                    detail: "No USB serial device is connected to this Mac. Plug "
                        + "the device in with a data cable - a charge-only cable "
                        + "powers it without appearing here - and press Refresh.",
                    action: .connectDevice)
            }
            return UsbOnboardingPlan(
                headline: "Choose the USB device",
                detail: "Pick the device's serial device above. Nothing is sent to "
                    + "a device this app picked by itself, which is deliberate: "
                    + "esptool will choose one on its own if it is not told, and "
                    + "the wrong choice writes firmware to somebody's working "
                    + "device.",
                action: .chooseDevice)
        }

        switch request.mode {
        case .configureOnly:
            // AN UNANSWERED FIRST PROBE IS NOT PROOF THAT NOTHING IS THERE. A
            // board mid-boot, or one another program briefly held, looks the
            // same. The run asks again and reads the chip and MAC with esptool
            // before sending anything, so the only genuine block is having no
            // esptool to do that with.
            if case .silent = request.existing, case .missing = request.tool {
                return UsbOnboardingPlan(
                    headline: "Nothing answered on that device",
                    detail: "The device did not answer, and the esptool that would "
                        + "confirm which device it is before anything is sent is "
                        + "not installed - and flashing needs it too. Install it "
                        + "with \"arduino-cli core install esp32:esp32\".",
                    action: .boardNotAnswering)
            }
            if let plan = networkPlan(request) { return plan }
            if case .silent = request.existing {
                return UsbOnboardingPlan(
                    headline: "Send the WiFi credentials",
                    detail: "The device did not answer when it was first asked, so it "
                        + "is asked again, and its chip and MAC are read, before "
                        + "anything is sent. Its credentials for \"\(request.ssid)\" "
                        + "then go over the cable and it restarts and joins. The "
                        + "firmware on it is left alone; if it is blank or runs "
                        + "something else, nothing is sent and the reason is shown.",
                    action: .configureOnly)
            }
            return UsbOnboardingPlan(
                headline: "Send the WiFi credentials",
                detail: describeExisting(request.existing)
                    + "Its credentials for \"\(request.ssid)\" are sent over the "
                    + "cable, and it restarts and joins. The firmware on it is "
                    + "left alone.",
                action: .configureOnly)

        case .flashAndConfigure:
            // The tool before the chip, because reading the chip is itself an
            // esptool run: without it there is no detection to wait for.
            if case .missing(let searched) = request.tool {
                return UsbOnboardingPlan(
                    headline: "The esp32 core is not installed",
                    detail: "Writing a device over USB uses the esptool that comes "
                        + "with the Arduino esp32 core, and it was not found"
                        + describeSearched(searched)
                        + " Install it with \"arduino-cli core install "
                        + "esp32:esp32\". Until then, tools/espdisp.py flash does "
                        + "the same job from a terminal.",
                    action: .esptoolMissing)
            }
            if request.bundle == nil, !request.shipsFirmware {
                return UsbOnboardingPlan(
                    headline: "No firmware to write",
                    detail: request.bundleProblem.map {
                        $0 + " Choose an .espdispfw file instead."
                    } ?? ("This copy of the app did not come with a firmware "
                        + "bundle, so choose an .espdispfw file - or build one "
                        + "with tools/espdisp.py bundle."),
                    action: .chooseBundle)
            }
            switch request.detection {
            case .notAttempted:
                return UsbOnboardingPlan(
                    headline: "Read the device",
                    detail: "The chip is read off the device rather than chosen "
                        + "from a list, so the right image is written whichever "
                        + "device this is.",
                    action: .detectChip)
            case .failed(let reason):
                return UsbOnboardingPlan(
                    headline: "Could not tell what this device is",
                    detail: "esptool could not read the chip: \(reason) A device "
                        + "in the middle of booting, a cable that only carries "
                        + "power, or another program holding the port all look "
                        + "like this. Press the refresh button (↻) to read it "
                        + "again, or use "
                        + "\"Repair a Device\", which writes the firmware through the "
                        + "chip's own bootloader for the device you choose.",
                    action: .chipUnreadable)
            case .detected(let chip, _):
                guard let bundle = request.bundle else {
                    let boards = request.boardChoices.map {
                        GeneratedBoardCatalog.boardNameByProfile[$0] ?? $0
                    }
                    if let chosen = request.chosenBoard, !chosen.isEmpty {
                        let named = GeneratedBoardCatalog.boardNameByProfile[chosen]
                            ?? chosen
                        return UsbOnboardingPlan(
                            headline: "No image for \(named) in this firmware",
                            detail: "The firmware loaded here has no "
                                + "\(chip) image for \(named). Choose another device "
                                + "model, or an .espdispfw file that includes it.",
                            action: .noImageForChip)
                    }
                    guard !boards.isEmpty else {
                        return UsbOnboardingPlan(
                            headline: "Nothing in this firmware for this device",
                            detail: "This device is an \(chip), and the firmware that "
                                + "is loaded has no usable image for it"
                                + (request.unavailableReason.map { ": \($0)" } ?? "")
                                + ". Choose an .espdispfw file that includes \(chip), "
                                + "or another catalog folder.",
                            action: .noImageForChip)
                    }
                    return UsbOnboardingPlan(
                        headline: "Choose which device this is",
                        detail: "esptool read an \(chip), and the chip alone does "
                            + "not say which device this is, so the device "
                            + "is named before anything is written. "
                            + "Choose it under Device model: "
                            + boards.joined(separator: ", ") + ".",
                        action: .chooseBoard)
                }
                let compatibleTargets = Array(Set(bundle.images
                    .filter { $0.chip == chip }
                    .flatMap(\.targets))).sorted()
                guard !compatibleTargets.isEmpty else {
                    return UsbOnboardingPlan(
                        headline: "Nothing in this firmware for this device",
                        detail: "This device is an \(chip). The bundle carries "
                            + "\(describe(bundle.chips)). Choose a bundle that "
                            + "includes \(chip), or build one with "
                            + "tools/espdisp.py bundle --family <family>.",
                        action: .noImageForChip)
                }

                let target: String
                if let selected = request.target?.trimmingCharacters(
                    in: .whitespacesAndNewlines), !selected.isEmpty {
                    guard let image = bundle.image(forTarget: selected),
                          image.chip == chip
                    else {
                        return UsbOnboardingPlan(
                            headline: "That target does not match this device",
                            detail: "The selected target \(selected) is not a \(chip) "
                                + "image in this bundle. Choose one of "
                                + "\(compatibleTargets.joined(separator: ", ")).",
                            action: .noImageForTarget)
                    }
                    target = selected
                } else if chip == "esp32c6", compatibleTargets.contains("c6") {
                    // C6 has one exact target, so its chip identifies it safely.
                    target = "c6"
                } else {
                    return UsbOnboardingPlan(
                        headline: "Choose the exact firmware target",
                        detail: "esptool identified the \(chip), but that does not "
                            + "distinguish its attached screen and pin layout. "
                            + "Choose \(compatibleTargets.joined(separator: " or ")) "
                            + "before anything is written.",
                        action: .chooseTarget)
                }

                guard let writes = bundle.flashPlan(forTarget: target) else {
                    return UsbOnboardingPlan(
                        headline: "This bundle cannot set up a blank device",
                        detail: "The \(target) image does not carry the bootloader, "
                            + "partition table and boot_app0 a device that has never "
                            + "been flashed also needs. It is still a good "
                            + "over-the-air update. Build a current one with "
                            + "tools/espdisp.py bundle.",
                        action: .bundleIsOTAOnly)
                }
                if let plan = networkPlan(request) { return plan }
                let bytes = writes.reduce(0) { $0 + $1.payload.count }
                let version = bundle.firmwareBuild.map {
                    "\(bundle.firmwareVersion)+\($0)"
                } ?? bundle.firmwareVersion
                let reported = request.boardFirmwareVersion?
                    .trimmingCharacters(in: .whitespacesAndNewlines)
                    .nilIfEmpty
                let direction = reported.flatMap {
                    flashDirection(
                        bundleVersion: bundle.firmwareVersion,
                        bundleBuild: bundle.firmwareBuild,
                        bundleSource: FirmwareSourceIdentity(bundle: bundle),
                        boardVersion: $0,
                        boardSource: request.boardFirmwareSource)
                }
                let headline: String
                switch direction {
                case "Upgrade": headline = "Upgrade to \(version) for \(target)"
                case "Reinstall": headline = "Reinstall \(version) for \(target)"
                case "Downgrade": headline = "Downgrade to \(version) for \(target)"
                default: headline = "Write \(version) for \(target)"
                }
                let versionNote: String
                if let reported {
                    let build = request.boardFirmwareSource.map {
                        " (build \($0.summary))"
                    } ?? ""
                    versionNote = direction == nil
                        ? "The device reports \(reported)\(build), which cannot be "
                            + "placed against \(version): it may be a different "
                            + "build of the same version, an upgrade or a "
                            + "downgrade. Flashing is still offered. "
                        : "The device reports \(reported)\(build). "
                } else {
                    versionNote = ""
                }
                return UsbOnboardingPlan(
                    headline: headline,
                    detail: versionNote + describeExisting(request.existing)
                        + "\(writes.count) parts, \(bytes) bytes, are written in "
                        + "one go at the addresses the bundle carries. The image "
                        + "targets \(target) and its chip matches \(chip). Then the "
                        + "credentials for \"\(request.ssid)\" go over the same "
                        + "cable and the device restarts, joins, and appears in "
                        + "the sidebar by itself.",
                    action: .flash,
                    direction: direction)
            }
        }
    }

    /// The network check, shared by both modes so they cannot drift.
    ///
    /// A board with no credentials boots into whatever `wifi_config.h` its builder
    /// compiled in - possibly somebody else's network, possibly the checked-in
    /// placeholders - and then never appears in the sidebar. Refusing here is what
    /// makes the flow end where the user expects it to.
    private static func networkPlan(_ request: UsbOnboarding.Request) -> UsbOnboardingPlan? {
        if request.ssid.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
            return UsbOnboardingPlan(
                headline: "Choose the WiFi network",
                detail: "The device needs credentials of its own to reach this Mac. "
                    + "The images in a bundle carry whatever network their builder "
                    + "compiled in, which is why they are sent separately, and the "
                    + "device's own saved network wins on the next boot.",
                action: .chooseNetwork)
        }
        if request.credential == .incomplete {
            return UsbOnboardingPlan(
                headline: "Enter the password for \"\(request.ssid)\"",
                detail: "Or say the network is open, if it has no password. A blank "
                    + "field is not read as an open network here: sending an empty "
                    + "password to a board that needs one leaves it unable to join "
                    + "and nothing on screen to say why.",
                action: .enterPassword)
        }
        return nil
    }

    /// "Upgrade", "Reinstall" or "Downgrade" for writing a bundle over what
    /// the board reports, or nil when the two cannot honestly be placed.
    ///
    /// Different version cores order by number. The SAME core is only a
    /// reinstall when it is provably the same build: the same clean commit
    /// (`src=` against the bundle's `source_commit`), or the same build number,
    /// or - with no build evidence on either side at all - the same release.
    /// Two builds of one version are never ordered by build number: the board
    /// does not report one, and `rev-list --count` numbers from different
    /// branches do not order. A reported `2.0.0+369.g04ac678` reads as core
    /// 2.0.0, build 369.
    public static func flashDirection(
        bundleVersion: String, bundleBuild: UInt32?,
        bundleSource: FirmwareSourceIdentity? = nil,
        boardVersion: String, boardSource: FirmwareSourceIdentity? = nil
    ) -> String? {
        let parts = boardVersion.split(
            separator: "+", maxSplits: 1, omittingEmptySubsequences: false)
        guard let core = parts.first.map(String.init), !core.isEmpty else { return nil }
        let boardBuild = parts.count > 1
            ? UInt32(parts[1].prefix { $0.isASCII && $0.isNumber })
            : nil
        switch FirmwareVersion.compare(bundleVersion, to: core) {
        case .newer: return "Upgrade"
        case .older: return "Downgrade"
        case .incomparable: return nil
        case .same:
            if let bundleSource, let boardSource {
                return bundleSource == boardSource && !boardSource.dirty
                    ? "Reinstall" : nil
            }
            switch (bundleBuild, boardBuild) {
            case let (bundle?, board?): return bundle == board ? "Reinstall" : nil
            case (nil, nil):
                return bundleSource == nil && boardSource == nil ? "Reinstall" : nil
            default: return nil
            }
        }
    }

    private static func describeExisting(_ existing: UsbOnboarding.ExistingFirmware) -> String {
        switch existing {
        case .answered(let name, _) where !name.isEmpty:
            return "This board already runs this firmware and calls itself "
                + "\"\(name)\". "
        case .answered:
            return "This board already runs this firmware and has no name yet. "
        case .silent, .notChecked:
            return ""
        }
    }

    private static func describeSearched(_ searched: [String]) -> String {
        guard !searched.isEmpty else { return "." }
        return " under \(searched.joined(separator: " or "))."
    }

    /// `esp32c6`, or `esp32c6 and esp32s3`. Same phrasing as
    /// `FirmwareUpdatePlan.describe`, so a bundle described in two places reads
    /// the same way twice.
    private static func describe(_ chips: [String]) -> String {
        switch chips.count {
        case 0: return "no images at all"
        case 1: return "an image for \(chips[0])"
        default:
            let last = chips[chips.count - 1]
            let rest = chips.dropLast().joined(separator: ", ")
            return "images for \(rest) and \(last)"
        }
    }
}

private extension String {
    var nilIfEmpty: String? { isEmpty ? nil : self }
}

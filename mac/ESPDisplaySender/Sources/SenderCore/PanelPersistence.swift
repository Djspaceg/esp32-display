import Foundation
import SenderProtocol

/// The durable half of a panel record.
///
/// Identity, user settings, and immutable board facts live here. Momentary
/// readings such as signal strength, uptime, free heap, pacing, frame counters,
/// brightness, flip, sleep, and pause state remain live-only, because restoring
/// those from disk presents old telemetry as current.
struct PersistedPanel: Codable, Equatable {
    /// Bonjour service name. Still the live routing key, so it is stored to
    /// reattach a record to a session before EINF arrives with the hardware ID.
    var serviceName: String
    /// Shown in the UI, set by the device's own name or by an explicit rename.
    var displayName: String
    /// When the user added this record. Optional only so files from builds that
    /// predate the field continue to decode.
    var dateAdded: Date?
    /// Stable across renames and re-flashes; the real identity of the panel.
    var hardwareID: String?
    /// The hardware ID the board reported over USB. No serial path is stored:
    /// ports are paired with records by the ID a board reports, each time it
    /// is plugged in. Files that still carry a `usbPort` decode with it ignored.
    var usbHardwareID: String?
    /// `PanelSnapshot.usbSerialNumbers`, absent when none is known.
    var usbSerialNumbers: [String]?
    /// Last known address, kept as a hint for the UI while offline.
    var address: String?
    /// When the panel was last heard from, so "last seen" survives a restart.
    var lastSeen: Date?
    /// Fixed hardware facts learned from mDNS, CFGSHOW, or EINF. Each is
    /// optional so old records decode and older app versions ignore these keys.
    /// A new live report replaces these saved values.
    var geometry: PanelGeometry?
    var chip: String?
    var target: String?
    var profile: String?
    var partition: String?
    var capabilitiesRaw: UInt32?
    /// `true` only when the device explicitly reported `res=0x0`. Optional so
    /// old records continue to mean "not reported".
    var reportedNoScreen: Bool?
    /// What the user chose this panel should show, absent for automatic. Stored
    /// in the same shape as a `devices.json` entry.
    var source: SourceSpec?
    /// Lines the panel shows on its own status card while nothing is driving it.
    var idleText: String?
    /// Which gesture bindings the user chose, absent for the default. Absent
    /// rather than always written for the same reason `source` is: a record that
    /// only says "the default" is noise, and an older file that predates presets
    /// should load as the default rather than fail to decode.
    var gesturePreset: GesturePreset?
    /// The user's own input assignments, input number to function token,
    /// absent when there are none. A token this build cannot name (from a
    /// newer app) is dropped on load rather than failing the record.
    var inputAssignments: [String: String]?
    /// The display speaker's volume, absent for the default, the same way
    /// `gesturePreset` records its default.
    var speakerVolume: Double?

    init(snapshot: PanelSnapshot) {
        serviceName = snapshot.serviceName
        displayName = snapshot.displayName
        dateAdded = Date(
            timeIntervalSince1970:
                snapshot.dateAdded.timeIntervalSince1970.rounded(.down))
        hardwareID = snapshot.hardwareID
        usbHardwareID = snapshot.usbHardwareID
        usbSerialNumbers = snapshot.usbSerialNumbers.isEmpty
            ? nil : snapshot.usbSerialNumbers
        address = snapshot.address
        lastSeen = snapshot.lastSeen
        let details = snapshot.rememberedDetails
        geometry = details.geometry
        chip = details.chip
        target = details.target
        profile = details.profile
        partition = details.partition
        capabilitiesRaw = details.capabilitiesRaw
        reportedNoScreen = snapshot.reportedNoScreen ? true : nil
        source = snapshot.source.spec
        idleText = snapshot.idleText.isEmpty ? nil : snapshot.idleText
        gesturePreset = snapshot.gesturePreset == .standard
            ? nil : snapshot.gesturePreset
        inputAssignments = snapshot.inputAssignments.isEmpty
            ? nil
            : Dictionary(uniqueKeysWithValues: snapshot.inputAssignments.map {
                (String($0.key.rawValue), $0.value.token)
            })
        let volume = PanelSpeakerVolume.clamped(snapshot.speakerVolume)
        speakerVolume = volume == PanelSpeakerVolume.default ? nil : volume
    }

    /// Rebuild a runtime snapshot. Everything not persisted starts at its
    /// default, so a freshly loaded panel reads as offline with no telemetry
    /// until the device actually reports in.
    var snapshot: PanelSnapshot {
        var panel = PanelSnapshot(
            serviceName: serviceName,
            displayName: displayName,
            dateAdded: dateAdded ?? lastSeen ?? .distantPast,
            hardwareID: hardwareID,
            address: address,
            usbHardwareID: usbHardwareID,
            lastSeen: lastSeen)
        panel.reportedNoScreen = reportedNoScreen ?? false
        if !panel.reportedNoScreen {
            panel.geometry = geometry
                ?? profile.flatMap { GeneratedBoardCatalog.geometryByProfile[$0] }
                ?? Self.geometryRecovered(from: source)
        }
        panel.chip = chip
        panel.target = target
        panel.profile = profile
        panel.partition = partition
        panel.capabilitiesRaw = capabilitiesRaw ?? 0
        panel.applyProfileRoundness()
        panel.usbSerialNumbers = usbSerialNumbers ?? []
        panel.source = PanelSource(source)
        panel.normalizeRoundSource()
        panel.idleText = idleText ?? ""
        panel.gesturePreset = gesturePreset ?? .standard
        for (input, token) in inputAssignments ?? [:] {
            guard let raw = UInt8(input),
                  let gesture = DeviceProtocol.TouchGesture(rawValue: raw),
                  let function = InputFunction(token: token)
            else { continue }
            panel.inputAssignments[gesture] = function
        }
        panel.speakerVolume = PanelSpeakerVolume.clamped(
            speakerVolume ?? PanelSpeakerVolume.default)
        return panel
    }

    /// Recover only an exact whole-number region scale. A freely resized
    /// rectangle supplies merely an aspect ratio, which is not enough evidence
    /// to invent a panel resolution.
    private static func geometryRecovered(from source: SourceSpec?) -> PanelGeometry? {
        guard let region = PanelSource(source).region else { return nil }
        let candidates = Set(GeneratedBoardCatalog.geometryByProfile.values).filter {
            geometry in
            let horizontal = region.width / CGFloat(geometry.width)
            let vertical = region.height / CGFloat(geometry.height)
            let scale = horizontal.rounded()
            return scale >= 1
                && abs(horizontal - scale) < 0.001
                && abs(vertical - scale) < 0.001
        }
        return candidates.count == 1 ? candidates.first : nil
    }
}

/// Facts that describe a board rather than its momentary connection or
/// telemetry. Kept separate from `PersistedPanel` so runtime paths can decide
/// whether a newly learned fixed fact warrants an immediate save.
struct RememberedPanelDetails: Equatable {
    var geometry: PanelGeometry?
    var chip: String?
    var target: String?
    var profile: String?
    var partition: String?
    var capabilitiesRaw: UInt32?

    var isEmpty: Bool {
        geometry == nil && chip == nil && target == nil && profile == nil
            && partition == nil && capabilitiesRaw == nil
    }
}

/// Reading and writing the durable records. Split out from `PanelManager` so
/// the manager decides *when* to save while this decides *how*, and so failures
/// are returned rather than swallowed: the file holds the user's display names
/// and stable USB-device assignments, and losing it silently is not acceptable.
enum PanelStore {
    static var defaultURL: URL? {
        FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)
            .first?
            .appendingPathComponent("ESPDisplaySender", isDirectory: true)
            .appendingPathComponent("panels.json")
    }

    /// A missing file is the normal first-run case and reports no failure. A
    /// file that exists but cannot be read or decoded does, because that means
    /// settings the user entered are about to be silently dropped.
    static func load(from url: URL?) -> (records: [PersistedPanel], failure: String?) {
        guard let url, FileManager.default.fileExists(atPath: url.path) else {
            return ([], nil)
        }
        do {
            let data = try Data(contentsOf: url)
            return (try JSONDecoder.espDisplay.decode([PersistedPanel].self, from: data), nil)
        } catch {
            return ([], error.localizedDescription)
        }
    }

    static func save(_ records: [PersistedPanel], to url: URL) throws {
        let data = try JSONEncoder.espDisplay.encode(records)
        try FileManager.default.createDirectory(
            at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
        try data.write(to: url, options: .atomic)
    }
}

extension JSONEncoder {
    static var espDisplay: JSONEncoder {
        let encoder = JSONEncoder()
        encoder.dateEncodingStrategy = .iso8601
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        return encoder
    }
}

extension JSONDecoder {
    /// Files written before persistence was split still contain the full
    /// snapshot. Unknown keys are ignored during decoding, so those files load
    /// as `PersistedPanel` records without a migration step and the stale
    /// telemetry they carry is dropped on the way in.
    static var espDisplay: JSONDecoder {
        let decoder = JSONDecoder()
        decoder.dateDecodingStrategy = .iso8601
        return decoder
    }
}

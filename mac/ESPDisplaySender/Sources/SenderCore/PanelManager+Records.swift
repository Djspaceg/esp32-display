import AppKit
import Foundation
import Network
import ScreenCaptureKit
import SenderProtocol

/// Record lifecycle: discovery, session registration, hardware-ID
/// identity binding and service-name migration, and removal. The
/// invariants that keep one physical board attached to exactly one
/// sidebar record live here.
extension PanelManager {
    func noteDiscovery(_ devices: [DeviceBrowser.Device]) {
        let visible = Set(devices.map(\.name))
        var correctedRegion = false
        var learnedFixedDetails = false
        unownedServiceNames.formIntersection(visible)
        for index in panels.indices {
            let isVisible = visible.contains(panels[index].serviceName)
            panels[index].discovered = isVisible
            if !isVisible {
                // Connection-scoped announcements leave with the service. Fixed
                // board facts stay on the saved record so an offline device can
                // still be framed and described; a fresh report replaces them.
                panels[index].liveChip = nil
                panels[index].liveTarget = nil
                panels[index].liveProfile = nil
                panels[index].livePartition = nil
                panels[index].announcedSSID = nil
                panels[index].announcedAt = nil
            }
        }
        // Discovery attaches live state to records; it does not create records.
        // A physical board becomes a sidebar item only through Add Display over
        // USB, where its stable hardware ID is established first. Records loaded
        // from older versions are grandfathered and continue matching by their
        // saved service name until EINF confirms the hardware ID.
        // Recorded after the append loop so it reaches panels that already
        // existed - a panel restored from disk, or one whose first browse result
        // arrived before its TXT query answered.
        //
        // Only written when the record is there. NWBrowser can report a service
        // and then report it again with metadata attached, so overwriting with
        // nil would let the second-best result erase a chip that had already
        // arrived, and there is no such thing as a panel that stops knowing
        // which chip it is.
        //
        // Indexed rather than routed through updatePanel, which creates a row
        // for a name it does not find: a superseded service name must not come
        // back as a second row for a panel that has already been renamed.
        for device in devices where device.metadata.chip != nil {
            guard let index = panels.firstIndex(where: { $0.serviceName == device.name })
            else { continue }
            if panels[index].chip != device.metadata.chip {
                panels[index].chip = device.metadata.chip
                learnedFixedDetails = true
            }
            panels[index].liveChip = device.metadata.chip
        }
        // The build travels with `fw`: a result that carries a version speaks
        // for the firmware announcing it, so its `src` (or lack of one) replaces
        // what was there. A result without `fw` says nothing about either.
        for device in devices {
            guard let version = device.metadata.firmwareVersion,
                  let index = panels.firstIndex(where: { $0.serviceName == device.name })
            else { continue }
            panels[index].noteFirmwareSource(
                device.metadata.firmwareSource, reportedWith: version)
        }
        for device in devices where device.metadata.target != nil {
            guard let index = panels.firstIndex(where: { $0.serviceName == device.name })
            else { continue }
            if panels[index].target != device.metadata.target {
                panels[index].target = device.metadata.target
                learnedFixedDetails = true
            }
            panels[index].liveTarget = device.metadata.target
        }
        for device in devices where device.metadata.profile != nil {
            guard let index = panels.firstIndex(where: { $0.serviceName == device.name })
            else { continue }
            if panels[index].profile != device.metadata.profile {
                panels[index].profile = device.metadata.profile
                learnedFixedDetails = true
            }
            panels[index].liveProfile = device.metadata.profile
        }
        for device in devices where device.metadata.partition != nil {
            guard let index = panels.firstIndex(where: { $0.serviceName == device.name })
            else { continue }
            if panels[index].partition != device.metadata.partition {
                panels[index].partition = device.metadata.partition
                learnedFixedDetails = true
            }
            panels[index].livePartition = device.metadata.partition
        }
        for device in devices where device.metadata.capabilities != nil {
            guard let index = panels.firstIndex(where: { $0.serviceName == device.name }),
                  let capabilities = device.metadata.capabilities
            else { continue }
            if panels[index].capabilitiesRaw != capabilities.rawValue {
                panels[index].capabilitiesRaw = capabilities.rawValue
                learnedFixedDetails = true
            }
        }
        // A profile is generated from the same board descriptors as firmware
        // and the catalog. It supplies a retained bezel shape only when this
        // advertisement did not explicitly report the live capability bits.
        for device in devices
        where device.metadata.profile != nil && device.metadata.capabilities == nil {
            guard let index = panels.firstIndex(where: { $0.serviceName == device.name })
            else { continue }
            if panels[index].applyProfileRoundness() {
                learnedFixedDetails = true
            }
        }
        // The joined network, announced while the panel is on WiFi. Kept like
        // the records above when a later result omits it, and in its own field
        // so a cached announcement cannot overwrite a newer USB report.
        for device in devices where device.metadata.ssid != nil {
            guard let index = panels.firstIndex(where: { $0.serviceName == device.name })
            else { continue }
            guard panels[index].announcedSSID != device.metadata.ssid else { continue }
            panels[index].announcedSSID = device.metadata.ssid
            panels[index].announcedAt = Date()
        }
        // The resolution takes the same treatment and for the same reason: a
        // second browse result without metadata must not erase a `res` that has
        // already arrived. A panel does not stop knowing its own screen size.
        // A board that announces no screen has no geometry to keep, whatever a
        // USB identity or an earlier result suggested.
        for device in devices where device.metadata.reportsNoScreen {
            guard let index = panels.firstIndex(where: { $0.serviceName == device.name })
            else { continue }
            if !panels[index].reportedNoScreen {
                panels[index].reportedNoScreen = true
                learnedFixedDetails = true
            }
            if panels[index].geometry != nil {
                panels[index].geometry = nil
                learnedFixedDetails = true
            }
        }
        for device in devices where device.metadata.geometry != nil {
            guard let index = panels.firstIndex(where: { $0.serviceName == device.name })
            else { continue }
            guard let geometry = device.metadata.geometry else { continue }
            if panels[index].reportedNoScreen {
                panels[index].reportedNoScreen = false
                learnedFixedDetails = true
            }
            if panels[index].geometry != geometry {
                panels[index].geometry = geometry
                learnedFixedDetails = true
            }
            if let region = panels[index].source.region,
               !region.matchesAspect(of: geometry) {
                let aligned = region.realigned(to: geometry)
                panels[index].source = .region(aligned)
                panels[index].sourceDescription = PanelSource.region(aligned).label
                sessions[device.name]?.useRegion(aligned)
                correctedRegion = true
            }
            followRotationAwaitingGeometry(for: device.name)
            alignRegionToRotation(for: device.name)
        }
        for index in panels.indices where panels[index].normalizeRoundSource() {
            guard let region = panels[index].source.region else { continue }
            sessions[panels[index].serviceName]?.useRegion(region)
            correctedRegion = true
            learnedFixedDetails = true
        }
        if correctedRegion {
            refreshPreviewDriver()
        }
        if correctedRegion || learnedFixedDetails { persistIfNeeded(force: true) }
        sortPanels()
        if selectedServiceName == nil {
            selectedServiceName = panels.first?.serviceName
        }
    }

    func hasRecord(forServiceName serviceName: String) -> Bool {
        panels.contains { $0.serviceName == serviceName }
            && !supersededServiceNames.contains(serviceName)
    }

    func shouldLaunchDiscoveredService(_ serviceName: String) -> Bool {
        guard !supersededServiceNames.contains(serviceName),
              !unownedServiceNames.contains(serviceName)
        else { return false }
        if hasRecord(forServiceName: serviceName) { return true }
        // A record may have been renamed outside this process. One paused
        // provisional session obtains EINF so the stable hardware ID can bind
        // it; non-matches are suppressed above.
        return panels.contains { stableHardwareID(of: $0) != nil }
    }


    func register(
        _ session: DeviceSession,
        allowUnowned: Bool = false,
        provisional: Bool = false
    ) {
        guard !supersededServiceNames.contains(session.name) else {
            session.stop()
            return
        }
        let ownsName = panels.contains { $0.serviceName == session.name }
        guard ownsName || provisional else {
            if !allowUnowned { session.stop() }
            return
        }
        sessions[session.name] = session
        session.setFPS(settings.fps)
        if let rotation = panels.first(where: { $0.serviceName == session.name })?.rotation {
            session.setPanelRotation(rotation)
        }
        session.applyPacing(
            spacingMicros: settings.spacingMicros, adaptive: settings.adaptivePacing)
        session.applyTileQuality(settings.tileQuality)
        session.applyAudio(tuning: settings.audioTuning)
        session.setAudioDownlink(macAudio.downlinks.source(for: session.name))
        if let volume = panels.first(where: { $0.serviceName == session.name })?
            .speakerVolume {
            session.setSpeakerVolume(volume)
        }
        // No frames leave until EINF proves this service is the owned hardware.
        session.setPaused(true)
        if session.name == previewFocus {
            session.setPreviewEnabled(true)
        }
        if ownsName { refreshPreviewDriver() }
    }

    func retire(_ serviceName: String, sessionID: UUID? = nil) {
        if let sessionID, sessions[serviceName]?.id != sessionID { return }
        sessions[serviceName] = nil
        pendingTelemetry[serviceName] = nil
        telemetryThrottle.forget(serviceName)
        if previewFocus == serviceName { preview.clearFrame() }
        // No session left to preview from, so the stand-in takes over.
        defer { refreshPreviewDriver() }
        guard !supersededServiceNames.contains(serviceName) else { return }
        updatePanel(serviceName) { panel in
            panel.discovered = false
            panel.awaitingIdentity = false
            panel.displayFPS = 0
            panel.captureStatus = .failed(DeviceReachabilityText.noSession)
            panel.audioStatus = nil
            // Said as a schedule, because it is one: `SessionRegistry` offers
            // the name again after its cooldown even if discovery never
            // reports a change.
            panel.lastError = DeviceReachabilityText.retrying
        }
    }


    func canForget(_ serviceName: String) -> Bool {
        panels.contains { $0.serviceName == serviceName }
    }

    func forget(_ serviceName: String) {
        guard let index = panels.firstIndex(where: { $0.serviceName == serviceName })
        else { return }
        let panel = panels[index]
        supersededServiceNames.insert(serviceName)
        sessions.removeValue(forKey: serviceName)?.stop()
        commandedBrightness[serviceName] = nil
        lastTouchSequence[serviceName] = nil
        if pickerTarget == serviceName { pickerTarget = nil }
        if regionTarget == serviceName {
            regionSelector.hide()
            regionTarget = nil
            sourceBeforeRegion = nil
        }
        if let hardwareID = stableHardwareID(of: panel) {
            _ = setRememberedOTAPassword(nil, for: hardwareID)
            // Nothing is expected of a board without a record, so neither is a
            // copy of the presets.
            forgetWifiPresetSync(hardwareID: hardwareID)
            resolve(.wifiPresetSync, source: hardwareID)
        }
        panels.remove(at: index)
        if selectedServiceName == serviceName {
            let next = panels.isEmpty ? nil : min(index, panels.count - 1)
            selectedServiceName = next.map { panels[$0].serviceName }
        }
        persistIfNeeded(force: true)
    }

    func flushPersistence() {
        persistIfNeeded(force: true)
    }



    /// Whether this service's session is still under the identity hold that
    /// `register` puts on every new session. No session, nothing held.
    func sessionAwaitsIdentity(_ serviceName: String) -> Bool {
        guard let session = sessions[serviceName] else { return false }
        return !identityBoundSessionIDs.contains(session.id)
    }

    /// Lift a session's provisional pause on its FIRST identity bind only.
    /// EINF repeats every 2 seconds and every arrival re-binds, so unpausing
    /// unconditionally here silently undid any user pause within seconds of
    /// it being set - the "panel keeps un-pausing itself" bug.
    private func liftProvisionalPause(_ serviceName: String) {
        guard let session = sessions[serviceName],
              identityBoundSessionIDs.insert(session.id).inserted
        else { return }
        // Bound to its record only now: a session that arrived under a new
        // service name was registered before any record owned that name, so
        // it is still at the default volume rather than the saved one.
        if let volume = panels.first(where: { $0.serviceName == serviceName })?
            .speakerVolume {
            session.setSpeakerVolume(volume)
        }
        // A pause the user made during the hold is kept (`applyPaused`).
        let userPaused = panels.first(where: { $0.serviceName == serviceName })?
            .paused ?? false
        session.setPaused(userPaused)
        // What capture is really doing, read now: the status that follows can
        // be up to five seconds away, or never come while capture is stuck on
        // an unchanged state.
        let capture = session.captureStatus
        updatePanel(serviceName) { panel in
            panel.awaitingIdentity = false
            if !panel.paused { panel.captureStatus = capture }
        }
    }

    /// Bind a paused discovery session to one owned hardware record. Returns
    /// whether the record's service name migrated, or nil when this service is
    /// not owned and the provisional session was stopped.
    func bindSessionIdentity(
        hardwareID: String, serviceName: String
    ) -> Bool? {
        let actualID = ConfigCommands.canonicalHardwareID(hardwareID) ?? hardwareID
        if let exact = panels.first(where: { $0.serviceName == serviceName }) {
            let expectedID = stableHardwareID(of: exact)
            if let expectedID, expectedID != actualID {
                rejectProvisionalSession(serviceName)
                return nil
            }
            unownedServiceNames.remove(serviceName)
            liftProvisionalPause(serviceName)
            return false
        }

        let reconciled = reconcilePanelIdentity(
            hardwareID: actualID, serviceName: serviceName)
        guard panels.contains(where: { $0.serviceName == serviceName }) else {
            rejectProvisionalSession(serviceName)
            return nil
        }
        unownedServiceNames.remove(serviceName)
        liftProvisionalPause(serviceName)
        refreshPreviewDriver()
        return reconciled
    }

    private func rejectProvisionalSession(_ serviceName: String) {
        unownedServiceNames.insert(serviceName)
        sessions.removeValue(forKey: serviceName)?.stop()
        // The board behind this session was not this record's, so a knob it
        // reported is not this record's either.
        updatePanel(serviceName) {
            $0.awaitingIdentity = false
            $0.knobReported = false
        }
    }

    /// Migrate a persisted record when the same hardware reappears under a
    /// different Bonjour name. The service name remains the live routing key,
    /// while EINF's hardware ID preserves identity across USB renames.
    private func reconcilePanelIdentity(
        hardwareID: String, serviceName: String
    ) -> Bool {
        let targetID = ConfigCommands.canonicalHardwareID(hardwareID) ?? hardwareID
        guard let oldIndex = panels.firstIndex(where: {
            stableHardwareID(of: $0) == targetID && $0.serviceName != serviceName
        }) else { return false }

        let oldServiceName = panels[oldIndex].serviceName
        supersededServiceNames.remove(serviceName)
        supersededServiceNames.insert(oldServiceName)
        sessions[oldServiceName] = nil
        var migrated = panels.remove(at: oldIndex)
        migrated.serviceName = serviceName
        if let currentIndex = panels.firstIndex(where: { $0.serviceName == serviceName }) {
            let current = panels[currentIndex]
            migrated.discovered = current.discovered
            migrated.lastSeen = [migrated.lastSeen, current.lastSeen]
                .compactMap { $0 }
                .max()
            panels[currentIndex] = migrated
        } else {
            panels.append(migrated)
        }
        if selectedServiceName == oldServiceName {
            selectedServiceName = serviceName
        }
        sortPanels()
        return true
    }

}

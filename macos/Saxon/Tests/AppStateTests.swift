import Foundation
import Combine

// Replace UI-only effects so these checks never prompt for permission, show
// windows, change the menu bar, or type into the user's active application.
@MainActor final class CursorOverlayManager {
    static let shared = CursorOverlayManager()
    private(set) var isEnabled = true
    private(set) var mode = "none"
    func setEnabled(_ enabled: Bool) { isEnabled = enabled }
    func startMonitoring() {}
    nonisolated func stopMonitoring() {}
    func refreshAccessibility() {}
    func hideOverlay() { mode = "none" }
    func showRecordingOverlay() { mode = "recording" }
    func showTranscribingOverlay() { mode = "transcribing" }
}
@MainActor final class AnimatedMenuBarIcon {
    enum Mode { case idle, recording, loading, transcribing }
    static let shared = AnimatedMenuBarIcon()
    private(set) var animationEnabled = true
    func setAnimationEnabled(_ enabled: Bool) { animationEnabled = enabled }
    func setMode(_ mode: Mode) {}
}

@main struct AppStateTests {
    static func testUninstallCleanupFixtures() throws {
        let manager = FileManager.default
        let home = manager.temporaryDirectory.appendingPathComponent("SaxonUninstallTests-\(UUID().uuidString)")
        defer { try? manager.removeItem(at: home) }
        let root = home.appendingPathComponent(".config/karabiner", isDirectory: true)
        let assets = root.appendingPathComponent("assets/complex_modifications", isDirectory: true)
        try manager.createDirectory(at: assets, withIntermediateDirectories: true)

        let releaseDescription = "Saxon: F5 down starts, F5 up stops dictation"
        let devDescription = "Saxon Dev: F5 down starts, F5 up stops dictation"
        let owned: [String: Any] = ["description": releaseDescription, "manipulators": [["type": "basic"]]]
        let devOwned: [String: Any] = ["description": devDescription, "manipulators": [["type": "basic"]]]
        let userRule: [String: Any] = ["description": "User custom shortcut", "manipulators": [["type": "basic"]]]
        let legacyOwned: [String: Any] = ["description": "F5 triggers dictation start and stop", "manipulators": [[
            "type": "basic", "from": ["key_code": "f5"],
            "to": [["shell_command": "$HOME/bin/saxdictationctl f5-down"]],
            "to_after_key_up": [["shell_command": "$HOME/bin/saxdictationctl f5-up"]]
        ]]]
        let unrelatedLegacyLabel: [String: Any] = ["description": "F5 triggers dictation start and stop", "manipulators": [[
            "type": "basic", "from": ["key_code": "f5"], "to": [["key_code": "escape"]]
        ]]]
        let config: [String: Any] = ["profiles": [
            ["name": "Current", "complex_modifications": ["rules": [owned, userRule, devOwned, legacyOwned, unrelatedLegacyLabel]]],
            ["name": "Backup", "complex_modifications": ["rules": [owned, legacyOwned]]]
        ]]
        let configURL = root.appendingPathComponent("karabiner.json")
        try JSONSerialization.data(withJSONObject: config, options: [.prettyPrinted]).write(to: configURL)
        let assetURL = assets.appendingPathComponent("saxon-release.json")
        let asset: [String: Any] = ["title": "Saxon", "rules": [owned, userRule, legacyOwned, unrelatedLegacyLabel]]
        try JSONSerialization.data(withJSONObject: asset, options: [.prettyPrinted]).write(to: assetURL)

        let firstReport = UninstallCoordinator.cleanupKarabiner(home: home, profile: "release")
        precondition(!firstReport.contains(where: { $0.hasPrefix("FAILED") }))
        let cleaned = try JSONSerialization.jsonObject(with: Data(contentsOf: configURL)) as! [String: Any]
        let profiles = cleaned["profiles"] as! [[String: Any]]
        let activeRules = ((profiles[0]["complex_modifications"] as! [String: Any])["rules"] as! [[String: Any]])
        let backupRules = ((profiles[1]["complex_modifications"] as! [String: Any])["rules"] as! [[String: Any]])
        precondition(activeRules.contains(where: { $0["description"] as? String == devDescription }))
        precondition(activeRules.contains(where: { $0["description"] as? String == "User custom shortcut" }))
        precondition(activeRules.contains(where: { $0["description"] as? String == "F5 triggers dictation start and stop" }))
        precondition(!activeRules.contains(where: { $0["description"] as? String == releaseDescription }))
        precondition(!activeRules.contains(where: { ($0["manipulators"] as? [[String: Any]])?.first?["to_after_key_up"] != nil }))
        precondition(backupRules.isEmpty)
        let cleanedAsset = try JSONSerialization.jsonObject(with: Data(contentsOf: assetURL)) as! [String: Any]
        let assetRules = cleanedAsset["rules"] as! [[String: Any]]
        precondition(assetRules.count == 2)
        precondition(assetRules.contains(where: { $0["description"] as? String == "User custom shortcut" }))
        precondition(assetRules.contains(where: { $0["description"] as? String == "F5 triggers dictation start and stop" }))
        let backups = try manager.contentsOfDirectory(atPath: root.path).filter { $0.contains("saxon-uninstall-backup") }
        let assetBackups = try manager.contentsOfDirectory(atPath: assets.path)
            .filter { $0.contains("saxon-uninstall-backup") }
        precondition(backups.count == 1 && assetBackups.count == 1,
                     "Edited Karabiner configuration and asset should each be backed up")

        let afterFirstRun = try Data(contentsOf: configURL)
        let secondReport = UninstallCoordinator.cleanupKarabiner(home: home, profile: "release")
        precondition(!secondReport.contains(where: { $0.hasPrefix("FAILED") }))
        let afterSecondRun = try Data(contentsOf: configURL)
        let backupsAfterSecondRun = try manager.contentsOfDirectory(atPath: root.path)
            .filter { $0.contains("saxon-uninstall-backup") }
        let assetBackupsAfterSecondRun = try manager.contentsOfDirectory(atPath: assets.path)
            .filter { $0.contains("saxon-uninstall-backup") }
        precondition(afterSecondRun == afterFirstRun, "Repeated cleanup must be idempotent")
        precondition(backupsAfterSecondRun.count == 1 && assetBackupsAfterSecondRun.count == 1)

        let malformedHome = home.appendingPathComponent("Malformed", isDirectory: true)
        let malformedRoot = malformedHome.appendingPathComponent(".config/karabiner", isDirectory: true)
        try manager.createDirectory(at: malformedRoot, withIntermediateDirectories: true)
        let malformedURL = malformedRoot.appendingPathComponent("karabiner.json")
        let malformedData = Data("{ invalid".utf8)
        try malformedData.write(to: malformedURL)
        let malformedReport = UninstallCoordinator.cleanupKarabiner(home: malformedHome, profile: "release")
        precondition(malformedReport.contains(where: { $0.hasPrefix("FAILED") }))
        let unchangedMalformedData = try Data(contentsOf: malformedURL)
        precondition(unchangedMalformedData == malformedData)

        let symlinkHome = home.appendingPathComponent("Symlink", isDirectory: true)
        let symlinkRoot = symlinkHome.appendingPathComponent(".config/karabiner", isDirectory: true)
        let externalConfig = home.appendingPathComponent("external-karabiner.json")
        try manager.createDirectory(at: symlinkRoot, withIntermediateDirectories: true)
        let externalConfigData = try JSONSerialization.data(withJSONObject: config, options: [.prettyPrinted])
        try externalConfigData.write(to: externalConfig)
        let symlinkConfig = symlinkRoot.appendingPathComponent("karabiner.json")
        try manager.createSymbolicLink(at: symlinkConfig, withDestinationURL: externalConfig)
        let symlinkReport = UninstallCoordinator.cleanupKarabiner(home: symlinkHome, profile: "release")
        precondition(symlinkReport.contains(where: { $0.contains("symlinked path") }))
        let symlinkDestination = try manager.destinationOfSymbolicLink(atPath: symlinkConfig.path)
        let untouchedConfig = try Data(contentsOf: externalConfig)
        precondition(symlinkDestination == externalConfig.path && untouchedConfig == externalConfigData)

        let missingHome = home.appendingPathComponent("Missing", isDirectory: true)
        let missingReport = UninstallCoordinator.cleanupKarabiner(home: missingHome, profile: "release")
        precondition(missingReport.allSatisfy { !$0.hasPrefix("FAILED") })
        let repeatedMissingReport = UninstallCoordinator.cleanupKarabiner(home: missingHome, profile: "release")
        precondition(repeatedMissingReport == missingReport)

        let support = home.appendingPathComponent("Application Support/Saxon", isDirectory: true)
        let standardPaths = UninstallCoordinator.persistentDataCleanupPaths(
            mode: .standard, support: support, home: home, bundleID: "com.saxon.app", engineID: "com.saxon.engine")
        let completePaths = UninstallCoordinator.persistentDataCleanupPaths(
            mode: .complete, support: support, home: home, bundleID: "com.saxon.app", engineID: "com.saxon.engine")
        precondition(standardPaths.isEmpty, "Standard uninstall must preserve persistent user data")
        precondition(completePaths.contains(support) && completePaths.count == 3,
                     "Complete uninstall must include support data and both preference domains")
    }

    @MainActor static func main() async throws {
        try testUninstallCleanupFixtures()
        let fixtures = try String(contentsOfFile: CommandLine.arguments[1], encoding: .utf8)
        let responses = try fixtures.split(separator: "\n").map {
            try JSONDecoder().decode(IPCResponse.self, from: Data($0.utf8))
        }
        precondition(responses.count == 10 && responses.allSatisfy(\.ok))
        precondition(responses[0].output_mode?.mode == "clipboard")
        precondition(responses[0].injection != nil)
        precondition(responses[0].automatic_memory_management == true)
        precondition(responses[1].models?.count == 4)
        precondition(responses[1].storage?.models_installed == 1)
        precondition(responses[4].engine == "whisper")
        precondition(responses[5].voz != nil)
        precondition(responses[6].engine == "voz" && responses[7].engine == "voz")
        precondition(responses[8].local_engine == "voz")
        precondition(responses[9].engine == "whisper")

        let client = DaemonClient(socketPath: CommandLine.arguments[2])
        let suite = "SaxonAppStateTests-\(UUID().uuidString)"
        let preferences = UserDefaults(suiteName: suite)!
        defer { preferences.removePersistentDomain(forName: suite) }
        var copied: [String] = []
        let state = AppState(client: client, startPolling: false, preferences: preferences, copyTranscription: { text in
            copied.append(text)
            return true
        })
        precondition(state.cursorAnimationEnabled && state.menuBarAnimationEnabled)
        state.cursorAnimationEnabled = false
        precondition(!CursorOverlayManager.shared.isEnabled)
        precondition(AnimatedMenuBarIcon.shared.animationEnabled)
        state.menuBarAnimationEnabled = false
        precondition(!AnimatedMenuBarIcon.shared.animationEnabled)
        let restored = AppState(client: client, startPolling: false, preferences: preferences)
        precondition(!restored.cursorAnimationEnabled && !restored.menuBarAnimationEnabled)
        state.cursorAnimationEnabled = true
        state.menuBarAnimationEnabled = true
        precondition(CursorOverlayManager.shared.isEnabled && AnimatedMenuBarIcon.shared.animationEnabled)
        await state.connect()
        // The fixture deliberately starts with the old scalar status schema.
        precondition(state.daemonState == .ready && state.connectionError == nil)
        precondition(state.availableModels.count == 1 && state.modelStorage != nil)
        precondition(state.injectionStatus?.available == false)

        // Both UI surfaces read one daemon-backed setting. Failed loads must
        // leave the switch off; eject updates policy and load state together.
        _ = try await client.send(IPCRequest(command: "test_fail_warm"))
        await state.setWarmMode(true)
        precondition(!state.warmMode && state.operationError == "Could not load the model")
        _ = try await client.send(IPCRequest(command: "test_allow_warm"))
        await state.setWarmMode(true)
        precondition(state.warmMode && state.localModelLoaded && !state.isChangingWarmMode)
        await state.setInactivityTimeout(600)
        precondition(state.inactivityTimeout == 600)
        await state.ejectModel()
        precondition(!state.warmMode && !state.localModelLoaded)
        await state.setWarmMode(true)
        await state.setWarmMode(false)
        precondition(!state.warmMode && state.localModelLoaded)
        precondition(DaemonCommand.setWarmMode(enabled: true).timeout >= 120)

        precondition(state.automaticMemoryManagement)
        await state.setAutomaticMemoryManagement(false)
        precondition(!state.automaticMemoryManagement && !state.isSavingAutomaticMemoryManagement)
        precondition(state.localModelLoaded && !state.warmMode)
        _ = try await client.send(IPCRequest(command: "test_fail_memory_management"))
        await state.setAutomaticMemoryManagement(true)
        precondition(!state.automaticMemoryManagement && state.operationError == "Could not save memory management")
        _ = try await client.send(IPCRequest(command: "test_allow_memory_management"))
        await state.setAutomaticMemoryManagement(true)
        precondition(state.automaticMemoryManagement && state.operationError == nil)

        // Grant access outside the app, then choose Type while its cached
        // permission is still false. The fresh daemon check must win.
        _ = try await client.send(IPCRequest(command: "test_grant"))
        await state.setOutputMode(.stream)
        precondition(state.outputMode == .stream && state.operationError == nil)
        precondition(state.injectionStatus?.available == true)
        await state.requestInputInjection() // Must not prompt when already granted.

        // Revocation is noticed too; Copy must always remain selectable.
        _ = try await client.send(IPCRequest(command: "test_revoke"))
        await state.loadOutputMode()
        precondition(state.streamingNeedsPermission)
        await state.setOutputMode(.clipboard)
        precondition(state.outputMode == .clipboard)
        await state.setOutputMode(.stream)
        precondition(state.operationError != nil && state.outputMode == .clipboard)
        _ = try await client.send(IPCRequest(command: "test_grant"))
        await state.connect()
        precondition(state.injectionStatus?.available == true)
        precondition(state.operationError == nil)

        // A bad status response cannot suppress the independent model list.
        _ = try await client.send(IPCRequest(command: "test_bad_status"))
        state.availableModels = []
        await state.connect()
        precondition(state.availableModels.count == 1)
        precondition(state.modelInventoryError == nil)

        _ = try await client.send(IPCRequest(command: "test_good_status"))
        _ = await state.refreshStatus()
        var changes = 0
        let subscription = state.objectWillChange.sink { changes += 1 }
        for _ in 0..<5 { _ = await state.refreshStatus() }
        precondition(changes == 0, "Idle polling must not redraw an unchanged UI")
        subscription.cancel()

        _ = try await client.send(IPCRequest(command: "test_f5_down"))
        _ = await state.refreshStatus()
        precondition(state.lastShortcutEvent == "f5_down")
        precondition(state.shortcutFeedback == "F5 press reached Saxon")
        _ = try await client.send(IPCRequest(command: "test_f5_up"))
        _ = await state.refreshStatus()
        precondition(state.lastShortcutEvent == "f5_up")
        precondition(state.shortcutFeedback == "F5 release reached Saxon")

        _ = try await client.send(IPCRequest(command: "test_recording"))
        _ = await state.refreshStatus()
        precondition(CursorOverlayManager.shared.mode == "recording")
        _ = try await client.send(IPCRequest(command: "test_stream_error"))
        _ = await state.refreshStatus()
        precondition(state.operationError == "Typing permission was revoked")
        _ = try await client.send(IPCRequest(command: "test_ready"))
        _ = await state.refreshStatus()
        precondition(CursorOverlayManager.shared.mode == "none" && state.operationError == nil)

        // Show an inventory failure, retain the last good list, and recover.
        _ = try await client.send(IPCRequest(command: "test_bad_models"))
        await state.loadModels()
        precondition(state.modelInventoryError != nil && state.availableModels.count == 1)
        _ = try await client.send(IPCRequest(command: "test_good_models"))
        await state.loadModels()
        precondition(state.modelInventoryError == nil)

        // Voz can transcribe without a selected Whisper model.
        state.selectedModel = ""
        state.transcriptionEngine = "voz"
        state.vozStatus = try JSONDecoder().decode(VozStatus.self, from: Data(#"{"available":true,"downloaded":true}"#.utf8))
        precondition(!state.localModelLoaded && state.statusLabel == "Model Not Loaded")
        state.vozStatus = try JSONDecoder().decode(VozStatus.self, from: Data(#"{"available":true,"downloaded":true,"loaded":true}"#.utf8))
        precondition(state.localModelLoaded && state.statusLabel == "Ready")
        state.hasPendingRecording = true
        precondition(state.canTranscribe)
        await state.transcribeRecording()
        precondition(copied == ["The complete Voz transcript."])
        precondition(state.operationError == nil)
        precondition(!state.hasPendingRecording)

        // Streamed text must not overwrite the clipboard as well.
        await state.setOutputMode(.stream)
        state.hasPendingRecording = true
        await state.transcribeRecording()
        precondition(copied.count == 1)
        print("Swift IPC and AppState regression tests passed")
    }
}

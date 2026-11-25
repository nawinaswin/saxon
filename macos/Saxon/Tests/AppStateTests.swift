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
    enum Mode { case idle, recording, transcribing }
    static let shared = AnimatedMenuBarIcon()
    private(set) var animationEnabled = true
    func setAnimationEnabled(_ enabled: Bool) { animationEnabled = enabled }
    func setMode(_ mode: Mode) {}
}

@main struct AppStateTests {
    @MainActor static func main() async throws {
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

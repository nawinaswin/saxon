import SwiftUI
import AVFoundation

@MainActor
class AppState: ObservableObject {
    @Published var daemonState: DaemonState = .stopped
    // The model the user picked. This is a saved preference: it survives the app
    // quitting and does not imply the model is loaded.
    @Published var selectedModel = ""
    // The model actually resident in the daemon, empty when none is loaded.
    @Published var loadedModel = ""
    @Published var modelState: ModelState = .unloaded
    @Published var warmMode = false
    @Published var isRecording = false
    @Published var hasPendingRecording = false
    @Published var recordedSamples = 0
    @Published var isChangingRecording = false
    @Published var isTranscribing = false
    @Published var historyEntries: [TranscriptionEntry] = []
    @Published var retention: RetentionPolicy?
    @Published var playingEntryID: Int64?
    @Published var availableModels: [DaemonModelInfo] = []
    @Published var modelStorage: ModelStorage?
    @Published var audioDevices: [AudioInputDevice] = []
    // Empty means "follow the system default", which is also the initial state.
    @Published var inputDevice = ""
    @Published var isChangingInputDevice = false
    @Published var connectionError: String?
    @Published var operationError: String?
    @Published var isLoadingModel = false
    @Published var modelLoadElapsed: TimeInterval = 0
    @Published var modelOperationComplete: String?

    var modelIsBusy: Bool { isLoadingModel || modelState.isChanging }

    // A model that is selected but not resident is neither ready nor absent, so
    // the popover says so instead of borrowing the ready colour.
    var modelIsSelectedButNotLoaded: Bool {
        !selectedModel.isEmpty && !modelState.isResident && !modelState.isChanging
    }

    /// The short status shown on the menu bar row.
    var statusLabel: String {
        guard daemonState == .ready else { return daemonState.displayName }
        guard !selectedModel.isEmpty else { return "No Model" }
        return modelIsSelectedButNotLoaded ? "Model Not Loaded" : "Ready"
    }

    /// The dot colour. Selection is deliberately not part of it: a chosen model
    /// that is not resident reads as "not warm", not as "not chosen".
    var statusColor: Color {
        switch daemonState {
        case .recording, .error:
            return .red
        case .transcribing, .loading, .unloading:
            return .orange
        case .starting:
            return .yellow
        case .stopped:
            return .secondary
        case .ready:
            return modelIsSelectedButNotLoaded ? .orange : .green
        }
    }

    // How many rows the background poll keeps loaded. The History window raises
    // this while it is open so the poll cannot truncate the longer list.
    private(set) var historyLimit = 10

    /// Rows to show in the History window.
    static let fullHistoryLimit = 200

    func setHistoryWindowVisible(_ visible: Bool) async {
        historyLimit = visible ? Self.fullHistoryLimit : 10
        await loadHistory()
    }
    var transcriptionIsBusy: Bool { isTranscribing || modelState == .inference }

    // The picker always offers following the system default, followed by the
    // microphones that are attached right now. The system default is labelled
    // with the microphone macOS is actually routing to, so it is clear what
    // will be recorded when headphones change the answer.
    var inputDeviceOptions: [AudioInputDevice] {
        AudioInputDevice.pickerOptions(for: audioDevices)
    }
    var canTranscribe: Bool {
        // A selected model is enough: the daemon loads it when it is not
        // already resident, so transcription is not blocked on a cold start.
        let hasModelToUse = modelState.canTranscribe || !selectedModel.isEmpty
        return hasPendingRecording && !isRecording && !isChangingRecording &&
            !transcriptionIsBusy && !modelIsBusy && hasModelToUse
    }

    private var statusTask: Task<Void, Never>?
    private var confirmationTask: Task<Void, Never>?
    private var modelLoadTask: Task<Void, Never>?
    private var modelLoadStartedAt: Date?
    private var audioPlayer: AVAudioPlayer?
    private let client: DaemonClient
    private var stateRevision = 0
    private var isConnecting = false

    init(client: DaemonClient = .shared, startPolling: Bool = true) {
        self.client = client
        // The daemon's copy is authoritative, but painting the last known
        // selection immediately means the popover never opens claiming no model
        // was ever picked.
        selectedModel = UserDefaults.standard.string(forKey: Self.selectedModelCacheKey) ?? ""
        if startPolling {
            Task { await connect() }
            startStatusPolling()
        }
    }

    private static let selectedModelCacheKey = "selectedModel"

    func connect() async {
        guard !isConnecting else { return }
        isConnecting = true
        defer { isConnecting = false }
        if await refreshStatus() {
            await loadModels()
            await loadHistory()
        }
    }

    func startRecording() async {
        guard !isChangingRecording, !isRecording, !hasPendingRecording else { return }
        isChangingRecording = true
        defer { isChangingRecording = false }
        if let response = await sendOperation(.startRecording) {
            updateState(from: response)
            isRecording = true
            daemonState = .recording
        } else {
            _ = await refreshStatus()
        }
    }

    func stopRecording() async {
        guard !isChangingRecording, isRecording else { return }
        isChangingRecording = true
        let response = await sendOperation(.stopCapture)
        if let response {
            updateState(from: response)
            isRecording = false
        }
        _ = await refreshStatus()
        isChangingRecording = false

        // Stopping the microphone never waits for a model to load. Audio stays
        // in the daemon's pending slot until transcription succeeds or discard.
        if response != nil && canTranscribe {
            await transcribeRecording()
        }
    }

    func toggleRecording() async {
        if isRecording {
            await stopRecording()
        } else {
            await startRecording()
        }
    }

    func transcribeRecording() async {
        guard canTranscribe else { return }
        isTranscribing = true
        defer { isTranscribing = false }
        if let response = await sendOperation(.transcribeRecording) {
            updateState(from: response)
            hasPendingRecording = false
            recordedSamples = 0
            await loadHistory()
        }
        // A failed transcription keeps the stopped recording available to retry.
        _ = await refreshStatus()
    }

    func discardRecording() async {
        guard hasPendingRecording, !isChangingRecording, !transcriptionIsBusy else { return }
        isChangingRecording = true
        defer { isChangingRecording = false }
        if let response = await sendOperation(.discardRecording) {
            updateState(from: response)
            hasPendingRecording = false
            recordedSamples = 0
        }
        _ = await refreshStatus()
    }

    // Choosing a model only changes which one is selected. Loading is separate
    // and happens on demand, or up front when warm mode is on.
    func selectModel(_ name: String) async {
        guard name != selectedModel, !modelIsBusy, !transcriptionIsBusy else { return }
        operationError = nil
        guard await sendOperation(.selectModel(name: name)) != nil else {
            // A refused change must not leave the picker showing something the
            // daemon did not accept.
            _ = await refreshStatus()
            return
        }
        cacheSelectedModel(name)
        _ = await refreshStatus()
        await loadModels()
    }

    func loadModel(_ name: String) async {
        guard !modelIsBusy, !transcriptionIsBusy else { return }
        isLoadingModel = true
        modelOperationComplete = nil
        operationError = nil
        startModelLoadTimer()
        defer {
            isLoadingModel = false
            stopModelLoadTimer()
        }

        if await sendOperation(.loadModel(name: name)) != nil {
            loadedModel = name
            cacheSelectedModel(name)
            showModelConfirmation("\(name) loaded")
        } else if connectionError == nil {
            // The request may have outrun its deadline while the daemon is still
            // working. Say which, instead of leaving an unexplained failure.
            operationError = modelLoadTimeoutMessage(for: name)
        }
        _ = await refreshStatus()
        await loadModels()
    }

    private func modelLoadTimeoutMessage(for name: String) -> String {
        guard modelState == .loading else {
            let reason = operationError ?? "The daemon did not accept the request."
            return "Loading \(name) failed. \(reason) Restart the daemon if it keeps failing."
        }
        return "The daemon is still loading \(name) after \(formattedElapsed). Large models take a while on first load. Use Restart Daemon if it never finishes."
    }

    private var formattedElapsed: String {
        let seconds = Int(modelLoadElapsed.rounded())
        if seconds < 60 { return "\(seconds)s" }
        return "\(seconds / 60)m \(seconds % 60)s"
    }

    // While a model is loading, a visible timer separates "slow" from "stuck".
    private func startModelLoadTimer() {
        stopModelLoadTimer()
        modelLoadStartedAt = Date()
        modelLoadElapsed = 0
        modelLoadTask = Task { [weak self] in
            while !Task.isCancelled {
                do { try await Task.sleep(nanoseconds: 1_000_000_000) }
                catch { return }
                guard let self, let started = self.modelLoadStartedAt else { return }
                self.modelLoadElapsed = Date().timeIntervalSince(started)
            }
        }
    }

    private func stopModelLoadTimer() {
        modelLoadTask?.cancel()
        modelLoadTask = nil
        modelLoadStartedAt = nil
        modelLoadElapsed = 0
    }

    func unloadModel() async {
        guard !modelIsBusy, !transcriptionIsBusy else { return }
        isLoadingModel = true
        modelOperationComplete = nil
        defer { isLoadingModel = false }
        if await sendOperation(.unloadModel) != nil {
            // Unloading frees memory; the user's choice stays where it was.
            loadedModel = ""
            showModelConfirmation("Model unloaded")
        }
        _ = await refreshStatus()
        await loadModels()
    }

    func setWarmMode(_ enabled: Bool) async {
        if await sendOperation(.setWarmMode(enabled: enabled)) != nil {
            warmMode = enabled
        }
    }

    func setMaxModelsOnDisk(_ max: Int) async {
        guard max >= 1, max <= 16 else { return }
        if await sendOperation(.setMaxModels(max: max)) != nil {
            await loadModels()
        }
    }

    // The list is re-read every time the Audio tab is opened, so a microphone
    // plugged in after launch appears without restarting the app.
    func loadAudioDevices() async {
        do {
            let response = try await client.send(.listAudioDevices)
            guard response.ok else { return }
            if let devices = response.audio_devices { audioDevices = devices }
            if let current = response.input_device { inputDevice = current }
        } catch {
            connectionError = error.localizedDescription
        }
    }

    func setInputDevice(_ id: String) async {
        guard id != inputDevice, !isChangingInputDevice, !isRecording else { return }
        isChangingInputDevice = true
        defer { isChangingInputDevice = false }
        guard let response = await sendOperation(.setInputDevice(id: id)) else { return }
        // The response carries the choice the daemon actually stored, so a
        // refused change leaves the picker showing the real microphone.
        if let current = response.input_device { inputDevice = current }
        if let devices = response.audio_devices { audioDevices = devices }
    }

    func deleteModel(_ name: String) async {
        guard !modelIsBusy, !transcriptionIsBusy else { return }
        if await sendOperation(.deleteModel(name: name)) != nil {
            showModelConfirmation("\(name) deleted from disk")
            await loadModels()
        }
    }

    func setRetention(mode: String? = nil, days: Int? = nil, count: Int? = nil,
                      retainAudio: Bool? = nil) async {
        if await sendOperation(.setRetention(mode: mode, days: days, count: count,
                                             retainAudio: retainAudio)) != nil {
            // The response carries the policy the change actually produced.
            await loadHistory()
        }
    }

    func deleteHistoryEntry(_ id: Int64) async {
        guard await sendOperation(.deleteHistory(id: id)) != nil else { return }
        stopPlayback()
        await loadHistory()
    }

    func clearHistory() async {
        guard await sendOperation(.clearHistory) != nil else { return }
        stopPlayback()
        await loadHistory()
    }

    // Fetch, decode, and play one stored recording. Tapping the playing entry
    // again stops it, so one row is never audible twice over.
    func togglePlayback(of entry: TranscriptionEntry) async {
        if playingEntryID == entry.id {
            stopPlayback()
            return
        }
        guard entry.hasAudio else { return }

        playingEntryID = entry.id
        do {
            let response = try await client.send(.getRecording(id: entry.id))
            guard response.ok, let encoded = response.audio_base64,
                  let data = Data(base64Encoded: encoded) else {
                operationError = response.message ?? "That recording could not be loaded."
                playingEntryID = nil
                return
            }
            let player = try AVAudioPlayer(data: data)
            player.play()
            audioPlayer = player
        } catch {
            operationError = error.localizedDescription
            playingEntryID = nil
        }
    }

    func stopPlayback() {
        audioPlayer?.stop()
        audioPlayer = nil
        playingEntryID = nil
    }

    func restartDaemon() async {
        if await sendOperation(.shutdown) != nil {
            try? await Task.sleep(nanoseconds: 1_000_000_000)
            await connect()
        }
    }

    private func sendOperation(_ command: DaemonCommand) async -> IPCResponse? {
        operationError = nil
        stateRevision += 1
        defer { stateRevision += 1 }
        do {
            let response = try await client.send(command)
            guard response.ok else {
                operationError = response.message ?? response.error ?? "The operation failed."
                return nil
            }
            return response
        } catch {
            operationError = error.localizedDescription
            return nil
        }
    }

    private func refreshStatus() async -> Bool {
        let revision = stateRevision
        do {
            let response = try await client.send(.status)
            guard response.ok else {
                connectionError = response.message ?? response.error ?? "Could not read daemon status."
                return false
            }
            connectionError = nil
            // Ignore a snapshot requested before another operation completed.
            if revision == stateRevision { updateState(from: response) }
            return true
        } catch {
            connectionError = error.localizedDescription
            if revision == stateRevision { daemonState = .error }
            return false
        }
    }

    private func updateState(from response: IPCResponse) {
        if let state = response.state { daemonState = DaemonState(rawValue: state) ?? .error }
        if let model = response.model { loadedModel = model }
        // A daemon from before the selection existed reports only the loaded
        // model, so its loaded name stands in for the selection.
        if let selected = response.selected_model {
            cacheSelectedModel(selected)
        } else if let model = response.model, !model.isEmpty, response.selected_model == nil {
            cacheSelectedModel(model)
        }
        if let state = response.model_state { modelState = ModelState(rawValue: state) ?? .unloaded }
        if let warm = response.warm { warmMode = warm }
        if let recording = response.recording { isRecording = recording }
        if let pending = response.pending_recording { hasPendingRecording = pending }
        if let samples = response.recorded_samples { recordedSamples = samples }
    }

    // The cache only exists so the popover can paint the right model on the
    // first frame. The daemon's copy wins as soon as it answers.
    private func cacheSelectedModel(_ name: String) {
        selectedModel = name
        UserDefaults.standard.set(name, forKey: Self.selectedModelCacheKey)
    }

    private func startStatusPolling() {
        statusTask = Task { [weak self] in
            while !Task.isCancelled {
                do { try await Task.sleep(nanoseconds: 2_500_000_000) }
                catch { return }
                await self?.connect()
            }
        }
    }

    private func showModelConfirmation(_ message: String) {
        confirmationTask?.cancel()
        modelOperationComplete = message
        confirmationTask = Task { [weak self] in
            do { try await Task.sleep(nanoseconds: 2_000_000_000) }
            catch { return }
            self?.modelOperationComplete = nil
        }
    }

    private func loadModels() async {
        do {
            let response = try await client.send(.listModels)
            if response.ok {
                if let models = response.models { availableModels = models }
                modelStorage = response.storage
            }
        } catch {
            connectionError = error.localizedDescription
        }
    }

    private func loadHistory() async {
        do {
            let response = try await client.send(.listHistory(limit: historyLimit, offset: 0))
            guard response.ok else { return }
            if let entries = response.entries { historyEntries = entries }
            if let policy = response.retention { retention = policy }
        } catch {
            connectionError = error.localizedDescription
        }
    }

    deinit {
        statusTask?.cancel()
        confirmationTask?.cancel()
        modelLoadTask?.cancel()
    }
}

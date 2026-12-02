import SwiftUI
import AVFoundation
import AppKit

@MainActor
class AppState: ObservableObject {
    @Published var daemonState: DaemonState = .stopped
    @Published var isEnginePaused = false

    private let cursorOverlayManager = CursorOverlayManager.shared
    @Published var cursorAnimationEnabled: Bool {
        didSet {
            preferences.set(cursorAnimationEnabled, forKey: "cursorAnimationEnabled")
            cursorOverlayManager.setEnabled(cursorAnimationEnabled)
            synchronizeCursorOverlay()
        }
    }
    @Published var menuBarAnimationEnabled: Bool {
        didSet {
            preferences.set(menuBarAnimationEnabled, forKey: "menuBarAnimationEnabled")
            AnimatedMenuBarIcon.shared.setAnimationEnabled(menuBarAnimationEnabled)
        }
    }
    @Published var showDarkDockIconWhileSettingsOpen: Bool {
        didSet {
            preferences.set(showDarkDockIconWhileSettingsOpen, forKey: Self.darkDockIconPreferenceKey)
            synchronizeDockIcon()
        }
    }
    @Published var pasteAfterCopy: Bool {
        didSet { preferences.set(pasteAfterCopy, forKey: Self.pasteAfterCopyPreferenceKey) }
    }
    // The model the user picked. This is a saved preference: it survives the app
    // quitting and does not imply the model is loaded.
    @Published var selectedModel = ""
    // The model actually resident in the daemon, empty when none is loaded.
    @Published var loadedModel = ""
    @Published var modelState: ModelState = .unloaded
    @Published var warmMode = false
    @Published var automaticMemoryManagement = true
    @Published var isSavingAutomaticMemoryManagement = false
    @Published var inactivityTimeout = 300
    @Published var memoryPressure = false
    @Published var isChangingWarmMode = false
    @Published var isSavingInactivityTimeout = false
    @Published var isRecording = false
    @Published var hasPendingRecording = false
    @Published var recordedSamples = 0
    @Published var isChangingRecording = false
    @Published var isTranscribing = false
    @Published var streamHasTypedText = false
    @Published var historyEntries: [TranscriptionEntry] = []
    @Published var retention: RetentionPolicy?
    @Published var playingEntryID: Int64?
    @Published var availableModels: [DaemonModelInfo] = []
    @Published var isShowingFallbackModelCatalog = false
    @Published var modelStorage: ModelStorage?
    @Published var modelInventoryError: String?
    @Published var downloadingWhisperModel: String?
    @Published var whisperDownloadError: String?
    @Published var isRefreshingModels = false
    private var modelsRefreshInProgress = false
    @Published var audioDevices: [AudioInputDevice] = []
    @Published var launchAgentSetupStatus: LaunchAgentSetupStatus?
    @Published var karabinerSetupStatus: KarabinerSetupStatus?
    @Published var karabinerSetupError: String?
    @Published var isInstallingKarabinerRule = false
    @Published var lastShortcutEvent: String?
    @Published var lastShortcutEventAt: Date?
    @Published var shortcutFeedback: String?
    @Published var microphoneKeyShortcutEnabled: Bool
    @Published var microphoneKeyShortcutActive = false
    @Published var microphoneKeyShortcutNeedsPermission = false
    @Published var microphoneKeyShortcutError: String?
    @Published var microphoneKeyShortcutAccessMessage: String?
    @Published var isTestingMicrophoneKeyShortcut = false
    @Published var microphoneKeyShortcutTestPassed = false
    @Published var microphoneKeyShortcutTestMessage: String?
    @Published var microphoneAuthorization = "unknown"
    @Published var keepMicWarm = false
    @Published var micWarmActive = false
    @Published var isChangingMicWarm = false
    private var pendingMicWarmEnable = false
    // Empty means "follow the system default", which is also the initial state.
    @Published var inputDevice = ""
    @Published var isChangingInputDevice = false
    // Cloud transcription settings, as the daemon holds them. Nil until they
    // have been read, which the settings tab shows as a loading state.
    @Published var cloudSettings: CloudSettings?
    // The daemon's own verdict on whether the next recording will be transcribed
    // by the provider, taken from `status` so it stays correct even when the
    // Cloud tab was never opened. Nil until the daemon has answered.
    @Published var cloudConfigured: Bool?
    @Published var isSavingCloud = false
    @Published var isTestingCloud = false
    // The outcome of the last connection test, kept with its state so a later
    // refresh cannot leave a stale success on screen.
    @Published var cloudTestResult: String?
    @Published var cloudTestSucceeded: Bool?
    // How finished text reaches the user, as the daemon holds it. Nil until it
    // has answered, which the popover and settings show as "Copy" until then.
    @Published var outputModeSettings: OutputModeSettings?
    @Published var isChangingOutputMode = false
    @Published var isChangingDelivery = false
    // Kept apart from outputModeSettings so a `get_input_injection` reply can
    // refresh the permission without also claiming to know the mode.
    @Published var injectionStatus: InjectionStatus?
    @Published var deviceControlRefreshMessage: String?
    // The local engine choice: "whisper" or "voz". Read from the daemon
    // rather than cached, for the same reason the cloud settings are.
    @Published var transcriptionEngine = "whisper"
    // The Voz helper and model state, from the status poll.
    @Published var vozStatus: VozStatus?
    @Published var isChangingEngine = false
    @Published var isDownloadingVoz = false
    @Published var isDeletingVoz = false
    @Published var vozDownloadElapsed: TimeInterval = 0
    @Published var connectionError: String?
    @Published var operationError: String?
    @Published var engineServiceError: String?
    @Published var isLoadingModel = false
    @Published var isUnloadingModel = false
    @Published var modelLoadElapsed: TimeInterval = 0
    @Published var modelOperationComplete: String?

    var microphoneKeyShortcutDiagnostics: String {
        guard let status = injectionStatus else { return "Waiting for Saxon Engine permission status." }
        let device = status.device_control
        let tapState = device?.listener_active == true ? "Active" :
            device?.listener_starting == true ? "Starting" : "Inactive"
        return [
            "Engine: \(status.permissionApplicationURL?.path ?? status.executable_path ?? "unknown")",
            "Device Control check (Core Graphics): \(device?.permission_granted == true ? "granted" : "not granted")",
            "Text event check (IOHID): \(status.authorization ?? "unknown")",
            "Core Graphics event-post check: \(status.event_posting_preflight == true ? "granted" : "not granted")",
            "Accessibility trust check: \(status.accessibility_trusted == true ? "trusted" : "not trusted")",
            "Microphone-key tap: \(tapState)",
            "Tap detail: \(device?.listener_error ?? "none")",
            "Keyboard events received: \(device?.keyboard_events ?? 0)",
            "Microphone-key events received: \(device?.microphone_key_events ?? 0)",
            "Last event: \(device?.last_event_type ?? "none"), key code \(device?.last_key_code ?? -1)"
        ].joined(separator: "\n")
    }

    var modelIsBusy: Bool {
        isLoadingModel || modelState.isChanging || vozStatus?.loading == true ||
        isChangingWarmMode || downloadingWhisperModel != nil || isDeletingVoz
    }
    var isModelLoading: Bool {
        (isLoadingModel && !isUnloadingModel) || modelState == .loading || vozStatus?.loading == true
    }

    var localModelLoaded: Bool {
        transcriptionEngine == "voz" ? vozStatus?.loaded == true : modelState.isResident
    }

    var canChangeWarmMode: Bool {
        !modelIsBusy && !isChangingEngine && !isDownloadingVoz && !isRecording &&
            !transcriptionIsBusy && daemonState == .ready
    }

    /// Where dictation output goes. Falls back to the clipboard, which is what a
    /// daemon that cannot stream does anyway, so the control never shows a mode
    /// the daemon is not honouring.
    var outputMode: OutputMode { outputModeSettings?.outputMode ?? .clipboard }

    var deliveryMode: DeliveryMode {
        if outputMode == .stream { return .typeAsYouGo }
        return pasteAfterCopy ? .pasteWhenDone : .copyToClipboard
    }

    /// Paste shortcuts and streamed typing both use the daemon's event injector.
    var needsTextInjectionPermission: Bool {
        deliveryMode != .copyToClipboard
    }

    /// Whether streaming can actually type: the mode has to be stream *and* the
    /// daemon has to be allowed to send keystrokes. Without both, choosing stream
    /// would promise text that never arrives.
    var streamingNeedsPermission: Bool {
        outputMode == .stream && injectionStatus?.available != true
    }

    /// Used to explain missing access, never to block a fresh daemon check.
    var canSelectStreaming: Bool { injectionStatus?.available ?? true }

    /// Whether a recording can be transcribed right now. A ready cloud provider
    /// counts on its own: it replaces the local engine, so no local model has to
    /// be selected or resident for dictation to work.
    ///
    /// The daemon's answer is preferred over the settings this app holds, so a
    /// change made from the CLI or by editing the config file is noticed too.
    var cloudTranscriptionReady: Bool {
        cloudConfigured ?? (cloudSettings?.isActive ?? false)
    }

    var usesVoz: Bool { transcriptionEngine == "voz" && !cloudTranscriptionReady }

    var hasTranscriptionModel: Bool {
        cloudTranscriptionReady || (usesVoz ? vozStatus?.downloaded == true :
            (modelState.canTranscribe || !selectedModel.isEmpty))
    }

    /// A model that is selected but not resident is neither ready nor absent, so
    /// the popover says so instead of borrowing the ready colour.
    var modelIsSelectedButNotLoaded: Bool {
        guard !cloudTranscriptionReady else { return false }
        if usesVoz {
            return vozStatus?.downloaded == true && vozStatus?.loaded != true && vozStatus?.loading != true
        }
        return !selectedModel.isEmpty && !modelState.isResident && !modelState.isChanging
    }

    /// The short status shown on the menu bar row.
    var statusLabel: String {
        guard daemonState == .ready else { return daemonState.displayName }
        if usesVoz {
            guard vozStatus?.available == true else { return "Voz Unavailable" }
            guard vozStatus?.downloaded == true else { return "Model Not Downloaded" }
            return modelIsSelectedButNotLoaded ? "Model Not Loaded" : "Ready"
        }
        // Cloud transcription standing in for a local model counts as ready,
        // because a recording will be transcribed either way.
        guard !selectedModel.isEmpty || cloudTranscriptionReady else { return "No Model" }
        if cloudTranscriptionReady && selectedModel.isEmpty { return "Cloud" }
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
    var transcriptionIsBusy: Bool { isTranscribing || modelState == .inference || daemonState == .transcribing }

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
        // A ready cloud provider needs neither a selection nor a local load.
        return hasPendingRecording && !isRecording && !isChangingRecording &&
            !transcriptionIsBusy && !modelIsBusy && !isDownloadingVoz && hasTranscriptionModel
    }

    private var statusTask: Task<Void, Never>?
    private var detailsTask: Task<Void, Never>?
    private var confirmationTask: Task<Void, Never>?
    private var modelLoadTask: Task<Void, Never>?
    private var modelLoadStartedAt: Date?
    private var audioPlayer: AVAudioPlayer?
    private let client: DaemonClient
    let preferences: UserDefaults
    private let copyTranscription: (String) -> Bool
    private var stateRevision = 0
    private var operationErrorCode: String?
    private var shortcutFeedbackTask: Task<Void, Never>?
    private var lastShortcutEventTimestamp: Int64?
    private var appActivationObserver: NSObjectProtocol?
    private var microphoneKeyShortcutTestTask: Task<Void, Never>?
    private var microphonePermissionRequestPending = false
    private weak var microphonePermissionReturnWindow: NSWindow?
    private var microphonePermissionFocusTask: Task<Void, Never>?
    private var settingsWindowIsOpen = false
    private var originalApplicationIcon: NSImage?
    private var darkApplicationIcon: NSImage?
    private var isInitializingDefaultInputDevice = false
    private var isConnecting = false
    private var injectionSettingsOpenedAt: Date?
    private var returnedFromInjectionSettings = false
    private var isRefreshingDeviceControlAccess = false

    init(client: DaemonClient = .shared, startPolling: Bool = true,
         startMicrophoneKeyShortcut: Bool = false,
         preferences: UserDefaults = .standard,
         copyTranscription: @escaping (String) -> Bool = { text in
             NSPasteboard.general.clearContents()
             return NSPasteboard.general.setString(text, forType: .string)
         }) {
        self.client = client
        self.preferences = preferences
        self.copyTranscription = copyTranscription
        cursorAnimationEnabled = preferences.object(forKey: "cursorAnimationEnabled") as? Bool ?? true
        menuBarAnimationEnabled = preferences.object(forKey: "menuBarAnimationEnabled") as? Bool ?? true
        showDarkDockIconWhileSettingsOpen = preferences.object(forKey: Self.darkDockIconPreferenceKey) as? Bool ?? false
        pasteAfterCopy = preferences.object(forKey: Self.pasteAfterCopyPreferenceKey) as? Bool ?? true
        microphoneKeyShortcutEnabled = preferences.object(forKey: Self.microphoneKeyShortcutPreferenceKey) as? Bool ?? true
        cursorOverlayManager.setEnabled(cursorAnimationEnabled)
        AnimatedMenuBarIcon.shared.setAnimationEnabled(menuBarAnimationEnabled)
        // The daemon's copy is authoritative, but painting the last known
        // selection immediately means the popover never opens claiming no model
        // was ever picked.
        selectedModel = preferences.string(forKey: Self.selectedModelCacheKey) ?? ""
        if startMicrophoneKeyShortcut {
            appActivationObserver = NotificationCenter.default.addObserver(
                forName: NSApplication.didBecomeActiveNotification,
                object: nil,
                queue: .main
            ) { [weak self] _ in
                Task { @MainActor [weak self] in
                    await self?.handleAppActivation()
                }
            }
            Task { [weak self] in
                guard let self else { return }
                _ = await self.sendOperation(.setMicrophoneKeyEnabled(enabled: self.microphoneKeyShortcutEnabled))
                await self.loadOutputMode()
                self.refreshMicrophoneKeyShortcut()
            }
            refreshMicrophoneKeyShortcut()
        }
        if startPolling {
            Task { await connect() }
            startStatusPolling()
            cursorOverlayManager.startMonitoring()
        }
    }

    private static let selectedModelCacheKey = "selectedModel"
    private static let pasteAfterCopyPreferenceKey = "pasteAfterCopy"
    private static let microphoneKeyShortcutPreferenceKey = "microphoneKeyShortcutEnabled"
    private static let darkDockIconPreferenceKey = "showDarkDockIconWhileSettingsOpen"
    private static let inputDeviceDefaultInitializedKey = "inputDeviceDefaultInitialized"

    func connect() async {
        if isEnginePaused {
            await refreshLaunchAgentSetupStatus()
            return
        }
        guard !isConnecting else { return }
        isConnecting = true
        defer { isConnecting = false }
        _ = await refreshStatus()
        await initializeDefaultInputDeviceIfNeeded()
        // These independent replies can still work if another status field is
        // unsupported. Do not hide the catalog behind a status decoding failure.
        await loadModels()
        await loadHistory()
        await loadOutputMode()
        cursorOverlayManager.refreshAccessibility()
        await refreshLaunchAgentSetupStatus()
        await refreshKarabinerSetupStatus()
    }

    func refreshLaunchAgentSetupStatus() async {
        launchAgentSetupStatus = await client.launchAgentSetupStatus()
    }

    func refreshKarabinerSetupStatus() async {
        karabinerSetupStatus = await client.karabinerSetupStatus()
    }

    func setupKarabinerF5Shortcut() async {
        guard !isInstallingKarabinerRule else { return }
        isInstallingKarabinerRule = true
        defer { isInstallingKarabinerRule = false }
        do {
            try await client.setupKarabinerF5Shortcut()
            karabinerSetupError = nil
            await refreshKarabinerSetupStatus()
        } catch {
            karabinerSetupError = error.localizedDescription
            await refreshKarabinerSetupStatus()
        }
    }

    func setMicrophoneKeyShortcutEnabled(_ enabled: Bool) {
        guard microphoneKeyShortcutEnabled != enabled else { return }
        microphoneKeyShortcutEnabled = enabled
        preferences.set(enabled, forKey: Self.microphoneKeyShortcutPreferenceKey)
        if enabled {
            requestMicrophoneKeyShortcutAccess()
        } else {
            stopMicrophoneKeyShortcutTest()
            Task { [weak self] in
                guard let self else { return }
                let response = await self.sendOperation(.setMicrophoneKeyEnabled(enabled: false))
                if let injection = response?.injection { self.updateInjectionStatus(injection) }
            }
            microphoneKeyShortcutActive = false
            microphoneKeyShortcutNeedsPermission = false
            microphoneKeyShortcutError = nil
            microphoneKeyShortcutAccessMessage = nil
        }
    }

    func requestMicrophoneKeyShortcutAccess() {
        guard microphoneKeyShortcutEnabled else { return }
        Task { [weak self] in
            guard let self else { return }
            if let response = await self.sendOperation(.setMicrophoneKeyEnabled(enabled: true)),
               let injection = response.injection {
                self.updateInjectionStatus(injection)
            }
            await self.requestInputInjection()
            self.refreshMicrophoneKeyShortcut()
            if self.microphoneKeyShortcutActive {
                self.microphoneKeyShortcutAccessMessage = nil
            } else if let device = self.injectionStatus?.device_control,
                      device.permission_granted, device.listener_starting == true {
                self.microphoneKeyShortcutAccessMessage = "Device Control Access is granted. Saxon Engine is starting the microphone-key tap."
            } else if let device = self.injectionStatus?.device_control,
                      device.permission_granted, let detail = device.listener_error, !detail.isEmpty {
                self.microphoneKeyShortcutAccessMessage = "Device Control Access is granted, but Saxon Engine reported a tap startup error. See Device Control diagnostics."
            } else if self.injectionStatus?.device_control?.permission_granted == true {
                self.microphoneKeyShortcutAccessMessage = "Device Control Access is granted. Waiting for Saxon Engine to report the microphone-key tap status."
            } else if self.injectionStatus?.device_control?.permission_granted == false {
                self.openMicrophoneKeyShortcutSettings()
            } else {
                self.microphoneKeyShortcutAccessMessage = "Waiting for Saxon Engine to return Device Control status."
            }
        }
    }

    func openMicrophoneKeyShortcutSettings() {
        guard SaxonPrivacySettings.openKeyboardAccessSettings() else {
            microphoneKeyShortcutAccessMessage = "Could not open Device Control Access settings. Open System Settings → Privacy & Security → \(SaxonPrivacySettings.keyboardControlPermissionName), then enable Saxon Engine."
            return
        }
        injectionSettingsOpenedAt = Date()
        returnedFromInjectionSettings = false
        microphoneKeyShortcutAccessMessage = "Enable Saxon Engine under \(SaxonPrivacySettings.keyboardControlPermissionName). The Engine uses this Device Control Access grant for both microphone-key suppression and text output."
    }

    func retryMicrophoneKeyListener() {
        guard microphoneKeyShortcutEnabled else { return }
        Task { [weak self] in
            guard let self else { return }
            if let response = await self.sendOperation(.setMicrophoneKeyEnabled(enabled: true)),
               let injection = response.injection {
                self.updateInjectionStatus(injection)
            }
            await self.loadOutputMode()
            self.refreshMicrophoneKeyShortcut()
        }
    }

    func startMicrophoneKeyShortcutTest() {
        guard microphoneKeyShortcutEnabled, microphoneKeyShortcutActive else { return }
        microphoneKeyShortcutTestTask?.cancel()
        microphoneKeyShortcutTestPassed = false
        microphoneKeyShortcutTestMessage = "Press and release the microphone icon key within 20 seconds. Fn+Microphone (F5) is a different key."
        isTestingMicrophoneKeyShortcut = true
        Task { [weak self] in
            guard let self else { return }
            if let response = await self.sendOperation(.beginMicrophoneKeyTest),
               let injection = response.injection {
                self.updateInjectionStatus(injection)
                self.refreshMicrophoneKeyShortcut()
            }
        }
        microphoneKeyShortcutTestTask = Task { [weak self] in
            do { try await Task.sleep(nanoseconds: 20_000_000_000) }
            catch { return }
            guard let self, self.isTestingMicrophoneKeyShortcut else { return }
            _ = await self.sendOperation(.stopMicrophoneKeyTest)
            self.isTestingMicrophoneKeyShortcut = false
            self.microphoneKeyShortcutTestMessage = "No microphone-key event reached Saxon Engine. Check Device Control Access, then test the microphone icon key itself."
        }
    }

    func stopMicrophoneKeyShortcutTest() {
        microphoneKeyShortcutTestTask?.cancel()
        microphoneKeyShortcutTestTask = nil
        isTestingMicrophoneKeyShortcut = false
        Task { [weak self] in
            guard let self else { return }
            if let response = await self.sendOperation(.stopMicrophoneKeyTest),
               let injection = response.injection {
                self.updateInjectionStatus(injection)
            }
        }
    }

    func refreshMicrophoneKeyShortcut() {
        if isEnginePaused {
            microphoneKeyShortcutActive = false
            microphoneKeyShortcutNeedsPermission = false
            microphoneKeyShortcutError = nil
            return
        }
        guard microphoneKeyShortcutEnabled else {
            microphoneKeyShortcutActive = false
            microphoneKeyShortcutNeedsPermission = false
            microphoneKeyShortcutError = nil
            return
        }
        let device = injectionStatus?.device_control
        microphoneKeyShortcutActive = device?.listener_active == true
        microphoneKeyShortcutNeedsPermission = device?.permission_granted == false
        if microphoneKeyShortcutActive {
            microphoneKeyShortcutError = nil
            microphoneKeyShortcutAccessMessage = nil
        } else if device?.listener_starting == true {
            microphoneKeyShortcutError = nil
            microphoneKeyShortcutAccessMessage = "Saxon Engine is starting the microphone-key listener…"
        } else if microphoneKeyShortcutNeedsPermission {
            microphoneKeyShortcutError = nil
        } else if let detail = device?.listener_error, !detail.isEmpty {
            microphoneKeyShortcutError = "The microphone-key tap is unavailable. See Device Control diagnostics for details."
        } else {
            microphoneKeyShortcutError = nil
        }
        if device?.test_passed == true {
            let newlyPassed = !microphoneKeyShortcutTestPassed
            microphoneKeyShortcutTestPassed = true
            microphoneKeyShortcutTestMessage = "Saxon Engine received the microphone-key press and release. Device Control Access is working."
            isTestingMicrophoneKeyShortcut = false
            microphoneKeyShortcutTestTask?.cancel()
            microphoneKeyShortcutTestTask = nil
            if newlyPassed {
                Task { [weak self] in
                    guard let self else { return }
                    let response = await self.sendOperation(.stopMicrophoneKeyTest)
                    if let injection = response?.injection { self.updateInjectionStatus(injection) }
                }
            }
        } else if device?.testing == true {
            isTestingMicrophoneKeyShortcut = true
            microphoneKeyShortcutTestMessage = "Listening for the microphone key. Press and release it to verify access."
        }
    }

    func startRecording(keyDownTimestampNanoseconds: UInt64? = nil) async {
        guard !isChangingRecording, !isRecording, !hasPendingRecording else { return }
        isChangingRecording = true
        defer {
            isChangingRecording = false
            synchronizeCursorOverlay()
        }
        let command: DaemonCommand = keyDownTimestampNanoseconds.map(DaemonCommand.startRecordingAt) ?? .startRecording
        if let response = await sendOperation(command) {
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
        } else {
            synchronizeCursorOverlay()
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
        let shouldCopy = outputMode == .clipboard
        let shouldPaste = pasteAfterCopy
        isTranscribing = true
        synchronizeCursorOverlay()
        defer {
            isTranscribing = false
            synchronizeCursorOverlay()
        }
        if let response = await sendOperation(.transcribeRecording) {
            updateState(from: response)
            hasPendingRecording = false
            recordedSamples = 0
            if shouldCopy, let text = response.transcription ?? response.text,
               !text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
                if copyTranscription(text) {
                    if shouldPaste {
                        if await sendOperation(.pasteClipboard) != nil {
                            showModelConfirmation("Copied and ⌘V sent")
                        } else {
                            let reason = operationError ?? "The paste shortcut could not be sent."
                            operationError = "Transcription copied, but Paste When Done failed: \(reason)"
                            showModelConfirmation("Transcription copied")
                        }
                    } else {
                        showModelConfirmation("Transcription copied")
                    }
                } else {
                    operationError = "Transcription saved in History, but it could not be copied."
                }
            }
            await loadHistory()
        }
        // A failed transcription keeps the stopped recording available to retry.
        _ = await refreshStatus()
    }

    func discardRecording() async {
        guard hasPendingRecording, !isChangingRecording, !transcriptionIsBusy else { return }
        isChangingRecording = true
        defer {
            isChangingRecording = false
            synchronizeCursorOverlay()
        }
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
        synchronizeCursorOverlay()
        modelOperationComplete = nil
        operationError = nil
        startModelLoadTimer()
        defer {
            isLoadingModel = false
            stopModelLoadTimer()
            synchronizeCursorOverlay()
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
        isUnloadingModel = true
        synchronizeCursorOverlay()
        modelOperationComplete = nil
        defer {
            isLoadingModel = false
            isUnloadingModel = false
            synchronizeCursorOverlay()
        }
        if await sendOperation(.unloadModel) != nil {
            // Unloading frees memory; the user's choice stays where it was.
            loadedModel = ""
            showModelConfirmation("Model unloaded")
        }
        _ = await refreshStatus()
        await loadModels()
    }

    func setWarmMode(_ enabled: Bool) async {
        guard canChangeWarmMode else { return }
        isChangingWarmMode = true
        defer { isChangingWarmMode = false }
        if let response = await sendOperation(.setWarmMode(enabled: enabled)) {
            updateState(from: response)
        }
        _ = await refreshStatus()
    }

    func ejectModel() async {
        guard canChangeWarmMode else { return }
        isChangingWarmMode = true
        defer { isChangingWarmMode = false }
        if let response = await sendOperation(.ejectModel) {
            updateState(from: response)
            showModelConfirmation("Model ejected")
        }
        _ = await refreshStatus()
        await loadModels()
    }

    func setAutomaticMemoryManagement(_ enabled: Bool) async {
        guard !isSavingAutomaticMemoryManagement, canChangeWarmMode else { return }
        isSavingAutomaticMemoryManagement = true
        defer { isSavingAutomaticMemoryManagement = false }
        if let response = await sendOperation(.setAutomaticMemoryManagement(enabled: enabled)) {
            updateState(from: response)
        }
        _ = await refreshStatus()
    }

    func setInactivityTimeout(_ seconds: Int) async {
        guard !isSavingInactivityTimeout, (60...3600).contains(seconds) else { return }
        isSavingInactivityTimeout = true
        defer { isSavingInactivityTimeout = false }
        if let response = await sendOperation(.setInactivityTimeout(seconds: seconds)) {
            updateState(from: response)
        }
        _ = await refreshStatus()
    }

    func setMaxModelsOnDisk(_ max: Int) async {
        guard max >= 1, max <= 16 else { return }
        if await sendOperation(.setMaxModels(max: max)) != nil {
            await loadModels()
        }
    }

    // The list is re-read every time the Audio tab is opened, so a microphone
    // plugged in after launch appears without restarting the app.
    @discardableResult
    func loadAudioDevices() async -> Bool {
        do {
            let response = try await client.send(.listAudioDevices)
            guard response.ok else { return false }
            if let devices = response.audio_devices { audioDevices = devices }
            if let current = response.input_device { inputDevice = current }
            return response.audio_devices != nil
        } catch {
            connectionError = error.localizedDescription
            return false
        }
    }

    private func initializeDefaultInputDeviceIfNeeded() async {
        guard !preferences.bool(forKey: Self.inputDeviceDefaultInitializedKey),
              !isInitializingDefaultInputDevice else { return }
        isInitializingDefaultInputDevice = true
        defer { isInitializingDefaultInputDevice = false }
        guard await loadAudioDevices() else { return }

        // Preserve explicit microphone selections. If this profile was still
        // following macOS's default, pin the built-in input once so connecting
        // headphones or another USB microphone cannot silently change Saxon's
        // default recording source.
        if inputDevice.isEmpty, let builtIn = audioDevices.first(where: \.isBuiltIn) {
            await setInputDevice(builtIn.id)
            guard inputDevice == builtIn.id else { return }
        }
        preferences.set(true, forKey: Self.inputDeviceDefaultInitializedKey)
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

    func requestMicrophoneAccess() async {
        guard microphoneAuthorization == "not_determined" else { return }
        microphonePermissionReturnWindow = NSApp.keyWindow
        microphonePermissionRequestPending = true
        guard let response = await sendOperation(.requestMicrophoneAccess) else {
            microphonePermissionRequestPending = false
            microphonePermissionReturnWindow = nil
            return
        }
        if let status = response.microphone_authorization {
            updateMicrophoneAuthorization(status)
        }
        _ = await refreshStatus()
    }

    private func updateMicrophoneAuthorization(_ status: String) {
        let previous = microphoneAuthorization
        microphoneAuthorization = status
        guard microphonePermissionRequestPending,
              previous == "not_determined", status != "not_determined" else { return }

        // The AVFoundation prompt is owned by Saxon Engine, a background-only
        // helper. macOS can leave the menu-bar app's Settings/Setup window
        // behind after the prompt closes, so return focus to the window that
        // initiated the request once TCC reports its decision.
        microphonePermissionFocusTask?.cancel()
        let targetWindow = microphonePermissionReturnWindow
        microphonePermissionFocusTask = Task { [weak self, weak targetWindow] in
            do { try await Task.sleep(nanoseconds: 350_000_000) }
            catch { return }
            guard let self else { return }
            self.microphonePermissionRequestPending = false
            self.microphonePermissionReturnWindow = nil
            guard let targetWindow, targetWindow.isVisible else { return }
            NSApp.activate(ignoringOtherApps: true)
            targetWindow.makeKeyAndOrderFront(nil)
        }
    }

    func setSettingsWindowOpen(_ isOpen: Bool) {
        settingsWindowIsOpen = isOpen
        synchronizeDockIcon()
    }

    private func synchronizeDockIcon() {
        let shouldShowDarkDockIcon = showDarkDockIconWhileSettingsOpen && settingsWindowIsOpen
        if shouldShowDarkDockIcon {
            if originalApplicationIcon == nil { originalApplicationIcon = NSApp.applicationIconImage }
            if darkApplicationIcon == nil, let originalApplicationIcon {
                darkApplicationIcon = Self.darkDockIcon(from: originalApplicationIcon)
            }
            _ = NSApp.setActivationPolicy(.regular)
            if let darkApplicationIcon { NSApp.applicationIconImage = darkApplicationIcon }
        } else {
            if let originalApplicationIcon { NSApp.applicationIconImage = originalApplicationIcon }
            _ = NSApp.setActivationPolicy(.accessory)
        }
    }

    private static func darkDockIcon(from source: NSImage) -> NSImage {
        let size = source.size
        let image = NSImage(size: size)
        image.lockFocus()
        let rect = NSRect(origin: .zero, size: size)
        source.draw(in: rect, from: NSRect(origin: .zero, size: size), operation: .copy, fraction: 1)
        let context = NSGraphicsContext.current
        let previousOperation = context?.compositingOperation
        context?.compositingOperation = .sourceOver
        NSColor(calibratedWhite: 0, alpha: 0.55).set()
        rect.fill()
        if let previousOperation { context?.compositingOperation = previousOperation }
        image.unlockFocus()
        image.isTemplate = false
        return image
    }

    func setKeepMicWarm(_ enabled: Bool) async {
        guard !isChangingMicWarm, !isRecording else { return }
        if enabled && microphoneAuthorization != "authorized" {
            operationError = "Grant microphone access in General > Permissions before enabling Keep Mic Warm."
            return
        }
        isChangingMicWarm = true
        defer { isChangingMicWarm = false }
        if let response = await sendOperation(.setKeepMicWarm(enabled: enabled)) {
            updateState(from: response)
        } else {
            _ = await refreshStatus()
        }
    }

    /// Keep the daemon's explicit permission request available to call sites
    /// that need the native prompt, but never present it after access is known
    /// to be granted.
    func requestInputInjection() async {
        if injectionStatus?.device_control?.permission_granted != true {
            _ = await loadOutputMode()
        }
        guard injectionStatus?.device_control?.permission_granted != true,
              !isRecording, !hasPendingRecording, !transcriptionIsBusy else { return }
        guard let response = await sendOperation(.requestInputInjection) else { return }
        if let injection = response.injection {
            updateInjectionStatus(injection)
        } else {
            _ = await loadOutputMode()
        }
    }

    func openInjectionPermissionSettings() {
        if SaxonPrivacySettings.openKeyboardAccessSettings() {
            injectionSettingsOpenedAt = Date()
            returnedFromInjectionSettings = false
        }
    }

    /// Only treat app activation as a return from System Settings after Saxon
    /// opened the permission pane itself. This avoids restarting the engine on
    /// every ordinary app activation.
    func markReturnedFromInjectionSettings() {
        guard injectionSettingsOpenedAt != nil else { return }
        returnedFromInjectionSettings = true
    }

    private func handleAppActivation() async {
        markReturnedFromInjectionSettings()
        if let openedAt = injectionSettingsOpenedAt {
            let remaining = 1 - Date().timeIntervalSince(openedAt)
            if remaining > 0 {
                try? await Task.sleep(nanoseconds: UInt64(remaining * 1_000_000_000))
            }
            await refreshInjectionPermissionAfterSettings()
        }
        if injectionSettingsOpenedAt == nil {
            await loadOutputMode()
        }
        refreshMicrophoneKeyShortcut()
    }

    /// TCC can leave a background process with a cached denial after its
    /// permission changes. Restart the idle engine once when the user returns
    /// from its privacy pane, then refresh the permission from the new process.
    func refreshInjectionPermissionAfterSettings() async {
        guard returnedFromInjectionSettings,
              let openedAt = injectionSettingsOpenedAt,
              Date().timeIntervalSince(openedAt) >= 1 else { return }
        guard !isRecording, !hasPendingRecording, !isChangingRecording,
              !transcriptionIsBusy, !isDownloadingVoz, !modelIsBusy,
              !isChangingEngine, !isChangingOutputMode, !isSavingCloud,
              !isTestingCloud, !isChangingInputDevice,
              !isSavingAutomaticMemoryManagement, !isSavingInactivityTimeout else { return }

        injectionSettingsOpenedAt = nil
        returnedFromInjectionSettings = false
        await restartEngineAndRefreshDeviceControlAccess()
    }

    /// TCC authorization belongs to the Saxon Engine process. Recreate that
    /// process after a Device Control change so it rechecks the current grant.
    func restartEngineAndRefreshDeviceControlAccess() async {
        guard !isRefreshingDeviceControlAccess else { return }
        guard !isRecording, !hasPendingRecording, !isChangingRecording,
              !transcriptionIsBusy, !isDownloadingVoz, !modelIsBusy,
              !isChangingEngine, !isChangingOutputMode, !isSavingCloud,
              !isTestingCloud, !isChangingInputDevice,
              !isSavingAutomaticMemoryManagement, !isSavingInactivityTimeout else {
            deviceControlRefreshMessage = "Finish the current audio or model operation before restarting Saxon Engine."
            return
        }

        isRefreshingDeviceControlAccess = true
        defer { isRefreshingDeviceControlAccess = false }
        deviceControlRefreshMessage = "Restarting Saxon Engine to refresh Device Control Access…"
        await restartDaemonForPermissionRefresh()
        await loadOutputMode()
        let engineIsConnected: Bool
        switch daemonState {
        case .ready, .recording, .transcribing, .loading, .unloading:
            engineIsConnected = true
        case .stopped, .starting, .error:
            engineIsConnected = false
        }
        if !engineIsConnected {
            deviceControlRefreshMessage = "Saxon Engine could not reconnect. Start it from General settings and try again."
        } else if injectionStatus?.device_control?.listener_active == true {
            deviceControlRefreshMessage = "Device Control Access is granted and the microphone-key tap is active."
        } else if injectionStatus?.device_control?.permission_granted == true {
            deviceControlRefreshMessage = "Device Control Access is granted, but the microphone-key tap is not active. See Device Control diagnostics."
        } else {
            deviceControlRefreshMessage = "Saxon Engine restarted, but its Device Control permission check is still denied. Review the Engine entry in Privacy & Security."
        }
        refreshMicrophoneKeyShortcut()
    }

    func deleteModel(_ name: String) async {
        guard !modelIsBusy, !transcriptionIsBusy else { return }
        if selectedModel == name {
            guard await sendOperation(.selectModel(name: "")) != nil else { return }
            cacheSelectedModel("")
        }
        if await sendOperation(.deleteModel(name: name)) != nil {
            showModelConfirmation("\(name) deleted from disk")
            await loadModels()
        }
    }

    func downloadWhisperModel(_ model: DaemonModelInfo) async {
        guard !model.available, downloadingWhisperModel == nil,
              !modelIsBusy, !isChangingEngine, !isRecording, !transcriptionIsBusy,
              !isDownloadingVoz else { return }
        guard let modelStorage else {
            whisperDownloadError = "Model storage is not ready yet. Refresh the model list and try again."
            return
        }

        // Model paths come from the daemon's catalog, but only simple GGML
        // filenames are valid for the official Whisper.cpp download endpoint.
        let filename = model.path
        guard filename == URL(fileURLWithPath: filename).lastPathComponent,
              filename.hasPrefix("ggml-"), filename.hasSuffix(".bin"),
              let source = URL(string:
                "https://huggingface.co/ggerganov/whisper.cpp/resolve/main/\(filename)") else {
            whisperDownloadError = "This model does not have a supported download source."
            return
        }

        downloadingWhisperModel = model.name
        whisperDownloadError = nil
        defer { downloadingWhisperModel = nil }

        let directory = URL(fileURLWithPath: modelStorage.model_dir, isDirectory: true)
        let destination = directory.appendingPathComponent(filename, isDirectory: false)
        do {
            try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
            guard !FileManager.default.fileExists(atPath: destination.path) else {
                throw WhisperModelDownloadError.alreadyExists
            }

            let (temporary, response) = try await URLSession.shared.download(from: source)
            defer { try? FileManager.default.removeItem(at: temporary) }
            guard let http = response as? HTTPURLResponse,
                  (200..<300).contains(http.statusCode) else {
                let status = (response as? HTTPURLResponse)?.statusCode ?? 0
                throw WhisperModelDownloadError.httpStatus(status)
            }
            let attributes = try FileManager.default.attributesOfItem(atPath: temporary.path)
            let fileSize = (attributes[.size] as? NSNumber)?.int64Value ?? 0
            guard fileSize > 1_048_576 else {
                throw WhisperModelDownloadError.emptyDownload
            }
            // moveItem refuses to overwrite an existing file, so a repeated or
            // racing download cannot silently replace a model already on disk.
            try FileManager.default.moveItem(at: temporary, to: destination)
            showModelConfirmation("\(model.name) downloaded")
            await loadModels()
        } catch {
            whisperDownloadError = error.localizedDescription
        }
    }

    private enum WhisperModelDownloadError: LocalizedError {
        case alreadyExists
        case emptyDownload
        case httpStatus(Int)

        var errorDescription: String? {
            switch self {
            case .alreadyExists:
                return "A file with this model name already exists. Refresh the model list before trying again."
            case .emptyDownload:
                return "The model download was empty. Check your connection and try again."
            case .httpStatus(let status):
                return status == 0
                    ? "The model server returned an invalid response."
                    : "The model server returned HTTP \(status). Check your connection and try again."
            }
        }
    }

    // Cloud settings are read from the daemon rather than cached locally: the
    // daemon owns them, and a second copy would drift the moment the config file
    // is edited by hand or from the CLI.
    func loadCloudSettings() async {
        do {
            let response = try await client.send(.getCloud)
            guard response.ok else { return }
            if let settings = response.cloud { cloudSettings = settings }
            if let configured = response.cloud_configured { cloudConfigured = configured }
        } catch {
            connectionError = error.localizedDescription
        }
    }

    /// The two-way switch between local transcription and a cloud provider. Both
    /// entry points — the settings window and the menu bar popover — go through
    /// here, so the two can never disagree about which engine is in use.
    func setCloudTranscriptionEnabled(_ enabled: Bool) async {
        let current = cloudSettings?.enabled ?? cloudConfigured ?? false
        guard enabled != current, !isSavingCloud else { return }
        await updateCloud(enabled: enabled)
    }

    /// Apply a partial change to the cloud settings. Every argument is optional
    /// so a single control cannot reset the others back to their defaults. The
    /// response carries what the daemon actually stored, so a refused change
    /// leaves the tab showing the real settings rather than the intended ones.
    func updateCloud(enabled: Bool? = nil, provider: String? = nil, baseURL: String? = nil,
                     apiKey: String? = nil, model: String? = nil, longModel: String? = nil,
                     longRecordingSeconds: Int? = nil, prompt: String? = nil) async {
        guard !isSavingCloud else { return }
        isSavingCloud = true
        defer { isSavingCloud = false }
        guard let response = await sendOperation(.setCloud(enabled: enabled, provider: provider,
                                                           baseURL: baseURL, apiKey: apiKey,
                                                           model: model, longModel: longModel,
                                                           longRecordingSeconds: longRecordingSeconds,
                                                           prompt: prompt)) else {
            _ = await refreshStatus()
            return
        }
        if let settings = response.cloud { cloudSettings = settings }
        if let configured = response.cloud_configured { cloudConfigured = configured }
        // Whether dictation can transcribe at all may have just changed.
        _ = await refreshStatus()
    }

    func clearCloudAPIKey() async {
        guard !isSavingCloud else { return }
        isSavingCloud = true
        defer { isSavingCloud = false }
        guard let response = await sendOperation(.clearCloudAPIKey) else {
            _ = await refreshStatus()
            return
        }
        if let settings = response.cloud { cloudSettings = settings }
        if let configured = response.cloud_configured { cloudConfigured = configured }
        cloudTestResult = nil
        cloudTestSucceeded = nil
        _ = await refreshStatus()
    }

    /// Ask the daemon to send a fraction of a second of silence to the provider.
    /// It returns no transcription, but it exercises the URL, the key, the model
    /// name, and the whole upload path, which is what has to work before a real
    /// recording can be trusted to the same endpoint.
    func testCloudConnection() async {
        guard !isTestingCloud, !isSavingCloud else { return }
        isTestingCloud = true
        cloudTestResult = nil
        cloudTestSucceeded = nil
        defer { isTestingCloud = false }

        guard let response = await sendOperation(.testCloud) else {
            cloudTestSucceeded = false
            cloudTestResult = operationError ?? "The provider could not be reached"
            return
        }
        if let settings = response.cloud { cloudSettings = settings }
        if let configured = response.cloud_configured { cloudConfigured = configured }
        cloudTestSucceeded = true
        cloudTestResult = response.message ?? "The provider accepted the request"
    }

    /// The output mode is read from the daemon rather than cached, for the same
    /// reason the cloud settings are: the daemon owns it, and a second copy would
    /// drift the moment the config file is edited by hand or from the CLI.
    func loadOutputMode() async {
        let revision = stateRevision
        do {
            let response = try await client.send(.getOutputMode)
            guard response.ok, revision == stateRevision else { return }
            if let settings = response.output_mode, outputModeSettings != settings { outputModeSettings = settings }
            if let injection = response.injection { updateInjectionStatus(injection) }
        } catch {
            connectionError = error.localizedDescription
        }
    }

    /// Switch between pasting the finished text and typing it as it arrives. The
    /// response carries the mode the daemon actually stored, so a change it
    /// refuses — a stream already running, or no Accessibility permission — leaves
    /// the control showing the mode that is really in effect.
    func setOutputMode(_ mode: OutputMode) async {
        guard mode != outputMode, !isChangingOutputMode else { return }
        // The daemon checks access on this request. A cached denial must not
        // trap the user after they grant permission in System Settings.
        isChangingOutputMode = true
        defer { isChangingOutputMode = false }
        guard let response = await sendOperation(.setOutputMode(mode: mode.rawValue)) else {
            await loadOutputMode()
            return
        }
        if let settings = response.output_mode, outputModeSettings != settings { outputModeSettings = settings }
        if let injection = response.injection { injectionStatus = injection }
    }

    /// Map the three user-facing choices onto the daemon's clipboard/stream
    /// mode and the app's paste-after-copy preference as one selection.
    func setDeliveryMode(_ mode: DeliveryMode) async {
        guard mode != deliveryMode, !isChangingDelivery, !isChangingOutputMode,
              !isRecording, !transcriptionIsBusy else { return }
        isChangingDelivery = true
        defer { isChangingDelivery = false }

        if outputMode != mode.outputMode {
            await setOutputMode(mode.outputMode)
            // A denied or refused stream change leaves the current selection
            // intact instead of changing the hidden paste preference.
            guard outputMode == mode.outputMode else { return }
        }
        pasteAfterCopy = mode.pastesWhenDone
    }

    func setEngine(_ engine: String) async {
        guard engine != transcriptionEngine, !isChangingEngine, !isDownloadingVoz,
              !isDeletingVoz, downloadingWhisperModel == nil,
              !isRecording, !transcriptionIsBusy else { return }
        isChangingEngine = true
        defer { isChangingEngine = false }
        if let response = await sendOperation(.setEngine(engine: engine)) {
            if let engine = response.engine { transcriptionEngine = engine }
            if let voz = response.voz { vozStatus = voz }
        }
        _ = await refreshStatus()
    }

    func downloadVoz() async {
        guard !isDownloadingVoz, !isDeletingVoz, downloadingWhisperModel == nil,
              !modelIsBusy, !isChangingEngine, !isRecording, !transcriptionIsBusy else { return }
        isDownloadingVoz = true
        defer { isDownloadingVoz = false }
        if let response = await sendOperation(.vozDownload) {
            if let voz = response.voz { vozStatus = voz }
            showModelConfirmation("Voz model downloaded")
        }
        _ = await refreshStatus()
    }

    func deleteVozModel() async {
        guard vozStatus?.downloaded == true, !isDeletingVoz, !isDownloadingVoz,
              downloadingWhisperModel == nil, !isRecording, !transcriptionIsBusy,
              !modelIsBusy else { return }
        isDeletingVoz = true
        defer { isDeletingVoz = false }
        if let response = await sendOperation(.vozDelete) {
            if let voz = response.voz { vozStatus = voz }
            showModelConfirmation("Voz model deleted")
        }
        _ = await refreshStatus()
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
        if isEnginePaused {
            await startDaemon()
            return
        }
        let stopped = await sendOperation(.shutdown) != nil
        if stopped {
            try? await Task.sleep(nanoseconds: 1_000_000_000)
        }
        connectionError = nil
        operationError = nil
        await connect()
    }

    private func restartDaemonForPermissionRefresh() async {
        if isEnginePaused {
            deviceControlRefreshMessage = "Saxon Engine is paused. Start it from General settings to refresh Device Control Access."
            return
        }
        let stopped = await sendOperation(.shutdown) != nil
        if stopped {
            try? await Task.sleep(nanoseconds: 1_000_000_000)
        }
        connectionError = nil
        operationError = nil
        for attempt in 0..<8 {
            if await refreshStatus() { return }
            if attempt < 7 { try? await Task.sleep(nanoseconds: 300_000_000) }
        }
    }

    func startDaemon() async {
        engineServiceError = nil
        do {
            try await client.startEngineService()
            isEnginePaused = false
            connectionError = nil
            await connect()
        } catch {
            engineServiceError = error.localizedDescription
            daemonState = .error
        }
    }

    func pauseDaemon() async {
        guard !isRecording, !hasPendingRecording, !isChangingRecording,
              !transcriptionIsBusy, !modelIsBusy, !isDownloadingVoz,
              !isChangingEngine, !isChangingOutputMode, !isSavingCloud,
              !isTestingCloud, !isChangingInputDevice,
              !isSavingAutomaticMemoryManagement, !isSavingInactivityTimeout else {
            engineServiceError = "Finish the current recording and model operation before pausing Saxon Engine."
            return
        }
        engineServiceError = nil
        isEnginePaused = true
        stateRevision += 1
        daemonState = .stopped
        microphoneKeyShortcutActive = false
        microphoneKeyShortcutError = nil
        microphoneKeyShortcutAccessMessage = "Saxon Engine is paused. The microphone key will work again when the Engine starts."
        do {
            try await client.pauseEngineService()
            connectionError = nil
            engineServiceError = nil
            await refreshLaunchAgentSetupStatus()
        } catch {
            isEnginePaused = false
            engineServiceError = error.localizedDescription
            await refreshLaunchAgentSetupStatus()
            _ = await refreshStatus()
        }
    }

    private func sendOperation(_ command: DaemonCommand) async -> IPCResponse? {
        operationError = nil
        operationErrorCode = nil
        stateRevision += 1
        defer { stateRevision += 1 }
        do {
            let response = try await client.send(command)
            guard response.ok else {
                operationErrorCode = response.error
                operationError = response.message ?? response.error ?? "The operation failed."
                return nil
            }
            return response
        } catch {
            operationError = error.localizedDescription
            return nil
        }
    }

    func refreshStatus() async -> Bool {
        guard !isEnginePaused else {
            daemonState = .stopped
            return false
        }
        let revision = stateRevision
        do {
            let response = try await client.send(.status)
            guard response.ok else {
                if revision == stateRevision {
                    connectionError = response.message ?? response.error ?? "Could not read daemon status."
                    daemonState = .error
                    synchronizeCursorOverlay()
                }
                return false
            }
            // Ignore a snapshot requested before another operation completed.
            if revision == stateRevision { updateState(from: response) }
            return true
        } catch {
            if revision == stateRevision {
                connectionError = error.localizedDescription
                daemonState = .error
                synchronizeCursorOverlay()
            }
            return false
        }
    }

    private func updateState(from response: IPCResponse) {
        if connectionError != nil { connectionError = nil }
        let hadMicrophoneAccess = microphoneAuthorization == "authorized"
        if let microphoneStatus = response.microphone_authorization {
            updateMicrophoneAuthorization(microphoneStatus)
        }
        if let enabled = response.keep_mic_warm { keepMicWarm = enabled }
        if let active = response.mic_warm_active { micWarmActive = active }
        if let state = response.state {
            let next = DaemonState(rawValue: state) ?? .error
            if daemonState != next { daemonState = next }
        }
        if let model = response.model, loadedModel != model { loadedModel = model }
        // A daemon from before the selection existed reports only the loaded
        // model, so its loaded name stands in for the selection.
        if let selected = response.selected_model {
            cacheSelectedModel(selected)
        } else if let model = response.model, !model.isEmpty, response.selected_model == nil {
            cacheSelectedModel(model)
        }
        if let state = response.model_state, modelState != (ModelState(rawValue: state) ?? .unloaded) { modelState = ModelState(rawValue: state) ?? .unloaded }
        if let warm = response.warm, warmMode != warm { warmMode = warm }
        if let automatic = response.automatic_memory_management, automaticMemoryManagement != automatic { automaticMemoryManagement = automatic }
        if let timeout = response.inactivity_timeout_seconds, inactivityTimeout != timeout { inactivityTimeout = timeout }
        if let pressure = response.memory_pressure, memoryPressure != pressure { memoryPressure = pressure }
        if let recording = response.recording, isRecording != recording { isRecording = recording }
        if let pending = response.pending_recording, hasPendingRecording != pending { hasPendingRecording = pending }
        if let hasTypedText = response.stream_has_typed_text, streamHasTypedText != hasTypedText {
            streamHasTypedText = hasTypedText
        } else if response.streaming == false, streamHasTypedText {
            streamHasTypedText = false
        }
        if let samples = response.recorded_samples, recordedSamples != samples { recordedSamples = samples }
        if let configured = response.cloud_configured, cloudConfigured != configured { cloudConfigured = configured }
        if let settings = response.output_mode, outputModeSettings != settings { outputModeSettings = settings }
        if let injection = response.injection {
            updateInjectionStatus(injection)
        } else if let available = response.injection_available,
                  available != injectionStatus?.available {
            updateInjectionStatus(InjectionStatus(available: available, reason: nil))
        }
        if let engine = response.local_engine ?? response.engine,
           engine == "whisper" || engine == "voz" {
            if transcriptionEngine != engine { transcriptionEngine = engine }
        }
        if let voz = response.voz, vozStatus != voz { vozStatus = voz }
        if let error = response.stream_error {
            if !error.isEmpty {
                operationErrorCode = "streaming_failed"
                if operationError != error { operationError = error }
            } else if operationErrorCode == "streaming_failed" {
                operationErrorCode = nil
                operationError = nil
            }
        }
        if let event = response.shortcut_event,
           let timestamp = response.shortcut_event_ms,
           timestamp > 0,
           timestamp != lastShortcutEventTimestamp {
            lastShortcutEventTimestamp = timestamp
            lastShortcutEvent = event
            lastShortcutEventAt = Date(timeIntervalSince1970: Double(timestamp) / 1000)
            shortcutFeedback = event == "f5_down"
                ? "F5 press reached Saxon"
                : "F5 release reached Saxon"
            shortcutFeedbackTask?.cancel()
            shortcutFeedbackTask = Task { [weak self] in
                do { try await Task.sleep(nanoseconds: 5_000_000_000) }
                catch { return }
                guard let self, self.lastShortcutEventTimestamp == timestamp else { return }
                self.shortcutFeedback = nil
            }
        }
        if !hadMicrophoneAccess, microphoneAuthorization == "authorized",
           keepMicWarm, !micWarmActive, !isChangingMicWarm, !pendingMicWarmEnable {
            pendingMicWarmEnable = true
            Task { [weak self] in
                guard let self else { return }
                await self.setKeepMicWarm(true)
                self.pendingMicWarmEnable = false
            }
        }
        synchronizeCursorOverlay()
    }

    private func updateInjectionStatus(_ status: InjectionStatus) {
        if injectionStatus != status { injectionStatus = status }
        refreshMicrophoneKeyShortcut()
        if status.available && operationErrorCode == "input_injection_unavailable" {
            operationError = nil
            operationErrorCode = nil
        }
    }

    // Both menu actions and CLI/shortcut activity flow through the daemon's
    // status. A local transcription request also covers its cold model load.
    private func synchronizeCursorOverlay() {
        if connectionError != nil || daemonState == .error || daemonState == .stopped {
            cursorOverlayManager.hideOverlay()
            AnimatedMenuBarIcon.shared.setMode(.idle)
        } else if isModelLoading {
            cursorOverlayManager.hideOverlay()
            AnimatedMenuBarIcon.shared.setMode(.loading)
        } else if isTranscribing || daemonState == .transcribing || modelState == .inference || streamHasTypedText {
            cursorOverlayManager.showTranscribingOverlay()
            AnimatedMenuBarIcon.shared.setMode(.transcribing)
        } else if isRecording {
            cursorOverlayManager.showRecordingOverlay()
            AnimatedMenuBarIcon.shared.setMode(.recording)
        } else if !isChangingRecording {
            // Keep the recording overlay while stopCapture decides whether to
            // continue straight into transcription.
            cursorOverlayManager.hideOverlay()
            AnimatedMenuBarIcon.shared.setMode(.idle)
        }
    }

    // The cache only exists so the popover can paint the right model on the
    // first frame. The daemon's copy wins as soon as it answers.
    private func cacheSelectedModel(_ name: String) {
        guard selectedModel != name else { return }
        selectedModel = name
        preferences.set(name, forKey: Self.selectedModelCacheKey)
    }

    private func startStatusPolling() {
        statusTask = Task { [weak self] in
            while !Task.isCancelled {
                do { try await Task.sleep(nanoseconds: 200_000_000) }
                catch { return }
                guard let self else { return }
                _ = await self.refreshStatus()
            }
        }
        // History and model inventory are much larger than status. Keep their
        // existing refresh cadence while checking activity promptly enough for
        // the overlay to follow recordings started outside the menu bar app.
        detailsTask = Task { [weak self] in
            while !Task.isCancelled {
                do { try await Task.sleep(nanoseconds: 2_500_000_000) }
                catch { return }
                guard let self else { return }
                if self.isEnginePaused {
                    await self.refreshLaunchAgentSetupStatus()
                    continue
                }
                await self.loadModels(showProgress: false)
                await self.loadHistory()
                await self.loadOutputMode()
                self.cursorOverlayManager.refreshAccessibility()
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

    func loadModels(showProgress: Bool = true) async {
        guard !modelsRefreshInProgress else { return }
        modelsRefreshInProgress = true
        if showProgress { isRefreshingModels = true }
        defer {
            modelsRefreshInProgress = false
            if showProgress { isRefreshingModels = false }
        }
        do {
            let response = try await client.send(.listModels)
            if let storage = response.storage, modelStorage != storage { modelStorage = storage }
            guard response.ok, let models = response.models else {
                modelInventoryError = response.message ?? response.error ?? "The daemon did not return a model list."
                if availableModels.isEmpty {
                    availableModels = Self.fallbackWhisperModels(in: modelStorage?.model_dir, loadedModel: loadedModel)
                    isShowingFallbackModelCatalog = true
                }
                return
            }
            let visibleModels = models.isEmpty
                ? Self.fallbackWhisperModels(in: modelStorage?.model_dir, loadedModel: loadedModel)
                : models
            if availableModels != visibleModels { availableModels = visibleModels }
            isShowingFallbackModelCatalog = models.isEmpty
            if modelInventoryError != nil { modelInventoryError = nil }
        } catch {
            modelInventoryError = "Could not refresh models: \(error.localizedDescription)"
            if availableModels.isEmpty {
                availableModels = Self.fallbackWhisperModels(in: modelStorage?.model_dir, loadedModel: loadedModel)
                isShowingFallbackModelCatalog = true
            }
        }
    }

    private static func fallbackWhisperModels(in directory: String?, loadedModel: String) -> [DaemonModelInfo] {
        let catalog: [(String, String, String)] = [
            ("tiny", "ggml-tiny.bin", "Fastest, lowest accuracy"),
            ("Whisper Small", "ggml-small.bin", "Fast, lower accuracy"),
            ("Whisper Medium", "ggml-medium.bin", "Balanced speed and accuracy"),
            ("Whisper Large", "ggml-large-v3.bin", "Best accuracy, slower")
        ]
        return catalog.map { name, path, description in
            let file = directory.map { URL(fileURLWithPath: $0, isDirectory: true).appendingPathComponent(path) }
            let attributes = file.flatMap { try? FileManager.default.attributesOfItem(atPath: $0.path) }
            let size = (attributes?[.size] as? NSNumber)?.int64Value ?? 0
            let exists = attributes != nil || loadedModel == name
            return DaemonModelInfo(name: name, path: path, description: description,
                                   sizeBytes: size, available: exists, loaded: loadedModel == name)
        }
    }

    private func loadHistory() async {
        do {
            let response = try await client.send(.listHistory(limit: historyLimit, offset: 0))
            guard response.ok else { return }
            if let entries = response.entries, historyEntries != entries { historyEntries = entries }
            if let policy = response.retention, retention != policy { retention = policy }
        } catch {
            connectionError = error.localizedDescription
        }
    }

    deinit {
        statusTask?.cancel()
        detailsTask?.cancel()
        confirmationTask?.cancel()
        modelLoadTask?.cancel()
        shortcutFeedbackTask?.cancel()
        if let appActivationObserver {
            NotificationCenter.default.removeObserver(appActivationObserver)
        }
        cursorOverlayManager.stopMonitoring()
    }
}

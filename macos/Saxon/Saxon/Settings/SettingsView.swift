import SwiftUI
import AppKit

struct KarabinerFallbackDisclosure: View {
    @EnvironmentObject private var appState: AppState
    @Binding var isExpanded: Bool

    private var profile: String {
        Bundle.main.object(forInfoDictionaryKey: "SaxonProfile") as? String
            ?? ((Bundle.main.bundleIdentifier ?? "").contains(".dev") ? "dev" : "release")
    }

    private var missingLabel: String {
        guard let status = appState.karabinerSetupStatus else { return "Checking…" }
        if !status.assetCurrent { return "Rule not installed" }
        if !status.activeProfilePresent { return "No active profile" }
        if !status.f5RuleEnabled { return "F5 rule not enabled" }
        if !status.commandMatches { return "Rule needs updating" }
        return "Karabiner profile not active"
    }

    var body: some View {
        DisclosureGroup(isExpanded: $isExpanded) {
            VStack(alignment: .leading, spacing: 8) {
                Text("Use Karabiner-Elements only if Saxon’s built-in microphone-key listener cannot be enabled, or if you want to choose a different key. Karabiner must be installed and running.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)

                if let event = appState.lastShortcutEvent, let date = appState.lastShortcutEventAt {
                    Label("\(event == "f5_down" ? "F5 press" : "F5 release") reached Saxon · \(date.formatted(date: .omitted, time: .shortened))",
                          systemImage: "keyboard")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }

                if appState.karabinerSetupStatus?.ready != true {
                    Button(appState.isInstallingKarabinerRule ? "Setting Up F5 Fallback…" : "Set Up F5 Fallback") {
                        Task { await appState.setupKarabinerF5Shortcut() }
                    }
                    .buttonStyle(.bordered)
                    .disabled(appState.isInstallingKarabinerRule)
                    Text("Adds Saxon’s hold-F5 rule to the active Karabiner profile. Setup stops if another enabled rule already uses F5.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }

                VStack(alignment: .leading, spacing: 4) {
                    Text("For a custom key, create a Basic rule in Karabiner → Complex Modifications. Choose your key as the source, then use these paired commands:")
                        .font(.caption)
                        .fixedSize(horizontal: false, vertical: true)
                    let down = KarabinerSetupManager.command(action: "f5-down", profile: profile)
                    let up = KarabinerSetupManager.command(action: "f5-up", profile: profile)
                    Text("key down:  \(down)\nkey release:  \(up)")
                        .font(.system(.caption, design: .monospaced))
                        .textSelection(.enabled)
                        .fixedSize(horizontal: false, vertical: true)
                        .padding(8)
                        .frame(maxWidth: .infinity, alignment: .leading)
                        .background(.quaternary.opacity(0.45), in: RoundedRectangle(cornerRadius: 6))
                    Text("Put the first command in `to` and the second in `to_after_key_up`; the absolute CLI path shown above is important because Karabiner has a limited PATH.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }

                if let error = appState.karabinerSetupError {
                    Text(error).font(.caption).foregroundStyle(.red)
                }
            }
            .padding(.top, 6)
        } label: {
            HStack {
                Label("Optional fallback: Karabiner-Elements", systemImage: "keyboard")
                Spacer()
                if let ready = appState.karabinerSetupStatus?.ready {
                    Label(ready ? "Ready" : missingLabel,
                          systemImage: ready ? "checkmark.circle.fill" : "info.circle")
                        .font(.caption)
                        .foregroundStyle(ready ? Color.green : Color.secondary)
                } else {
                    Label("Checking…", systemImage: "ellipsis.circle")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }
            }
        }
    }
}

// The settings window holds everything the menu bar popover deliberately leaves
// out: model selection, model management, cloud transcription, history, and the
// deeper preferences.
struct SettingsView: View {
    @EnvironmentObject var appState: AppState
    @AppStorage("language") private var language = "en"
    @AppStorage("ffmpegPath") private var ffmpegPath = "ffmpeg"
    // The FFmpeg path is only editable on request, so a stray keystroke cannot
    // leave the daemon looking for a binary that is not there.
    @State private var isEditingFFmpegPath = false
    @State private var savedFFmpegPath = ""
    @State private var showingUninstallConfirmation = false
    @State private var uninstallStartError: String?
    @State private var selectedTab: String
    @State private var showKarabinerFallback = false

    init(initialTab: String = "general") {
        _selectedTab = State(initialValue: initialTab)
    }

    var body: some View {
        TabView(selection: $selectedTab) {
            ModelManagementView()
                .tabItem {
                    Label("Models", systemImage: "shippingbox")
                }
                .tag("models")

            CloudTranscriptionView()
                .tabItem {
                    Label("Cloud", systemImage: "cloud")
                }
                .tag("cloud")

            HistoryView()
                .tabItem {
                    Label("History", systemImage: "clock")
                }
                .tag("history")

            generalSettings
                .tabItem {
                    Label("General", systemImage: "gear")
                }
                .tag("general")

            appearanceSettings
                .tabItem {
                    Label("Appearance", systemImage: "paintbrush")
                }
                .tag("appearance")

            audioSettings
                .tabItem {
                    Label("Audio", systemImage: "mic")
                }
                .tag("audio")
        }
        .frame(width: 520, height: 520)
        .onAppear { appState.setSettingsWindowOpen(true) }
        .onDisappear { appState.setSettingsWindowOpen(false) }
    }

    private var generalSettings: some View {
        Form {
            Section("Setup") {
                HStack {
                    Text("Review required permissions and test the microphone key.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                    Spacer()
                    Button("Open Setup Guide…") {
                        SetupWizardWindowController.shared.present(appState: appState)
                    }
                }
            }

            Section("Saxon Engine") {
                HStack {
                    Label("Engine Status", systemImage: "bolt.horizontal.circle")
                    Spacer()
                    Text(appState.isEnginePaused ? "Paused" : appState.daemonState.displayName)
                        .foregroundStyle(appState.isEnginePaused ? Color.secondary : appState.daemonState.statusColor)
                }
                if appState.isEnginePaused {
                    Label("Background service paused", systemImage: "pause.circle.fill")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                } else if let launchStatus = appState.launchAgentSetupStatus {
                    Label(launchStatus.ready ? "Background service ready" : "Background service needs setup",
                          systemImage: launchStatus.ready ? "checkmark.circle.fill" : "exclamationmark.circle")
                        .font(.caption)
                        .foregroundStyle(launchStatus.ready ? Color.green : Color.orange)
                }
                if let connectionError = appState.connectionError {
                    Text(connectionError)
                        .font(.caption)
                        .foregroundStyle(.red)
                        .fixedSize(horizontal: false, vertical: true)
                }
                if let engineServiceError = appState.engineServiceError {
                    Text(engineServiceError)
                        .font(.caption)
                        .foregroundStyle(.red)
                        .fixedSize(horizontal: false, vertical: true)
                }
                HStack {
                    if appState.isEnginePaused || appState.daemonState == .stopped || appState.daemonState == .error {
                        Button("Start Engine") {
                            Task { await appState.startDaemon() }
                        }
                        .buttonStyle(.borderedProminent)
                    } else {
                        Button("Restart Engine") {
                            Task { await appState.restartDaemon() }
                        }
                        .buttonStyle(.borderedProminent)
                        Button("Pause Engine") {
                            Task { await appState.pauseDaemon() }
                        }
                        .buttonStyle(.bordered)
                    }
                }
                .disabled(appState.isRecording || appState.hasPendingRecording ||
                          appState.transcriptionIsBusy || appState.modelIsBusy ||
                          appState.isChangingRecording || appState.isChangingEngine ||
                          appState.isDownloadingVoz || appState.isChangingOutputMode ||
                          appState.isSavingCloud || appState.isTestingCloud)
            }

            outputSettings

            permissionsSettings

            Section("Behavior") {
                Toggle("Automatic model memory management", isOn: Binding(
                    get: { appState.automaticMemoryManagement },
                    set: { enabled in Task { await appState.setAutomaticMemoryManagement(enabled) } }
                ))
                .disabled(appState.isSavingAutomaticMemoryManagement || !appState.canChangeWarmMode)
                Text("Automatically unload idle models to free memory. Turn off to keep loaded models in memory, even under memory pressure.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                WarmModeControl()
                Stepper("Inactivity Timeout: \(appState.inactivityTimeout)s", value: Binding(
                    get: { appState.inactivityTimeout },
                    set: { seconds in Task { await appState.setInactivityTimeout(seconds) } }
                ), in: 60...3600, step: 60)
                .disabled(!appState.automaticMemoryManagement || appState.isSavingInactivityTimeout || !appState.canChangeWarmMode)
                Text(appState.automaticMemoryManagement
                     ? "Turning warmth off starts this countdown. Eject releases the model immediately and turns warmth off."
                     : "Automatic unloading is off. Eject releases the model immediately and turns warmth off.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                if let error = appState.operationError {
                    Text(error).font(.caption).foregroundStyle(.red)
                }
            }

            Section("Language") {
                Picker("Language", selection: $language) {
                    Text("English").tag("en")
                    Text("Spanish").tag("es")
                    Text("French").tag("fr")
                    Text("German").tag("de")
                    Text("Auto").tag("auto")
                }
                .pickerStyle(.menu)
            }

            Section("Uninstall") {
                Button("Uninstall Saxon…", role: .destructive) {
                    showingUninstallConfirmation = true
                }
                Text("Remove the app and its integrations. Choose whether to keep or permanently delete your Saxon data.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                if let uninstallStartError {
                    Text(uninstallStartError)
                        .font(.caption)
                        .foregroundStyle(.red)
                        .fixedSize(horizontal: false, vertical: true)
                }
            }
        }
        .formStyle(.grouped)
        .sheet(isPresented: $showingUninstallConfirmation) {
            UninstallConfirmationView(
                appState: appState,
                startError: $uninstallStartError,
                profile: UninstallCoordinator.currentProfile()
            ) { mode in
                guard !appState.isRecording, !appState.hasPendingRecording,
                      !appState.transcriptionIsBusy, !appState.modelIsBusy,
                      !appState.isChangingEngine, !appState.isChangingRecording,
                      !appState.isDownloadingVoz, appState.downloadingWhisperModel == nil else {
                    uninstallStartError = "Finish or discard the current recording and wait for model operations to finish before uninstalling."
                    return false
                }
                do {
                    try await Task.detached(priority: .utility) {
                        try UninstallCoordinator.start(mode: mode, profile: UninstallCoordinator.currentProfile())
                    }.value
                    NSApplication.shared.terminate(nil)
                    return true
                } catch {
                    uninstallStartError = error.localizedDescription
                    return false
                }
            }
        }
        .onAppear {
            Task {
                await appState.refreshLaunchAgentSetupStatus()
                await appState.refreshKarabinerSetupStatus()
                await appState.loadOutputMode()
            }
        }
    }

    private var appearanceSettings: some View {
        Form {
            Section("Pointer") {
                Toggle("Show pointer animation", isOn: $appState.cursorAnimationEnabled)
                Text("Show the recording and transcription animation beside the mouse pointer as it moves.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }
            Section("Menu Bar") {
                Toggle("Animate menu bar icon", isOn: $appState.menuBarAnimationEnabled)
                Text("When turned off, a still icon shows whether Saxon is recording or transcribing.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }
            Section("Dock") {
                Toggle("Show a dark Dock icon while Settings is open",
                       isOn: $appState.showDarkDockIconWhileSettingsOpen)
                Text("Saxon normally stays in the menu bar. This temporarily shows a dark app icon in the Dock while this window is open.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }
        }
        .formStyle(.grouped)
    }

    // Where the text goes once it is transcribed. This is the one dictation
    // setting people look for first, so it leads the General tab rather than
    // being buried under the engine settings.
    private var outputSettings: some View {
        Section {
            VStack(spacing: 12) {
                Picker("", selection: Binding(
                    get: { appState.deliveryMode },
                    set: { mode in Task { await appState.setDeliveryMode(mode) } }
                )) {
                    ForEach(DeliveryMode.allCases) { mode in
                        Text(mode.label).tag(mode)
                    }
                }
                .labelsHidden()
                .pickerStyle(.segmented)
                .frame(maxWidth: 380)
                .disabled(appState.isChangingDelivery || appState.isChangingOutputMode || appState.isRecording ||
                          appState.transcriptionIsBusy)

                Text(appState.deliveryMode.explanation)
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
            .frame(maxWidth: .infinity, alignment: .center)
        } header: {
            Text("Dictation Output Delivery")
        }
    }

    private var permissionsSettings: some View {
        Section("Permissions & System Setup") {
            VStack(alignment: .leading, spacing: 6) {
                HStack {
                    Label("Microphone", systemImage: "mic")
                    Spacer()
                    permissionStatus(microphonePermissionGranted)
                }

                if appState.microphoneAuthorization == "not_determined" {
                    Text("Needed to record dictation.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                    Button("Request Microphone Access") {
                        Task { await appState.requestMicrophoneAccess() }
                    }
                    .buttonStyle(.borderedProminent)
                } else if appState.microphoneAuthorization == "denied" {
                    Text("Turn on Saxon Engine in Microphone settings.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                    Button("Open Microphone Settings") {
                        SaxonPrivacySettings.open("Privacy_Microphone")
                    }
                    .buttonStyle(.borderedProminent)
                } else if appState.microphoneAuthorization == "restricted" {
                    Text("Microphone access is restricted by macOS or this Mac’s administrator.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                } else if appState.microphoneAuthorization != "authorized" {
                    Text("Checking microphone access…")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }
            }

            VStack(alignment: .leading, spacing: 6) {
                HStack {
                    Label("Device Control Access", systemImage: "keyboard")
                    Spacer()
                    permissionStatus(appState.injectionStatus?.device_control?.permission_granted,
                                     deniedLabel: "Not granted")
                }
                Text("One Device Control Access grant lets Saxon Engine suppress the built-in Dictation/Siri action and deliver text with Paste When Done or Type as You Go. Copy to Clipboard works without it.")
                    .font(.caption)
                    .foregroundStyle(.secondary)

                if appState.injectionStatus?.device_control?.permission_granted == false {
                    if appState.injectionStatus?.authorization == "denied" {
                        Text("macOS has not granted Device Control Access to Saxon Engine yet.")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                    Text("Grant access in the setup guide. Saxon checks it when you return, then waits for the microphone key.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }
                if let message = appState.deviceControlRefreshMessage {
                    Text(message)
                        .font(.caption)
                        .foregroundStyle(appState.microphoneKeyShortcutActive ? Color.green : Color.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }
                builtInMicrophoneKeyControls
                if appState.microphoneKeyShortcutEnabled {
                    DisclosureGroup("Device Control diagnostics") {
                        Text(appState.microphoneKeyShortcutDiagnostics)
                            .font(.system(.caption2, design: .monospaced))
                            .textSelection(.enabled)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                    .padding(.top, 4)
                }
            }

            VStack(alignment: .leading, spacing: 6) {
                HStack {
                    Label("LaunchAgent (launchd)", systemImage: "gearshape.2")
                    Spacer()
                    setupStatus(appState.launchAgentSetupStatus?.ready,
                                missingLabel: launchAgentMissingLabel)
                }
                Text("Starts Saxon Engine in the background. Status checks the loaded service, its plist, and the bundled engine path.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }

            KarabinerFallbackDisclosure(isExpanded: $showKarabinerFallback)
        }
    }

    private var builtInMicrophoneKeyControls: some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack {
                Label("Built-in Microphone Key", systemImage: "mic")
                Spacer()
                if appState.microphoneKeyShortcutActive {
                    Label("Ready", systemImage: "checkmark.circle.fill")
                        .font(.caption)
                        .foregroundStyle(.green)
                } else if appState.injectionStatus?.device_control?.listener_starting == true {
                    Label("Starting…", systemImage: "ellipsis.circle")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                } else if appState.microphoneKeyShortcutNeedsPermission {
                    Label("Needs Device Control Access", systemImage: "exclamationmark.circle")
                        .font(.caption)
                        .foregroundStyle(.orange)
                } else if let error = appState.microphoneKeyShortcutError {
                    Label("Unavailable", systemImage: "exclamationmark.circle")
                        .font(.caption)
                        .foregroundStyle(.orange)
                        .help(error)
                } else {
                    Label("Disabled", systemImage: "minus.circle")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }
            }
            Toggle("Use the Microphone key for Saxon", isOn: Binding(
                get: { appState.microphoneKeyShortcutEnabled },
                set: { appState.setMicrophoneKeyShortcutEnabled($0) }
            ))
            Text("Hold the microphone icon key to record. Fn+Microphone (F5) remains separate.")
                .font(.caption)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)

            if appState.microphoneKeyShortcutEnabled && !appState.microphoneKeyShortcutActive,
               appState.injectionStatus?.device_control != nil {
                Button(appState.microphoneKeyShortcutNeedsPermission ? "Grant Device Control Access" : "Try Again") {
                    if appState.microphoneKeyShortcutNeedsPermission {
                        appState.requestMicrophoneKeyShortcutAccess()
                    } else {
                        appState.retryMicrophoneKeyListener()
                    }
                }
                .buttonStyle(.bordered)
                .disabled(appState.injectionStatus?.device_control?.listener_starting == true)
            }
            if let error = appState.microphoneKeyShortcutError {
                Text(error)
                    .font(.caption)
                    .foregroundStyle(.red)
                    .fixedSize(horizontal: false, vertical: true)
            }
            if appState.microphoneKeyShortcutActive {
                Button(appState.isTestingMicrophoneKeyShortcut
                       ? "Listening… Press and Release the Microphone Key"
                       : "Test Microphone Key") {
                    if appState.isTestingMicrophoneKeyShortcut {
                        appState.stopMicrophoneKeyShortcutTest()
                    } else {
                        appState.startMicrophoneKeyShortcutTest()
                    }
                }
                .buttonStyle(.bordered)
                if let message = appState.microphoneKeyShortcutTestMessage {
                    Label(message,
                          systemImage: appState.microphoneKeyShortcutTestPassed
                            ? "checkmark.circle.fill" : "keyboard")
                        .font(.caption)
                        .foregroundStyle(appState.microphoneKeyShortcutTestPassed ? Color.green : Color.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }
            }
            if appState.microphoneKeyShortcutEnabled && appState.karabinerSetupStatus?.ready == true {
                Text("Saxon’s Karabiner F5 fallback is also enabled. If both shortcuts use the same physical key, disable one to avoid duplicate recordings.")
                    .font(.caption)
                    .foregroundStyle(.orange)
                    .fixedSize(horizontal: false, vertical: true)
            }
    }
    }
    private var microphonePermissionGranted: Bool? {
        switch appState.microphoneAuthorization {
        case "authorized": return true
        case "denied", "restricted": return false
        default: return nil
        }
    }

    @ViewBuilder
    private func permissionStatus(_ granted: Bool?, deniedLabel: String = "Not granted") -> some View {
        if let granted {
            Label(granted ? "Granted" : deniedLabel,
                  systemImage: granted ? "checkmark.circle.fill" : "exclamationmark.circle")
                .font(.caption)
                .foregroundStyle(granted ? Color.green : Color.orange)
        } else {
            Label("Checking…", systemImage: "ellipsis.circle")
                .font(.caption)
                .foregroundStyle(.secondary)
        }
    }

    @ViewBuilder
    private func setupStatus(_ ready: Bool?, missingLabel: String) -> some View {
        if let ready {
            Label(ready ? "Ready" : missingLabel,
                  systemImage: ready ? "checkmark.circle.fill" : "exclamationmark.circle")
                .font(.caption)
                .foregroundStyle(ready ? Color.green : Color.orange)
        } else {
            Label("Checking…", systemImage: "ellipsis.circle")
                .font(.caption)
                .foregroundStyle(.secondary)
        }
    }

    private var launchAgentMissingLabel: String {
        guard let status = appState.launchAgentSetupStatus else { return "Checking…" }
        if !status.plistConfigured || !status.executableMatches { return "Needs setup" }
        return "Not loaded"
    }

    private var audioSettings: some View {
        Form {
            Section {
                Picker("Microphone", selection: Binding(
                    get: { appState.inputDevice },
                    set: { id in Task { await appState.setInputDevice(id) } }
                )) {
                    ForEach(appState.inputDeviceOptions) { device in
                        Text(device.name).tag(device.id)
                    }
                }
                .pickerStyle(.menu)
                .disabled(appState.isChangingInputDevice || appState.isRecording)

                if appState.isChangingInputDevice {
                    HStack(spacing: 4) {
                        ProgressView().scaleEffect(0.6).frame(width: 12, height: 12)
                        Text("Switching microphone…")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                }

                Text("Saxon selects your Mac’s built-in microphone by default when available. Your choice here is saved until you choose another microphone.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            } header: {
                Text("Input")
            }

            Section {
                Toggle("Keep Mic Warm", isOn: Binding(
                    get: { appState.keepMicWarm },
                    set: { enabled in Task { await appState.setKeepMicWarm(enabled) } }
                ))
                .disabled(appState.isChangingMicWarm || appState.isRecording ||
                          (appState.microphoneAuthorization != "authorized" && !appState.keepMicWarm))

                if appState.isChangingMicWarm {
                    HStack(spacing: 4) {
                        ProgressView().scaleEffect(0.6).frame(width: 12, height: 12)
                        Text("Updating microphone…")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                } else if appState.keepMicWarm && appState.micWarmActive {
                    Label("Microphone stream is open", systemImage: "checkmark.circle.fill")
                        .font(.caption)
                        .foregroundStyle(.green)
                } else if appState.keepMicWarm {
                    Text("Waiting for microphone access or an available input device.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }
                if appState.microphoneAuthorization != "authorized" {
                    Text("Grant microphone access in General → Permissions to enable this setting.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }
                if let error = appState.operationError {
                    Text(error).font(.caption).foregroundStyle(.red)
                }

                Text("Keeps Saxon Engine’s microphone stream open between dictations. Idle audio is discarded and never sent to transcription. macOS shows its microphone indicator while warming is active; Bluetooth headphones may stay in call audio mode and use more power.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            } header: {
                Text("Keep Mic Warm")
            }

            Section {
                if isEditingFFmpegPath {
                    TextField("FFmpeg Path", text: $ffmpegPath)
                        .textFieldStyle(.roundedBorder)
                    HStack {
                        Button("Cancel") {
                            // Discard the edit rather than silently saving it.
                            ffmpegPath = savedFFmpegPath
                            isEditingFFmpegPath = false
                        }
                        Spacer()
                        Button("Save") {
                            savedFFmpegPath = ffmpegPath
                            isEditingFFmpegPath = false
                        }
                        .buttonStyle(.borderedProminent)
                    }
                } else {
                    LabeledContent("Path") {
                        Text(ffmpegPath.isEmpty ? "Not set" : ffmpegPath)
                            .foregroundStyle(ffmpegPath.isEmpty ? Color.secondary : Color.primary)
                            .lineLimit(1)
                            .truncationMode(.head)
                            .textSelection(.enabled)
                    }
                    Button("Change…") { isEditingFFmpegPath = true }
                }

                Text("The daemon finds FFmpeg on its own. Change this only if it reports that it cannot.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            } header: {
                Text("FFmpeg")
            }
        }
        .formStyle(.grouped)
        .onAppear {
            savedFFmpegPath = ffmpegPath
            Task { await appState.loadAudioDevices() }
            // Re-read on every appearance so a permission granted in System
            // Settings while this tab was closed is noticed.
            Task { await appState.loadOutputMode() }
        }
    }
}

private struct UninstallConfirmationView: View {
    @Environment(\.dismiss) private var dismiss
    @ObservedObject var appState: AppState
    @Binding var startError: String?
    let profile: String
    let onUninstall: (UninstallMode) async -> Bool
    @State private var mode: UninstallMode = .standard
    @State private var isStartingUninstall = false

    private var canUninstall: Bool {
        !appState.isRecording && !appState.hasPendingRecording &&
            !appState.transcriptionIsBusy && !appState.modelIsBusy &&
            !appState.isChangingEngine && !appState.isChangingRecording &&
            !appState.isDownloadingVoz && appState.downloadingWhisperModel == nil
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Uninstall Saxon?")
                .font(.title2.weight(.semibold))

            Picker("Uninstall type", selection: $mode) {
                ForEach(UninstallMode.allCases) { option in
                    Text(option.title).tag(option)
                }
            }
            .pickerStyle(.segmented)
            .disabled(isStartingUninstall)

            Text(mode == .standard
                 ? "Standard removes the app, shortcut integration, services, cache and logs. Your models, settings and history stay on disk."
                 : "Complete permanently deletes the app, models, settings, history and retained recordings as well as its integrations.")
                .font(.subheadline)
                .fixedSize(horizontal: false, vertical: true)
            if isStartingUninstall {
                Label("Preparing uninstall…", systemImage: "hourglass")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }

            ScrollView {
                Text(UninstallCoordinator.preview(profile: profile, mode: mode))
                    .font(.caption)
                    .textSelection(.enabled)
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .padding(10)
            }
            .background(.quaternary.opacity(0.45), in: RoundedRectangle(cornerRadius: 8))

            if !canUninstall {
                Text("Finish or discard any pending recording and wait for model operations to finish before uninstalling.")
                    .font(.caption)
                    .foregroundStyle(.orange)
            }
            if let startError {
                Text(startError)
                    .font(.caption)
                    .foregroundStyle(.red)
                    .fixedSize(horizontal: false, vertical: true)
            }

            HStack {
                Button("Cancel") { dismiss() }
                    .keyboardShortcut(.cancelAction)
                    .disabled(isStartingUninstall)
                Spacer()
                Button(mode == .standard ? "Uninstall Saxon" : "Uninstall and Delete Everything", role: .destructive) {
                    Task {
                        isStartingUninstall = true
                        defer { isStartingUninstall = false }
                        if await onUninstall(mode) { dismiss() }
                    }
                }
                .buttonStyle(.borderedProminent)
                .tint(.red)
                .disabled(!canUninstall || isStartingUninstall)
                if isStartingUninstall {
                    ProgressView().controlSize(.small)
                }
            }
        }
        .padding(18)
        .frame(width: 540, height: 600)
        .onChange(of: mode) { _, _ in startError = nil }
    }
}

// Both surfaces use the daemon's live, persisted policy.
struct WarmModeControl: View {
    @EnvironmentObject var appState: AppState

    var body: some View {
        VStack(alignment: .leading, spacing: 4) {
            HStack {
                Text("Keep Model Warm")
                Spacer()
                if appState.isChangingWarmMode {
                    ProgressView().controlSize(.small)
                }
                if appState.warmMode {
                    Button { Task { await appState.ejectModel() } } label: {
                        Text("Eject").underline().foregroundStyle(.blue)
                    }
                    .buttonStyle(.plain)
                    .help("Release the model now and turn Keep Model Warm off")
                }
                Toggle("Keep Model Warm", isOn: Binding(
                    get: { appState.warmMode },
                    set: { enabled in Task { await appState.setWarmMode(enabled) } }
                ))
                .labelsHidden()
                .toggleStyle(.switch)
            }
            .disabled(!appState.canChangeWarmMode)
            if appState.warmMode && !appState.localModelLoaded && !appState.modelIsBusy {
                Text(appState.automaticMemoryManagement && appState.memoryPressure ? "Released for memory pressure." : "Not loaded. Loads on next dictation.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }
        }
        .help("Keep the selected local model loaded between uses. macOS can still reclaim memory.")
    }
}

#Preview {
    SettingsView()
        .environmentObject(AppState())
}

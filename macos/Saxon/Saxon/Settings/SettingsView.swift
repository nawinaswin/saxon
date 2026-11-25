import SwiftUI
import AppKit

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
    @State private var selectedTab: String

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
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in
            Task {
                appState.markReturnedFromInjectionSettings()
                await appState.connect()
                await appState.refreshInjectionPermissionAfterSettings()
            }
        }
    }

    private var generalSettings: some View {
        Form {
            if let connectionError = appState.connectionError {
                Section("Saxon Engine") {
                    Text(connectionError)
                        .font(.caption)
                        .foregroundStyle(.red)
                        .fixedSize(horizontal: false, vertical: true)
                    Button("Start Engine") {
                        Task { await appState.restartDaemon() }
                    }
                    .buttonStyle(.borderedProminent)
                }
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
        }
        .formStyle(.grouped)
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
                    Label("Device Control", systemImage: "keyboard")
                    Spacer()
                    permissionStatus(appState.injectionStatus.map(\.available),
                                     deniedLabel: appState.injectionStatus?.authorization == "denied" ? "Denied" : "Not granted")
                }
                Text("Needed for Paste When Done and Type as You Go. Copy to Clipboard works without it.")
                    .font(.caption)
                    .foregroundStyle(.secondary)

                if appState.injectionStatus?.available != true {
                    if appState.injectionStatus?.authorization == "denied" {
                        Text("macOS currently denies this running engine. A checked entry can belong to an earlier development build, even when it has the same name and path.")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                    Button("Open \(InjectionStatus.settingsName)") {
                        appState.openInjectionPermissionSettings()
                    }
                    .buttonStyle(.borderedProminent)

                    DisclosureGroup("Saxon Engine is listed but still denied?") {
                        VStack(alignment: .leading, spacing: 6) {
                            Text("Development builds are ad-hoc signed. After rebuilding the engine, select the old Saxon Engine row, remove it with −, then use + to add the current bundle and enable it.")
                                .font(.caption)
                                .fixedSize(horizontal: false, vertical: true)
                            if let url = appState.injectionStatus?.permissionApplicationURL {
                                Button("Show Saxon Engine in Finder") {
                                    NSWorkspace.shared.activateFileViewerSelecting([url])
                                }
                            }
                        }
                    }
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

            VStack(alignment: .leading, spacing: 6) {
                HStack {
                    Label("Karabiner F5 Shortcut", systemImage: "keyboard")
                    Spacer()
                    setupStatus(appState.karabinerSetupStatus?.ready,
                                missingLabel: karabinerMissingLabel)
                }
                Text("Checks the installed rule, its enabled state in the selected profile, Karabiner's live profile, and Saxon's current key-down/key-up commands.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)

                if appState.karabinerSetupStatus?.ready != true {
                    Button(appState.isInstallingKarabinerRule ? "Setting Up F5 Shortcut…" : "Install and Enable F5 Shortcut") {
                        Task { await appState.setupKarabinerF5Shortcut() }
                    }
                    .buttonStyle(.bordered)
                    .disabled(appState.isInstallingKarabinerRule)
                    Text("Adds the Saxon rule to Karabiner's active profile. If another enabled rule already uses F5, setup stops and leaves that rule unchanged.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }
                if let error = appState.karabinerSetupError {
                    Text(error).font(.caption).foregroundStyle(.red)
                }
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

    private var karabinerMissingLabel: String {
        guard let status = appState.karabinerSetupStatus else { return "Checking…" }
        if !status.assetCurrent { return "Rule not installed" }
        if !status.activeProfilePresent { return "No active profile" }
        if !status.f5RuleEnabled { return "F5 rule not enabled" }
        if !status.commandMatches { return "Rule needs updating" }
        return "Karabiner profile not active"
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

                Text("System Default follows whatever macOS routes to, so it changes when headphones connect. Choosing a microphone here keeps using it.")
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

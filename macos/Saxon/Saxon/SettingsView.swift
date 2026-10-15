import SwiftUI
import AppKit

// The settings window holds everything the menu bar popover deliberately leaves
// out: model selection, model management, cloud transcription, history, and the
// deeper preferences.
struct SettingsView: View {
    @EnvironmentObject var appState: AppState
    @AppStorage("inactivityTimeout") private var inactivityTimeout = 300
    @AppStorage("warmModeDefault") private var warmModeDefault = false
    @AppStorage("language") private var language = "en"
    @AppStorage("ffmpegPath") private var ffmpegPath = "ffmpeg"
    // The FFmpeg path is only editable on request, so a stray keystroke cannot
    // leave the daemon looking for a binary that is not there.
    @State private var isEditingFFmpegPath = false
    @State private var savedFFmpegPath = ""
    @State private var selectedTab: String

    init(initialTab: String = "models") {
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
            Task { await appState.connect() }
        }
    }

    private var generalSettings: some View {
        Form {
            outputSettings

            Section("Behavior") {
                Stepper("Inactivity Timeout: \(inactivityTimeout)s", value: $inactivityTimeout, in: 60...3600, step: 60)

                Toggle("Warm Mode Default", isOn: $warmModeDefault)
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
            Task { await appState.loadOutputMode() }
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
            Picker("Deliver", selection: Binding(
                get: { appState.outputMode },
                set: { mode in Task { await appState.setOutputMode(mode) } }
            )) {
                ForEach(OutputMode.allCases) { mode in
                    Text(mode.label).tag(mode)
                }
            }
            .pickerStyle(.segmented)
            .disabled(appState.isChangingOutputMode || appState.isRecording ||
                      appState.transcriptionIsBusy)

            Text(appState.outputMode.explanation)
                .font(.caption)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)

            Toggle("Paste automatically after copying", isOn: $appState.pasteAfterCopy)
            Text(pasteAfterCopyExplanation)
                .font(.caption)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)

            // Missing Accessibility access blocks streaming and automatic paste,
            // so show the grant beside these choices instead of discovering the
            // limitation only after dictation.
            injectionPermissionRow
        } header: {
            Text("Dictation Output")
        }
    }

    private var pasteAfterCopyExplanation: String {
        if appState.outputMode == .stream {
            return "This setting applies when Deliver is set to Copy When Done."
        }
        if appState.pasteAfterCopy {
            return "Sends ⌘V to the focused app after the transcript is copied. If no text field is focused, the app may ignore it. Requires the permission below."
        }
        return "Leaves the transcript on the clipboard for you to paste with ⌘V."
    }

    @ViewBuilder
    private var injectionPermissionRow: some View {
        if appState.injectionStatus?.available == false {
            VStack(alignment: .leading, spacing: 6) {
                Label("macOS has not authorized the running Saxon daemon to type or paste into other apps.",
                      systemImage: "exclamationmark.triangle.fill")
                    .font(.caption)
                    .foregroundStyle(.orange)
                    .fixedSize(horizontal: false, vertical: true)

                Button("Open \(InjectionStatus.settingsName) Settings") {
                    // The grant is made in System Settings, so the app can only
                    // take the user there and re-read the answer afterwards.
                    if let url = URL(string:
                        "x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility") {
                        NSWorkspace.shared.open(url)
                    }
                }
                HStack {
                    Button("Grant Access…") {
                        Task { await appState.requestInputInjection() }
                    }
                    .buttonStyle(.borderedProminent)
                    Button("Check Again") {
                        Task { await appState.loadOutputMode() }
                    }
                    if let url = appState.injectionStatus?.permissionApplicationURL {
                        Button("Show Engine") {
                            NSWorkspace.shared.activateFileViewerSelecting([url])
                        }
                    }
                }
                DisclosureGroup("Already enabled after an update?") {
                    Text("A checked entry can still belong to an older build. Remove the old Saxon Engine or saxdictationd entry with the minus button in System Settings, then use Show Engine to add the current app with the plus button. Enable it and choose Check Again.")
                        .font(.caption)
                        .fixedSize(horizontal: false, vertical: true)
                }
                Button("Restart Daemon and Check") {
                    Task { await appState.restartDaemon() }
                }
                .disabled(appState.isRecording || appState.hasPendingRecording ||
                          appState.transcriptionIsBusy || appState.isDownloadingVoz || appState.modelIsBusy)
                Text("saxdictationd sends typing and paste shortcuts and needs this permission. The Voz helper (vozd) and pointer animation do not need it.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                if let status = appState.injectionStatus, let authorization = status.authorization {
                    DisclosureGroup("Permission Details") {
                        Text("macOS event permission: \(authorization)")
                        if let path = status.executable_path {
                            Text(path).textSelection(.enabled)
                        }
                        if let preflight = status.event_posting_preflight {
                            Text("Cached event check: \(preflight ? "allowed" : "denied")")
                        }
                    }
                    .font(.caption)
                }
            }
        } else if appState.needsTextInjectionPermission {
            Label("Saxon can type into or paste into other apps.", systemImage: "checkmark.circle.fill")
                .font(.caption)
                .foregroundStyle(.green)
        }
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

#Preview {
    SettingsView()
        .environmentObject(AppState())
}

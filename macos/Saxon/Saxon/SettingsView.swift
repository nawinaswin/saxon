import SwiftUI

// The settings window holds everything the menu bar popover deliberately leaves
// out: model selection, model management, history, and the deeper preferences.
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

    var body: some View {
        TabView {
            ModelManagementView()
                .tabItem {
                    Label("Models", systemImage: "shippingbox")
                }

            HistoryView()
                .tabItem {
                    Label("History", systemImage: "clock")
                }

            generalSettings
                .tabItem {
                    Label("General", systemImage: "gear")
                }

            audioSettings
                .tabItem {
                    Label("Audio", systemImage: "mic")
                }
        }
        .frame(width: 520, height: 520)
    }

    private var generalSettings: some View {
        Form {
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
        }
    }
}

#Preview {
    SettingsView()
        .environmentObject(AppState())
}

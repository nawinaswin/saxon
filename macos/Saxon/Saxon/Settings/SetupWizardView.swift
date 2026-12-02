import AppKit
import SwiftUI

@MainActor private enum SetupWizardStep: Int, CaseIterable {
    case engine
    case microphone
    case microphoneKey
    case transcription
    case textDelivery

    var title: String {
        switch self {
        case .engine: return "Connect Saxon Engine"
        case .microphone: return "Allow Microphone Access"
        case .microphoneKey: return "Set Up the Microphone Key"
        case .transcription: return "Choose a Transcription Model"
        case .textDelivery: return "Choose Where Text Goes"
        }
    }

    var symbol: String {
        switch self {
        case .engine: return "bolt.horizontal.circle"
        case .microphone: return "mic"
        case .microphoneKey: return "keyboard"
        case .transcription: return "waveform"
        case .textDelivery: return "text.cursor"
        }
    }

    var explanation: String {
        switch self {
        case .engine:
            return "Saxon Engine runs in the background and handles audio capture and transcription. Saxon checks that it is reachable and that its LaunchAgent is set up."
        case .microphone:
            return "Saxon Engine needs microphone access to record dictation. Saxon checks the live macOS permission status after you respond."
        case .microphoneKey:
            return "Grant Device Control Access to Saxon Engine. When access is ready, Saxon will wait for a press and release of the microphone icon key. That confirms the key works before setup continues. Fn+Microphone (F5) remains separate."
        case .transcription:
            return "Select a downloaded Whisper or Voz model, or configure cloud transcription. Saxon checks for a usable transcription path."
        case .textDelivery:
            return "Choose where finished dictation goes. Paste When Done and Type as You Go use the Device Control Access grant from the previous step; Copy to Clipboard works without it."
        }
    }
}

struct SetupWizardView: View {
    static let completedPreferenceKey = "firstRunSetupGuideCompleted"

    @EnvironmentObject private var appState: AppState
    @State private var stepIndex = 0
    @State private var showKarabinerFallback = false
    @State private var showDeviceControlDiagnostics = false
    let onFinish: () -> Void
    let onLater: () -> Void
    let onOpenSettings: () -> Void

    private var step: SetupWizardStep { SetupWizardStep.allCases[stepIndex] }
    private var isLastStep: Bool { stepIndex == SetupWizardStep.allCases.count - 1 }
    private var canContinue: Bool {
        step != .microphoneKey || (appState.microphoneKeyShortcutActive && appState.microphoneKeyShortcutTestPassed)
    }

    private var engineReady: Bool {
        switch appState.daemonState {
        case .ready, .recording, .transcribing, .loading, .unloading: return true
        case .stopped, .starting, .error: return false
        }
    }

    private var transcriptionReady: Bool {
        if appState.cloudTranscriptionReady { return true }
        if appState.usesVoz { return appState.vozStatus?.downloaded == true }
        guard !appState.selectedModel.isEmpty else { return false }
        if let model = appState.availableModels.first(where: { $0.name == appState.selectedModel }) {
            return model.available
        }
        return appState.modelState.canTranscribe
    }

    private var transcriptionDescription: String {
        if appState.cloudTranscriptionReady { return "Cloud transcription is ready." }
        if appState.usesVoz {
            return appState.vozStatus?.downloaded == true
                ? "Voz is downloaded and ready to use."
                : "Download the Voz model from Models settings."
        }
        if !appState.selectedModel.isEmpty {
            return appState.availableModels.first(where: { $0.name == appState.selectedModel })?.available == true
                ? "\(appState.selectedModel) is selected and downloaded."
                : "\(appState.selectedModel) is selected but is not available on disk. Open Models settings to fix it."
        }
        return "Choose or download a model in Models settings, or configure cloud transcription."
    }

    var body: some View {
        VStack(spacing: 0) {
            VStack(alignment: .leading, spacing: 8) {
                HStack(spacing: 10) {
                    Image(systemName: step.symbol)
                        .font(.title2)
                        .foregroundStyle(Color.accentColor)
                    VStack(alignment: .leading, spacing: 2) {
                        Text("Set Up Saxon")
                            .font(.title2.weight(.semibold))
                        Text("Step \(stepIndex + 1) of \(SetupWizardStep.allCases.count)")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                    Spacer()
                    Button("Set Up Later", action: onLater)
                        .buttonStyle(.borderless)
                }
                ProgressView(value: Double(stepIndex + 1), total: Double(SetupWizardStep.allCases.count))
            }
            .padding(.bottom, 18)

            ScrollView {
                VStack(alignment: .leading, spacing: 16) {
                    Text(step.title)
                        .font(.title3.weight(.semibold))
                    Text(step.explanation)
                        .font(.body)
                        .foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)

                    statusCard
                    stepActions
                }
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding(.bottom, 8)
            }

            Divider().padding(.vertical, 14)
            HStack {
                Button("Previous") { stepIndex = max(0, stepIndex - 1) }
                    .disabled(stepIndex == 0)
                Spacer()
                if isLastStep {
                    Button("Finish Setup") { onFinish() }
                        .buttonStyle(.borderedProminent)
                } else {
                    Button("Continue") { stepIndex += 1 }
                        .buttonStyle(.borderedProminent)
                        .disabled(!canContinue)
                }
            }
        }
        .padding(24)
        .frame(minWidth: 540, minHeight: 520)
        .onAppear { beginMicrophoneKeyTestIfReady() }
        .onChange(of: stepIndex) { _, _ in beginMicrophoneKeyTestIfReady() }
        .onChange(of: appState.microphoneKeyShortcutActive) { _, _ in beginMicrophoneKeyTestIfReady() }
        .onDisappear { appState.stopMicrophoneKeyShortcutTest() }
    }

    private var statusCard: some View {
        HStack(alignment: .top, spacing: 10) {
            Image(systemName: statusSymbol)
                .foregroundStyle(statusColor)
                .font(.title3)
            VStack(alignment: .leading, spacing: 4) {
                Text(statusTitle)
                    .font(.headline)
                Text(statusDetail)
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
            Spacer(minLength: 0)
        }
        .padding(14)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(.quaternary.opacity(0.35), in: RoundedRectangle(cornerRadius: 10))
    }

    @ViewBuilder
    private var stepActions: some View {
        switch step {
        case .engine:
            if !engineReady {
                Button("Retry Engine Connection") {
                    Task { await appState.restartDaemon() }
                }
                .buttonStyle(.borderedProminent)
                if let error = appState.connectionError {
                    Text(error).font(.caption).foregroundStyle(.red)
                }
            }
            if let launchStatus = appState.launchAgentSetupStatus, !launchStatus.ready {
                Text("The LaunchAgent is not fully set up. Reinstall the release app or restart the development run, then check again.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }

        case .microphone:
            if appState.microphoneAuthorization == "not_determined" {
                Button("Request Microphone Access") {
                    Task { await appState.requestMicrophoneAccess() }
                }
                .buttonStyle(.borderedProminent)
                .disabled(!engineReady)
            } else if appState.microphoneAuthorization == "denied" || appState.microphoneAuthorization == "restricted" {
                Button("Open Microphone Settings") {
                    SaxonPrivacySettings.open("Privacy_Microphone")
                }
                .buttonStyle(.borderedProminent)
            }

        case .microphoneKey:
            if appState.microphoneKeyShortcutActive {
                if appState.microphoneKeyShortcutTestPassed {
                    Label("Key press received", systemImage: "checkmark.circle.fill")
                        .foregroundStyle(.green)
                } else if appState.isTestingMicrophoneKeyShortcut {
                    Label("Ready — press and release the microphone key", systemImage: "keyboard")
                        .foregroundStyle(.secondary)
                } else {
                    Button("Try the Microphone Key Again") {
                        appState.startMicrophoneKeyShortcutTest()
                    }
                    .buttonStyle(.borderedProminent)
                }
                if let message = appState.microphoneKeyShortcutTestMessage {
                    Text(message)
                        .font(.caption)
                        .foregroundStyle(appState.microphoneKeyShortcutTestPassed ? Color.green : Color.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }
            } else if appState.injectionStatus?.device_control == nil {
                Label("Checking Device Control Access…", systemImage: "ellipsis.circle")
                    .foregroundStyle(.secondary)
            } else {
                Button(appState.microphoneKeyShortcutNeedsPermission
                       ? "Grant Device Control Access" : "Try Again") {
                    if appState.microphoneKeyShortcutNeedsPermission {
                        appState.requestMicrophoneKeyShortcutAccess()
                    } else {
                        appState.retryMicrophoneKeyListener()
                    }
                }
                .buttonStyle(.borderedProminent)
                if let error = appState.microphoneKeyShortcutError {
                    Text(error).font(.caption).foregroundStyle(.red)
                }
            }
            KarabinerFallbackDisclosure(isExpanded: $showKarabinerFallback)
            DisclosureGroup("Device Control diagnostics", isExpanded: $showDeviceControlDiagnostics) {
                Text(appState.microphoneKeyShortcutDiagnostics)
                    .font(.system(.caption2, design: .monospaced))
                    .textSelection(.enabled)
                    .fixedSize(horizontal: false, vertical: true)
            }

        case .transcription:
            if !transcriptionReady {
                Button("Open Saxon Settings") { onOpenSettings() }
                    .buttonStyle(.borderedProminent)
                Text("In Settings, open Models to choose or download a local model. Cloud transcription can also be configured in the Cloud tab.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }

        case .textDelivery:
            EmptyView()
        }
    }

    private var statusTitle: String {
        switch step {
        case .engine: return engineReady ? "Engine connected" : "Waiting for Engine"
        case .microphone:
            switch appState.microphoneAuthorization {
            case "authorized": return "Microphone access granted"
            case "denied": return "Microphone access denied"
            case "restricted": return "Microphone access restricted"
            default: return "Microphone access not granted"
            }
        case .microphoneKey:
            if appState.microphoneKeyShortcutActive && appState.microphoneKeyShortcutTestPassed {
                return "Microphone key verified"
            }
            if appState.microphoneKeyShortcutActive { return "Ready for microphone key input" }
            if appState.injectionStatus?.device_control == nil { return "Checking Device Control Access" }
            if appState.injectionStatus?.device_control?.listener_starting == true { return "Preparing the microphone key" }
            if appState.microphoneKeyShortcutNeedsPermission { return "Waiting for Device Control Access" }
            if let error = appState.microphoneKeyShortcutError, !error.isEmpty { return "Listener failed to start" }
            return "Checking microphone-key tap status"
        case .transcription: return transcriptionReady ? "Transcription is ready" : "Choose a model"
        case .textDelivery: return "Text delivery: \(appState.deliveryMode.label)"
        }
    }

    private var statusDetail: String {
        switch step {
        case .engine:
            if let status = appState.launchAgentSetupStatus {
                return "Engine status: \(appState.daemonState.displayName). LaunchAgent: \(status.ready ? "ready" : "needs setup")."
            }
            return appState.connectionError ?? "Checking the Engine and its LaunchAgent…"
        case .microphone:
            return "Current status: \(appState.microphoneAuthorization)."
        case .microphoneKey:
            if appState.injectionStatus?.device_control == nil {
                return "Checking Device Control status from Saxon Engine…"
            }
            if appState.microphoneKeyShortcutTestPassed {
                return appState.microphoneKeyShortcutTestMessage ?? "The key press and release were received."
            }
            if let error = appState.microphoneKeyShortcutError { return error }
            if appState.injectionStatus?.device_control?.listener_starting == true {
                return appState.microphoneKeyShortcutAccessMessage ?? "Saxon is preparing the microphone key…"
            }
            if let message = appState.microphoneKeyShortcutTestMessage { return message }
            if appState.injectionStatus?.device_control?.permission_granted == true {
                return appState.microphoneKeyShortcutAccessMessage ?? "Device Control Access is granted. Saxon is checking the microphone-key tap."
            }
            if appState.microphoneKeyShortcutActive {
                return appState.isTestingMicrophoneKeyShortcut
                    ? "Device Control Access is ready. Press and release the microphone icon key now."
                    : "Device Control Access is ready. Saxon is waiting for the microphone icon key."
            }
            return "Enable Saxon Engine under Privacy & Security → \(SaxonPrivacySettings.keyboardControlPermissionName). Saxon will start waiting for the key when you return."
        case .transcription:
            return transcriptionDescription
        case .textDelivery:
            if appState.deliveryMode == .copyToClipboard {
                return "Copy to Clipboard works without Device Control Access."
            }
            return "Paste and typing use the Device Control Access check from the previous step. If it is still unavailable, return to that step and refresh access."
        }
    }

    private var statusSymbol: String {
        switch step {
        case .engine: return engineReady ? "checkmark.circle.fill" : "exclamationmark.circle"
        case .microphone: return appState.microphoneAuthorization == "authorized" ? "checkmark.circle.fill" : "exclamationmark.circle"
        case .microphoneKey:
            if appState.microphoneKeyShortcutTestPassed { return "checkmark.circle.fill" }
            return appState.microphoneKeyShortcutActive ? "keyboard" : "exclamationmark.circle"
        case .transcription: return transcriptionReady ? "checkmark.circle.fill" : "exclamationmark.circle"
        case .textDelivery: return "text.cursor"
        }
    }

    private var statusColor: Color {
        switch step {
        case .engine: return engineReady ? .green : .orange
        case .microphone: return appState.microphoneAuthorization == "authorized" ? .green : .orange
        case .microphoneKey:
            if appState.microphoneKeyShortcutTestPassed { return .green }
            return appState.microphoneKeyShortcutActive ? .accentColor : .orange
        case .transcription: return transcriptionReady ? .green : .orange
        case .textDelivery: return .green
        }
    }

    private func beginMicrophoneKeyTestIfReady() {
        guard step == .microphoneKey,
              appState.microphoneKeyShortcutActive,
              !appState.microphoneKeyShortcutTestPassed,
              !appState.isTestingMicrophoneKeyShortcut else { return }
        appState.startMicrophoneKeyShortcutTest()
    }
}

@MainActor
final class SetupWizardWindowController: NSObject, NSWindowDelegate {
    static let shared = SetupWizardWindowController()

    private var window: NSWindow?

    func present(appState: AppState) {
        if let window, window.isVisible {
            NSApp.activate(ignoringOtherApps: true)
            window.makeKeyAndOrderFront(nil)
            return
        }

        let content = SetupWizardView(
            onFinish: { [weak self] in
                appState.preferences.set(true, forKey: SetupWizardView.completedPreferenceKey)
                self?.window?.close()
            },
            onLater: { [weak self] in self?.window?.close() },
            onOpenSettings: {
                NSApp.sendAction(Selector(("showSettingsWindow:")), to: nil, from: nil)
            }
        )
        .environmentObject(appState)
        .defaultAppStorage(appState.preferences)

        let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 580, height: 620),
                              styleMask: [.titled, .closable, .miniaturizable],
                              backing: .buffered, defer: false)
        window.contentViewController = NSHostingController(rootView: content)
        window.title = "Set Up Saxon"
        window.setContentSize(NSSize(width: 580, height: 620))
        window.isReleasedWhenClosed = false
        window.center()
        window.delegate = self
        self.window = window
        NSApp.activate(ignoringOtherApps: true)
        window.makeKeyAndOrderFront(nil)
    }

    func windowWillClose(_ notification: Notification) {
        window = nil
    }
}

import SwiftUI
import AppKit

private struct OpenSettingsButton: View {
    @Environment(\.openSettings) private var openSettings

    var body: some View {
        Button {
            NSApp.activate(ignoringOtherApps: true)
            openSettings()
        } label: {
            Label("Settings", systemImage: "app.badge")
                .frame(maxWidth: .infinity)
        }
        .help("Open the settings window")
    }
}

// Project development preferences stay beside the local daemon configuration.
final class ProjectPreferences: UserDefaults {
    private let file: URL
    private var values: [String: Any]
    init(file: String) {
        self.file = URL(fileURLWithPath: file)
        values = (try? Data(contentsOf: self.file)).flatMap {
            (try? PropertyListSerialization.propertyList(from: $0, format: nil)) as? [String: Any]
        } ?? [:]
        super.init(suiteName: "SaxonProjectInMemory")!
    }
    override func object(forKey key: String) -> Any? { values[key] }
    override func string(forKey key: String) -> String? { values[key] as? String }
    override func bool(forKey key: String) -> Bool { (values[key] as? NSNumber)?.boolValue ?? false }
    override func integer(forKey key: String) -> Int { (values[key] as? NSNumber)?.intValue ?? 0 }
    override func double(forKey key: String) -> Double { (values[key] as? NSNumber)?.doubleValue ?? 0 }
    override func set(_ value: Any?, forKey key: String) {
        willChangeValue(forKey: key)
        values[key] = value
        do {
            try FileManager.default.createDirectory(at: file.deletingLastPathComponent(), withIntermediateDirectories: true)
            let data = try PropertyListSerialization.data(fromPropertyList: values, format: .binary, options: 0)
            try data.write(to: file, options: .atomic)
        } catch { NSLog("Could not save project preferences: %@", error.localizedDescription) }
        didChangeValue(forKey: key)
        NotificationCenter.default.post(name: UserDefaults.didChangeNotification, object: self)
    }
    override func set(_ value: Bool, forKey key: String) { set(NSNumber(value: value) as Any, forKey: key) }
    override func set(_ value: Int, forKey key: String) { set(NSNumber(value: value) as Any, forKey: key) }
    override func set(_ value: Double, forKey key: String) { set(NSNumber(value: value) as Any, forKey: key) }
    override func removeObject(forKey key: String) { set(nil, forKey: key) }
}

@main
struct Saxon: App {
    @StateObject private var appState: AppState

    init() {
        let environment = ProcessInfo.processInfo.environment
        let preferences: UserDefaults = environment["SAXON_PREFERENCES_FILE"].map { ProjectPreferences(file: $0) } ?? environment["SAXON_PREFERENCES_SUITE"].flatMap(UserDefaults.init(suiteName:)) ?? .standard
        let smokeOutput = environment["SAXON_GUI_SMOKE_OUTPUT"]
        let state = AppState(startPolling: smokeOutput == nil,
                             startMicrophoneKeyShortcut: smokeOutput == nil,
                             preferences: preferences)
        _appState = StateObject(wrappedValue: state)
        if smokeOutput == nil && !preferences.bool(forKey: SetupWizardView.completedPreferenceKey) {
            Task { @MainActor in
                // Wait for SwiftUI and the status-bar scene to finish launching
                // before presenting the first-run window.
                try? await Task.sleep(nanoseconds: 500_000_000)
                SetupWizardWindowController.shared.present(appState: state)
            }
        }
        if let output = smokeOutput {
            Task { @MainActor in
                await state.connect()
                // Render our own view offscreen: no screen capture, input
                // injection, Accessibility prompt, or microphone access.
                var rendered = true
                for tab in ["models", "general", "appearance"] {
                    let view = NSHostingView(rootView: SettingsView(initialTab: tab).environmentObject(state).defaultAppStorage(preferences))
                    let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 520, height: 520),
                                          styleMask: [.titled], backing: .buffered, defer: false)
                    window.isReleasedWhenClosed = false
                    window.contentView = view
                    view.frame = NSRect(x: 0, y: 0, width: 520, height: 520)
                    view.layoutSubtreeIfNeeded()
                    if let bitmap = view.bitmapImageRepForCachingDisplay(in: view.bounds) {
                        view.cacheDisplay(in: view.bounds, to: bitmap)
                        do {
                            guard let png = bitmap.representation(using: .png, properties: [:]) else {
                                rendered = false
                                continue
                            }
                            try png.write(to: URL(fileURLWithPath: output + "." + tab + ".png"))
                        } catch { rendered = false }
                    } else { rendered = false }
                    window.close()
                }
                let gifs = ["record5", "transcribe5", "model_loading1"].allSatisfy {
                    Bundle.main.url(forResource: $0, withExtension: "gif") != nil
                }
                let resources = gifs && Bundle.main.url(forResource: "model_loading_static", withExtension: "png") != nil
                let report: [String: Any] = ["connected": state.connectionError == nil,
                                             "models": !state.availableModels.isEmpty,
                                             "voz": state.vozStatus?.available == true,
                                             "resources": resources, "rendered": rendered]
                if let json = try? JSONSerialization.data(withJSONObject: report, options: [.sortedKeys]) {
                    try? json.write(to: URL(fileURLWithPath: output), options: .atomic)
                }
                NSApplication.shared.terminate(nil)
            }
        }
    }

    var body: some Scene {
        // The status item stays live and shallow; the settings window below it
        // holds model selection and the rest of the deeper configuration.
        MenuBarExtra {
            VStack(spacing: 0) {
                ContentView()
                    .environmentObject(appState)
                    .defaultAppStorage(appState.preferences)

                Divider()

                // One row of controls rather than a stacked list.
                HStack(spacing: 6) {
                    Button {
                        Task { await appState.restartDaemon() }
                    } label: {
                        Label(appState.connectionError == nil ? "Restart" : "Start",
                              systemImage: appState.connectionError == nil ? "arrow.clockwise" : "play.fill")
                            .frame(maxWidth: .infinity)
                    }
                    .help(appState.connectionError == nil ? "Restart the Saxon dictation daemon" : "Start the Saxon dictation daemon")

                    OpenSettingsButton()

                    Button {
                        NSApplication.shared.terminate(nil)
                    } label: {
                        Label("Quit", systemImage: "power")
                            .frame(maxWidth: .infinity)
                    }
                    .help("Quit Saxon")
                }
                .buttonStyle(.borderless)
                .labelStyle(.titleAndIcon)
                .padding(.horizontal, 12)
                .padding(.top, 2)
                .padding(.bottom, 6)
            }
            .frame(width: 280)
            // Recompute the menu's content height as transient rows come and go,
            // instead of letting its previous window height stretch the controls.
            .fixedSize(horizontal: false, vertical: true)
        } label: {
            AnimatedMenuBarIconLabel()
        }
        .menuBarExtraStyle(.window)

        Settings {
            SettingsView()
                .environmentObject(appState)
                .defaultAppStorage(appState.preferences)
                .frame(width: 520, height: 520)
        }
    }
}

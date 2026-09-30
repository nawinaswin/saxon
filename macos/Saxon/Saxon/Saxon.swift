import SwiftUI
import AppKit

@main
struct Saxon: App {
    @StateObject private var appState = AppState()

    var body: some Scene {
        // The status item stays live and shallow; the settings window below it
        // holds model selection and the rest of the deeper configuration.
        MenuBarExtra("Saxon Dictation Control", systemImage: "mic.fill") {
            ContentView()
                .environmentObject(appState)
                .frame(width: 280)

            Divider()

            // One row of controls rather than a stacked list.
            HStack(spacing: 6) {
                Button {
                    Task { await appState.restartDaemon() }
                } label: {
                    Label("Restart", systemImage: "arrow.clockwise")
                        .frame(maxWidth: .infinity)
                }
                .help("Restart the Saxon dictation daemon")

                SettingsLink {
                    Label("Settings", systemImage: "app.badge")
                        .frame(maxWidth: .infinity)
                }
                .help("Open the settings window")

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
        .menuBarExtraStyle(.window)

        Settings {
            SettingsView()
                .environmentObject(appState)
                .frame(width: 520, height: 520)
        }
    }
}

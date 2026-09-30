import SwiftUI
import AppKit

// The menu bar popover is deliberately shallow: live status and the two
// controls used while dictating. Everything else lives in the settings window.
struct ContentView: View {
    @EnvironmentObject var appState: AppState

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            headerView

            Divider()

            recordingControlView

            if appState.hasPendingRecording {
                pendingRecordingView
            } else if appState.selectedModel.isEmpty {
                Text("No model selected. Choose one in Settings.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }

            Divider()

            warmModeView

            if !appState.historyEntries.isEmpty {
                Divider()
                recentTranscriptionsView
            }

            // Deliberately no Spacer between here and the messages. A Spacer
            // absorbs whatever height the popover window currently has, and
            // that window does not shrink again after the pending-recording
            // buttons have gone, so the leftover would be stranded under the
            // list. Letting the stack hug its content is what makes the extra
            // space disappear.
            if let confirmation = appState.modelOperationComplete {
                Text("✓ \(confirmation)")
                    .font(.caption)
                    .foregroundStyle(.green)
                    .transition(.opacity)
                    .animation(.easeInOut(duration: 0.3), value: confirmation)
            }

            if let error = appState.connectionError {
                Text("Error: \(error)")
                    .font(.caption)
                    .foregroundStyle(.red)
                    .lineLimit(2)
            }

            if let error = appState.operationError {
                Text(error)
                    .font(.caption)
                    .foregroundStyle(.red)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .padding(12)
        .frame(width: 280)
    }

    private var headerView: some View {
        VStack(alignment: .leading, spacing: 4) {
            HStack {
                Text("Saxon Dictation Control")
                    .font(.headline)
                Spacer()
                modelActivityView
            }

            // Status and model share one line to keep the popover compact. The
            // dot answers "can I dictate", not "which model did I pick", so a
            // selected-but-unloaded model shows its name with an amber dot.
            HStack(spacing: 5) {
                statusDot
                Text(appState.statusLabel)
                Text("·")
                Text(appState.selectedModel.isEmpty ? "No model" : appState.selectedModel)
                    .lineLimit(1)
                    .truncationMode(.tail)
            }
            .font(.caption)
            .foregroundStyle(.secondary)
        }
    }

    @ViewBuilder
    private var modelActivityView: some View {
        if appState.modelIsBusy {
            HStack(spacing: 4) {
                ProgressView()
                    .scaleEffect(0.6)
                    .frame(width: 12, height: 12)
                // A visible elapsed time tells a slow load apart from a stuck one.
                if appState.modelLoadElapsed > 0 {
                    Text("\(Int(appState.modelLoadElapsed.rounded()))s")
                        .font(.caption)
                        .monospacedDigit()
                        .foregroundStyle(.secondary)
                }
            }
        }
    }

    private var statusDot: some View {
        Circle()
            .fill(appState.statusColor)
            .frame(width: 8, height: 8)
    }

    private var recordingControlView: some View {
        Button(action: {
            Task { await appState.toggleRecording() }
        }) {
            // Centered so the control reads as one wide action rather than a
            // left-aligned tinted rectangle. The weight is set by the button
            // style so the label and the fill stay in one compositing group.
            HStack(spacing: 6) {
                Image(systemName: appState.isRecording ? "stop.circle.fill" : "mic.circle")
                Text(appState.isRecording ? "Stop Recording" : "Start Recording")
            }
            .frame(maxWidth: .infinity)
            .frame(height: 32)
        }
        .buttonStyle(CapsuleActionButtonStyle(isRecording: appState.isRecording))
        .disabled(appState.isChangingRecording ||
                  (!appState.isRecording && (appState.hasPendingRecording || appState.transcriptionIsBusy)))
    }

    private var pendingRecordingView: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text("Recording held in memory. Restarting the daemon discards it.")
                .font(.caption)
                .foregroundStyle(.secondary)
            if appState.selectedModel.isEmpty && !appState.modelIsBusy {
                Text("Choose a model in Settings to transcribe.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }
            HStack {
                Button(transcribeButtonLabel) {
                    Task { await appState.transcribeRecording() }
                }
                .disabled(!appState.canTranscribe)
                Button("Discard", role: .destructive) {
                    Task { await appState.discardRecording() }
                }
                .disabled(appState.isChangingRecording || appState.transcriptionIsBusy)
            }
        }
    }

    // A selected model that is not resident is loaded as part of transcribing,
    // so the button says when it is loading rather than transcribing.
    private var transcribeButtonLabel: String {
        if appState.isTranscribing { return "Transcribing…" }
        if appState.modelState == .loading { return "Loading model…" }
        return "Transcribe"
    }

    private var warmModeView: some View {
        HStack {
            Text("Keep Model Warm")
            Spacer()
            Toggle("", isOn: Binding(
                get: { appState.warmMode },
                set: { enabled in Task { await appState.setWarmMode(enabled) } }
            ))
                .toggleStyle(.switch)
        }
        .padding(.horizontal, 4)
    }

    private var recentTranscriptionsView: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text("Recent Transcriptions")
                .font(.caption)
                .foregroundStyle(.secondary)

            // A ScrollView expands to fill the height it is offered, which
            // leaves a band of empty space under the tiles. fixedSize makes the
            // row exactly as tall as its content, so the popover ends right
            // below the last one.
            ScrollView(.horizontal, showsIndicators: false) {
                HStack(spacing: 8) {
                    ForEach(appState.historyEntries.prefix(10)) { entry in
                        TranscriptionPreviewView(entry: entry)
                    }
                }
            }
            .fixedSize(horizontal: false, vertical: true)
        }
        .padding(.horizontal, 4)
    }
}

// A capsule filled the way a matte control is: a translucent material base, a
// faint tint, and a hairline edge. The whole capsule is the hit area, so the
// button responds anywhere inside its shape rather than only on its label.
//
// The fill and the label are siblings in one ZStack rather than a label with a
// background, because a material background can otherwise composite over the
// label it is meant to sit behind. compositingGroup makes the material rasterize
// on its own first, so the label above it keeps full contrast. While recording
// the base goes white and the label turns red.
private struct CapsuleActionButtonStyle: ButtonStyle {
    let isRecording: Bool

    func makeBody(configuration: Configuration) -> some View {
        ZStack {
            Capsule()
                .fill(.ultraThinMaterial)
                .overlay {
                    Capsule().fill(isRecording ? Color.white : Color.primary.opacity(0.06))
                }
                // The soft specular edge that separates the fill from whatever
                // is behind the popover.
                .overlay(alignment: .top) {
                    Capsule()
                        .stroke(Color.white.opacity(0.35), lineWidth: 0.5)
                        .padding(0.5)
                }
                .compositingGroup()

            configuration.label
                .fontWeight(.semibold)
                .foregroundStyle(isRecording ? Color.red : Color.accentColor)
        }
        .overlay {
            Capsule()
                .strokeBorder(Color.primary.opacity(configuration.isPressed ? 0.22 : 0.12),
                              lineWidth: 0.75)
        }
        .contentShape(Capsule())
        .opacity(configuration.isPressed ? 0.85 : 1)
    }
}

struct TranscriptionPreviewView: View {
    let entry: TranscriptionEntry

    var body: some View {
        VStack(alignment: .leading, spacing: 2) {
            Text(entry.text.prefix(30) + (entry.text.count > 30 ? "..." : ""))
                .font(.caption)
                .lineLimit(1)
            Text("\(entry.dateCategory) · \(entry.timeLabel)")
                .font(.caption2)
                .foregroundStyle(.secondary)
        }
        .padding(.horizontal, 8)
        .padding(.vertical, 4)
        .background(.ultraThinMaterial)
        .cornerRadius(6)
        .contextMenu {
            Button("Copy") {
                let pasteboard = NSPasteboard.general
                pasteboard.clearContents()
                pasteboard.setString(entry.text, forType: .string)
            }
        }
    }
}

#Preview {
    ContentView()
        .environmentObject(AppState())
}

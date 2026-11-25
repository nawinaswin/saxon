import SwiftUI
import AppKit

// The History window's retention controls and the stored transcription list.
struct HistoryView: View {
    @EnvironmentObject var appState: AppState
    @AppStorage("retentionMode") private var mode = "days"
    @AppStorage("retentionDays") private var days = 30
    @AppStorage("retentionCount") private var count = 100
    @State private var expanded: Set<Int64> = []
    @State private var confirmingClear = false

    var body: some View {
        VStack(spacing: 0) {
            retentionSection
            Divider()
            historyList
        }
        .task {
            // Raise the poll's limit so the list is not cut back to 10 rows
            // while the window is open.
            await appState.setHistoryWindowVisible(true)
        }
        .onDisappear {
            appState.stopPlayback()
            Task { await appState.setHistoryWindowVisible(false) }
        }
    }

    private var retentionSection: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                Text("Retention")
                    .font(.headline)
                Spacer()
                if let policy = appState.retention {
                    Text("\(policy.stored) stored · keeping \(policy.limitLabel)")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }
            }

            Picker("Policy", selection: Binding(
                get: { appState.retention?.mode ?? mode },
                set: { value in
                    mode = value
                    Task { await appState.setRetention(mode: value) }
                }
            )) {
                Text("By time").tag("days")
                Text("By number of clippings").tag("count")
            }
            .pickerStyle(.segmented)
            .labelsHidden()

            if (appState.retention?.mode ?? mode) == "count" {
                Stepper(
                    "Keep newest: \(appState.retention?.count ?? count)",
                    value: Binding(
                        get: { appState.retention?.count ?? count },
                        set: { value in
                            count = value
                            Task { await appState.setRetention(count: value) }
                        }
                    ),
                    in: 1...1000,
                    step: 10
                )
            } else {
                Stepper(
                    "Keep newest: \(appState.retention?.days ?? days) days",
                    value: Binding(
                        get: { appState.retention?.days ?? days },
                        set: { value in
                            days = value
                            Task { await appState.setRetention(days: value) }
                        }
                    ),
                    in: 1...365,
                    step: 1
                )
            }

            Toggle("Retain audio for playback", isOn: Binding(
                get: { appState.retention?.retainAudio ?? false },
                set: { value in Task { await appState.setRetention(retainAudio: value) } }
            ))

            if let error = appState.operationError {
                Text(error)
                    .font(.caption)
                    .foregroundStyle(.red)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .padding(12)
    }

    private var historyList: some View {
        VStack(spacing: 0) {
            HStack {
                Text("Transcriptions")
                    .font(.headline)
                Spacer()
                Button("Clear All") {
                    confirmingClear = true
                }
                .disabled(appState.historyEntries.isEmpty)
            }
            .padding(.horizontal, 12)
            .padding(.vertical, 8)

            if appState.historyEntries.isEmpty {
                Text("Nothing recorded yet.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
            } else {
                ScrollView {
                    LazyVStack(alignment: .leading, spacing: 0) {
                        ForEach(appState.historyEntries) { entry in
                            HistoryRow(
                                entry: entry,
                                isExpanded: expanded.contains(entry.id),
                                isPlaying: appState.playingEntryID == entry.id,
                                toggleExpand: { toggleExpand(entry.id) },
                                togglePlay: { Task { await appState.togglePlayback(of: entry) } },
                                copy: { copyToPasteboard(entry.text) },
                                remove: { Task { await appState.deleteHistoryEntry(entry.id) } }
                            )
                            Divider()
                        }
                    }
                }
            }
        }
        .confirmationDialog(
            "Delete all \(appState.historyEntries.count) transcriptions?",
            isPresented: $confirmingClear
        ) {
            Button("Delete All", role: .destructive) {
                Task { await appState.clearHistory() }
            }
            Button("Cancel", role: .cancel) {}
        } message: {
            Text("Stored audio is deleted with them. This cannot be undone.")
        }
    }

    private func toggleExpand(_ id: Int64) {
        if expanded.contains(id) {
            expanded.remove(id)
        } else {
            expanded.insert(id)
        }
    }

    private func copyToPasteboard(_ text: String) {
        let pasteboard = NSPasteboard.general
        pasteboard.clearContents()
        pasteboard.setString(text, forType: .string)
    }
}

// One stored transcription: collapsed shows a preview, expanded shows the full
// text plus a copy action. Playback only appears where audio was kept.
private struct HistoryRow: View {
    let entry: TranscriptionEntry
    let isExpanded: Bool
    let isPlaying: Bool
    let toggleExpand: () -> Void
    let togglePlay: () -> Void
    let copy: () -> Void
    let remove: () -> Void

    var body: some View {
        HStack(alignment: .top, spacing: 10) {
            Button(action: togglePlay) {
                Image(systemName: isPlaying ? "stop.fill" : "play.fill")
                    .frame(width: 22, height: 22)
            }
            .buttonStyle(.borderless)
            .disabled(!entry.hasAudio)
            .help(entry.hasAudio
                  ? (isPlaying ? "Stop playback" : "Play this recording")
                  : "No audio kept for this entry")

            VStack(alignment: .leading, spacing: 3) {
                HStack(spacing: 6) {
                    Text(entry.dateLabel)
                    Text(entry.timeLabel)
                    Text("·")
                    Text(entry.durationLabel)
                    if !entry.model.isEmpty {
                        Text("·")
                        Text(entry.model)
                            .lineLimit(1)
                    }
                }
                .font(.caption2)
                .foregroundStyle(.secondary)

                Text(entry.text)
                    .font(.callout)
                    .lineLimit(isExpanded ? nil : 2)
                    .fixedSize(horizontal: false, vertical: true)
                    .frame(maxWidth: .infinity, alignment: .leading)

                if isExpanded {
                    Button("Copy", action: copy)
                        .buttonStyle(.borderless)
                        .font(.caption)
                }
            }

            VStack(spacing: 4) {
                Button(action: toggleExpand) {
                    Image(systemName: isExpanded ? "chevron.up" : "chevron.down")
                }
                .buttonStyle(.borderless)
                .help(isExpanded ? "Hide the full text" : "Show the full text")

                Button(role: .destructive, action: remove) {
                    Image(systemName: "trash")
                }
                .buttonStyle(.borderless)
                .help("Delete this entry")
            }
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 8)
    }
}

#Preview {
    HistoryView()
        .environmentObject(AppState())
}

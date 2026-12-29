import SwiftUI

struct ModelManagementView: View {
    @EnvironmentObject var appState: AppState

    private var downloadedWhisperModels: [DaemonModelInfo] {
        appState.availableModels.filter(\.available)
    }

    private var vozModelDownloaded: Bool {
        appState.vozStatus?.available == true && appState.vozStatus?.downloaded == true
    }

    private var whisperModelSource: URL {
        URL(string: "https://huggingface.co/ggerganov/whisper.cpp/tree/main")!
    }

    private var selectedModelOption: String {
        if appState.transcriptionEngine == "voz" {
            return vozModelDownloaded ? "voz:default" : ""
        }
        if downloadedWhisperModels.contains(where: { $0.name == appState.selectedModel }) {
            return "whisper:\(appState.selectedModel)"
        }
        return ""
    }

    var body: some View {
        Form {
            Section("Local Engine") {
                Picker("Use", selection: Binding(
                    get: { appState.transcriptionEngine },
                    set: { engine in Task { await appState.setEngine(engine) } }
                )) {
                    Text("GPU · Whisper.cpp").tag("whisper")
                    Text("Apple Neural Engine · Voz").tag("voz")
                }
                .disabled(appState.modelIsBusy || appState.isChangingEngine || appState.isRecording ||
                          appState.transcriptionIsBusy || appState.isDownloadingVoz ||
                          appState.isDeletingVoz || appState.downloadingWhisperModel != nil)

                Text("Whisper.cpp models run on the GPU. Voz models run on the Apple Neural Engine (ANE). Each model works only with its own engine.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }

            Section("Models & Storage") {
                Picker("Selected model", selection: Binding(
                    get: { selectedModelOption },
                    set: { selectModelOption($0) }
                )) {
                    Text("None")
                        .tag("")
                        .disabled(appState.transcriptionEngine == "voz" && vozModelDownloaded)

                    if !downloadedWhisperModels.isEmpty {
                        Section("GPU · Whisper.cpp") {
                            ForEach(downloadedWhisperModels) { model in
                                Text(model.name).tag("whisper:\(model.name)")
                            }
                        }
                    }

                    if vozModelDownloaded {
                        Section("Apple Neural Engine · Voz") {
                            Text("Voz").tag("voz:default")
                        }
                    }
                }
                .disabled(appState.modelIsBusy || appState.transcriptionIsBusy ||
                          appState.isChangingEngine || appState.isRecording ||
                          appState.isDownloadingVoz)

                if appState.transcriptionEngine == "whisper" {
                    whisperSelectionStatus
                } else if vozModelDownloaded {
                    LabeledContent("Voz model") {
                        HStack(spacing: 6) {
                            Text(appState.vozStatus?.loaded == true ? "Loaded" : "Downloaded")
                                .foregroundStyle(.secondary)
                            if appState.vozStatus?.loaded == true {
                                Button("Eject") { Task { await appState.ejectModel() } }
                                    .buttonStyle(.link)
                                    .disabled(!appState.canChangeWarmMode)
                            }
                        }
                    }
                } else if appState.transcriptionEngine == "voz" {
                    Text("Download the Voz model below before using this engine.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }

                if appState.modelIsBusy && !appState.isDeletingVoz {
                    HStack(spacing: 8) {
                        if appState.isModelLoading {
                            AnimatedGIFView(gifName: "model_loading1", bundle: .main, isAnimating: .constant(true))
                                .frame(width: 18, height: 18)
                        } else {
                            ProgressView().controlSize(.small)
                        }
                        Text(appState.isModelLoading ? "Loading model…" : "Updating model…")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                }

                if appState.isDeletingVoz {
                    ProgressView("Deleting Voz model…")
                        .font(.caption)
                }

                if let error = appState.operationError {
                    Text(error)
                        .font(.caption)
                        .foregroundStyle(.red)
                        .fixedSize(horizontal: false, vertical: true)
                }
                if let error = appState.whisperDownloadError {
                    Text(error)
                        .font(.caption)
                        .foregroundStyle(.red)
                        .fixedSize(horizontal: false, vertical: true)
                }
                if let error = appState.modelInventoryError {
                    Text(error)
                        .font(.caption)
                        .foregroundStyle(.red)
                    Button("Retry") { Task { await appState.loadModels() } }
                        .disabled(appState.isRefreshingModels)
                }

                if let storage = appState.modelStorage {
                    LabeledContent("Whisper models on disk") {
                        Text("\(storage.models_installed) of \(storage.models_total)")
                            .foregroundStyle(storage.over_limit ? Color.red : Color.secondary)
                    }

                    LabeledContent("Maximum Whisper models") {
                        Stepper(
                            "\(storage.max_models_on_disk)",
                            value: Binding(
                                get: { storage.max_models_on_disk },
                                set: { max in Task { await appState.setMaxModelsOnDisk(max) } }
                            ),
                            in: 1...16
                        )
                        .fixedSize()
                        .disabled(appState.modelIsBusy || appState.transcriptionIsBusy)
                    }

                    LabeledContent("Storage used") {
                        Text(storage.sizeLabel).foregroundStyle(.secondary)
                    }
                    LabeledContent("Free space") {
                        Text(storage.freeLabel).foregroundStyle(.secondary)
                    }
                    LabeledContent("Whisper folder") {
                        Text(storage.model_dir)
                            .font(.caption)
                            .foregroundStyle(.secondary)
                            .textSelection(.enabled)
                            .lineLimit(1)
                            .truncationMode(.head)
                    }
                    if storage.over_limit {
                        Label(
                            "Whisper storage is above the limit. Delete models you no longer need.",
                            systemImage: "exclamationmark.triangle.fill"
                        )
                        .font(.caption)
                        .foregroundStyle(.orange)
                    }
                } else {
                    Text("Storage details appear once the daemon is connected.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }

                if appState.isRefreshingModels && appState.availableModels.isEmpty {
                    ProgressView("Loading model catalog…")
                }

                if appState.isShowingFallbackModelCatalog {
                    Text("Showing Saxon's built-in Whisper catalog because the daemon returned no inventory. Downloaded files are checked in the model folder above.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }

                ForEach(appState.availableModels) { model in
                    whisperModelRow(model)
                }

                if appState.vozStatus?.available == true {
                    vozModelRow
                } else {
                    HStack {
                        VStack(alignment: .leading, spacing: 2) {
                            Text("Voz")
                            Text("Apple Neural Engine · Helper unavailable")
                                .font(.caption)
                                .foregroundStyle(.secondary)
                        }
                    }
                    .foregroundStyle(.secondary)
                }

                Link("Whisper model source", destination: whisperModelSource)
                    .font(.caption)
            }
        }
        .formStyle(.grouped)
        .task {
            await appState.loadModels()
            _ = await appState.refreshStatus()
        }
    }

    @ViewBuilder
    private var whisperSelectionStatus: some View {
        if let selected = downloadedWhisperModels.first(where: { $0.name == appState.selectedModel }) {
            LabeledContent("Whisper model") {
                HStack(spacing: 6) {
                    Text(appState.loadedModel == selected.name ? "Loaded" : "Not loaded")
                        .foregroundStyle(appState.loadedModel == selected.name ? Color.secondary : Color.orange)
                    if appState.loadedModel == selected.name {
                        Button("Eject") { Task { await appState.ejectModel() } }
                            .buttonStyle(.link)
                            .disabled(!appState.canChangeWarmMode)
                    } else {
                        Button("Load now") { Task { await appState.loadModel(selected.name) } }
                            .buttonStyle(.link)
                            .disabled(appState.modelIsBusy || appState.transcriptionIsBusy)
                    }
                }
            }
        } else {
            Text("Download a Whisper model below to select and load it.")
                .font(.caption)
                .foregroundStyle(.secondary)
        }
    }

    private var vozModelRow: some View {
        HStack(alignment: .top, spacing: 12) {
            VStack(alignment: .leading, spacing: 2) {
                HStack(spacing: 6) {
                    Text("Voz")
                    if appState.vozStatus?.loaded == true {
                        statusBadge("Loaded", tint: .blue)
                    } else if appState.transcriptionEngine == "voz" {
                        statusBadge("Selected", tint: .orange)
                    }
                }
                Text("Apple Neural Engine")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                Link("Model source & weights", destination: URL(string: "https://huggingface.co/desert-ant-labs/voz")!)
                    .font(.caption2)
                Link("Powered by Desert Ant Labs", destination: URL(string: "https://desertant.com")!)
                    .font(.caption2)
                Text(appState.vozStatus?.downloaded == true ? "Downloaded" :
                     appState.isDownloadingVoz ? "Downloading…" : "Not downloaded")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }

            Spacer()

            if appState.isDownloadingVoz {
                ProgressView().controlSize(.small)
            } else if appState.isDeletingVoz {
                ProgressView().controlSize(.small)
            } else if appState.vozStatus?.downloaded == true {
                Button(role: .destructive) {
                    Task { await appState.deleteVozModel() }
                } label: {
                    Image(systemName: "trash")
                }
                .buttonStyle(.borderless)
                .disabled(appState.modelIsBusy || appState.isRecording || appState.transcriptionIsBusy)
                .help("Delete the Voz model from disk")
            } else {
                Button {
                    Task { await appState.downloadVoz() }
                } label: {
                    Label("Download", systemImage: "arrow.down.circle")
                }
                .buttonStyle(.borderless)
                .disabled(appState.isDownloadingVoz || appState.isRecording ||
                          appState.transcriptionIsBusy || appState.downloadingWhisperModel != nil)
            }
        }
    }

    private func whisperModelRow(_ model: DaemonModelInfo) -> some View {
        HStack(alignment: .top, spacing: 12) {
            VStack(alignment: .leading, spacing: 2) {
                HStack(spacing: 6) {
                    Text(model.name)
                    if model.loaded {
                        statusBadge("Loaded", tint: .blue)
                    } else if appState.transcriptionEngine == "whisper" &&
                                appState.selectedModel == model.name && model.available {
                        statusBadge("Selected", tint: .orange)
                    }
                }
                Text("GPU · Whisper.cpp · \(model.description)")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                if let source = whisperSource(for: model) {
                    Link("Model source", destination: source)
                        .font(.caption2)
                }
                Text(model.available ? model.sizeLabel :
                     appState.downloadingWhisperModel == model.name ? "Downloading…" : "Not downloaded")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }

            Spacer()

            if model.available {
                Button(role: .destructive) {
                    Task { await appState.deleteModel(model.name) }
                } label: {
                    Image(systemName: "trash")
                }
                .buttonStyle(.borderless)
                .disabled(model.loaded || appState.modelIsBusy || appState.transcriptionIsBusy)
                .help(model.loaded ? "Unload \(model.name) before deleting it" : "Delete \(model.name) from disk")
            } else if appState.downloadingWhisperModel == model.name {
                ProgressView().controlSize(.small).help("Downloading \(model.name)")
            } else {
                Button {
                    Task { await appState.downloadWhisperModel(model) }
                } label: {
                    Label("Download", systemImage: "arrow.down.circle")
                }
                .buttonStyle(.borderless)
                .disabled(appState.modelIsBusy || appState.isDeletingVoz ||
                          appState.isDownloadingVoz || appState.isRecording || appState.transcriptionIsBusy)
            }
        }
    }

    private func whisperSource(for model: DaemonModelInfo) -> URL? {
        guard model.path == URL(fileURLWithPath: model.path).lastPathComponent,
              model.path.hasPrefix("ggml-"), model.path.hasSuffix(".bin") else { return nil }
        return URL(string: "https://huggingface.co/ggerganov/whisper.cpp/blob/main/\(model.path)")
    }

    private func selectModelOption(_ option: String) {
        if option.isEmpty {
            Task { await appState.selectModel("") }
            return
        }
        if option == "voz:default" {
            Task { await appState.setEngine("voz") }
            return
        }
        guard option.hasPrefix("whisper:") else { return }
        let name = String(option.dropFirst("whisper:".count))
        guard downloadedWhisperModels.contains(where: { $0.name == name }) else { return }
        Task {
            await appState.selectModel(name)
            if appState.transcriptionEngine != "whisper" {
                await appState.setEngine("whisper")
            }
        }
    }

    private func statusBadge(_ title: String, tint: Color) -> some View {
        Text(title)
            .font(.caption2)
            .padding(.horizontal, 5)
            .padding(.vertical, 1)
            .background(tint.opacity(0.18), in: Capsule())
            .foregroundStyle(tint)
    }
}

#Preview {
    ModelManagementView()
        .environmentObject(AppState())
}

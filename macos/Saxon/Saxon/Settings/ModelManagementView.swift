import SwiftUI

// Model management: which model is loaded, how many models live on disk, how
// much space they take, and the ceiling the user allows them to occupy.
struct ModelManagementView: View {
    @EnvironmentObject var appState: AppState

    var body: some View {
        Form {
            Section("Local Engine") {
                Picker("Recognizer", selection: Binding(
                    get: { appState.transcriptionEngine },
                    set: { engine in Task { await appState.setEngine(engine) } }
                )) {
                    Text("Whisper").tag("whisper")
                    Text("Voz").tag("voz")
                }
                .disabled(appState.isChangingEngine || appState.isRecording ||
                          appState.transcriptionIsBusy || appState.isDownloadingVoz)

                if appState.transcriptionEngine == "voz" {
                    if appState.vozStatus?.available != true {
                        Text("The Voz helper is not installed. Build and install Saxon with Voz support to use it.")
                            .font(.caption)
                            .foregroundStyle(.orange)
                    } else if appState.isDownloadingVoz {
                        ProgressView("Downloading Voz…")
                    } else if appState.vozStatus?.downloaded == true {
                        Label("Voz model downloaded", systemImage: "checkmark.circle")
                        LabeledContent("Model") {
                            HStack {
                                Text(appState.vozStatus?.loaded == true ? "Loaded" : "Not loaded")
                                if appState.vozStatus?.loaded == true {
                                    Button("Eject") { Task { await appState.ejectModel() } }
                                        .buttonStyle(.link)
                                        .disabled(!appState.canChangeWarmMode)
                                }
                            }
                        }
                    } else {
                        Button("Download Voz Model") { Task { await appState.downloadVoz() } }
                            .disabled(appState.isRecording || appState.transcriptionIsBusy)
                        Text("The model downloads on first use. Download it now to prepare for offline dictation.")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                }
            }
            Section("Whisper Model") {
                if appState.transcriptionEngine == "voz" {
                    Text("Voz is selected for local dictation. The Whisper selection below is saved for when you switch back.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }
                Picker("Selected", selection: Binding(
                    get: { appState.selectedModel },
                    set: { name in Task { await appState.selectModel(name) } }
                )) {
                    Text("None").tag("")
                    ForEach(appState.availableModels) { model in
                        Text(model.name)
                            .tag(model.name)
                            .disabled(!model.available)
                    }
                }
                .disabled(appState.modelIsBusy || appState.transcriptionIsBusy)

                if appState.modelIsBusy {
                    HStack {
                        if appState.isModelLoading {
                            AnimatedGIFView(gifName: "model_loading1", bundle: .main, isAnimating: .constant(true))
                                .frame(width: 18, height: 18)
                        } else {
                            ProgressView()
                                .scaleEffect(0.6)
                        }
                        Text(appState.isModelLoading ? "Loading model…" : "Switching model…")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                }

                // Selecting a model and holding it in memory are two different
                // things, so the load state gets its own row and its own button.
                if !appState.selectedModel.isEmpty {
                    LabeledContent("Model") {
                        HStack(spacing: 6) {
                            Text(appState.loadedModel.isEmpty ? "Not loaded" : "Loaded")
                                .foregroundStyle(appState.loadedModel.isEmpty ? Color.orange : Color.secondary)
                            if !appState.loadedModel.isEmpty {
                                Button("Eject") {
                                    Task { await appState.ejectModel() }
                                }
                                .buttonStyle(.link)
                                .disabled(!appState.canChangeWarmMode)
                            } else {
                                Button("Load now") {
                                    Task { await appState.loadModel(appState.selectedModel) }
                                }
                                .buttonStyle(.link)
                                .disabled(appState.modelIsBusy || appState.transcriptionIsBusy)
                            }
                        }
                    }

                    Text("A model that is selected but not loaded is used as it is: the daemon loads it the first time you dictate, unless Keep Model Warm is on.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }

                // Lowering the limit below the installed count is refused by the
                // daemon; its message says how many models to delete first.
                if let error = appState.operationError {
                    Text(error)
                        .font(.caption)
                        .foregroundStyle(.red)
                        .fixedSize(horizontal: false, vertical: true)
                }
            }

            storageSection

            limitsSection
        }
        .formStyle(.grouped)
        .task { await appState.loadModels() }
    }

    private var storageSection: some View {
        Section("Storage") {
            if let storage = appState.modelStorage {
                LabeledContent("Models on disk") {
                    Text("\(storage.models_installed) of \(storage.models_total) available")
                        .foregroundStyle(storage.over_limit ? Color.red : Color.secondary)
                }

                LabeledContent("Maximum on disk") {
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

                LabeledContent("Space used") {
                    Text(storage.sizeLabel).foregroundStyle(.secondary)
                }

                LabeledContent("Free space") {
                    Text(storage.freeLabel).foregroundStyle(.secondary)
                }

                LabeledContent("Folder") {
                    Text(storage.model_dir)
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .textSelection(.enabled)
                        .lineLimit(1)
                        .truncationMode(.head)
                }

                if storage.over_limit {
                    Label(
                        "\(storage.models_installed) models on disk is above your limit of \(storage.max_models_on_disk). Delete the ones you no longer need.",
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
        }
    }

    private var limitsSection: some View {
        Section("Whisper Models") {
            if let error = appState.modelInventoryError {
                Text(error)
                    .font(.caption)
                    .foregroundStyle(.red)
                Button("Retry") { Task { await appState.loadModels() } }
                    .disabled(appState.isRefreshingModels)
            } else if appState.isRefreshingModels && appState.availableModels.isEmpty {
                ProgressView("Loading models…")
            } else if appState.availableModels.isEmpty {
                Text("No models reported by the daemon.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }

            ForEach(appState.availableModels) { model in
                modelRow(model)
            }
        }
    }

    private func modelRow(_ model: DaemonModelInfo) -> some View {
        HStack(alignment: .top, spacing: 12) {
            VStack(alignment: .leading, spacing: 2) {
                HStack(spacing: 6) {
                    Text(model.name)
                    if model.loaded {
                        Text("Loaded")
                            .font(.caption2)
                            .padding(.horizontal, 5)
                            .padding(.vertical, 1)
                            .background(.tint.opacity(0.18), in: Capsule())
                    } else if appState.selectedModel == model.name {
                        Text("Selected")
                            .font(.caption2)
                            .padding(.horizontal, 5)
                            .padding(.vertical, 1)
                            .background(.orange.opacity(0.18), in: Capsule())
                            .foregroundStyle(.orange)
                    }
                }
                Text(model.description)
                    .font(.caption)
                    .foregroundStyle(.secondary)
                Text(model.available ? model.sizeLabel : "Not downloaded")
                    .font(.caption)
                    .foregroundStyle(model.available ? Color.secondary : Color.secondary.opacity(0.7))
            }

            Spacer()

            Button(role: .destructive) {
                Task { await appState.deleteModel(model.name) }
            } label: {
                Image(systemName: "trash")
            }
            .buttonStyle(.borderless)
            .disabled(!model.available || model.loaded || appState.modelIsBusy || appState.transcriptionIsBusy)
            .help(model.loaded
                  ? "Unload \(model.name) before deleting it"
                  : "Delete \(model.name) from disk")
        }
    }
}

#Preview {
    ModelManagementView()
        .environmentObject(AppState())
}

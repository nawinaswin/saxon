import SwiftUI

// Cloud transcription: send the recording to a speech-to-text provider over
// HTTPS instead of running it through whisper.cpp. Everything it needs is here —
// which provider, its API key, and the endpoint, which is either the provider's
// default or a URL typed in by hand.
struct CloudTranscriptionView: View {
    @EnvironmentObject var appState: AppState

    // Edited locally and committed on demand, so a half-typed key or URL is
    // never written to the config file.
    @State private var apiKey = ""
    @State private var baseURL = ""
    @State private var model = ""
    @State private var longModel = ""
    @State private var prompt = ""
    @State private var longRecordingSeconds = ""
    @State private var isEditingEndpoint = false
    @State private var isEditingModel = false
    @State private var isEditingPrompt = false

    private var settings: CloudSettings? { appState.cloudSettings }

    var body: some View {
        Form {
            usageSection
            providerSection
            apiKeySection
            endpointSection
            modelSection
            testSection

            if let error = appState.operationError, appState.isSavingCloud || appState.isTestingCloud {
                Text(error)
                    .font(.caption)
                    .foregroundStyle(.red)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .formStyle(.grouped)
        .onAppear {
            restoreFields()
            Task { await appState.loadCloudSettings() }
        }
        // The daemon owns these settings, so the fields follow it rather than
        // keeping an edit that was already replaced. A field the user is
        // currently typing in is left alone, since half-typed text is not
        // something to overwrite from under them.
        .onChange(of: appState.cloudSettings) {
            if !isEditingEndpoint && !isEditingModel && !isEditingPrompt {
                restoreFields()
            }
        }
    }

    // The switch between the two engines, stated as a choice rather than an
    // on/off box: the point is which one is in use, not that cloud exists.
    private var usageSection: some View {
        Section {
            Picker("Transcription", selection: Binding(
                get: { appState.cloudSettings?.enabled ?? false },
                set: { enabled in Task { await appState.setCloudTranscriptionEnabled(enabled) } }
            )) {
                Text("Local").tag(false)
                Text("Cloud").tag(true)
            }
            .pickerStyle(.segmented)
            .disabled(appState.isSavingCloud || appState.isTestingCloud || settings == nil)

            LabeledContent("Dictation uses") {
                Text(appState.cloudTranscriptionReady ? "Cloud provider" : "Local model")
                    .foregroundStyle(appState.cloudTranscriptionReady ? Color.accentColor : Color.secondary)
            }

            // Naming why one of them is unavailable is more useful than letting
            // the switch sit there apparently not working.
            if (settings?.enabled ?? false) && !appState.cloudTranscriptionReady {
                Label(notReadyReason, systemImage: "exclamationmark.triangle.fill")
                    .font(.caption)
                    .foregroundStyle(.orange)
                    .fixedSize(horizontal: false, vertical: true)
            }

            Text("Local runs whisper.cpp on this Mac and nothing leaves the machine. Cloud uploads the recording to the provider below and uses what comes back; no local model is selected or loaded while it is on.")
                .font(.caption)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
        } header: {
            Text("Transcription")
        }
    }

    private var notReadyReason: String {
        guard let settings else { return "Cloud settings are still loading" }
        if !settings.hasAPIKey {
            return settings.endpoint.isEmpty
                ? "Enter an API key and an endpoint below, then dictation will use the cloud provider."
                : "Enter an API key below, then dictation will use the cloud provider."
        }
        return "Enter a base URL below, then dictation will use the cloud provider."
    }

    private var providerSection: some View {
        Section {
            Picker("Provider", selection: Binding(
                get: { settings?.provider ?? "groq" },
                set: { provider in
                    // A provider supplies a default endpoint, so switching to one
                    // that has one clears a typed URL rather than silently ignoring
                    // it. Custom has no default, so the typed URL stays.
                    Task {
                        if CloudProviderOption.option(for: provider).defaultBaseURL.isEmpty {
                            await appState.updateCloud(provider: provider, baseURL: baseURL)
                        } else {
                            await appState.updateCloud(provider: provider, baseURL: "")
                        }
                    }
                }
            )) {
                ForEach(CloudProviderOption.all) { option in
                    Text(option.label).tag(option.id)
                }
            }
            .pickerStyle(.menu)
            .disabled(appState.isSavingCloud || appState.isTestingCloud || settings == nil)

            if let option = settings?.providerOption, !option.defaultBaseURL.isEmpty {
                LabeledContent("Default endpoint") {
                    Text(option.defaultBaseURL)
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .lineLimit(1)
                        .truncationMode(.head)
                }
            }
        } header: {
            Text("Provider")
        }
    }

    private var apiKeySection: some View {
        Section {
            HStack {
                SecureField("API key", text: $apiKey)
                    .textFieldStyle(.roundedBorder)
                    .onSubmit(saveAPIKey)
                Button("Save", action: saveAPIKey)
                    .buttonStyle(.borderedProminent)
                    .disabled(apiKey.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
                              || appState.isSavingCloud)
            }

            if settings?.hasAPIKey == true {
                HStack {
                    Label("A key is saved", systemImage: "checkmark.circle.fill")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                    Spacer()
                    Button("Remove", role: .destructive) {
                        Task { await appState.clearCloudAPIKey() }
                    }
                    .buttonStyle(.link)
                    .disabled(appState.isSavingCloud)
                }
            } else {
                Text("No key is saved, so cloud transcription cannot be turned on.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }

            Text("Get a key from the provider, then paste it here. It is stored as plain text in the config file so the daemon can use it; nothing else on this Mac reads that file.")
                .font(.caption)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
        } header: {
            Text("API Key")
        }
    }

    private var endpointSection: some View {
        Section {
            if isEditingEndpoint {
                TextField("Base URL", text: $baseURL)
                    .textFieldStyle(.roundedBorder)
                    .autocorrectionDisabled()
                HStack {
                    Button("Cancel") {
                        baseURL = settings?.baseURL ?? ""
                        isEditingEndpoint = false
                    }
                    Spacer()
                    Button("Save") {
                        Task { await saveEndpoint() }
                    }
                    .buttonStyle(.borderedProminent)
                }
            } else {
                LabeledContent("Base URL") {
                    Text(baseURLLabel)
                        .foregroundStyle(baseURL.isEmpty ? Color.secondary : Color.primary)
                        .lineLimit(1)
                        .truncationMode(.head)
                        .textSelection(.enabled)
                }
                Button("Change…") { isEditingEndpoint = true }
                    .disabled(appState.isSavingCloud || settings == nil)
            }

            if let endpoint = settings?.endpoint, !endpoint.isEmpty {
                LabeledContent("Requests go to") {
                    Text(endpoint)
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .lineLimit(1)
                        .truncationMode(.head)
                        .textSelection(.enabled)
                }
            }

            Text("Leave this empty to use the provider's default endpoint. Set it to point at a proxy, a gateway, or a transcription server you run yourself.")
                .font(.caption)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
        } header: {
            Text("Endpoint")
        }
    }

    private var modelSection: some View {
        Section {
            if isEditingModel {
                VStack(alignment: .leading, spacing: 8) {
                    TextField("Model", text: $model)
                        .textFieldStyle(.roundedBorder)
                            .autocorrectionDisabled()
                    TextField("Long-recording model", text: $longModel)
                        .textFieldStyle(.roundedBorder)
                            .autocorrectionDisabled()
                    TextField("Long-recording threshold (seconds)", text: $longRecordingSeconds)
                        .textFieldStyle(.roundedBorder)
                    HStack {
                        Button("Cancel") {
                            restoreModelFields()
                            isEditingModel = false
                        }
                        Spacer()
                        Button("Save") {
                            Task { await saveModel() }
                        }
                        .buttonStyle(.borderedProminent)
                        .disabled(model.trimmingCharacters(in: .whitespaces).isEmpty)
                    }
                }
            } else {
                LabeledContent("Model") {
                    Text(currentModelLabel)
                        .foregroundStyle(currentModelLabel == "Not set" ? Color.secondary : Color.primary)
                        .lineLimit(1)
                        .truncationMode(.middle)
                }
                LabeledContent("Long recordings") {
                    Text(longRecordingSummary)
                        .foregroundStyle(.secondary)
                        .lineLimit(2)
                }
                Button("Change…") { isEditingModel = true }
                    .disabled(appState.isSavingCloud || settings == nil)
            }

            if isEditingPrompt {
                TextField("Prompt", text: $prompt, axis: .vertical)
                    .textFieldStyle(.roundedBorder)
                    .lineLimit(2...4)
                HStack {
                    Button("Cancel") {
                        prompt = settings?.prompt ?? ""
                        isEditingPrompt = false
                    }
                    Spacer()
                    Button("Save") {
                        Task { await savePrompt() }
                    }
                    .buttonStyle(.borderedProminent)
                }
            } else {
                LabeledContent("Prompt") {
                    Text(currentPromptLabel)
                        .foregroundStyle(currentPromptLabel == "None" ? Color.secondary : Color.primary)
                        .lineLimit(2)
                }
                Button("Change…") { isEditingPrompt = true }
                    .disabled(appState.isSavingCloud || settings == nil)
            }

            Text("A recording longer than the threshold uses the long-recording model instead. The prompt is sent as context, which helps with names and jargon the transcription would otherwise get wrong.")
                .font(.caption)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
        } header: {
            Text("Model")
        }
    }

    private var testSection: some View {
        Section {
            Button {
                Task { await appState.testCloudConnection() }
            } label: {
                HStack {
                    Text("Test connection")
                    if appState.isTestingCloud {
                        Spacer()
                        ProgressView().scaleEffect(0.6)
                    }
                }
            }
            .disabled(appState.isTestingCloud || appState.isSavingCloud || settings?.hasAPIKey != true)

            if let result = appState.cloudTestResult {
                Label(result, systemImage: appState.cloudTestSucceeded == true
                      ? "checkmark.circle.fill" : "exclamationmark.triangle.fill")
                    .font(.caption)
                    .foregroundStyle(appState.cloudTestSucceeded == true ? .green : .red)
                    .fixedSize(horizontal: false, vertical: true)
            }

            Text("Sends a fraction of a second of silence. It produces no text, but it checks the URL, the key, and the model name against the real provider, so a failure shows up here instead of at the end of your next dictation.")
                .font(.caption)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
        } header: {
            Text("Check")
        }
    }

    // MARK: - Actions

    private func saveAPIKey() {
        let key = apiKey.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !key.isEmpty else { return }
        Task {
            await appState.updateCloud(apiKey: key)
            // The key has left the field, so it is not left sitting in memory in
            // a view that stays open for the rest of the session.
            if appState.operationError == nil { apiKey = "" }
        }
    }

    private func saveEndpoint() async {
        let url = baseURL.trimmingCharacters(in: .whitespacesAndNewlines)
        await appState.updateCloud(baseURL: url)
        guard appState.operationError == nil else { return }
        isEditingEndpoint = false
    }

    private func saveModel() async {
        let short = model.trimmingCharacters(in: .whitespaces)
        guard !short.isEmpty else { return }
        let long = longModel.trimmingCharacters(in: .whitespaces)
        // A blank long-recording model would have nowhere to fall back to, so an
        // empty field means "keep using the short one".
        let threshold = Int(longRecordingSeconds.trimmingCharacters(in: .whitespaces))
            ?? appState.cloudSettings?.longRecordingSeconds

        await appState.updateCloud(model: short, longModel: long.isEmpty ? short : long,
                                   longRecordingSeconds: threshold)
        guard appState.operationError == nil else { return }
        isEditingModel = false
    }

    private func savePrompt() async {
        await appState.updateCloud(prompt: prompt)
        guard appState.operationError == nil else { return }
        isEditingPrompt = false
    }

    // MARK: - Field state

    private func restoreFields() {
        baseURL = appState.cloudSettings?.baseURL ?? ""
        restoreModelFields()
        prompt = appState.cloudSettings?.prompt ?? ""
    }

    private func restoreModelFields() {
        model = appState.cloudSettings?.model ?? ""
        longModel = appState.cloudSettings?.longModel ?? ""
        longRecordingSeconds = appState.cloudSettings.map { String($0.longRecordingSeconds) } ?? ""
    }

    private var baseURLLabel: String {
        if !baseURL.isEmpty { return baseURL }
        if let option = settings?.providerOption, !option.defaultBaseURL.isEmpty {
            return option.defaultBaseURL
        }
        return "Not set"
    }

    private var currentModelLabel: String {
        guard let model = settings?.model, !model.isEmpty else { return "Not set" }
        return model
    }

    private var currentPromptLabel: String {
        guard let prompt = settings?.prompt, !prompt.isEmpty else { return "None" }
        return prompt
    }

    private var longRecordingSummary: String {
        guard let settings else { return "Not set" }
        if settings.longModel == settings.model || settings.longModel.isEmpty {
            return "Same model, after \(settings.longRecordingSeconds)s"
        }
        return "\(settings.longModel), after \(settings.longRecordingSeconds)s"
    }
}

#Preview {
    CloudTranscriptionView()
        .environmentObject(AppState())
}

import Foundation
import SwiftUI
import AppKit
import CoreGraphics

@MainActor enum SaxonPrivacySettings {
    static var mainAppDeviceControlGranted: Bool { CGPreflightPostEventAccess() }

    static func requestMainAppDeviceControl() {
        if !CGPreflightPostEventAccess() { CGRequestPostEventAccess() }
    }

    @discardableResult
    static func open(_ anchor: String) -> Bool {
        let host: String
        if #available(macOS 26, *) {
            host = "com.apple.settings.PrivacySecurity.extension"
        } else {
            host = "com.apple.preference.security"
        }
        guard let url = URL(string: "x-apple.systempreferences:\(host)?\(anchor)") else { return false }
        return NSWorkspace.shared.open(url)
    }

    @discardableResult
    static func openPrivacySecurity() -> Bool {
        guard let url = URL(string: "x-apple.systempreferences:com.apple.settings.PrivacySecurity.extension") else {
            return false
        }
        return NSWorkspace.shared.open(url)
    }

    @discardableResult
    static func openKeyboardAccessSettings() -> Bool {
        // Suppressing a key uses PostEvent access. macOS groups it under
        // Accessibility on older releases and Device Control / System & App
        // Protection Override on newer releases. Keep the deep link anchored
        // to that permission category instead of opening the Privacy & Security
        // root settings page.
        return open("Privacy_Accessibility")
    }

    static var keyboardControlPermissionName: String {
        if #available(macOS 27.3, *) { return "System & App Protection Override" }
        if #available(macOS 27, *) { return "Device Control and Data Access" }
        return "Accessibility"
    }
}

enum DaemonState: String, Codable {
    case stopped
    case starting
    case ready
    case recording
    case transcribing
    case loading
    case unloading
    case error

    var displayName: String {
        switch self {
        case .stopped: return "Stopped"
        case .starting: return "Starting"
        case .ready: return "Ready"
        case .recording: return "Recording"
        case .transcribing: return "Transcribing"
        case .loading: return "Loading Model"
        case .unloading: return "Unloading Model"
        case .error: return "Error"
        }
    }

    // The dot answers "can I dictate right now", which is not the same question
    // as "which model did I pick". A model that is selected but not resident
    // is its own state, so it does not borrow the ready colour.
    var statusColor: Color {
        switch self {
        case .recording: return .red
        case .error: return .red
        case .transcribing, .loading, .unloading: return .orange
        case .starting: return .yellow
        case .ready, .stopped: return .green
        }
    }
}

struct DaemonModelInfo: Codable, Identifiable, Equatable {
    let name: String
    let path: String
    let description: String
    let sizeBytes: Int64
    let available: Bool
    let loaded: Bool

    enum CodingKeys: String, CodingKey {
        case name, path, description, available, loaded
        case sizeBytes = "size_bytes"
    }

    init(name: String, path: String, description: String, sizeBytes: Int64,
         available: Bool, loaded: Bool) {
        self.name = name
        self.path = path
        self.description = description
        self.sizeBytes = sizeBytes
        self.available = available
        self.loaded = loaded
    }

    // A daemon that predates model management omits the last two fields, so
    // the app still lists its models instead of failing to decode the response.
    init(from decoder: Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        name = try container.decode(String.self, forKey: .name)
        path = try container.decode(String.self, forKey: .path)
        description = try container.decodeIfPresent(String.self, forKey: .description) ?? ""
        sizeBytes = try container.decodeIfPresent(Int64.self, forKey: .sizeBytes) ?? 0
        available = try container.decode(Bool.self, forKey: .available)
        loaded = try container.decode(Bool.self, forKey: .loaded)
    }

    var id: String { name }
    var sizeLabel: String { ByteCountFormatter.string(fromByteCount: sizeBytes, countStyle: .file) }
}

// What the daemon reports about the model directory: how many models exist,
// the bytes they occupy, and the ceiling the user set for keeping them.
struct ModelStorage: Codable, Equatable {
    let model_dir: String
    let models_installed: Int
    let models_total: Int
    let max_models_on_disk: Int
    let over_limit: Bool
    let size_bytes: Int64
    let free_bytes: Int64

    var sizeLabel: String { ByteCountFormatter.string(fromByteCount: size_bytes, countStyle: .file) }
    var freeLabel: String { ByteCountFormatter.string(fromByteCount: free_bytes, countStyle: .file) }
    var canLowerLimit: Bool { max_models_on_disk > models_installed }
}

struct LaunchAgentSetupStatus: Equatable, Sendable {
    let plistConfigured: Bool
    let serviceLoaded: Bool
    let executableMatches: Bool

    var ready: Bool { plistConfigured && serviceLoaded && executableMatches }
}

struct KarabinerSetupStatus: Equatable, Sendable {
    let assetCurrent: Bool
    let activeProfilePresent: Bool
    let activeProfileLoaded: Bool
    let f5RuleEnabled: Bool
    let commandMatches: Bool

    var ready: Bool { assetCurrent && activeProfilePresent && activeProfileLoaded && f5RuleEnabled && commandMatches }
}

enum ModelState: String, Codable {
    case unloaded, loading, loaded, inference, idle, unloading

    var canTranscribe: Bool { self == .loaded || self == .idle }
    var isChanging: Bool { self == .loading || self == .unloading }
    // Whether the selected model is actually in memory. A model that is only
    // selected still works: the daemon loads it when a transcription needs it.
    var isResident: Bool { self != .unloaded && self != .loading && self != .unloading }
}

struct TranscriptionEntry: Codable, Identifiable, Equatable {
    let id: Int64
    let timestamp: String
    let durationMs: Int64
    let model: String
    let language: String
    let text: String
    let hasAudio: Bool

    enum CodingKeys: String, CodingKey {
        case id, timestamp, model, language, text
        case durationMs = "duration_ms"
        case hasAudio = "has_audio"
    }

    // A daemon without audio retention omits the flag, and playback is simply
    // not offered for those rows.
    init(from decoder: Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        id = try container.decode(Int64.self, forKey: .id)
        timestamp = try container.decode(String.self, forKey: .timestamp)
        durationMs = try container.decodeIfPresent(Int64.self, forKey: .durationMs) ?? 0
        model = try container.decodeIfPresent(String.self, forKey: .model) ?? ""
        language = try container.decodeIfPresent(String.self, forKey: .language) ?? ""
        text = try container.decode(String.self, forKey: .text)
        hasAudio = try container.decodeIfPresent(Bool.self, forKey: .hasAudio) ?? false
    }

    // Timestamps arrive as ISO-8601 UTC ("2026-09-30T03:14:01Z").
    var timeLabel: String { Self.timeFormatter.string(from: date) }
    var dateLabel: String { Self.dateFormatter.string(from: date) }
    var durationLabel: String { String(format: "%.1fs", Double(durationMs) / 1000) }

    // Coarse grouping for the menu bar popover, where a full date is too long.
    // The History window keeps the full date instead.
    var dateCategory: String {
        let calendar = Calendar.current
        if calendar.isDateInToday(date) { return "Today" }
        if calendar.isDateInYesterday(date) { return "Yesterday" }

        if let thisWeek = calendar.dateInterval(of: .weekOfYear, for: Date()), thisWeek.contains(date) {
            return "This Week"
        }
        // One week back lands in the preceding calendar week.
        let lastWeekStart = calendar.dateInterval(of: .weekOfYear, for: Date().addingTimeInterval(-604800))
        if let lastWeek = lastWeekStart, lastWeek.contains(date) {
            return "Last Week"
        }
        return "Earlier"
    }

    private var date: Date {
        Self.isoFormatter.date(from: timestamp) ?? Date(timeIntervalSince1970: 0)
    }

    private static let isoFormatter: ISO8601DateFormatter = {
        let formatter = ISO8601DateFormatter()
        formatter.formatOptions = [.withInternetDateTime]
        return formatter
    }()

    private static let timeFormatter: DateFormatter = {
        let formatter = DateFormatter()
        formatter.locale = Locale.current
        formatter.dateFormat = "HH:mm"
        return formatter
    }()

    private static let dateFormatter: DateFormatter = {
        let formatter = DateFormatter()
        formatter.locale = Locale.current
        formatter.dateFormat = "yyyy-MM-dd"
        return formatter
    }()
}

// One microphone the daemon can record from. The id is a stable device
// identifier, so a saved choice keeps pointing at the same microphone even
// when macOS renames it or another one is plugged in.
struct AudioInputDevice: Codable, Identifiable, Equatable {
    let id: String
    let name: String
    let isDefault: Bool
    let isBuiltIn: Bool

    enum CodingKeys: String, CodingKey {
        case id, name
        case isDefault = "is_default"
        case isBuiltIn = "is_built_in"
    }

    init(id: String, name: String, isDefault: Bool, isBuiltIn: Bool = false) {
        self.id = id
        self.name = name
        self.isDefault = isDefault
        self.isBuiltIn = isBuiltIn
    }

    init(from decoder: Decoder) throws {
        let values = try decoder.container(keyedBy: CodingKeys.self)
        id = try values.decode(String.self, forKey: .id)
        name = try values.decode(String.self, forKey: .name)
        isDefault = try values.decode(Bool.self, forKey: .isDefault)
        isBuiltIn = try values.decodeIfPresent(Bool.self, forKey: .isBuiltIn) ?? false
    }

    // The system default has no saved id, so it is a separate picker row.
    static let systemDefault = AudioInputDevice(id: "", name: "System Default", isDefault: true)

    // The picker always offers following the system default, followed by the
    // microphones that are attached right now. The default is labelled with the
    // microphone macOS is actually routing to, so it is clear what will be
    // recorded when headphones change the answer.
    static func pickerOptions(for devices: [AudioInputDevice]) -> [AudioInputDevice] {
        let label = devices.first(where: { $0.isDefault })
            .map { "System Default (\($0.name))" } ?? AudioInputDevice.systemDefault.name
        return [AudioInputDevice(id: "", name: label, isDefault: true)] + devices
    }
}

// The policy the daemon enforces, as shown in the History settings.
struct RetentionPolicy: Codable, Equatable {
    let mode: String
    let days: Int
    let count: Int
    let retainAudio: Bool
    let stored: Int
    let withAudio: Int

    enum CodingKeys: String, CodingKey {
        case mode, days, count, stored
        case retainAudio = "retain_audio"
        case withAudio = "with_audio"
    }

    var isByCount: Bool { mode == "count" }
    var limitLabel: String { isByCount ? "\(count) entries" : "\(days) days" }
}

// One entry in the provider picker. The daemon owns this list, so the labels
// here are only the ones the picker shows; the endpoint that is actually used
// always comes back from the daemon, which has the final say on resolution.
struct CloudProviderOption: Identifiable, Equatable {
    let id: String
    let label: String
    let defaultBaseURL: String

    // "custom" has no default on purpose: the point of it is a URL typed in by
    // hand, which also covers self-hosted gateways.
    static let all: [CloudProviderOption] = [
        CloudProviderOption(id: "groq", label: "Groq", defaultBaseURL: "https://api.groq.com/openai/v1"),
        CloudProviderOption(id: "openai", label: "OpenAI", defaultBaseURL: "https://api.openai.com/v1"),
        CloudProviderOption(id: "custom", label: "Custom", defaultBaseURL: "")
    ]

    static func option(for id: String) -> CloudProviderOption {
        all.first { $0.id == id } ?? all[2]
    }
}

// Cloud transcription settings as the daemon holds them. The API key is never
// part of this: `hasAPIKey` says whether one is saved, and the key itself only
// travels one way, from the text field to the daemon.
struct CloudSettings: Codable, Equatable {
    let enabled: Bool
    let provider: String
    let baseURL: String
    let endpoint: String
    let model: String
    let longModel: String
    let longRecordingSeconds: Int
    let prompt: String
    let timeoutSeconds: Int
    let hasAPIKey: Bool

    enum CodingKeys: String, CodingKey {
        case enabled, provider, endpoint, model, prompt
        case baseURL = "base_url"
        case longModel = "long_model"
        case longRecordingSeconds = "long_recording_seconds"
        case timeoutSeconds = "timeout_seconds"
        case hasAPIKey = "has_api_key"
    }

    // A daemon from before cloud transcription omits the object entirely, which
    // leaves the tab describing the defaults rather than failing to decode.
    init(from decoder: Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        enabled = try container.decodeIfPresent(Bool.self, forKey: .enabled) ?? false
        provider = try container.decodeIfPresent(String.self, forKey: .provider) ?? "groq"
        baseURL = try container.decodeIfPresent(String.self, forKey: .baseURL) ?? ""
        endpoint = try container.decodeIfPresent(String.self, forKey: .endpoint) ?? ""
        model = try container.decodeIfPresent(String.self, forKey: .model) ?? "whisper-large-v3-turbo"
        longModel = try container.decodeIfPresent(String.self, forKey: .longModel) ?? "whisper-large-v3"
        longRecordingSeconds = try container.decodeIfPresent(Int.self, forKey: .longRecordingSeconds) ?? 1000
        prompt = try container.decodeIfPresent(String.self, forKey: .prompt) ?? ""
        timeoutSeconds = try container.decodeIfPresent(Int.self, forKey: .timeoutSeconds) ?? 120
        hasAPIKey = try container.decodeIfPresent(Bool.self, forKey: .hasAPIKey) ?? false
    }

    var providerOption: CloudProviderOption { CloudProviderOption.option(for: provider) }
    // Whether a request can actually be made: on, with a key, and an endpoint.
    var isUsable: Bool {
        enabled && hasAPIKey && !endpoint.isEmpty
    }
    // True when cloud transcription will be used the next time you dictate.
    var isActive: Bool { isUsable }
}

// Where finished text goes. Clipboard keeps the completed text on the pasteboard
// and can optionally send a paste shortcut; stream types into the front app as
// the text arrives. Both forms of event injection need Accessibility permission.
enum OutputMode: String, Codable, CaseIterable, Identifiable {
    case clipboard
    case stream

    var id: String { rawValue }

    var label: String {
        switch self {
        case .clipboard: return "Copy to Clipboard"
        case .stream: return "Type as You Go"
        }
    }

    // The popover is narrow, so the short labels are kept separate from the
    // settings window's.
    var shortLabel: String {
        switch self {
        case .clipboard: return "Copy"
        case .stream: return "Type"
        }
    }

    var explanation: String {
        switch self {
        case .clipboard:
            return "Copies finished text to the clipboard."
        case .stream:
            return "Types the text into the app you are using while you talk, so you do not have to paste at the end."
        }
    }
}

// The user-facing delivery choices combine the daemon's output mode with the
// app's paste-after-copy preference into one three-position control.
enum DeliveryMode: String, CaseIterable, Identifiable {
    case copyToClipboard
    case pasteWhenDone
    case typeAsYouGo

    var id: String { rawValue }

    var label: String {
        switch self {
        case .copyToClipboard: return "Copy to Clipboard"
        case .pasteWhenDone: return "Paste When Done"
        case .typeAsYouGo: return "Type as You Go"
        }
    }

    var shortLabel: String {
        switch self {
        case .copyToClipboard: return "Copy"
        case .pasteWhenDone: return "Paste"
        case .typeAsYouGo: return "Type"
        }
    }

    var explanation: String {
        switch self {
        case .copyToClipboard:
            return "Copies the finished transcript. You can paste it yourself with ⌘V."
        case .pasteWhenDone:
            return "Copies the finished transcript and sends ⌘V to the focused app. Requires Device Control permission."
        case .typeAsYouGo:
            return "Types the transcript into the focused app while you speak. Requires Device Control permission."
        }
    }

    var outputMode: OutputMode {
        self == .typeAsYouGo ? .stream : .clipboard
    }

    var pastesWhenDone: Bool { self == .pasteWhenDone }
}

// The Voz recognizer's state: whether the helper the daemon
// supervises is installed, and whether its model is downloaded.
struct VozStatus: Codable, Equatable {
    let available: Bool
    let downloaded: Bool
    let loaded: Bool
    let loading: Bool

    // A daemon from before Voz omits the object entirely; one that
    // has it but predates a field reports the safe answer.
    init(from decoder: Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        available = try container.decodeIfPresent(Bool.self, forKey: .available) ?? false
        downloaded = try container.decodeIfPresent(Bool.self, forKey: .downloaded) ?? false
        loaded = try container.decodeIfPresent(Bool.self, forKey: .loaded) ?? false
        loading = try container.decodeIfPresent(Bool.self, forKey: .loading) ?? false
    }

    enum CodingKeys: String, CodingKey {
        case available
        case downloaded
        case loaded, loading
    }
}

// Whether the daemon is allowed to type into other applications. `reason` is only
// present when it is not, and says what is missing.
struct InjectionStatus: Codable, Equatable {
    let available: Bool
    let reason: String?
    var authorization: String? = nil
    var executable_path: String? = nil
    var accessibility_trusted: Bool? = nil
    var event_posting_preflight: Bool? = nil
    var device_control: DeviceControlStatus? = nil

    var permissionApplicationURL: URL? {
        guard let path = executable_path else { return nil }
        // Reveal the nearest owning app bundle, so the user grants the engine's
        // stable bundle identity rather than adding a separate helper binary.
        if let range = path.range(of: ".app/Contents/MacOS/", options: .backwards) {
            return URL(fileURLWithPath: String(path[..<range.lowerBound]) + ".app")
        }
        return URL(fileURLWithPath: path)
    }

    var explanation: String {
        if available { return "Saxon Engine has Device Control Access for typing and the microphone key." }
        return reason ?? "Saxon is not allowed to type into other apps."
    }

    static var settingsName: String {
        if #available(macOS 27.3, *) { return "System & App Protection Override" }
        if #available(macOS 27, *) { return "Device Control and Data Access" }
        return "Accessibility"
    }
}

struct DeviceControlStatus: Codable, Equatable {
    let permission_granted: Bool
    let enabled: Bool
    let listener_active: Bool
    var listener_starting: Bool? = nil
    var listener_error: String? = nil
    let testing: Bool
    let test_passed: Bool
    let keyboard_events: UInt64
    let microphone_key_events: UInt64
    let last_key_code: Int64
    let last_event_type: String
}

// The output mode as the daemon holds it, with the timings that decide how often
// streamed text is committed and how much of it has to accumulate first.
struct OutputModeSettings: Codable, Equatable {
    let mode: String
    let streaming: Bool
    let streamChunkMs: Int
    let streamCommitMs: Int
    let injection: InjectionStatus?

    enum CodingKeys: String, CodingKey {
        case mode, streaming, injection
        case streamChunkMs = "stream_chunk_ms"
        case streamCommitMs = "stream_commit_ms"
    }

    // A daemon from before streaming existed reports nothing here, so the missing
    // object has to decode to the mode it was already behaving as.
    init(from decoder: Decoder) throws {
        // Older status replies used a string while get_output_mode used an
        // object. Accept both so upgrading the app before the daemon still
        // allows status (and therefore model discovery) to complete.
        if let mode = try? decoder.singleValueContainer().decode(String.self) {
            self.mode = mode
            streaming = false
            streamChunkMs = 1000
            streamCommitMs = 0
            injection = nil
            return
        }
        let container = try decoder.container(keyedBy: CodingKeys.self)
        mode = try container.decodeIfPresent(String.self, forKey: .mode) ?? OutputMode.clipboard.rawValue
        streaming = try container.decodeIfPresent(Bool.self, forKey: .streaming) ?? false
        streamChunkMs = try container.decodeIfPresent(Int.self, forKey: .streamChunkMs) ?? 1000
        streamCommitMs = try container.decodeIfPresent(Int.self, forKey: .streamCommitMs) ?? 0
        injection = try container.decodeIfPresent(InjectionStatus.self, forKey: .injection)
    }

    // An unrecognised mode reads as clipboard, which is what the daemon does with
    // one it cannot parse.
    var outputMode: OutputMode { OutputMode(rawValue: mode) ?? .clipboard }
}

struct IPCRequest: Encodable {
    let command: String
    let id: String?
    let params: [String: AnyCodable]?
    // How long the caller waits before giving up on this request. It is a
    // client-side concern and stays off the wire.
    let timeout: TimeInterval

    enum CodingKeys: String, CodingKey {
        case command, id, params
    }

    init(command: String, id: String? = nil, params: [String: AnyCodable]? = nil, timeout: TimeInterval = 15) {
        self.command = command
        self.id = id
        self.params = params
        self.timeout = timeout
    }

    func toJSON() throws -> Data {
        let encoder = JSONEncoder()
        var data = try encoder.encode(self)
        data.append(0x0A)
        return data
    }
}

struct IPCResponse: Codable {
    let ok: Bool
    let command: String?
    let id: String?
    let error: String?
    // Carries either the reason a command failed or, for a command whose result
    // is a report rather than a change such as testing the provider connection,
    // a line describing what happened.
    let message: String?

    let state: String?
    let microphone_authorization: String?
    // The model currently resident in memory, empty when none is loaded.
    let model: String?
    // The saved selection, which persists whether or not the model is loaded.
    let selected_model: String?
    let model_path: String?
    let warm: Bool?
    let keep_mic_warm: Bool?
    let mic_warm_active: Bool?
    let automatic_memory_management: Bool?
    let inactivity_timeout_seconds: Int?
    let memory_pressure: Bool?
    let recording: Bool?
    let pending_recording: Bool?
    let recorded_samples: Int?
    let model_state: String?
    let text: String?
    let transcription: String?
    let duration_ms: Int?
    let current: String?
    let models: [DaemonModelInfo]?
    let storage: ModelStorage?
    let max_models_on_disk: Int?
    let entries: [TranscriptionEntry]?
    let total: Int?
    let retention: RetentionPolicy?
    let audio_base64: String?
    let audio_devices: [AudioInputDevice]?
    // The saved microphone id, empty when the daemon follows the system default.
    let input_device: String?
    let cloud: CloudSettings?
    // Whether cloud transcription is on and usable, which is what decides
    // whether a recording can be transcribed without any local model.
    let cloud_configured: Bool?
    // The local engine choice: "whisper" or "voz".
    let engine: String?
    let local_engine: String?
    // The Voz helper and model state.
    let voz: VozStatus?
    // The output mode and whether streaming is running right now.
    let output_mode: OutputModeSettings?
    // Also sent on its own, so the permission state can be read without asking
    // about the mode.
    let injection: InjectionStatus?
    // Compatibility with the scalar fields in older status replies.
    let injection_available: Bool?
    let streaming: Bool?
    let stream_has_typed_text: Bool?
    let stream_error: String?
    let shortcut_event: String?
    let shortcut_event_ms: Int64?
    let `data`: [String: AnyCodable]?
}

struct AnyCodable: Codable {
    let value: Any

    init(_ value: Any) {
        self.value = value
    }

    init(from decoder: Decoder) throws {
        let container = try decoder.singleValueContainer()
        if let intVal = try? container.decode(Int.self) {
            value = intVal
        } else if let doubleVal = try? container.decode(Double.self) {
            value = doubleVal
        } else if let boolVal = try? container.decode(Bool.self) {
            value = boolVal
        } else if let stringVal = try? container.decode(String.self) {
            value = stringVal
        } else if let arrayVal = try? container.decode([AnyCodable].self) {
            value = arrayVal.map { $0.value }
        } else if let dictVal = try? container.decode([String: AnyCodable].self) {
            value = dictVal.mapValues { $0.value }
        } else {
            value = NSNull()
        }
    }

    func encode(to encoder: Encoder) throws {
        var container = encoder.singleValueContainer()
        switch value {
        // Fixed-width integers come first: on Darwin an Int64 boxed in Any also
        // casts to Int, so a later Int case would swallow it and a value with
        // no Int case at all would encode as null.
        case let int64Val as Int64:
            try container.encode(int64Val)
        case let uint64Val as UInt64:
            try container.encode(uint64Val)
        case let int32Val as Int32:
            try container.encode(int32Val)
        case let intVal as Int:
            try container.encode(intVal)
        case let doubleVal as Double:
            try container.encode(doubleVal)
        case let boolVal as Bool:
            try container.encode(boolVal)
        case let stringVal as String:
            try container.encode(stringVal)
        case let arrayVal as [Any]:
            try container.encode(arrayVal.map { AnyCodable($0) })
        case let dictVal as [String: Any]:
            try container.encode(dictVal.mapValues { AnyCodable($0) })
        default:
            try container.encodeNil()
        }
    }
}

enum DaemonCommand {
    case status
    case startRecording
    case startRecordingAt(keyDownTimestampNanoseconds: UInt64)
    case stopRecording
    case stopCapture
    case transcribeRecording
    case discardRecording
    case loadModel(name: String)
    case selectModel(name: String)
    case unloadModel
    case setWarmMode(enabled: Bool)
    case setAutomaticMemoryManagement(enabled: Bool)
    case ejectModel
    case setInactivityTimeout(seconds: Int)
    case setMaxModels(max: Int)
    case listAudioDevices
    case requestMicrophoneAccess
    case setKeepMicWarm(enabled: Bool)
    case setInputDevice(id: String)
    case deleteModel(name: String)
    case listModels
    case listHistory(limit: Int, offset: Int)
    case searchHistory(query: String)
    case getRecording(id: Int64)
    case getRetention
    // Defaults keep partial changes to the policy to one line at the call site.
    case setRetention(mode: String? = nil, days: Int? = nil,
                      count: Int? = nil, retainAudio: Bool? = nil)
    case deleteHistory(id: Int64)
    case clearHistory
    case getCloud
    // Every field is optional so one control cannot reset the others to their
    // defaults. `apiKey` is only sent when the user typed a new one.
    case setCloud(enabled: Bool? = nil, provider: String? = nil, baseURL: String? = nil,
                  apiKey: String? = nil, model: String? = nil, longModel: String? = nil,
                  longRecordingSeconds: Int? = nil, prompt: String? = nil)
    case clearCloudAPIKey
    case testCloud
    case getOutputMode
    case setOutputMode(mode: String)
    case getInputInjection
    // Only ever sent from an explicit button: the macOS prompt it raises is modal.
    case requestInputInjection
    case setMicrophoneKeyEnabled(enabled: Bool)
    case beginMicrophoneKeyTest
    case stopMicrophoneKeyTest
    case pasteClipboard
    case getEngine
    case setEngine(engine: String)
    case getVozStatus
    case vozDownload
    case vozDelete
    case shutdown

    var commandString: String {
        switch self {
        case .status: return "status"
        case .startRecording, .startRecordingAt: return "start_recording"
        case .stopRecording: return "stop_recording"
        case .stopCapture: return "stop_capture"
        case .transcribeRecording: return "transcribe_recording"
        case .discardRecording: return "discard_recording"
        case .loadModel: return "load_model"
        case .selectModel: return "select_model"
        case .unloadModel: return "unload_model"
        case .setWarmMode: return "set_warm_mode"
        case .setAutomaticMemoryManagement: return "set_automatic_memory_management"
        case .ejectModel: return "eject_model"
        case .setInactivityTimeout: return "set_inactivity_timeout"
        case .setMaxModels: return "set_max_models"
        case .listAudioDevices: return "list_audio_devices"
        case .requestMicrophoneAccess: return "request_microphone_access"
        case .setKeepMicWarm: return "set_keep_mic_warm"
        case .setInputDevice: return "set_input_device"
        case .deleteModel: return "delete_model"
        case .listModels: return "list_models"
        case .listHistory: return "list_history"
        case .searchHistory: return "search_history"
        case .getRecording: return "get_recording"
        case .getRetention: return "get_retention"
        case .setRetention: return "set_retention"
        case .deleteHistory: return "delete_history"
        case .clearHistory: return "clear_history"
        case .getCloud: return "get_cloud"
        case .setCloud: return "set_cloud"
        case .clearCloudAPIKey: return "clear_cloud_api_key"
        case .testCloud: return "test_cloud"
        case .getOutputMode: return "get_output_mode"
        case .setOutputMode: return "set_output_mode"
        case .getInputInjection: return "get_input_injection"
        case .requestInputInjection: return "request_input_injection"
        case .setMicrophoneKeyEnabled: return "set_microphone_key_enabled"
        case .beginMicrophoneKeyTest: return "begin_microphone_key_test"
        case .stopMicrophoneKeyTest: return "stop_microphone_key_test"
        case .pasteClipboard: return "paste_clipboard"
        case .getEngine: return "get_engine"
        case .setEngine: return "set_engine"
        case .getVozStatus: return "voz_status"
        case .vozDownload: return "voz_download"
        case .vozDelete: return "voz_delete"
        case .shutdown: return "shutdown"
        }
    }

    var params: [String: AnyCodable]? {
        switch self {
        case .status, .startRecording, .stopRecording, .stopCapture,
             .transcribeRecording, .discardRecording, .unloadModel, .listModels,
             .getRetention, .shutdown, .clearHistory, .listAudioDevices,
             .getCloud, .clearCloudAPIKey, .testCloud, .getOutputMode,
             .getInputInjection, .requestInputInjection, .beginMicrophoneKeyTest,
             .stopMicrophoneKeyTest, .requestMicrophoneAccess, .getEngine,
             .pasteClipboard, .getVozStatus, .vozDownload, .vozDelete, .ejectModel:
            return nil
        case .startRecordingAt(let timestamp):
            return ["key_down_timestamp_ns": AnyCodable(timestamp)]
        case .loadModel(let name):
            return ["name": AnyCodable(name)]
        // An empty name clears the selection, so the key is always sent.
        case .selectModel(let name):
            return ["name": AnyCodable(name)]
        case .setWarmMode(let enabled), .setAutomaticMemoryManagement(let enabled):
            return ["enabled": AnyCodable(enabled)]
        case .setInactivityTimeout(let seconds):
            return ["seconds": AnyCodable(seconds)]
        case .setOutputMode(let mode):
            return ["mode": AnyCodable(mode)]
        case .setMicrophoneKeyEnabled(let enabled):
            return ["enabled": AnyCodable(enabled)]
        case .setEngine(let engine):
            return ["engine": AnyCodable(engine)]
        case .setMaxModels(let max):
            return ["max": AnyCodable(max)]
        case .deleteModel(let name):
            return ["name": AnyCodable(name)]
        // An empty id is meaningful, so the key is always sent even when it
        // selects the system default.
        case .setInputDevice(let id):
            return ["id": AnyCodable(id)]
        case .setKeepMicWarm(let enabled):
            return ["enabled": AnyCodable(enabled)]
        case .getRecording(let id):
            return ["id": AnyCodable(id)]
        case .deleteHistory(let id):
            return ["id": AnyCodable(id)]
        case .setRetention(let mode, let days, let count, let retainAudio):
            // Only the fields being changed are sent, so one control cannot
            // overwrite the others with defaults.
            var params: [String: AnyCodable] = [:]
            if let mode { params["mode"] = AnyCodable(mode) }
            if let days { params["days"] = AnyCodable(days) }
            if let count { params["count"] = AnyCodable(count) }
            if let retainAudio { params["retain_audio"] = AnyCodable(retainAudio) }
            return params.isEmpty ? nil : params
        case .setCloud(let enabled, let provider, let baseURL, let apiKey,
                       let model, let longModel, let longRecordingSeconds, let prompt):
            var params: [String: AnyCodable] = [:]
            if let enabled { params["enabled"] = AnyCodable(enabled) }
            if let provider { params["provider"] = AnyCodable(provider) }
            if let baseURL { params["base_url"] = AnyCodable(baseURL) }
            // The key travels one way only: it is never read back out of the
            // daemon, so it is sent only when the user typed a new one.
            if let apiKey { params["api_key"] = AnyCodable(apiKey) }
            if let model { params["model"] = AnyCodable(model) }
            if let longModel { params["long_model"] = AnyCodable(longModel) }
            if let longRecordingSeconds { params["long_recording_seconds"] = AnyCodable(longRecordingSeconds) }
            if let prompt { params["prompt"] = AnyCodable(prompt) }
            return params.isEmpty ? nil : params
        case .listHistory(let limit, let offset):
            return ["limit": AnyCodable(limit), "offset": AnyCodable(offset)]
        case .searchHistory(let query):
            return ["query": AnyCodable(query)]
        }
    }

    func toRequest(id: String? = nil) -> IPCRequest {
        return IPCRequest(command: commandString, id: id, params: params, timeout: timeout)
    }

    // Deadlines sized to the work each command actually does. Loading a model
    // maps gigabytes and transcribing runs the engine, so both get far more room
    // than a status poll; testing the provider crosses the network; everything
    // else answers immediately.
    var timeout: TimeInterval {
        switch self {
        case .loadModel, .selectModel, .setWarmMode, .setEngine:
            return 180
        case .transcribeRecording, .stopRecording, .stopCapture:
            return 300
        case .testCloud:
            // The daemon's own cloud timeout is the real deadline; this only has
            // to outlast it so the daemon's answer is the one that arrives.
            return 180
        case .vozDownload:
            // 467 MB over a slow link; the daemon's own deadline is
            // longer still, this only has to outlast the answer.
            return 1800
        case .vozDelete:
            return 120
        default:
            return 15
        }
    }
}

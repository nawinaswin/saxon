import Foundation
import SwiftUI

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

struct DaemonModelInfo: Codable, Identifiable {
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

enum ModelState: String, Codable {
    case unloaded, loading, loaded, inference, idle, unloading

    var canTranscribe: Bool { self == .loaded || self == .idle }
    var isChanging: Bool { self == .loading || self == .unloading }
    // Whether the selected model is actually in memory. A model that is only
    // selected still works: the daemon loads it when a transcription needs it.
    var isResident: Bool { self != .unloaded && self != .loading && self != .unloading }
}

struct TranscriptionEntry: Codable, Identifiable {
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

    enum CodingKeys: String, CodingKey {
        case id, name
        case isDefault = "is_default"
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
    let message: String?

    let state: String?
    // The model currently resident in memory, empty when none is loaded.
    let model: String?
    // The saved selection, which persists whether or not the model is loaded.
    let selected_model: String?
    let model_path: String?
    let warm: Bool?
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
    case stopRecording
    case stopCapture
    case transcribeRecording
    case discardRecording
    case loadModel(name: String)
    case selectModel(name: String)
    case unloadModel
    case setWarmMode(enabled: Bool)
    case setMaxModels(max: Int)
    case listAudioDevices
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
    case shutdown

    var commandString: String {
        switch self {
        case .status: return "status"
        case .startRecording: return "start_recording"
        case .stopRecording: return "stop_recording"
        case .stopCapture: return "stop_capture"
        case .transcribeRecording: return "transcribe_recording"
        case .discardRecording: return "discard_recording"
        case .loadModel: return "load_model"
        case .selectModel: return "select_model"
        case .unloadModel: return "unload_model"
        case .setWarmMode: return "set_warm_mode"
        case .setMaxModels: return "set_max_models"
        case .listAudioDevices: return "list_audio_devices"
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
        case .shutdown: return "shutdown"
        }
    }

    var params: [String: AnyCodable]? {
        switch self {
        case .status, .startRecording, .stopRecording, .stopCapture,
             .transcribeRecording, .discardRecording, .unloadModel, .listModels,
             .getRetention, .shutdown, .clearHistory, .listAudioDevices:
            return nil
        case .loadModel(let name):
            return ["name": AnyCodable(name)]
        // An empty name clears the selection, so the key is always sent.
        case .selectModel(let name):
            return ["name": AnyCodable(name)]
        case .setWarmMode(let enabled):
            return ["enabled": AnyCodable(enabled)]
        case .setMaxModels(let max):
            return ["max": AnyCodable(max)]
        case .deleteModel(let name):
            return ["name": AnyCodable(name)]
        // An empty id is meaningful, so the key is always sent even when it
        // selects the system default.
        case .setInputDevice(let id):
            return ["id": AnyCodable(id)]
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
    // than a status poll; everything else answers immediately.
    var timeout: TimeInterval {
        switch self {
        case .loadModel, .selectModel:
            return 120
        case .transcribeRecording, .stopRecording, .stopCapture:
            return 300
        default:
            return 15
        }
    }
}

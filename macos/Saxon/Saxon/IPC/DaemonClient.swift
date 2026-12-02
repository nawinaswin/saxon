import Foundation
import Darwin

actor DaemonClient {
    static let shared = DaemonClient(autoStart: true)

    private let socketPath: String
    private let profile: String
    private let autoStart: Bool
    private var daemonStartupAttemptActive = false
    private var enginePaused = false

    init(socketPath: String? = nil, autoStart: Bool = false) {
        let profile = Bundle.main.object(forInfoDictionaryKey: "SaxonProfile") as? String
            ?? ((Bundle.main.bundleIdentifier ?? "").contains(".dev") ? "dev" : "release")
        self.profile = profile
        self.autoStart = autoStart
        self.socketPath = socketPath ?? ProcessInfo.processInfo.environment["SAXDICTATIOND_SOCKET"]
            ?? "/tmp/saxon-\(getuid())-\(profile)/daemon.sock"
    }

    func launchAgentSetupStatus() -> LaunchAgentSetupStatus {
        let label = profile == "dev" ? "com.saxon.dev.dictation" : "com.saxon.dictation"
        let domain = "gui/\(getuid())"
        let loaded = runLaunchctl(["print", "\(domain)/\(label)"]).status == 0
        let home = URL(fileURLWithPath: NSHomeDirectory(), isDirectory: true)
        let plistURL: URL
        if let path = ProcessInfo.processInfo.environment["SAXON_LAUNCH_AGENT_PLIST"], !path.isEmpty {
            plistURL = URL(fileURLWithPath: path)
        } else {
            plistURL = home.appendingPathComponent("Library/LaunchAgents/\(label).plist")
        }
        let daemon = Bundle.main.bundleURL
            .appendingPathComponent("Contents/Helpers/Saxon Engine.app/Contents/MacOS/saxdictationd")
        guard let data = try? Data(contentsOf: plistURL),
              let manifest = try? PropertyListSerialization.propertyList(from: data, format: nil) as? [String: Any] else {
            return LaunchAgentSetupStatus(plistConfigured: false, serviceLoaded: loaded, executableMatches: false)
        }
        let configured = manifest["Label"] as? String == label
            && manifest["RunAtLoad"] as? Bool == true
            && manifest["KeepAlive"] as? Bool == true
        let arguments = manifest["ProgramArguments"] as? [String] ?? []
        return LaunchAgentSetupStatus(
            plistConfigured: configured,
            serviceLoaded: loaded,
            executableMatches: arguments.first == daemon.path
                && arguments.count >= 3
                && arguments[1] == "--config"
        )
    }

    func karabinerSetupStatus() async -> KarabinerSetupStatus {
        await KarabinerSetupManager.status(profile: profile)
    }

    func setupKarabinerF5Shortcut() throws {
        try KarabinerSetupManager.installAndEnable(profile: profile)
    }

    func send(_ command: DaemonCommand) async throws -> IPCResponse {
        let request = command.toRequest()
        return try await send(request)
    }

    func send(_ request: IPCRequest) async throws -> IPCResponse {
        do {
            return try await sendWithDeadline(request)
        } catch {
            guard autoStart, !enginePaused, request.command == "status",
                  let clientError = error as? DaemonClientError,
                  case .connectionFailed = clientError else {
                throw error
            }
        }

        let ownsStartupAttempt = !daemonStartupAttemptActive
        if ownsStartupAttempt {
            daemonStartupAttemptActive = true
            do { try startBundledDaemon() }
            catch {
                daemonStartupAttemptActive = false
                throw error
            }
        }
        defer {
            if ownsStartupAttempt { daemonStartupAttemptActive = false }
        }
        let deadline = Date().addingTimeInterval(20)
        var lastError = "The daemon did not become ready."
        while Date() < deadline {
            do { return try await sendWithDeadline(request) }
            catch {
                lastError = error.localizedDescription
                try await Task.sleep(nanoseconds: 150_000_000)
            }
        }
        throw DaemonClientError.startupFailed(lastError)
    }

    func startEngineService() throws {
        enginePaused = false
        try startBundledDaemon()
    }

    func pauseEngineService() throws {
        let label = profile == "dev" ? "com.saxon.dev.dictation" : "com.saxon.dictation"
        let domain = "gui/\(getuid())"
        guard runLaunchctl(["print", "\(domain)/\(label)"]).status == 0 else {
            enginePaused = true
            return
        }
        let result = runLaunchctl(["bootout", "\(domain)/\(label)"])
        guard result.status == 0 else {
            throw DaemonClientError.startupFailed(
                result.output.isEmpty ? "launchd could not pause Saxon Engine." : result.output)
        }
        enginePaused = true
    }

    private func sendWithDeadline(_ request: IPCRequest) async throws -> IPCResponse {
        let data: Data
        do {
            data = try request.toJSON()
        } catch {
            throw DaemonClientError.invalidRequest
        }

        // The daemon answers load_model only after the model is fully resident,
        // so every request needs a deadline. Without one a wedged daemon leaves
        // the caller waiting forever.
        return try await withTimeout(request.timeout) {
            try await withCheckedThrowingContinuation { continuation in
                DispatchQueue.global().async {
                    let result = sendToDaemon(self.socketPath, data, request.timeout)
                    switch result {
                    case .success(let response):
                        continuation.resume(returning: response)
                    case .failure(let error):
                        continuation.resume(throwing: error)
                    }
                }
            }
        }
    }

    private func startBundledDaemon() throws {
        let app = Bundle.main.bundleURL
        let daemon = app.appendingPathComponent("Contents/Helpers/Saxon Engine.app/Contents/MacOS/saxdictationd")
        guard FileManager.default.isExecutableFile(atPath: daemon.path) else {
            throw DaemonClientError.startupFailed("The bundled Saxon Engine daemon is missing. Rebuild the app with `make all`.")
        }

        let home = URL(fileURLWithPath: NSHomeDirectory(), isDirectory: true)
        let appName = profile == "dev" ? "Saxon Dev" : "Saxon"
        let bundleID = Bundle.main.bundleIdentifier ?? (profile == "dev" ? "com.saxon.dev" : "com.saxon.app")
        let engineID = profile == "dev" ? "com.saxon.dev.engine" : "com.saxon.engine"
        let label = profile == "dev" ? "com.saxon.dev.dictation" : "com.saxon.dictation"
        let support = home.appendingPathComponent("Library/Application Support/\(appName)", isDirectory: true)
        let logs = home.appendingPathComponent("Library/Logs/\(appName)", isDirectory: true)
        let cache = home.appendingPathComponent("Library/Caches/\(appName)", isDirectory: true)
        let runtime = URL(fileURLWithPath: "/tmp/saxon-\(getuid())-\(profile)", isDirectory: true)
        let config = support.appendingPathComponent("config.json")
        let log = logs.appendingPathComponent("daemon.log")
        let socket = socketPath

        do {
            for directory in [support, logs, cache, runtime] {
                try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
                if (try? directory.resourceValues(forKeys: [.isSymbolicLinkKey]).isSymbolicLink) == true {
                    throw DaemonClientError.startupFailed("A Saxon data directory cannot be a symbolic link: \(directory.path)")
                }
                try FileManager.default.setAttributes([.posixPermissions: 0o700], ofItemAtPath: directory.path)
            }

            var values: [String: Any]
            let isNewConfig = !FileManager.default.fileExists(atPath: config.path)
            if isNewConfig,
               let example = Bundle.main.url(forResource: "config.example", withExtension: "json") {
                let data = try Data(contentsOf: example)
                values = try JSONSerialization.jsonObject(with: data) as? [String: Any] ?? [:]
            } else if !isNewConfig {
                let data = try Data(contentsOf: config)
                guard let parsed = try JSONSerialization.jsonObject(with: data) as? [String: Any] else {
                    throw DaemonClientError.startupFailed("The daemon configuration is not a JSON object.")
                }
                values = parsed
            } else {
                throw DaemonClientError.startupFailed("The app bundle is missing config.example.json.")
            }

            var daemonSettings = values["daemon"] as? [String: Any] ?? [:]
            daemonSettings["socket_path"] = socket
            daemonSettings["log_path"] = log.path
            values["daemon"] = daemonSettings
            if isNewConfig {
                var whisper = values["whisper"] as? [String: Any] ?? [:]
                whisper["model_dir"] = support.appendingPathComponent("models", isDirectory: true).path
                values["whisper"] = whisper
                var history = values["history"] as? [String: Any] ?? [:]
                history["database_path"] = support.appendingPathComponent("history.db").path
                values["history"] = history
                var voz = values["voz"] as? [String: Any] ?? [:]
                voz["cache_root"] = support.appendingPathComponent("models/voz", isDirectory: true).path
                values["voz"] = voz
            }
            let configData = try JSONSerialization.data(withJSONObject: values, options: [.prettyPrinted, .sortedKeys])
            try configData.write(to: config, options: .atomic)
            try FileManager.default.setAttributes([.posixPermissions: 0o600], ofItemAtPath: config.path)

            let agent: URL
            if let path = ProcessInfo.processInfo.environment["SAXON_LAUNCH_AGENT_PLIST"], !path.isEmpty {
                agent = URL(fileURLWithPath: path)
            } else {
                let launchAgents = home.appendingPathComponent("Library/LaunchAgents", isDirectory: true)
                agent = launchAgents.appendingPathComponent(label + ".plist")
            }
            try FileManager.default.createDirectory(at: agent.deletingLastPathComponent(), withIntermediateDirectories: true)
            let environment = [
                "SAXDICTATIOND_SOCKET": socket,
                "TMPDIR": cache.path + "/",
                "SAXON_VOZ_CACHE_ROOT": support.appendingPathComponent("models/voz", isDirectory: true).path,
                "PATH": ProcessInfo.processInfo.environment["PATH"] ?? "/usr/bin:/bin:/usr/sbin:/sbin"
            ]
            let manifest: [String: Any] = [
                "Label": label,
                "ProgramArguments": [daemon.path, "--config", config.path],
                "RunAtLoad": true,
                "KeepAlive": true,
                "ThrottleInterval": 3,
                "ProcessType": "Interactive",
                "AssociatedBundleIdentifiers": [bundleID, engineID],
                "StandardOutPath": log.path,
                "StandardErrorPath": log.path,
                "EnvironmentVariables": environment
            ]
            let manifestData = try PropertyListSerialization.data(fromPropertyList: manifest, format: .xml, options: 0)
            try manifestData.write(to: agent, options: .atomic)

            let domain = "gui/\(getuid())"
            let loaded = runLaunchctl(["print", "\(domain)/\(label)"]).status == 0
            if loaded {
                let restarted = runLaunchctl(["kickstart", "-k", "\(domain)/\(label)"])
                guard restarted.status == 0 else {
                    throw DaemonClientError.startupFailed(restarted.output.isEmpty ? "launchd could not start the daemon." : restarted.output)
                }
            } else {
                let started = runLaunchctl(["bootstrap", domain, agent.path])
                if started.status != 0 {
                    let becameLoaded = runLaunchctl(["print", "\(domain)/\(label)"]).status == 0
                    guard becameLoaded else {
                        throw DaemonClientError.startupFailed(started.output.isEmpty ? "launchd could not register the daemon." : started.output)
                    }
                    let restarted = runLaunchctl(["kickstart", "-k", "\(domain)/\(label)"])
                    guard restarted.status == 0 else {
                        throw DaemonClientError.startupFailed(restarted.output.isEmpty ? "launchd could not start the daemon." : restarted.output)
                    }
                }
            }
        } catch let error as DaemonClientError {
            throw error
        } catch {
            throw DaemonClientError.startupFailed(error.localizedDescription)
        }
    }

    private func runLaunchctl(_ arguments: [String]) -> (status: Int32, output: String) {
        let process = Process()
        process.executableURL = URL(fileURLWithPath: "/bin/launchctl")
        process.arguments = arguments
        let output = Pipe()
        process.standardOutput = output
        process.standardError = output
        do {
            try process.run()
            let data = output.fileHandleForReading.readDataToEndOfFile()
            process.waitUntilExit()
            return (process.terminationStatus, String(data: data, encoding: .utf8)?.trimmingCharacters(in: .whitespacesAndNewlines) ?? "")
        } catch {
            return (-1, error.localizedDescription)
        }
    }

    private func withTimeout<T: Sendable>(
        _ seconds: TimeInterval,
        operation: @escaping @Sendable () async throws -> T
    ) async throws -> T {
        try await withThrowingTaskGroup(of: T.self) { group in
            group.addTask { try await operation() }
            group.addTask {
                try await Task.sleep(nanoseconds: UInt64(seconds * 1_000_000_000))
                throw DaemonClientError.timedOut(seconds)
            }
            defer { group.cancelAll() }
            guard let result = try await group.next() else {
                throw DaemonClientError.noResponse
            }
            return result
        }
    }

    func disconnect() {
    }
}

private func sendToDaemon(_ socketPath: String, _ data: Data, _ timeout: TimeInterval) -> Result<IPCResponse, Error> {
    let sock = socket(AF_UNIX, SOCK_STREAM, 0)
    if sock < 0 {
        return .failure(DaemonClientError.connectionFailed)
    }
    defer { close(sock) }

    // A daemon disconnect must fail this request instead of terminating the app.
    var noSigPipe: Int32 = 1
    guard setsockopt(sock, SOL_SOCKET, SO_NOSIGPIPE, &noSigPipe,
                     socklen_t(MemoryLayout.size(ofValue: noSigPipe))) == 0 else {
        return .failure(DaemonClientError.connectionFailed)
    }

    // Bound the blocking read so a silent daemon cannot pin this thread. EAGAIN
    // from the expired timeout is reported as a timeout, not a lost connection.
    var receiveTimeout = timeval(
        tv_sec: Int(timeout),
        tv_usec: Int32((timeout - Double(Int(timeout))) * 1_000_000)
    )
    guard setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &receiveTimeout,
                     socklen_t(MemoryLayout.size(ofValue: receiveTimeout))) == 0 else {
        return .failure(DaemonClientError.connectionFailed)
    }

    var addr = sockaddr_un()
    addr.sun_family = sa_family_t(AF_UNIX)
    guard socketPath.utf8.count < MemoryLayout.size(ofValue: addr.sun_path) else {
        return .failure(DaemonClientError.connectionFailed)
    }
    _ = socketPath.withCString { ptr in
        strncpy(&addr.sun_path, ptr, Int(MemoryLayout.size(ofValue: addr.sun_path) - 1))
    }

    let connectResult = withUnsafeMutablePointer(to: &addr) { ptr -> Int32 in
        return ptr.withMemoryRebound(to: sockaddr.self, capacity: 1) { addrPtr in
            return connect(sock, addrPtr, socklen_t(MemoryLayout<sockaddr_un>.size))
        }
    }

    if connectResult < 0 {
        return .failure(DaemonClientError.connectionFailed)
    }

    let didWrite = data.withUnsafeBytes { rawBuffer -> Bool in
        guard let ptr = rawBuffer.baseAddress else { return false }
        var sent = 0
        while sent < data.count {
            let count = write(sock, ptr.advanced(by: sent), data.count - sent)
            if count < 0 && errno == EINTR { continue }
            guard count > 0 else { return false }
            sent += count
        }
        return true
    }

    if !didWrite {
        return .failure(DaemonClientError.connectionFailed)
    }

    var buffer = [UInt8](repeating: 0, count: 65536)
    var responseData = Data()

    while true {
        let bytesRead = read(sock, &buffer, buffer.count)
        if bytesRead > 0 {
            responseData.append(buffer, count: bytesRead)
            if let newline = responseData.firstIndex(of: 0x0A) {
                responseData = Data(responseData[..<newline])
                break
            }
        } else if bytesRead == 0 {
            break
        } else if errno == EINTR {
            continue
        } else if errno == EAGAIN || errno == EWOULDBLOCK {
            return .failure(DaemonClientError.timedOut(timeout))
        } else {
            return .failure(DaemonClientError.noResponse)
        }
    }

    guard !responseData.isEmpty else {
        return .failure(DaemonClientError.noResponse)
    }

    do {
        let response = try JSONDecoder().decode(IPCResponse.self, from: responseData)
        return .success(response)
    } catch {
        return .failure(error)
    }
}

enum DaemonClientError: LocalizedError {
    case invalidRequest
    case noResponse
    case connectionFailed
    case timedOut(TimeInterval)
    case startupFailed(String)

    var errorDescription: String? {
        switch self {
        case .invalidRequest:
            return "Invalid request"
        case .noResponse:
            return "No response from daemon"
        case .connectionFailed:
            return "Failed to connect to daemon"
        case .timedOut(let seconds):
            return "The daemon did not respond within \(Int(seconds))s"
        case .startupFailed(let reason):
            return "Could not start the Saxon Engine: \(reason)"
        }
    }

    var isTimeout: Bool {
        if case .timedOut = self { return true }
        return false
    }
}

enum KarabinerSetupManager {
    static func assetURL(for bundleIdentifier: String?) -> URL {
        let profile = (bundleIdentifier ?? "").contains(".dev") ? "dev" : "release"
        return assetURL(profile: profile)
    }

    static func status(profile: String) async -> KarabinerSetupStatus {
        let expected = rule(profile: profile)
        let assetInstalled: Bool
        if let data = try? Data(contentsOf: assetURL(profile: profile)),
           let actual = try? JSONSerialization.jsonObject(with: data) as? [String: Any] {
            assetInstalled = NSDictionary(dictionary: expected).isEqual(NSDictionary(dictionary: actual))
        } else {
            assetInstalled = false
        }

        let configURL = home.appendingPathComponent(".config/karabiner/karabiner.json")
        guard let data = try? Data(contentsOf: configURL),
              let config = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
              let profiles = config["profiles"] as? [[String: Any]] else {
            return KarabinerSetupStatus(assetCurrent: assetInstalled, activeProfilePresent: false,
                                        activeProfileLoaded: false, f5RuleEnabled: false,
                                        commandMatches: false)
        }
        let selected = profiles.filter { $0["selected"] as? Bool == true }
        guard selected.count == 1 else {
            return KarabinerSetupStatus(assetCurrent: assetInstalled, activeProfilePresent: false,
                                        activeProfileLoaded: false, f5RuleEnabled: false,
                                        commandMatches: false)
        }

        let selectedProfile = selected[0]
        let selectedName = selectedProfile["name"] as? String ?? ""
        let activeRules = (selectedProfile["complex_modifications"] as? [String: Any])?["rules"] as? [[String: Any]] ?? []
        let expectedDescription = ruleDescription(profile: profile)
        let saxonRule = activeRules.first { $0["description"] as? String == expectedDescription }
        let enabled = saxonRule?["enabled"] as? Bool == true
        let commandMatches = saxonRule.map { ruleMatches($0, profile: profile) } ?? false
        let activeProfileLoaded: Bool
        if assetInstalled && enabled && commandMatches {
            activeProfileLoaded = await currentProfileName() == selectedName
        } else {
            activeProfileLoaded = false
        }
        return KarabinerSetupStatus(assetCurrent: assetInstalled, activeProfilePresent: true,
                                    activeProfileLoaded: activeProfileLoaded,
                                    f5RuleEnabled: enabled, commandMatches: commandMatches)
    }

    static func installAndEnable(profile: String) throws {
        let configURL = home.appendingPathComponent(".config/karabiner/karabiner.json")
        guard let configData = try? Data(contentsOf: configURL),
              var config = try? JSONSerialization.jsonObject(with: configData) as? [String: Any],
              var profiles = config["profiles"] as? [[String: Any]] else {
            throw karabinerError("Karabiner's configuration was not found or could not be read.")
        }
        let selectedIndices = profiles.indices.filter { profiles[$0]["selected"] as? Bool == true }
        guard selectedIndices.count == 1 else {
            throw karabinerError("Select one active profile in Karabiner before setting up the F5 shortcut.")
        }
        let index = selectedIndices[0]
        var selectedProfile = profiles[index]
        var complex = selectedProfile["complex_modifications"] as? [String: Any] ?? [:]
        var activeRules = complex["rules"] as? [[String: Any]] ?? []
        let description = ruleDescription(profile: profile)
        let conflict = activeRules.first { existing in
            guard existing["description"] as? String != description,
                  existing["enabled"] as? Bool == true,
                  let manipulators = existing["manipulators"] as? [[String: Any]] else { return false }
            return manipulators.contains { ($0["from"] as? [String: Any])?["key_code"] as? String == "f5" }
        }
        if let conflict {
            let name = conflict["description"] as? String ?? "another enabled F5 rule"
            throw karabinerError("F5 is already used by \(name). Disable that rule in the active profile, then retry.")
        }

        guard var ownRule = (rule(profile: profile)["rules"] as? [[String: Any]])?.first else {
            throw karabinerError("Could not generate the Saxon F5 rule.")
        }
        ownRule["enabled"] = true
        activeRules.removeAll { $0["description"] as? String == description }
        activeRules.append(ownRule)
        complex["rules"] = activeRules
        selectedProfile["complex_modifications"] = complex
        profiles[index] = selectedProfile
        config["profiles"] = profiles

        let encodedConfig = try JSONSerialization.data(withJSONObject: config,
                                                       options: [.prettyPrinted, .sortedKeys])
        let originalAttributes = try FileManager.default.attributesOfItem(atPath: configURL.path)
        let originalPermissions = originalAttributes[.posixPermissions] as? NSNumber
        let backup = configURL.appendingPathExtension("saxon-backup")
        if !FileManager.default.fileExists(atPath: backup.path) {
            try configData.write(to: backup, options: .atomic)
            if let originalPermissions {
                try FileManager.default.setAttributes([.posixPermissions: originalPermissions], ofItemAtPath: backup.path)
            }
        }
        try encodedConfig.write(to: configURL, options: .atomic)
        if let originalPermissions {
            try FileManager.default.setAttributes([.posixPermissions: originalPermissions], ofItemAtPath: configURL.path)
        }
        try installAsset(profile: profile)
    }

    @discardableResult
    private static func installAsset(profile: String) throws -> URL {
        let destination = assetURL(profile: profile)
        try FileManager.default.createDirectory(at: destination.deletingLastPathComponent(),
                                                withIntermediateDirectories: true)
        let data = try JSONSerialization.data(withJSONObject: rule(profile: profile),
                                              options: [.prettyPrinted, .sortedKeys])
        try data.write(to: destination, options: .atomic)
        try FileManager.default.setAttributes([.posixPermissions: 0o600], ofItemAtPath: destination.path)
        return destination
    }

    private static func karabinerError(_ message: String) -> NSError {
        NSError(domain: "SaxonKarabinerSetup", code: 1,
                userInfo: [NSLocalizedDescriptionKey: message])
    }

    private static func currentProfileName() async -> String? {
        let cli = URL(fileURLWithPath: "/Library/Application Support/org.pqrs/Karabiner-Elements/bin/karabiner_cli")
        guard FileManager.default.isExecutableFile(atPath: cli.path) else { return nil }
        let process = Process()
        process.executableURL = cli
        process.arguments = ["--show-current-profile-name"]
        let output = Pipe()
        process.standardOutput = output
        process.standardError = FileHandle.nullDevice
        return await withCheckedContinuation { continuation in
            process.terminationHandler = { child in
                let data = output.fileHandleForReading.readDataToEndOfFile()
                let name = child.terminationStatus == 0
                    ? String(data: data, encoding: .utf8)?.trimmingCharacters(in: .whitespacesAndNewlines)
                    : nil
                continuation.resume(returning: name?.isEmpty == true ? nil : name)
            }
            do {
                try process.run()
                DispatchQueue.global().asyncAfter(deadline: .now() + 1.5) {
                    if process.isRunning { process.terminate() }
                }
            } catch {
                continuation.resume(returning: nil)
            }
        }
    }

    private static var home: URL {
        URL(fileURLWithPath: NSHomeDirectory(), isDirectory: true)
    }

    private static func assetURL(profile: String) -> URL {
        home.appendingPathComponent(".config/karabiner/assets/complex_modifications/saxon-\(profile).json")
    }

    private static func ruleDescription(profile: String) -> String {
        "\(profile == "dev" ? "Saxon Dev" : "Saxon"): F5 down starts, F5 up stops dictation"
    }

    static func command(action: String, profile: String) -> String {
        let cli: String
        if let configured = ProcessInfo.processInfo.environment["SAXON_KARABINER_CLI"], !configured.isEmpty {
            cli = configured
        } else if profile == "dev" {
            let repository = Bundle.main.bundleURL
                .deletingLastPathComponent()
                .deletingLastPathComponent()
                .deletingLastPathComponent()
            cli = repository.appendingPathComponent("scripts/dev-ctl").path
        } else {
            cli = home.appendingPathComponent("bin/saxdictationctl").path
        }
        return "\(shellQuote(cli)) \(action)"
    }

    private static func shellQuote(_ value: String) -> String {
        if value.range(of: "^[A-Za-z0-9_@%+=:,./-]+$", options: .regularExpression) != nil {
            return value
        }
        return "'" + value.replacingOccurrences(of: "'", with: "'\"'\"'") + "'"
    }

    private static func rule(profile: String) -> [String: Any] {
        let name = profile == "dev" ? "Saxon Dev" : "Saxon"
        let manipulator: [String: Any] = [
            "type": "basic",
            "from": ["key_code": "f5", "modifiers": ["optional": ["any"]]],
            "to": [["shell_command": command(action: "f5-down", profile: profile), "repeat": false]],
            "to_after_key_up": [["shell_command": command(action: "f5-up", profile: profile)]]
        ]
        return [
            "title": "\(name): hold F5 to dictate",
            "rules": [[
                "description": ruleDescription(profile: profile),
                "manipulators": [manipulator]
            ]]
        ]
    }

    private static func ruleMatches(_ rule: [String: Any], profile: String) -> Bool {
        guard let manipulators = rule["manipulators"] as? [[String: Any]] else { return false }
        return manipulators.contains { manipulator in
            guard let from = manipulator["from"] as? [String: Any],
                  from["key_code"] as? String == "f5",
                  let modifiers = from["modifiers"] as? [String: Any],
                  (modifiers["optional"] as? [String])?.contains("any") == true,
                  let downAction = (manipulator["to"] as? [[String: Any]])?.first,
                  let down = downAction["shell_command"] as? String,
                  downAction["repeat"] as? Bool == false,
                  let up = (manipulator["to_after_key_up"] as? [[String: Any]])?.first?["shell_command"] as? String else {
                return false
            }
            return down == command(action: "f5-down", profile: profile)
                && up == command(action: "f5-up", profile: profile)
        }
    }
}

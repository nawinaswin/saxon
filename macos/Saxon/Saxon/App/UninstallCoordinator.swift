import Foundation
import Darwin

enum UninstallMode: String, CaseIterable, Identifiable, Hashable {
    case standard
    case complete

    var id: String { rawValue }
    var title: String { self == .standard ? "Standard" : "Complete" }
}

/// Coordinates the application-owned cleanup. System-owned TCC decisions are
/// only reset through tccutil; Karabiner is edited surgically and backed up.
enum UninstallCoordinator {
    private struct CommandResult {
        let status: Int32
        let output: String
    }

    private final class CommandOutput: @unchecked Sendable {
        private let lock = NSLock()
        private var data = Data()

        func set(_ data: Data) {
            lock.lock()
            self.data = data
            lock.unlock()
        }

        func string() -> String {
            lock.lock()
            defer { lock.unlock() }
            return String(data: data, encoding: .utf8) ?? ""
        }
    }

    private struct Context {
        let profile: String
        let home: URL
        let bundle: URL
        let appBundles: [URL]
        let bundleID: String
        let engineID: String
        let cliID: String
        let support: URL
        let cache: URL
        let logs: URL
        let runtime: URL
        let launchAgent: URL
        let launchLabel: String
        let cliLink: URL?

        init(profile: String) {
            let selectedProfile = profile == "dev" ? "dev" : "release"
            let homeURL = FileManager.default.homeDirectoryForCurrentUser
            let bundleURL = Bundle.main.bundleURL.standardizedFileURL
            let mainBundleID = selectedProfile == "dev" ? "com.saxon.dev" : "com.saxon.app"
            let engineBundleID = selectedProfile == "dev" ? "com.saxon.dev.engine" : "com.saxon.engine"
            let label = selectedProfile == "dev" ? "com.saxon.dev.dictation" : "com.saxon.dictation"
            self.profile = selectedProfile
            home = homeURL
            bundle = bundleURL
            bundleID = mainBundleID
            engineID = engineBundleID
            cliID = engineBundleID + ".saxdictationctl"
            launchLabel = label

            if selectedProfile == "dev" {
                let repository = bundleURL.deletingLastPathComponent()
                    .deletingLastPathComponent().deletingLastPathComponent()
                let local = repository.appendingPathComponent(".local/dev", isDirectory: true)
                support = local.appendingPathComponent("data", isDirectory: true)
                cache = local.appendingPathComponent("cache", isDirectory: true)
                logs = local.appendingPathComponent("logs", isDirectory: true)
                runtime = local.appendingPathComponent("run", isDirectory: true)
                launchAgent = runtime.appendingPathComponent("run.plist")
                cliLink = nil
                appBundles = [bundle]
            } else {
                let library = homeURL.appendingPathComponent("Library", isDirectory: true)
                support = library.appendingPathComponent("Application Support/Saxon", isDirectory: true)
                cache = library.appendingPathComponent("Caches/Saxon", isDirectory: true)
                logs = library.appendingPathComponent("Logs/Saxon", isDirectory: true)
                runtime = URL(fileURLWithPath: "/tmp/saxon-\(getuid())-release", isDirectory: true)
                launchAgent = homeURL.appendingPathComponent("Library/LaunchAgents/\(label).plist")
                cliLink = homeURL.appendingPathComponent("bin/saxdictationctl")
                let installed = homeURL.appendingPathComponent("Applications/Saxon.app", isDirectory: true)
                let ownedInstalled = Bundle(url: installed)?.bundleIdentifier == mainBundleID ? [installed] : []
                appBundles = ([bundleURL] + ownedInstalled).uniquedPaths
            }
        }

        var engineBundles: [URL] {
            appBundles.map { $0.appendingPathComponent("Contents/Helpers/Saxon Engine.app", isDirectory: true) }
        }
        var ownedDaemonExecutables: [URL] {
            var executables = engineBundles.flatMap { engine in
                ["saxdictationd", "vozd", "voz"].map { engine.appendingPathComponent("Contents/MacOS/\($0)") }
            }
            if profile == "release" {
                let legacy = home.appendingPathComponent("Applications/Saxon", isDirectory: true)
                executables += ["saxdictationd", "vozd", "voz"].map { legacy.appendingPathComponent($0) }
            }
            return executables
        }
        var ownedCLIExecutables: [URL] {
            var executables = engineBundles.map { $0.appendingPathComponent("Contents/MacOS/saxdictationctl") }
            if let cliLink { executables.append(cliLink) }
            if profile == "release" {
                executables.append(home.appendingPathComponent("Applications/Saxon/saxdictationctl"))
            }
            return executables
        }
    }

    static func currentProfile() -> String {
        Bundle.main.object(forInfoDictionaryKey: "SaxonProfile") as? String
            ?? ((Bundle.main.bundleIdentifier ?? "").contains(".dev") ? "dev" : "release")
    }

    static func preview(profile: String, mode: UninstallMode) -> String {
        let context = Context(profile: profile)
        let appPaths = context.appBundles.map(\.path).joined(separator: "\n  • ")
        let legacyPaths = context.profile == "release" ? """

        Release compatibility paths are checked and removed only when owned by Saxon:
          • \(context.home.appendingPathComponent("Library/LaunchAgents/com.saxon.dictationd.plist").path)
          • \(context.home.appendingPathComponent("Library/LaunchAgents/com.local.dictationd.plist").path)
          • \(context.home.appendingPathComponent("Applications/Saxon/saxdictationd").path)
          • \(context.home.appendingPathComponent("Applications/Saxon/vozd").path)
          • \(context.home.appendingPathComponent("Applications/Saxon/voz").path)
          • \(context.home.appendingPathComponent("Applications/Saxon/saxdictationctl").path)
          • \(context.home.appendingPathComponent("Library/Logs/saxdictationd.log").path)
          • /tmp/saxdictationd.sock (only if it is a socket owned by this user)
        """ : ""
        let common = """
        The uninstall will stop the Saxon LaunchAgent and remove the app bundle(s):
          • \(appPaths)

        It will also remove the profile LaunchAgent plist at:
          • \(context.launchAgent.path)

        Karabiner cleanup removes Saxon's F5 rule from the profile and its asset:
          • \(context.home.appendingPathComponent(".config/karabiner/karabiner.json").path)
          • \(context.home.appendingPathComponent(".config/karabiner/assets/complex_modifications/saxon-\(context.profile).json").path)
        Other Karabiner rules and settings are preserved. Timestamped backups are kept beside each JSON file Saxon edits or removes; the installer's existing karabiner.json.saxon-backup is retained.

        It removes Saxon's cache, logs, saved window state, and temporary runtime files:
          • \(context.cache.path)
          • \(context.logs.path)
          • \(context.home.appendingPathComponent("Library/Saved Application State/\(context.bundleID).savedState").path)
          • \(context.home.appendingPathComponent("Library/Saved Application State/\(context.engineID).savedState").path)
          • \(context.runtime.path)

        The installed CLI path is \(context.cliLink?.path ?? "a development script in the repository checkout"); it is removed only if it links to or matches Saxon's bundled CLI. No Login Item or SMAppService registration is installed. Karabiner-Elements itself is not removed.

        \(legacyPaths)

        macOS controls Microphone, Accessibility, and Automation permissions. Saxon will ask tccutil to reset the app, engine, and CLI entries where applicable, but cannot verify revocation. The completion report will list reset failures and the System Settings panels to check.
        """
        if mode == .standard {
            return common + "\n\nStandard keeps Saxon's settings, history, retained recordings, and downloaded models at:\n  • \(context.support.path)\nIt also keeps preferences at:\n  • \(context.home.appendingPathComponent("Library/Preferences/\(context.bundleID).plist").path)\n  • \(context.home.appendingPathComponent("Library/Preferences/\(context.engineID).plist").path)\n\nCustom model or history paths outside this directory are not managed or removed."
        }
        return common + "\n\nComplete also deletes Saxon's settings, history, retained recordings, preferences, and downloaded models at:\n  • \(context.support.path)\n  • \(context.home.appendingPathComponent("Library/Preferences/\(context.bundleID).plist").path)\n  • \(context.home.appendingPathComponent("Library/Preferences/\(context.engineID).plist").path)\n\nCustom model or history paths outside these locations are preserved. This cannot be undone."
    }

    static func persistentDataCleanupPaths(mode: UninstallMode, support: URL, home: URL,
                                           bundleID: String, engineID: String) -> [URL] {
        guard mode == .complete else { return [] }
        return [support,
                home.appendingPathComponent("Library/Preferences/\(bundleID).plist"),
                home.appendingPathComponent("Library/Preferences/\(engineID).plist")]
    }

    /// Removes only rules and assets whose descriptions identify Saxon. Kept
    /// internal so the fixture suite can exercise it using a temporary home.
    static func cleanupKarabiner(home: URL, profile: String) -> [String] {
        let root = home.appendingPathComponent(".config/karabiner", isDirectory: true)
        let configURL = root.appendingPathComponent("karabiner.json")
        var report: [String] = []

        if FileManager.default.fileExists(atPath: configURL.path) {
            do {
                guard !isSymlink(configURL), !isSymlink(configURL.deletingLastPathComponent()),
                      !isSymlink(configURL.deletingLastPathComponent().deletingLastPathComponent()) else {
                    throw UninstallError("Karabiner configuration is under a symlinked path; preserved for safety")
                }
                let original = try Data(contentsOf: configURL)
                guard var config = try JSONSerialization.jsonObject(with: original) as? [String: Any] else {
                    throw UninstallError("Karabiner configuration is not a JSON object")
                }
                guard var profiles = config["profiles"] as? [[String: Any]] else {
                    throw UninstallError("Karabiner configuration has no profiles array")
                }
                var changed = false
                for index in profiles.indices {
                    guard var complex = profiles[index]["complex_modifications"] as? [String: Any],
                          let rules = complex["rules"] as? [[String: Any]] else { continue }
                    let kept = rules.filter { rule in
                        !isOwnedRule(rule, profile: profile)
                    }
                    if kept.count != rules.count {
                        complex["rules"] = kept
                        profiles[index]["complex_modifications"] = complex
                        changed = true
                    }
                }
                if changed {
                    config["profiles"] = profiles
                    let backup = backupURL(for: configURL)
                    try FileManager.default.copyItem(at: configURL, to: backup)
                    let permissions = (try? FileManager.default.attributesOfItem(atPath: configURL.path)[.posixPermissions])
                    let encoded = try JSONSerialization.data(withJSONObject: config, options: [.prettyPrinted, .sortedKeys])
                    guard (try JSONSerialization.jsonObject(with: encoded)) is [String: Any] else {
                        throw UninstallError("Filtered Karabiner configuration did not validate")
                    }
                    try encoded.write(to: configURL, options: .atomic)
                    if let permissions {
                        try? FileManager.default.setAttributes([.posixPermissions: permissions], ofItemAtPath: configURL.path)
                    }
                    report.append("Updated \(configURL.path); removed only Saxon's F5 rule. Backup: \(backup.path)")
                } else {
                    report.append("No Saxon F5 rule found in \(configURL.path)")
                }
            } catch {
                report.append("FAILED to update \(configURL.path); original preserved. \(error.localizedDescription)")
            }
        } else {
            report.append("Karabiner configuration already absent: \(configURL.path)")
        }

        let assetURL = root.appendingPathComponent("assets/complex_modifications/saxon-\(profile).json")
        if FileManager.default.fileExists(atPath: assetURL.path) {
            do {
                guard !isSymlink(assetURL), !isSymlink(assetURL.deletingLastPathComponent()),
                      !isSymlink(assetURL.deletingLastPathComponent().deletingLastPathComponent()),
                      !isSymlink(assetURL.deletingLastPathComponent().deletingLastPathComponent().deletingLastPathComponent()),
                      !isSymlink(root), !isSymlink(root.deletingLastPathComponent()) else {
                    throw UninstallError("Saxon asset is under a symlinked path; preserved for safety")
                }
                let data = try Data(contentsOf: assetURL)
                guard var asset = try JSONSerialization.jsonObject(with: data) as? [String: Any],
                      let rules = asset["rules"] as? [[String: Any]] else {
                    throw UninstallError("Saxon asset is malformed JSON; preserved")
                }
                let kept = rules.filter { rule in
                    !isOwnedRule(rule, profile: profile)
                }
                if kept.count == rules.count {
                    report.append("No owned F5 rule in asset; preserved: \(assetURL.path)")
                } else {
                    let backup = backupURL(for: assetURL)
                    try FileManager.default.copyItem(at: assetURL, to: backup)
                    if kept.isEmpty {
                        try FileManager.default.removeItem(at: assetURL)
                        report.append("Removed Saxon Karabiner asset: \(assetURL.path); backup: \(backup.path)")
                    } else {
                        asset["rules"] = kept
                        let encoded = try JSONSerialization.data(withJSONObject: asset, options: [.prettyPrinted, .sortedKeys])
                        guard (try JSONSerialization.jsonObject(with: encoded)) is [String: Any] else {
                            throw UninstallError("Filtered Saxon asset did not validate")
                        }
                        try encoded.write(to: assetURL, options: .atomic)
                        report.append("Removed the Saxon F5 rule and preserved other entries in \(assetURL.path); backup: \(backup.path)")
                    }
                }
            } catch {
                report.append("FAILED to clean \(assetURL.path). \(error.localizedDescription)")
            }
        } else {
            report.append("Saxon Karabiner asset already absent: \(assetURL.path)")
        }
        return report
    }

    /// Prepares integrations while Saxon is still running, then delegates
    /// filesystem deletion until after this process exits. This avoids unlinking
    /// executable files that are still in use.
    static func start(mode: UninstallMode, profile: String) throws {
        let context = Context(profile: profile)
        var report = ["Saxon \(mode.title.lowercased()) uninstall report", "Profile: \(context.profile)"]

        let labels = context.profile == "release"
            ? [context.launchLabel, "com.saxon.dictationd", "com.local.dictationd"]
            : [context.launchLabel]
        var launchAgentStopFailed = false
        for label in labels {
            let target = "gui/\(getuid())/\(label)"
            let current = run("/bin/launchctl", ["print", target])
            if current.status == 0 {
                let stopped = run("/bin/launchctl", ["bootout", target])
                let verified = run("/bin/launchctl", ["print", target])
                if verified.status == 0 {
                    report.append("FAILED to stop LaunchAgent \(label): \(stopped.output)")
                    launchAgentStopFailed = true
                } else {
                    report.append("Stopped LaunchAgent \(label)")
                }
            } else {
                report.append("LaunchAgent already stopped: \(label)")
            }
        }
        if launchAgentStopFailed {
            throw UninstallError(report.joined(separator: "\n"))
        }

        let stoppedDaemons = stopOwnedDaemons(context.ownedDaemonExecutables)
        report.append(contentsOf: stoppedDaemons)
        if stoppedDaemons.contains(where: { $0.hasPrefix("FAILED") }) {
            throw UninstallError(report.joined(separator: "\n"))
        }
        let runningCLIs = waitForProcessesToExit(context.ownedCLIExecutables)
        if !runningCLIs.isEmpty {
            report.append("FAILED to wait for Saxon CLI processes to finish: \(runningCLIs.joined(separator: ", "))")
            throw UninstallError(report.joined(separator: "\n"))
        }

        for line in cleanupKarabiner(home: context.home, profile: context.profile) {
            report.append(line)
        }

        let identifiers = [context.bundleID, context.engineID]
        for service in ["Microphone", "Accessibility", "AppleEvents"] {
            let targets = service == "AppleEvents" ? identifiers + [context.cliID] : identifiers
            for identifier in targets {
                let result = run("/usr/bin/tccutil", ["reset", service, identifier])
                if result.status == 0 {
                    report.append("Requested TCC reset for \(service), \(identifier); macOS revocation was not independently verified.")
                } else {
                    report.append("TCC reset not confirmed for \(service), \(identifier): \(result.output.trimmingCharacters(in: .whitespacesAndNewlines))")
                }
            }
        }

        let registrar = "/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister"
        for app in context.appBundles where FileManager.default.fileExists(atPath: app.path) {
            for registered in [app, app.appendingPathComponent("Contents/Helpers/Saxon Engine.app")] {
                let result = run(registrar, ["-u", registered.path])
                report.append(result.status == 0
                    ? "Removed LaunchServices registration: \(registered.path)"
                    : "LaunchServices unregister returned \(result.status) for \(registered.path): \(result.output.trimmingCharacters(in: .whitespacesAndNewlines))")
            }
        }

        if context.profile == "release" {
            let link = context.cliLink!
            if isOwnedCLI(link, bundles: context.appBundles) {
                report.append("Will remove owned Saxon CLI at: \(link.path)")
            } else {
                report.append("CLI path absent or not a symlink to this Saxon app; preserved: \(link.path)")
            }
        } else {
            report.append("Development CLI script is part of the checkout and is preserved.")
        }
        report.append("No Login Item or SMAppService registration was found in this app's installation workflow.")
        report.append("Karabiner-Elements and its virtual HID driver are preserved.")
        report.append("Review System Settings → Privacy & Security → Microphone and Accessibility / Device Control and Data Access for Saxon (\(context.bundleID)) and Saxon Engine (\(context.engineID)). Review Automation for stale Saxon entries, including \(context.cliID), if present.")

        var paths = [context.launchAgent, context.cache, context.logs, context.runtime]
        paths += context.appBundles
        for identifier in [context.bundleID, context.engineID] {
            paths.append(context.home.appendingPathComponent("Library/Saved Application State/\(identifier).savedState"))
        }
        if let link = context.cliLink, isOwnedCLI(link, bundles: context.appBundles) { paths.append(link) }

        if context.profile == "release" {
            paths += [
                context.home.appendingPathComponent("Library/LaunchAgents/com.saxon.dictationd.plist"),
                context.home.appendingPathComponent("Library/LaunchAgents/com.local.dictationd.plist"),
                context.home.appendingPathComponent("Library/Logs/saxdictationd.log"),
            ]
            appendLegacyExecutables(home: context.home, to: &paths)
            let legacySocket = URL(fileURLWithPath: "/tmp/saxdictationd.sock")
            if isOwnedSocket(legacySocket) { paths.append(legacySocket) }
        }
        if mode == .complete {
            report.append("Complete mode will remove managed settings, transcription history, retained recordings, downloaded models, and preferences.")
        } else {
            report.append("Standard mode keeps settings, history, retained recordings, downloaded models, and preferences at \(context.support.path).")
        }
        paths += persistentDataCleanupPaths(mode: mode, support: context.support, home: context.home,
                                            bundleID: context.bundleID, engineID: context.engineID)

        let uniquePaths = paths.uniquedPaths
        for path in uniquePaths where (isSymlink(path) && path != context.cliLink) ||
            hasSymlinkedHomeParent(path, home: context.home) {
            report.append("Refused to remove a symlinked Saxon path for safety: \(path.path)")
        }
        let safePaths = uniquePaths.filter {
            (!isSymlink($0) || $0 == context.cliLink) && !hasSymlinkedHomeParent($0, home: context.home)
        }

        let reportRoot = FileManager.default.temporaryDirectory
            .appendingPathComponent("saxon-uninstall-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: reportRoot, withIntermediateDirectories: true,
                                                attributes: [.posixPermissions: 0o700])
        let reportURL = reportRoot.appendingPathComponent("report.txt")
        try (report.joined(separator: "\n") + "\n").write(to: reportURL, atomically: true, encoding: .utf8)

        let domains = mode == .complete ? [context.bundleID, context.engineID] : []
        let script = #"""
# Wait until Saxon has exited before deleting its bundle or support files.
parent_pid=$1
report_path=$2
report_root=$3
path_count=$4
shift 4
attempt=0
# Keep recursive model and bundle cleanup at the lowest scheduling priority.
/usr/bin/renice -n 20 -p $$ >/dev/null 2>&1 || true
while /bin/kill -0 "$parent_pid" 2>/dev/null && [ "$attempt" -lt 300 ]; do
  /bin/sleep 0.2
  attempt=$((attempt + 1))
done
if /bin/kill -0 "$parent_pid" 2>/dev/null; then
  /usr/bin/printf 'FAILED: Saxon did not exit; the app bundle and user data paths were preserved. Karabiner and permission cleanup above may already have run. Quit Saxon and retry.\n' >> "$report_path"
  osascript_source='on run argv
set reportText to do shell script "/bin/cat " & quoted form of (item 1 of argv)
display dialog reportText with title "Saxon Uninstall" buttons {"OK"} default button "OK"
end run'
  if /usr/bin/osascript -e "$osascript_source" "$report_path" >/dev/null 2>&1; then
    /bin/rm -rf -- "$report_root"
  else
    /usr/bin/open -a TextEdit "$report_path" >/dev/null 2>&1 || true
  fi
  exit 0
fi
remove_path() {
  path=$1
  if [ -L "$path" ] || [ -e "$path" ]; then
    if /bin/rm -rf -- "$path"; then
      /usr/bin/printf 'Removed: %s\n' "$path" >> "$report_path"
    else
      /usr/bin/printf 'FAILED to remove: %s\n' "$path" >> "$report_path"
    fi
  else
    /usr/bin/printf 'Already absent: %s\n' "$path" >> "$report_path"
  fi
}
index=0
while [ "$index" -lt "$path_count" ]; do
  remove_path "$1"
  shift
  index=$((index + 1))
done
domain_count=$1
shift
index=0
while [ "$index" -lt "$domain_count" ]; do
  domain=$1
  if /usr/bin/defaults read "$domain" >/dev/null 2>&1; then
    if /usr/bin/defaults delete "$domain" >/dev/null 2>&1; then
      /usr/bin/printf 'Removed preferences domain: %s\n' "$domain" >> "$report_path"
    else
      /usr/bin/printf 'FAILED to delete preferences domain: %s\n' "$domain" >> "$report_path"
    fi
  else
    /usr/bin/printf 'No preference domain to remove: %s\n' "$domain" >> "$report_path"
  fi
  shift
  index=$((index + 1))
done
osascript_source='on run argv
set reportText to do shell script "/bin/cat " & quoted form of (item 1 of argv)
display dialog reportText with title "Saxon Uninstall" buttons {"OK"} default button "OK"
end run'
if /usr/bin/osascript -e "$osascript_source" "$report_path" >/dev/null 2>&1; then
  /bin/rm -rf -- "$report_root"
else
  /usr/bin/open -a TextEdit "$report_path" >/dev/null 2>&1 || true
fi
"""#
        let process = Process()
        process.executableURL = URL(fileURLWithPath: "/bin/sh")
        process.arguments = ["-c", script, "saxon-uninstall", String(getpid()), reportURL.path,
                             reportRoot.path, String(safePaths.count)] + safePaths.map(\.path)
            + [String(domains.count)] + domains
        process.standardInput = FileHandle.nullDevice
        process.standardOutput = FileHandle.nullDevice
        process.standardError = FileHandle.nullDevice
        try process.run()
    }

    private static func ownedRuleDescriptions(profile: String) -> Set<String> {
        ["\(profile == "dev" ? "Saxon Dev" : "Saxon"): F5 down starts, F5 up stops dictation"]
    }

    private static func isOwnedRule(_ rule: [String: Any], profile: String) -> Bool {
        if let description = rule["description"] as? String,
           ownedRuleDescriptions(profile: profile).contains(description) {
            return true
        }
        // Remove the exact legacy release rule shipped before the named asset
        // format. Its generic description alone is not enough to claim a rule.
        guard profile == "release",
              rule["description"] as? String == "F5 triggers dictation start and stop",
              let manipulators = rule["manipulators"] as? [[String: Any]] else { return false }
        return manipulators.contains { manipulator in
            guard manipulator["type"] as? String == "basic",
                  (manipulator["from"] as? [String: Any])?["key_code"] as? String == "f5",
                  let down = (manipulator["to"] as? [[String: Any]])?.first?["shell_command"] as? String,
                  let up = (manipulator["to_after_key_up"] as? [[String: Any]])?.first?["shell_command"] as? String else {
                return false
            }
            return down == "$HOME/bin/saxdictationctl f5-down" && up == "$HOME/bin/saxdictationctl f5-up"
        }
    }

    private static func backupURL(for config: URL) -> URL {
        let timestamp = Int(Date().timeIntervalSince1970)
        var candidate = config.appendingPathExtension("saxon-uninstall-backup-\(timestamp)")
        while FileManager.default.fileExists(atPath: candidate.path) {
            candidate = config.appendingPathExtension("saxon-uninstall-backup-\(timestamp)-\(UUID().uuidString.prefix(8))")
        }
        return candidate
    }

    private static func run(_ executable: String, _ arguments: [String]) -> CommandResult {
        guard FileManager.default.isExecutableFile(atPath: executable) else {
            return CommandResult(status: -1, output: "Missing executable: \(executable)")
        }
        let process = Process()
        process.executableURL = URL(fileURLWithPath: executable)
        process.arguments = arguments
        let pipe = Pipe()
        let output = CommandOutput()
        let outputDrained = DispatchSemaphore(value: 0)
        let processExited = DispatchSemaphore(value: 0)
        process.standardOutput = pipe
        process.standardError = pipe
        process.terminationHandler = { _ in processExited.signal() }
        do {
            try process.run()
            DispatchQueue.global(qos: .utility).async {
                output.set(pipe.fileHandleForReading.readDataToEndOfFile())
                outputDrained.signal()
            }
            if processExited.wait(timeout: .now() + 30) == .timedOut {
                process.terminate()
                if processExited.wait(timeout: .now() + 2) == .timedOut {
                    _ = kill(process.processIdentifier, SIGKILL)
                    _ = processExited.wait(timeout: .now() + 1)
                }
                _ = outputDrained.wait(timeout: .now() + 1)
                return CommandResult(status: -1,
                    output: "Timed out while running \(executable) \(arguments.joined(separator: " ")). " + output.string())
            }
            _ = outputDrained.wait(timeout: .now() + 2)
            return CommandResult(status: process.terminationStatus, output: output.string())
        } catch {
            return CommandResult(status: -1, output: error.localizedDescription)
        }
    }

    private static func stopOwnedDaemons(_ executables: [URL]) -> [String] {
        let ps = run("/bin/ps", ["-axo", "pid=,comm="])
        guard ps.status == 0 else { return ["FAILED to inspect running Saxon services: \(ps.output)"] }
        let paths = Set(executables.map { $0.standardizedFileURL.path })
        let processIDs = ps.output.split(separator: "\n").compactMap { line -> pid_t? in
            let text = line.trimmingCharacters(in: .whitespaces)
            guard let space = text.firstIndex(where: \.isWhitespace),
                  let pid = Int32(text[..<space]),
                  paths.contains(text[text.index(after: space)...].trimmingCharacters(in: .whitespaces)) else { return nil }
            return pid == getpid() ? nil : pid
        }
        for pid in processIDs { _ = kill(pid, SIGTERM) }
        let deadline = Date().addingTimeInterval(3)
        while Date() < deadline && hasRunningProcess(paths: paths) { Thread.sleep(forTimeInterval: 0.1) }
        if hasRunningProcess(paths: paths) {
            let remaining = runningProcessIDs(paths: paths)
            for pid in remaining where pid != getpid() { _ = kill(pid, SIGKILL) }
            Thread.sleep(forTimeInterval: 0.2)
        }
        return hasRunningProcess(paths: paths)
            ? ["FAILED to stop all Saxon Engine processes: \(paths.joined(separator: ", "))"]
            : ["Stopped all running Saxon Engine processes"]
    }

    private static func hasRunningProcess(paths: Set<String>) -> Bool {
        !runningProcessIDs(paths: paths).isEmpty
    }

    private static func waitForProcessesToExit(_ executables: [URL]) -> [String] {
        let paths = Set(executables.map { $0.standardizedFileURL.path })
        let deadline = Date().addingTimeInterval(2)
        var processIDs = runningProcessIDs(paths: paths)
        while !processIDs.isEmpty && Date() < deadline {
            Thread.sleep(forTimeInterval: 0.1)
            processIDs = runningProcessIDs(paths: paths)
        }
        return processIDs.map(String.init)
    }

    private static func runningProcessIDs(paths: Set<String>) -> [pid_t] {
        let ps = run("/bin/ps", ["-axo", "pid=,comm="])
        guard ps.status == 0 else { return [] }
        return ps.output.split(separator: "\n").compactMap { line in
            let text = line.trimmingCharacters(in: .whitespaces)
            guard let space = text.firstIndex(where: \.isWhitespace),
                  let pid = Int32(text[..<space]),
                  paths.contains(text[text.index(after: space)...].trimmingCharacters(in: .whitespaces)),
                  pid != getpid() else { return nil }
            return pid
        }
    }

    private static func isOwnedCLI(_ path: URL, bundles: [URL]) -> Bool {
        let manager = FileManager.default
        guard manager.fileExists(atPath: path.path) || isSymlink(path) else { return false }
        let expected = bundles.map {
            $0.appendingPathComponent("Contents/Helpers/Saxon Engine.app/Contents/MacOS/saxdictationctl").standardizedFileURL.path
        } + [manager.homeDirectoryForCurrentUser.appendingPathComponent("Applications/Saxon/saxdictationctl").standardizedFileURL.path]
        if isSymlink(path),
           let target = try? manager.destinationOfSymbolicLink(atPath: path.path) {
            let resolved = URL(fileURLWithPath: target, relativeTo: path.deletingLastPathComponent()).standardizedFileURL.path
            return expected.contains(resolved)
        }
        guard !isSymlink(path) else { return false }
        return expected.contains { manager.fileExists(atPath: $0) && manager.contentsEqual(atPath: path.path, andPath: $0) }
    }

    private static func appendLegacyExecutables(home: URL, to paths: inout [URL]) {
        let legacy = home.appendingPathComponent("Applications/Saxon", isDirectory: true)
        guard !isSymlink(legacy) else { return }
        for name in ["saxdictationd", "vozd", "voz", "saxdictationctl"] {
            let file = legacy.appendingPathComponent(name)
            if FileManager.default.fileExists(atPath: file.path) { paths.append(file) }
        }
    }

    private static func isOwnedSocket(_ url: URL) -> Bool {
        guard let attributes = try? FileManager.default.attributesOfItem(atPath: url.path),
              attributes[.type] as? FileAttributeType == .typeSocket,
              (attributes[.ownerAccountID] as? NSNumber)?.intValue == Int(getuid()) else { return false }
        return true
    }

    private static func isSymlink(_ url: URL) -> Bool {
        guard let attributes = try? FileManager.default.attributesOfItem(atPath: url.path),
              let type = attributes[.type] as? FileAttributeType else { return false }
        return type == .typeSymbolicLink
    }

    private static func hasSymlinkedHomeParent(_ url: URL, home: URL) -> Bool {
        let homePath = home.standardizedFileURL.path
        let path = url.standardizedFileURL.path
        guard path.hasPrefix(homePath + "/") else { return false }
        var parent = url.deletingLastPathComponent().standardizedFileURL
        while parent.path != homePath && parent.path != "/" {
            if isSymlink(parent) { return true }
            parent.deleteLastPathComponent()
        }
        return false
    }
}

private struct UninstallError: LocalizedError {
    let text: String
    init(_ text: String) { self.text = text }
    var errorDescription: String? { text }
}

private extension Array where Element == URL {
    var uniquedPaths: [URL] {
        var seen = Set<String>()
        return filter { seen.insert($0.standardizedFileURL.path).inserted }
    }
}

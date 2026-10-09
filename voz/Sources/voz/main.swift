import Foundation
import Voz

let usage = """
Usage: voz <audio-file> [options]

On-device speech recognition with Voz (Desert Ant Labs).
Runs entirely on Core ML / the Apple Neural Engine.

Arguments:
  <audio-file>            audio file to transcribe (any format the
                          system can decode; word timestamps land on
                          80 ms frames)

Options:
  --download              download the 467 MB model now, with progress,
                          so the first transcription does not wait
  --words                 print every word with its start and end time
  --help                  show this help

Notes:
  - The first load after a download takes 10-30 s while Core ML
    prepares the model for the Neural Engine; later loads take ~0.2 s.
  - Voz transcribes 25 languages and does not detect the language.
    Unsupported languages come back as fluent text that is wrong.
  - Short clips still take a full 15 s window to process.
"""

@main
struct VozCLI {
    static func main() async {
        let arguments = Array(CommandLine.arguments.dropFirst())

        if arguments.contains("--help") {
            print(usage)
            return
        }

        let wantsDownload = arguments.contains("--download")
        let wantsWords = arguments.contains("--words")
        let files = arguments.filter { !$0.hasPrefix("--") }

        if wantsDownload || files.isEmpty {
            do {
                try await ensureDownloaded(quiet: !wantsDownload)
            } catch {
                fail("download failed: \(error)")
            }
            if files.isEmpty {
                if !wantsDownload { print(usage) }
                return
            }
        }

        let path = files[0]
        let url = URL(fileURLWithPath: (path as NSString).expandingTildeInPath)
        var isDirectory: ObjCBool = false
        guard FileManager.default.fileExists(atPath: url.path, isDirectory: &isDirectory),
              !isDirectory.boolValue else {
            fail("file not found: \(path)")
        }

        do {
            let loadStart = Date()
            let voz = try await Voz(cacheRoot: ProcessInfo.processInfo.environment["SAXON_VOZ_CACHE_ROOT"])
            let loadTime = Date().timeIntervalSince(loadStart)

            let start = Date()
            let result = try await voz.transcribe(url)
            let elapsed = Date().timeIntervalSince(start)

            print("transcript: \(result.text)")
            print("words: \(result.words.count)")
            if wantsWords {
                for word in result.words {
                    print(String(format: "  %8.3f  %8.3f  %@",
                                 word.start, word.end, word.text))
                }
            } else if !result.words.isEmpty {
                for word in result.words.prefix(20) {
                    print(String(format: "  %8.3f  %@", word.start, word.text))
                }
                if result.words.count > 20 {
                    print("  … \(result.words.count - 20) more (use --words for all)")
                }
            }
            print(String(format: "load %.2f s · transcribe %.2f s · %.1fx realtime (Neural Engine)",
                         loadTime, elapsed, result.realtimeFactor))
        } catch {
            fail("transcription failed: \(error)")
        }
    }

    static func ensureDownloaded(quiet: Bool) async throws {
        let cacheRoot = ProcessInfo.processInfo.environment["SAXON_VOZ_CACHE_ROOT"]
        if Voz.isDownloaded(cacheRoot: cacheRoot) {
            if !quiet { print("Voz model is already downloaded.") }
            return
        }
        if !quiet {
            print("Downloading the Voz model (467 MB, one time)…")
        }
        try await Voz.download(cacheRoot: cacheRoot) { progress in
            let percent = Int(progress.fraction * 100)
            let line = "\r  \(percent)%   "
            FileHandle.standardError.write(line.data(using: .utf8) ?? Data())
        }
        FileHandle.standardError.write("\r  done        \n".data(using: .utf8) ?? Data())
    }

    static func fail(_ message: String) -> Never {
        FileHandle.standardError.write("voz: \(message)\n".data(using: .utf8) ?? Data())
        exit(1)
    }
}

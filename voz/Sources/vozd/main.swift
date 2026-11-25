import Foundation
import Darwin
import Voz

// vozd — the Swift helper that hosts the Voz speech recognizer for the
// C++ daemon. Voz is a Swift actor API backed by Core ML on the Neural
// Engine, so it cannot be linked into saxdictationd directly; the daemon
// supervises this process and speaks JSON Lines to it over stdin/stdout,
// the same arrangement the FFmpeg capture backend uses.
//
// Protocol: one JSON object per line. A request that carries audio is a
// header line followed by exactly `bytes` of raw little-endian 16-bit
// mono PCM. Responses echo the request's `id`. Lines with no `id` are
// events: download progress and live transcription updates.
//
// Ops: ping, status, load, download, transcribe, live_start, live_append
// (no response), live_finish, stop.

private struct Request {
    let id: Int
    let op: String
    let payload: [String: Any]
    let data: Data?
}

private enum HelperError: Error {
    case badRequest
    case eof
}

// Reads request frames off stdin: a JSON line, then the raw PCM bytes
// the line announced. Buffering is what lets a frame's data start in the
// middle of a chunk that also carried the next header.
private final class FrameReader {
    private let handle: FileHandle
    private var buffer = Data()

    init(handle: FileHandle) {
        self.handle = handle
    }

    func next() throws -> Request? {
        guard let lineData = try readLine() else { return nil }
        guard let json = try JSONSerialization.jsonObject(with: lineData) as? [String: Any],
              let op = json["op"] as? String else {
            throw HelperError.badRequest
        }
        var data: Data?
        if let bytes = json["bytes"] as? Int {
            guard bytes >= 0, bytes % 2 == 0 else { throw HelperError.badRequest }
            if bytes > 0 { data = try readExact(bytes) }
        }
        return Request(id: json["id"] as? Int ?? 0, op: op, payload: json, data: data)
    }

    // FileHandle.read(upToCount:) may wait to fill the entire request on a
    // pipe. A JSON-lines peer needs one POSIX read, which returns as soon as
    // bytes arrive, without requiring the caller to close stdin.
    private func readChunk(upTo count: Int) throws -> Data? {
        var bytes = [UInt8](repeating: 0, count: count)
        while true {
            let received = Darwin.read(handle.fileDescriptor, &bytes, count)
            if received > 0 { return Data(bytes.prefix(received)) }
            if received == 0 { return nil }
            if errno != EINTR { throw POSIXError(POSIXErrorCode(rawValue: errno) ?? .EIO) }
        }
    }

    private func readLine() throws -> Data? {
        while true {
            if let newline = buffer.firstIndex(of: 0x0A) {
                let line = Data(buffer[..<newline])
                buffer.removeSubrange(...newline)
                return line
            }
            guard let chunk = try readChunk(upTo: 65536) else {
                // A trailing line without its newline is still a line.
                let remainder = buffer
                buffer.removeAll()
                return remainder.isEmpty ? nil : remainder
            }
            buffer.append(chunk)
        }
    }

    private func readExact(_ count: Int) throws -> Data {
        var out = Data()
        if !buffer.isEmpty {
            let take = min(count, buffer.count)
            out.append(buffer.prefix(take))
            buffer.removeFirst(take)
        }
        while out.count < count {
            guard let chunk = try readChunk(upTo: count - out.count) else {
                throw HelperError.eof
            }
            out.append(chunk)
        }
        return out
    }
}

// Serializes writes to stdout: the operation loop and the live update
// consumer both print, and interleaved lines would corrupt the protocol.
private final class OutputWriter {
    private let lock = NSLock()

    func send(_ object: [String: Any]) {
        guard let data = try? JSONSerialization.data(withJSONObject: object) else { return }
        var line = data
        line.append(0x0A)
        lock.lock()
        FileHandle.standardOutput.write(line)
        lock.unlock()
    }
}

private func wordJson(_ word: Word) -> [String: Any] {
    ["text": word.text, "start": word.start, "end": word.end]
}

private typealias ProgressHandler = @Sendable (Double) -> Void

// int16 little-endian PCM to the Float samples Voz consumes.
private func decodePCM(_ data: Data) -> [Float] {
    let count = data.count / 2
    var integers = [Int16](repeating: 0, count: count)
    _ = integers.withUnsafeMutableBytes { destination in
        data.copyBytes(to: destination)
    }
    var floats = [Float](repeating: 0, count: count)
    for index in 0..<count {
        floats[index] = Float(integers[index]) / 32768.0
    }
    return floats
}

// Linear resampling for input that did not arrive at the model's rate.
private func resample(_ samples: [Float], from: Double, to: Double) -> [Float] {
    guard from > 0, to > 0, from != to, !samples.isEmpty else { return samples }
    let ratio = from / to
    let count = max(1, Int(Double(samples.count) / ratio))
    var out = [Float](repeating: 0, count: count)
    for index in 0..<count {
        let position = Double(index) * ratio
        let lower = Int(position)
        let fraction = Float(position - Double(lower))
        let a = samples[lower]
        let b = lower + 1 < samples.count ? samples[lower + 1] : a
        out[index] = a + (b - a) * fraction
    }
    return out
}

@main
struct VozD {
    static func main() async {
        signal(SIGTERM) { _ in exit(0) }
        let helper = VozDHelper()
        await helper.run()
    }
}

// Sendable because the Voz progress closures the helper hands
// over run on SDK-internal threads. What they touch is safe:
// `output` is lock-protected, and `voz`, `live`, and
// `liveUpdates` are only mutated from the sequential request
// loop, which the SDK never enters.
private final class VozDHelper: @unchecked Sendable {
    private let cacheRoot = ProcessInfo.processInfo.environment["SAXON_VOZ_CACHE_ROOT"]
    private let output = OutputWriter()
    private var voz: Voz?
    private var live: LiveTranscriber?
    private var liveUpdates: Task<Void, Never>?

    func run() async {
        let reader = FrameReader(handle: .standardInput)
        while true {
            do {
                guard let request = try reader.next() else { break }
                await handle(request)
            } catch {
                output.send(["op": "error", "ok": false, "error": "\(error)"])
            }
        }
        // The daemon closed the pipe, which is how its shutdown reaches
        // this process.
        exit(0)
    }

    private func loadVoz(progress: ProgressHandler? = nil) async throws -> Voz {
        if let voz { return voz }
        // The first load after a download pays the one-time Neural Engine
        // specialization, so it is reported like download progress.
        let instance = try await Voz(cacheRoot: cacheRoot) { stage in progress?(stage.fraction) }
        voz = instance
        return instance
    }

    private func handle(_ request: Request) async {
        switch request.op {
        case "ping":
            output.send(["id": request.id, "op": "ping", "ok": true, "version": "1"])
        case "status":
            output.send(["id": request.id, "op": "status", "ok": true,
                         "downloaded": Voz.isDownloaded(cacheRoot: cacheRoot),
                         "sample_rate": voz?.sampleRate ?? 0])
        case "download":
            await download(request)
        case "load":
            guard Voz.isDownloaded(cacheRoot: cacheRoot) else {
                output.send(["id": request.id, "op": "load", "ok": false,
                             "error": "Download the Voz model before enabling Keep Model Warm"])
                return
            }
            do {
                _ = try await loadVoz()
                output.send(["id": request.id, "op": "load", "ok": true])
            } catch {
                output.send(["id": request.id, "op": "load", "ok": false, "error": "\(error)"])
            }
        case "transcribe":
            await transcribe(request)
        case "live_start":
            await liveStart(request)
        case "live_append":
            // No response: the updates this produces arrive as events.
            await liveAppend(request)
        case "live_finish":
            await liveFinish(request)
        case "stop":
            output.send(["id": request.id, "op": "stop", "ok": true])
            exit(0)
        default:
            output.send(["id": request.id, "op": request.op, "ok": false,
                         "error": "unknown op"])
        }
    }

    private func download(_ request: Request) async {
        do {
            if Voz.isDownloaded(cacheRoot: cacheRoot) {
                output.send(["id": request.id, "op": "download", "ok": true,
                             "already_downloaded": true])
                return
            }
            try await Voz.download(cacheRoot: cacheRoot) { progress in
                self.output.send(["op": "progress", "fraction": progress.fraction])
            }
            output.send(["id": request.id, "op": "download", "ok": true])
        } catch {
            output.send(["id": request.id, "op": "download", "ok": false,
                         "error": "\(error)"])
        }
    }

    private func transcribe(_ request: Request) async {
        do {
            guard let data = request.data, !data.isEmpty else {
                throw VozError.invalidAudio("no samples")
            }
            let instance = try await loadVoz { progress in
                self.output.send(["op": "progress", "fraction": progress])
            }
            let fromRate = request.payload["sample_rate"] as? Double ?? 16000
            var samples = decodePCM(data)
            if fromRate != instance.sampleRate {
                samples = resample(samples, from: fromRate, to: instance.sampleRate)
            }
            let result = try await instance.transcribe(samples: samples)
            output.send(["id": request.id, "op": "transcribe", "ok": true,
                         "text": result.text,
                         "words": result.words.map(wordJson),
                         "duration": result.duration,
                         "processing_time": result.processingTime])
        } catch {
            output.send(["id": request.id, "op": "transcribe", "ok": false,
                         "error": "\(error)"])
        }
    }

    private func liveStart(_ request: Request) async {
        do {
            let instance = try await loadVoz { progress in
                self.output.send(["op": "progress", "fraction": progress])
            }
            let session = instance.liveTranscriber()
            live = session
            liveUpdates = Task { [weak self] in
                guard let self else { return }
                // Every update carries the whole settled transcript so the
                // daemon only ever has to diff against what it typed.
                for await update in session.updates {
                    self.output.send(["op": "live_update",
                                 "committed_text": update.committedText,
                                 "tentative_text": update.tentativeText,
                                 "is_final": update.isFinal])
                    if update.isFinal { break }
                }
            }
            output.send(["id": request.id, "op": "live_start", "ok": true,
                         "sample_rate": instance.sampleRate])
        } catch {
            output.send(["id": request.id, "op": "live_start", "ok": false,
                         "error": "\(error)"])
        }
    }

    private func liveAppend(_ request: Request) async {
        guard let live, let data = request.data, !data.isEmpty else { return }
        // The session accepts any sample rate and resamples itself.
        let fromRate = request.payload["sample_rate"] as? Double ?? 16000
        await live.append(decodePCM(data), sampleRate: fromRate)
    }

    private func liveFinish(_ request: Request) async {
        guard let live else {
            output.send(["id": request.id, "op": "live_finish", "ok": false,
                         "error": "no live session"])
            return
        }
        await live.finish()
        // The final update is emitted before the stream ends, so the last
        // settled words are on their way before this response is.
        await liveUpdates?.value
        self.live = nil
        output.send(["id": request.id, "op": "live_finish", "ok": true])
    }
}

import Foundation

actor DaemonClient {
    static let shared = DaemonClient()

    private let socketPath: String

    init(socketPath: String? = nil) {
        let profile = Bundle.main.object(forInfoDictionaryKey: "SaxonProfile") as? String
            ?? ((Bundle.main.bundleIdentifier ?? "").contains(".dev") ? "dev" : "release")
        self.socketPath = socketPath ?? ProcessInfo.processInfo.environment["SAXDICTATIOND_SOCKET"]
            ?? "/tmp/saxon-\(getuid())-\(profile)/daemon.sock"
    }

    func send(_ command: DaemonCommand) async throws -> IPCResponse {
        let request = command.toRequest()
        return try await send(request)
    }

    func send(_ request: IPCRequest) async throws -> IPCResponse {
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
        }
    }

    var isTimeout: Bool {
        if case .timedOut = self { return true }
        return false
    }
}

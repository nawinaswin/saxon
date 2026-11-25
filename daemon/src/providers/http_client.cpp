#include "providers/http_client.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <thread>

#ifdef __APPLE__
#include <CFNetwork/CFNetwork.h>
#include <CoreFoundation/CoreFoundation.h>
#endif

namespace saxon {

namespace {

std::string toLower(std::string value) {
    for (char& c : value) {
        c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    }
    return value;
}

std::string trim(const std::string& value) {
    size_t start = value.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return {};
    size_t end = value.find_last_not_of(" \t\r\n");
    return value.substr(start, end - start + 1);
}

bool parsePort(const std::string& text, int& port) {
    if (text.empty()) return false;
    for (char c : text) {
        if (!isdigit(static_cast<unsigned char>(c))) return false;
    }
    if (text.size() > 5) return false;
    long value = std::strtol(text.c_str(), nullptr, 10);
    if (value < 1 || value > 65535) return false;
    port = static_cast<int>(value);
    return true;
}

} // namespace

ParsedUrl parseUrl(const std::string& url) {
    ParsedUrl result;
    if (url.empty()) {
        result.error = "No endpoint URL is set";
        return result;
    }

    size_t scheme_end = url.find("://");
    if (scheme_end == std::string::npos) {
        result.error = "The endpoint URL must start with http:// or https://";
        return result;
    }

    std::string scheme = url.substr(0, scheme_end);
    for (char& c : scheme) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    if (scheme == "https") {
        result.tls = true;
        result.port = 443;
    } else if (scheme == "http") {
        result.tls = false;
        result.port = 80;
    } else {
        result.error = "The endpoint URL must start with http:// or https://";
        return result;
    }

    std::string rest = url.substr(scheme_end + 3);
    if (rest.empty()) {
        result.error = "The endpoint URL has no host";
        return result;
    }

    size_t path_start = rest.find('/');
    std::string authority = path_start == std::string::npos ? rest : rest.substr(0, path_start);
    result.path = path_start == std::string::npos ? "/" : rest.substr(path_start);

    // A key belongs in the key setting, never embedded in the URL where it
    // would end up in logs and error messages.
    if (authority.find('@') != std::string::npos) {
        result.error = "Put the API key in the API key field, not in the URL";
        return result;
    }

    std::string port_text;
    if (!authority.empty() && authority.front() == '[') {
        // IPv6 literal, optionally followed by a port.
        size_t close = authority.find(']');
        if (close == std::string::npos) {
            result.error = "The endpoint URL has a malformed IPv6 host";
            return result;
        }
        result.host = authority.substr(1, close - 1);
        if (close + 1 < authority.size()) {
            if (authority[close + 1] != ':') {
                result.error = "The endpoint URL has a malformed IPv6 host";
                return result;
            }
            port_text = authority.substr(close + 2);
        }
    } else {
        size_t colon = authority.rfind(':');
        if (colon != std::string::npos) {
            result.host = authority.substr(0, colon);
            port_text = authority.substr(colon + 1);
        } else {
            result.host = authority;
        }
    }

    if (result.host.empty()) {
        result.error = "The endpoint URL has no host";
        return result;
    }
    if (!port_text.empty() && !parsePort(port_text, result.port)) {
        result.error = "The endpoint URL has an invalid port";
        return result;
    }

    result.ok = true;
    return result;
}

std::string buildHttpRequest(const ParsedUrl& url, const HttpRequest& request) {
    std::string result = request.method + " " + url.path + " HTTP/1.1\r\n";

    bool has_host = false;
    int default_port = url.tls ? 443 : 80;
    std::string host_header = url.host;
    if (url.port != default_port) host_header += ":" + std::to_string(url.port);
    for (const auto& header : request.headers) {
        std::string name = toLower(header.first);
        if (name == "host") {
            result += "Host: " + header.second + "\r\n";
            has_host = true;
            continue;
        }
        // Content-Length is always ours to set: the body is fully known here.
        if (name == "content-length") continue;
        result += header.first + ": " + header.second + "\r\n";
    }
    if (!has_host) result += "Host: " + host_header + "\r\n";
    result += "Content-Length: " + std::to_string(request.body.size()) + "\r\n";
    result += "\r\n";
    result += request.body;
    return result;
}

namespace {

// The header block ends at the first blank line, tolerating a server that only
// uses bare newlines.
size_t findHeaderEnd(const std::string& raw) {
    size_t crlf = raw.find("\r\n\r\n");
    size_t lf = raw.find("\n\n");
    if (crlf == std::string::npos && lf == std::string::npos) return std::string::npos;
    if (crlf != std::string::npos && (lf == std::string::npos || crlf < lf)) return crlf + 4;
    return lf + 2;
}

std::vector<std::pair<std::string, std::string>> splitHeaderLines(const std::string& block) {
    std::vector<std::pair<std::string, std::string>> headers;
    size_t pos = 0;
    while (pos <= block.size()) {
        size_t end = block.find('\n', pos);
        std::string line = block.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
        line = trim(line);
        pos = end == std::string::npos ? block.size() + 1 : end + 1;
        if (line.empty()) continue;
        size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        headers.emplace_back(toLower(trim(line.substr(0, colon))), trim(line.substr(colon + 1)));
    }
    return headers;
}

std::string headerValue(const std::vector<std::pair<std::string, std::string>>& headers,
                        const std::string& name) {
    for (const auto& header : headers) {
        if (header.first == name) return header.second;
    }
    return {};
}

// Decode a chunked body. A malformed chunk is returned as-is rather than
// dropped, so the caller still sees whatever the server managed to send.
std::string decodeChunked(const std::string& body) {
    std::string result;
    size_t pos = 0;
    while (pos < body.size()) {
        size_t line_end = body.find("\r\n", pos);
        if (line_end == std::string::npos) return result + body.substr(pos);
        size_t size_end = body.find(';', pos);
        std::string size_text = body.substr(pos, size_end < line_end ? size_end - pos : line_end - pos);
        size_text = trim(size_text);
        if (size_text.empty()) return result + body.substr(pos);
        char* end = nullptr;
        unsigned long chunk = std::strtoul(size_text.c_str(), &end, 16);
        if (end == size_text.c_str()) return result + body.substr(pos);

        pos = line_end + 2;
        if (chunk == 0) return result;
        if (pos + chunk > body.size()) return result + body.substr(pos);
        result.append(body, pos, chunk);
        pos += chunk;
        // Each chunk is followed by its own CRLF.
        if (body.compare(pos, 2, "\r\n") == 0) pos += 2;
    }
    return result;
}

} // namespace

HttpResponse parseHttpResponse(const std::string& raw) {
    HttpResponse response;
    size_t header_end = findHeaderEnd(raw);
    if (header_end == std::string::npos) {
        response.error = raw.empty()
            ? "The provider closed the connection without sending a response"
            : "The provider's reply was not a valid HTTP response";
        return response;
    }

    std::string head = raw.substr(0, header_end);
    size_t status_end = head.find('\n');
    std::string status_line = trim(head.substr(0, status_end));
    if (status_line.compare(0, 5, "HTTP/") != 0) {
        response.error = "The provider's reply was not a valid HTTP response";
        return response;
    }
    size_t first_space = status_line.find(' ');
    if (first_space == std::string::npos) {
        response.error = "The provider's reply had no status code";
        return response;
    }
    std::string code = trim(status_line.substr(first_space + 1));
    size_t code_end = code.find(' ');
    if (code_end != std::string::npos) code = code.substr(0, code_end);
    if (code.empty() || !isdigit(static_cast<unsigned char>(code[0]))) {
        response.error = "The provider's reply had no status code";
        return response;
    }
    response.status_code = std::atoi(code.c_str());

    auto headers = splitHeaderLines(head);
    std::string body = raw.substr(header_end);
    if (toLower(headerValue(headers, "transfer-encoding")).find("chunked") != std::string::npos) {
        body = decodeChunked(body);
    }
    response.body = body;
    return response;
}

#ifdef __APPLE__

namespace {

// Minimal owning wrapper so the many CF types in this file cannot leak.
template <typename T>
class CFHandle {
public:
    CFHandle() = default;
    explicit CFHandle(T ref) : ref_(ref) {}
    CFHandle(const CFHandle&) = delete;
    CFHandle& operator=(const CFHandle&) = delete;
    CFHandle(CFHandle&& other) noexcept : ref_(other.ref_) { other.ref_ = nullptr; }
    CFHandle& operator=(CFHandle&& other) noexcept {
        if (this != &other) {
            reset();
            ref_ = other.ref_;
            other.ref_ = nullptr;
        }
        return *this;
    }
    ~CFHandle() { reset(); }

    T get() const { return ref_; }
    explicit operator bool() const { return ref_ != nullptr; }

    void reset(T ref = nullptr) {
        if (ref_) CFRelease(ref_);
        ref_ = ref;
    }

private:
    T ref_ = nullptr;
};

CFHandle<CFStringRef> makeString(const std::string& value) {
    return CFHandle<CFStringRef>(
        CFStringCreateWithCString(kCFAllocatorDefault, value.c_str(), kCFStringEncodingUTF8));
}

std::string copyString(CFStringRef value) {
    if (!value) return {};
    const char* utf8 = CFStringGetCStringPtr(value, kCFStringEncodingUTF8);
    if (utf8) return utf8;
    CFIndex length = CFStringGetLength(value);
    if (length <= 0) return {};
    // UTF-8 needs at most three bytes per UTF-16 code unit, plus the null
    // terminator CFStringGetCString always writes.
    std::string buffer(static_cast<size_t>(length) * 3 + 1, '\0');
    if (!CFStringGetCString(value, &buffer[0], buffer.size(), kCFStringEncodingUTF8)) return {};
    buffer.resize(std::strlen(buffer.c_str()));
    return buffer;
}

// The system's own description of a failure, which for TLS problems names the
// reason far better than a generic "connection failed" would.
std::string copyErrorMessage(CFErrorRef error) {
    if (!error) return {};
    CFHandle<CFStringRef> description(CFErrorCopyDescription(error));
    return copyString(description.get());
}

std::string streamFailureMessage(CFReadStreamRef read, CFWriteStreamRef write, const std::string& fallback) {
    if (read && CFReadStreamCopyError(read)) {
        std::string message = copyErrorMessage(CFReadStreamCopyError(read));
        if (!message.empty()) return message;
    }
    if (write && CFWriteStreamCopyError(write)) {
        std::string message = copyErrorMessage(CFWriteStreamCopyError(write));
        if (!message.empty()) return message;
    }
    return fallback;
}

bool statusIsFinished(CFStreamStatus status) {
    return status == kCFStreamStatusAtEnd || status == kCFStreamStatusClosed ||
           status == kCFStreamStatusError;
}

// True once the accumulated bytes already contain a whole response. A length is
// preferred because it ends the exchange immediately instead of waiting for the
// peer to close; chunked and close-delimited replies wait for the other rules.
bool responseLooksComplete(const std::string& raw, bool request_sent) {
    if (!request_sent || raw.empty()) return false;
    size_t header_end = findHeaderEnd(raw);
    if (header_end == std::string::npos) return false;
    auto headers = splitHeaderLines(raw.substr(0, header_end));
    if (toLower(headerValue(headers, "transfer-encoding")).find("chunked") != std::string::npos) {
        return false;
    }
    std::string length_text = headerValue(headers, "content-length");
    if (length_text.empty()) return false;
    for (char c : length_text) {
        if (!isdigit(static_cast<unsigned char>(c))) return false;
    }
    return raw.size() - header_end >= std::strtoull(length_text.c_str(), nullptr, 10);
}

} // namespace

HttpResponse httpRequest(const HttpRequest& request) {
    HttpResponse response;

    ParsedUrl url = parseUrl(request.url);
    if (!url.ok) {
        response.error = url.error;
        return response;
    }

    CFHandle<CFStringRef> host(makeString(url.host));
    if (!host) {
        response.error = "The endpoint host is not a valid domain name";
        return response;
    }

    CFReadStreamRef read_raw = nullptr;
    CFWriteStreamRef write_raw = nullptr;
    // Created without callbacks and driven directly below, so a refused
    // connection is reported here rather than as a stream that never opens.
    CFStreamCreatePairWithSocketToHost(kCFAllocatorDefault, host.get(),
                                       static_cast<UInt32>(url.port), &read_raw, &write_raw);
    CFHandle<CFReadStreamRef> read(read_raw);
    CFHandle<CFWriteStreamRef> write(write_raw);
    if (!read || !write) {
        response.error = "The connection to " + url.host + " could not be started";
        return response;
    }

    if (url.tls) {
        CFHandle<CFMutableDictionaryRef> settings(
            CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks,
                                      &kCFTypeDictionaryValueCallBacks));
        if (settings) {
            // Chain validation stays on: a transcription must not be handed to
            // whoever answers for the provider's name.
            CFDictionarySetValue(settings.get(), kCFStreamSSLLevel,
                                 kCFStreamSocketSecurityLevelNegotiatedSSL);
            CFDictionarySetValue(settings.get(), kCFStreamSSLPeerName, host.get());
            CFDictionarySetValue(settings.get(), kCFStreamSSLValidatesCertificateChain, kCFBooleanTrue);
            CFReadStreamSetProperty(read.get(), kCFStreamPropertySSLSettings, settings.get());
            CFWriteStreamSetProperty(write.get(), kCFStreamPropertySSLSettings, settings.get());
        }
    }

    CFReadStreamOpen(read.get());
    CFWriteStreamOpen(write.get());

    std::string wire = buildHttpRequest(url, request);
    const char* data = wire.data();
    size_t remaining = wire.size();
    std::string received;
    std::vector<UInt8> buffer(32 * 1024);
    int timeout_seconds = request.timeout_seconds > 0 ? request.timeout_seconds : 120;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_seconds);
    auto last_received = std::chrono::steady_clock::now();
    bool failed = false;
    std::string stream_error;

    while (std::chrono::steady_clock::now() < deadline) {
        bool progressed = false;

        if (remaining > 0) {
            CFIndex chunk = static_cast<CFIndex>(std::min<size_t>(remaining, 1 << 20));
            CFIndex written = CFWriteStreamWrite(write.get(), reinterpret_cast<const UInt8*>(data), chunk);
            if (written < 0) {
                response.error = streamFailureMessage(read.get(), write.get(),
                                                      "The connection failed while sending the recording");
                failed = true;
                break;
            }
            data += written;
            remaining -= static_cast<size_t>(written);
            progressed = true;
        }

        // Reads are interleaved with writes because the request is large enough
        // that a reply can start arriving before the last byte is sent.
        if (CFReadStreamHasBytesAvailable(read.get())) {
            CFIndex count = CFReadStreamRead(read.get(), buffer.data(), static_cast<CFIndex>(buffer.size()));
            if (count < 0) {
                response.error = streamFailureMessage(read.get(), write.get(),
                                                      "The connection failed while reading the reply");
                failed = true;
                break;
            }
            if (count > 0) {
                received.append(reinterpret_cast<const char*>(buffer.data()), static_cast<size_t>(count));
                last_received = std::chrono::steady_clock::now();
                progressed = true;
            }
        }

        bool request_sent = remaining == 0;
        if (responseLooksComplete(received, request_sent)) break;

        if (!progressed) {
            CFStreamStatus status = CFReadStreamGetStatus(read.get());
            if (statusIsFinished(status)) {
                // Whatever the stack says about the failure is more useful than
                // a generic message, so it is captured before the streams close.
                stream_error = streamFailureMessage(read.get(), write.get(), "");
                break;
            }
            // A reply that has stopped arriving but already started is finished
            // for our purposes; waiting out the whole timeout helps nobody.
            if (request_sent && !received.empty() &&
                std::chrono::steady_clock::now() - last_received > std::chrono::milliseconds(750)) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }

    CFReadStreamClose(read.get());
    CFWriteStreamClose(write.get());

    if (failed) return response;

    // Nothing arrived in the time allowed. Saying so is more useful than
    // reporting a malformed response, because the reply may still be on its way.
    const bool deadline_reached = std::chrono::steady_clock::now() >= deadline;

    if (remaining > 0 && received.empty()) {
        if (!stream_error.empty()) {
            response.error = stream_error;
        } else {
            response.error = remaining == wire.size()
                ? "The provider could not be reached"
                : "The connection to the provider ended while sending the recording";
        }
        return response;
    }

    if (deadline_reached && received.empty()) {
        response.error = "The provider did not answer within " +
                         std::to_string(timeout_seconds) + "s";
        return response;
    }

    HttpResponse parsed = parseHttpResponse(received);
    if (parsed.status_code == 0) {
        parsed.error = deadline_reached
            ? "The provider's reply did not finish within " +
                  std::to_string(timeout_seconds) + "s"
            : parsed.error;
    }
    return parsed;
}

#else

// Non-Apple builds have no transport. Requests fail with a clear message
// instead of pretending to succeed, and the parsing above stays available.
HttpResponse httpRequest(const HttpRequest& request) {
    HttpResponse response;
    ParsedUrl url = parseUrl(request.url);
    response.error = url.ok ? "Cloud transcription needs the macOS networking stack"
                            : url.error;
    return response;
}

#endif

}

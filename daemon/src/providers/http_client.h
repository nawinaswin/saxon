#pragma once

#include <string>
#include <utility>
#include <vector>

namespace saxon {

// One HTTP/1.1 exchange, done in the daemon's own process. Transport problems
// are reported through HttpResponse::error with a zero status code rather than
// by throwing, so every failure ends up on the same path as an HTTP error.
struct HttpResponse {
    int status_code = 0;
    std::string body;
    std::string error;
};

struct HttpRequest {
    std::string url;
    std::string method = "POST";
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    int timeout_seconds = 120;
};

// An absolute http:// or https:// URL taken apart into what the socket needs.
struct ParsedUrl {
    bool ok = false;
    std::string error;
    bool tls = true;
    std::string host;
    int port = 443;
    std::string path = "/";
};

// A malformed URL is rejected here with the same message it would get from the
// socket, so the setting can be checked without waiting for a failed request.
ParsedUrl parseUrl(const std::string& url);

// Serialise a request into HTTP/1.1 wire format, including the body and a
// Content-Length. The connection is asked to close, which is what makes the
// end of a response unambiguous without a persistent connection.
std::string buildHttpRequest(const ParsedUrl& url, const HttpRequest& request);

// Split a raw response into its status code and body, decoding chunked
// transfer encoding when the server used it.
HttpResponse parseHttpResponse(const std::string& raw);

// Send one request and read the reply. Uses the system's networking stack, so
// nothing outside this process and the provider is involved.
HttpResponse httpRequest(const HttpRequest& request);

}

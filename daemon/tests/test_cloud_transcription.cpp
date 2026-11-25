// Cloud transcription covers three layers that can each be wrong on their own:
// the endpoint a provider resolves to, the exact multipart bytes that go on the
// wire, and the reading of what comes back. All three are checked here without
// touching the network, so a broken request is caught by the test suite instead
// of by a user's first dictation.

#include "backends/cloud/cloud_transcriber.h"
#include "config/config.h"
#include "providers/http_client.h"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include <stdlib.h>
#include <unistd.h>

using saxon::CloudConfig;
using saxon::Config;
using saxon::DaemonConfig;
using saxon::HttpRequest;
using saxon::HttpResponse;
using saxon::ParsedUrl;
using saxon::TranscriptionResult;

namespace {

bool contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

void testParseUrl() {
    // The defaults a provider base URL implies, since the daemon has to know
    // where to connect without being told a port.
    ParsedUrl url = saxon::parseUrl("https://api.groq.com/openai/v1/audio/transcriptions");
    assert(url.ok);
    assert(url.tls);
    assert(url.host == "api.groq.com");
    assert(url.port == 443);
    assert(url.path == "/openai/v1/audio/transcriptions");

    url = saxon::parseUrl("http://127.0.0.1:8080/v1");
    assert(url.ok);
    assert(!url.tls);
    assert(url.host == "127.0.0.1");
    assert(url.port == 8080);
    assert(url.path == "/v1");

    // A bare host still has to produce a usable request target.
    url = saxon::parseUrl("http://localhost");
    assert(url.ok);
    assert(url.port == 80);
    assert(url.path == "/");

    url = saxon::parseUrl("https://gateway.internal:9443/openai/v1");
    assert(url.ok);
    assert(url.port == 9443);

    url = saxon::parseUrl("http://[::1]:9000/v1");
    assert(url.ok);
    assert(url.host == "::1");
    assert(url.port == 9000);

    // Everything below has to be refused with a message, not silently repaired.
    assert(!saxon::parseUrl("").ok);
    assert(!saxon::parseUrl("api.groq.com/v1").ok);
    assert(!saxon::parseUrl("ftp://api.groq.com/v1").ok);
    assert(!saxon::parseUrl("https://").ok);
    assert(!saxon::parseUrl("https://host:notaport/v1").ok);
    assert(!saxon::parseUrl("https://host:70000/v1").ok);
    // A key in the URL would end up in logs and error messages.
    assert(!saxon::parseUrl("https://key@api.groq.com/v1").ok);

    std::cout << "testParseUrl passed\n";
}

void testBuildHttpRequest() {
    ParsedUrl url = saxon::parseUrl("https://api.groq.com/openai/v1/audio/transcriptions");
    HttpRequest request;
    request.url = "https://api.groq.com/openai/v1/audio/transcriptions";
    request.headers = {
        {"Authorization", "Bearer secret"},
        {"Content-Type", "multipart/form-data; boundary=abc"},
    };
    request.body = "hello";

    std::string wire = saxon::buildHttpRequest(url, request);
    assert(contains(wire, "POST /openai/v1/audio/transcriptions HTTP/1.1\r\n"));
    assert(contains(wire, "Host: api.groq.com\r\n"));
    assert(contains(wire, "Authorization: Bearer secret\r\n"));
    assert(contains(wire, "Content-Length: 5\r\n"));
    assert(contains(wire, "\r\n\r\nhello"));

    // The default port is not spelled out, so the Host header stays the name
    // the certificate was issued for.
    assert(!contains(wire, "Host: api.groq.com:443"));

    // A non-default port has to reach the server, or a local gateway on 8080
    // would be looked for on 443.
    ParsedUrl local = saxon::parseUrl("http://127.0.0.1:8080/v1/audio/transcriptions");
    std::string local_wire = saxon::buildHttpRequest(local, request);
    assert(contains(local_wire, "Host: 127.0.0.1:8080\r\n"));

    // The length is always the one the body actually has, whatever the caller
    // claimed, because a wrong length truncates or hangs the upload.
    HttpRequest mismatched = request;
    mismatched.headers.push_back({"Content-Length", "999"});
    assert(contains(saxon::buildHttpRequest(url, mismatched), "Content-Length: 5\r\n"));
    assert(!contains(saxon::buildHttpRequest(url, mismatched), "999"));

    std::cout << "testBuildHttpRequest passed\n";
}

void testParseHttpResponse() {
    HttpResponse response = saxon::parseHttpResponse(
        "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 13\r\n\r\n{\"text\":\"hi\"}");
    assert(response.error.empty());
    assert(response.status_code == 200);
    assert(response.body == "{\"text\":\"hi\"}");

    response = saxon::parseHttpResponse("HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\n\r\n");
    assert(response.status_code == 401);

    // Chunked replies are decoded, or the transcription would be read out of
    // what is really the framing. The two chunks are eight and five bytes.
    response = saxon::parseHttpResponse(
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
        "8\r\n{\"text\":\r\n5\r\n\"hi\"}\r\n0\r\n\r\n");
    assert(response.status_code == 200);
    assert(response.body == "{\"text\":\"hi\"}");

    // A bare-newline header block is tolerated because some gateways send one.
    response = saxon::parseHttpResponse("HTTP/1.1 200 OK\nContent-Length: 2\n\n{}");
    assert(response.status_code == 200);
    assert(response.body == "{}");

    // Nothing that arrives has to be reported as a failure rather than as an
    // empty transcription.
    assert(!saxon::parseHttpResponse("").error.empty());
    assert(!saxon::parseHttpResponse("not http at all\r\n\r\n{}").error.empty());
    assert(!saxon::parseHttpResponse("garbage without a header break").error.empty());

    std::cout << "testParseHttpResponse passed\n";
}

void testEndpointResolution() {
    assert(saxon::cloudTranscriptionEndpoint("groq", "") ==
           "https://api.groq.com/openai/v1/audio/transcriptions");
    assert(saxon::cloudTranscriptionEndpoint("openai", "") ==
           "https://api.openai.com/v1/audio/transcriptions");

    // A typed URL replaces the provider default entirely, which is how a
    // self-hosted gateway or a proxy is used.
    assert(saxon::cloudTranscriptionEndpoint("groq", "https://proxy.internal/openai/v1") ==
           "https://proxy.internal/openai/v1/audio/transcriptions");
    assert(saxon::cloudTranscriptionEndpoint("custom", "http://localhost:8080/v1") ==
           "http://localhost:8080/v1/audio/transcriptions");

    // A trailing slash must not produce a doubled separator, which providers
    // answer with a redirect the upload cannot follow.
    assert(saxon::cloudTranscriptionEndpoint("custom", "http://localhost:8080/v1/") ==
           "http://localhost:8080/v1/audio/transcriptions");
    assert(saxon::cloudTranscriptionEndpoint("custom", "http://localhost:8080/v1///") ==
           "http://localhost:8080/v1/audio/transcriptions");
    assert(saxon::cloudTranscriptionEndpoint("groq", "  https://api.groq.com/openai/v1  ") ==
           "https://api.groq.com/openai/v1/audio/transcriptions");

    // Custom has no default, so it is unusable until a URL is supplied.
    assert(saxon::cloudTranscriptionEndpoint("custom", "").empty());
    assert(saxon::cloudTranscriptionEndpoint("nonsense", "").empty());

    assert(!saxon::cloudProviders().empty());
    std::cout << "testEndpointResolution passed\n";
}

void testModelForDuration() {
    CloudConfig config;
    config.model = "whisper-large-v3-turbo";
    config.long_model = "whisper-large-v3";
    config.long_recording_seconds = 1000;

    // The accuracy-first model only takes over past the threshold, which keeps
    // short dictation quick.
    assert(saxon::cloudModelForDuration(config, 5) == "whisper-large-v3-turbo");
    assert(saxon::cloudModelForDuration(config, 1000) == "whisper-large-v3-turbo");
    assert(saxon::cloudModelForDuration(config, 1001) == "whisper-large-v3");

    config.long_recording_seconds = 0;
    assert(saxon::cloudModelForDuration(config, 1) == "whisper-large-v3");

    std::cout << "testModelForDuration passed\n";
}

void testMultipartBody() {
    const std::string boundary = "SaxonFormBoundary0123";
    std::vector<uint8_t> audio = {'R', 'I', 'F', 'F', 0x00, 0xff, '"', '\n'};

    std::string body = saxon::buildTranscriptionBody(boundary, audio, "whisper-large-v3-turbo",
                                                      "Saxon, Kubernetes");

    assert(contains(body, "--" + boundary + "\r\n"));
    assert(contains(body, "Content-Disposition: form-data; name=\"file\"; filename=\"recording.wav\""));
    assert(contains(body, "Content-Type: audio/wav\r\n"));
    // The audio is sent byte for byte; a mangled sample is a wrong transcription.
    assert(contains(body, std::string(reinterpret_cast<const char*>(audio.data()), audio.size())));
    assert(contains(body, "Content-Disposition: form-data; name=\"model\"\r\n\r\nwhisper-large-v3-turbo\r\n"));
    assert(contains(body, "Content-Disposition: form-data; name=\"prompt\"\r\n\r\nSaxon, Kubernetes\r\n"));
    // The closing boundary has to be the last thing in the body, or the provider
    // waits for more data instead of parsing what it has.
    assert(contains(body, "\r\n--" + boundary + "--\r\n"));
    const std::string closing = "--" + boundary + "--\r\n";
    assert(body.size() >= closing.size());
    assert(body.compare(body.size() - closing.size(), closing.size(), closing) == 0);

    // A blank prompt is left out rather than sent as an empty hint, and the file
    // part still comes first either way.
    std::string without_prompt =
        saxon::buildTranscriptionBody(boundary, audio, "whisper-large-v3", "");
    assert(!contains(without_prompt, "name=\"prompt\""));
    assert(contains(without_prompt, "\r\n--" + boundary + "\r\n"));
    assert(without_prompt.find("name=\"file\"") < without_prompt.find("name=\"model\""));

    // An empty audio buffer must not read past its own start.
    std::string empty = saxon::buildTranscriptionBody(boundary, {}, "m", "");
    assert(contains(empty, "--" + boundary + "--\r\n"));

    std::cout << "testMultipartBody passed\n";
}

void testResponseParsing() {
    TranscriptionResult result = saxon::parseTranscriptionResponse(
        "{\"text\":\" Hello there\",\"language\":\"english\",\"duration\":1.2}", 200);
    assert(result.success);
    // Providers pad the text with a leading space, which would be pasted as
    // stray indentation at the cursor.
    assert(result.text == "Hello there");

    result = saxon::parseTranscriptionResponse("{\"text\":\"\"}", 200);
    assert(result.success);
    assert(result.text.empty());

    // Escapes inside the transcription must be resolved, or the user gets the
    // raw escape sequence pasted into their document.
    result = saxon::parseTranscriptionResponse("{\"text\":\"say \\\"hi\\\"\\nthen stop\"}", 200);
    assert(result.success);
    assert(result.text == "say \"hi\"\nthen stop");

    // The provider's own explanation is far more useful than "HTTP 401".
    result = saxon::parseTranscriptionResponse(
        "{\"error\":{\"message\":\"Invalid API Key\",\"type\":\"invalid_request_error\"}}", 401);
    assert(!result.success);
    assert(result.error_message == "Invalid API Key");

    result = saxon::parseTranscriptionResponse("{\"error\":\"model not found\"}", 404);
    assert(!result.success);
    assert(result.error_message == "model not found");

    // An error with nothing readable in it still has to name the status.
    result = saxon::parseTranscriptionResponse("<html>502</html>", 502);
    assert(!result.success);
    assert(contains(result.error_message, "502"));

    // A 200 that carries no transcription is a failure, not an empty clipboard.
    result = saxon::parseTranscriptionResponse("{\"unexpected\":true}", 200);
    assert(!result.success);
    assert(!result.error_message.empty());

    // A request that never reached a provider is reported before parsing.
    result = saxon::parseTranscriptionResponse("", 0);
    assert(!result.success);

    std::cout << "testResponseParsing passed\n";
}

void testConfigParsing() {
    char pattern[] = "/tmp/saxon-cloud-test-XXXXXX";
    char* created = mkdtemp(pattern);
    assert(created);
    std::filesystem::path directory(created);
    std::filesystem::path path = directory / "config.json";

    auto loadWith = [&](const std::string& document) {
        std::ofstream file(path);
        file << document;
        file.close();
        return Config::load(path.string());
    };

    // A document with no cloud section at all keeps every default.
    DaemonConfig config = loadWith("{\"daemon\":{\"socket_path\":\"/tmp/x.sock\"}}");
    assert(!config.cloud.enabled);
    assert(config.cloud.api_key.empty());
    assert(config.cloud.model == "whisper-large-v3-turbo");
    assert(config.cloud.long_model == "whisper-large-v3");
    assert(config.cloud.long_recording_seconds == 1000);
    assert(config.cloud.timeout_seconds == 120);

    config = loadWith(
        "{\"cloud\":{"
        "\"enabled\":true,"
        "\"provider\":\"groq\","
        "\"base_url\":\"https://proxy.internal/openai/v1\","
        "\"api_key\":\"gsk-test-key\","
        "\"model\":\"whisper-large-v3-turbo\","
        "\"long_model\":\"whisper-large-v3\","
        "\"long_recording_seconds\":45,"
        "\"prompt\":\"Saxon, Xcode\","
        "\"timeout_seconds\":90}}");
    assert(config.cloud.enabled);
    assert(config.cloud.provider == "groq");
    assert(config.cloud.base_url == "https://proxy.internal/openai/v1");
    assert(config.cloud.api_key == "gsk-test-key");
    assert(config.cloud.long_recording_seconds == 45);
    assert(config.cloud.prompt == "Saxon, Xcode");
    assert(config.cloud.timeout_seconds == 90);

    // A value that is only a substring of another must not satisfy a lookup, and
    // the same key in another section must not leak in.
    config = loadWith(
        "{\"whisper\":{\"provider\":\"local-only\"},"
        "\"audio\":{\"model\":\"ggml-tiny.bin\"},"
        "\"cloud\":{\"provider\":\"openai\",\"api_key\":\"sk-1\"}}");
    assert(config.cloud.provider == "openai");
    assert(config.cloud.api_key == "sk-1");
    assert(config.cloud.model == "whisper-large-v3-turbo");

    // Blanks and impossible numbers fall back rather than being honoured, since
    // both would fail every request in a way that looks like a network fault.
    config = loadWith("{\"cloud\":{\"model\":\"\",\"long_model\":\"\",\"timeout_seconds\":0}}");
    assert(config.cloud.model == "whisper-large-v3-turbo");
    assert(config.cloud.long_model == "whisper-large-v3");
    assert(config.cloud.timeout_seconds == 120);

    // Escapes survive the round trip, so a key or URL is never truncated at its
    // first backslash.
    config = loadWith("{\"cloud\":{\"base_url\":\"https://host/v1?a=\\\"b\\\"\"}}");
    assert(config.cloud.base_url == "https://host/v1?a=\"b\"");

    std::filesystem::remove_all(directory);
    std::cout << "testConfigParsing passed\n";
}

void testConfigWriting() {
    char pattern[] = "/tmp/saxon-cloud-write-XXXXXX";
    char* created = mkdtemp(pattern);
    assert(created);
    std::filesystem::path directory(created);
    std::filesystem::path path = directory / "config.json";

    // A cloud section that is not there yet is created, key by key.
    {
        std::ofstream file(path);
        file << "{\n  \"daemon\": {\n    \"debug\": false\n  }\n}\n";
        file.close();
    }
    assert(Config::updateStringSetting(path.string(), "cloud", "provider", "groq"));
    assert(Config::updateStringSetting(path.string(), "cloud", "api_key", "gsk-live"));
    assert(Config::updateBoolSetting(path.string(), "cloud", "enabled", true));
    assert(Config::updateIntSetting(path.string(), "cloud", "long_recording_seconds", 60));

    DaemonConfig config = Config::load(path.string());
    assert(config.cloud.provider == "groq");
    assert(config.cloud.api_key == "gsk-live");
    assert(config.cloud.enabled);
    assert(config.cloud.long_recording_seconds == 60);
    // Nothing else in the document was disturbed.
    assert(!config.debug);

    // Writing the same key again replaces it in place instead of appending a
    // duplicate the reader would then see twice.
    assert(Config::updateStringSetting(path.string(), "cloud", "api_key", "gsk-rotated"));
    config = Config::load(path.string());
    assert(config.cloud.api_key == "gsk-rotated");

    std::string document;
    {
        std::ifstream file(path);
        std::string line;
        while (std::getline(file, line)) document += line + "\n";
    }
    int occurrences = 0;
    for (size_t pos = document.find("\"api_key\""); pos != std::string::npos;
         pos = document.find("\"api_key\"", pos + 1)) {
        ++occurrences;
    }
    assert(occurrences == 1);

    // A value with a quote in it has to be stored so it reads back unchanged.
    assert(Config::updateStringSetting(path.string(), "cloud", "prompt", "say \"hello\" now"));
    config = Config::load(path.string());
    assert(config.cloud.prompt == "say \"hello\" now");

    // Replacing an already escaped value must not leave its old suffix behind.
    assert(Config::updateStringSetting(path.string(), "cloud", "prompt", "second\nquoted \"value\"\x01"));
    assert(Config::load(path.string()).cloud.prompt == "second\nquoted \"value\"\x01");
    assert(Config::updateStringSetting(path.string(), "whisper", "model_dir", "/tmp/quoted \"models\"/café"));
    assert(Config::load(path.string()).whisper.model_dir == "/tmp/quoted \"models\"/café");
    { std::ofstream file(path); file << "{}"; }
    assert(Config::updateStringSetting(path.string(), "cloud", "prompt", "first"));
    assert(Config::load(path.string()).cloud.prompt == "first");
    { std::ofstream file(path); file << "{\"cloud\":{}}"; }
    assert(Config::updateStringSetting(path.string(), "cloud", "prompt", "first in section"));
    assert(Config::load(path.string()).cloud.prompt == "first in section");

    std::filesystem::remove_all(directory);
    std::cout << "testConfigWriting passed\n";
}

void testTranscriberConfiguration() {
    saxon::CloudTranscriber transcriber;
    CloudConfig config;
    config.enabled = true;
    config.api_key = "gsk-test";
    transcriber.configure(config);
    assert(transcriber.isConfigured());

    // Turning it off is what actually stops requests, even with a key saved.
    CloudConfig disabled = config;
    disabled.enabled = false;
    transcriber.configure(disabled);
    assert(!transcriber.isConfigured());

    // A key with no resolvable endpoint is not usable either.
    CloudConfig custom;
    custom.enabled = true;
    custom.api_key = "gsk-test";
    custom.provider = "custom";
    custom.base_url = "";
    transcriber.configure(custom);
    assert(!transcriber.isConfigured());

    custom.base_url = "http://localhost:8080/v1";
    transcriber.configure(custom);
    assert(transcriber.isConfigured());
    assert(transcriber.config().provider == "custom");

    // Reconfiguring replaces the whole set, so a removed key cannot survive.
    CloudConfig fresh;
    fresh.enabled = false;
    transcriber.configure(fresh);
    assert(transcriber.config().api_key.empty());
    assert(!transcriber.isConfigured());

    std::cout << "testTranscriberConfiguration passed\n";
}

void testSendWithoutSettings() {
    // Both refusals happen before any socket is opened, so they are reported the
    // same way whether or not a provider was ever reachable.
    CloudConfig config;
    config.provider = "custom";
    config.base_url = "";
    std::vector<uint8_t> wav = {1, 2, 3, 4};
    TranscriptionResult result = saxon::sendTranscriptionRequest(config, wav);
    assert(!result.success);
    assert(contains(result.error_message, "endpoint"));

    config.provider = "groq";
    result = saxon::sendTranscriptionRequest(config, wav);
    assert(!result.success);
    assert(contains(result.error_message, "key"));

    config.api_key = "gsk-test";
    result = saxon::sendTranscriptionRequest(config, {});
    assert(!result.success);
    assert(contains(result.error_message, "audio"));

    std::cout << "testSendWithoutSettings passed\n";
}

} // namespace

int main() {
    testParseUrl();
    testBuildHttpRequest();
    testParseHttpResponse();
    testEndpointResolution();
    testModelForDuration();
    testMultipartBody();
    testResponseParsing();
    testConfigParsing();
    testConfigWriting();
    testTranscriberConfiguration();
    testSendWithoutSettings();
    std::cout << "All cloud transcription tests passed\n";
    return 0;
}

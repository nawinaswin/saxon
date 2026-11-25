#include "ipc/json_fields.h"
#include <charconv>

namespace saxon {

std::string jsonEscape(const std::string& s) {
    std::string result;
    for (char c : s) {
        switch (c) {
            case '"': result += "\\\""; break;
            case '\\': result += "\\\\"; break;
            case '\n': result += "\\n"; break;
            case '\r': result += "\\r"; break;
            case '\t': result += "\\t"; break;
            default: result += c;
        }
    }
    return result;
}

std::string okResponse(const std::string& data) {    if (data.empty()) {
        return "{\"ok\":true}\n";
    }
    return "{\"ok\":true," + data + "}\n";
}

std::string errorResponse(const std::string& error, const std::string& message) {
    return "{\"ok\":false,\"error\":\"" + error + "\",\"message\":\"" + jsonEscape(message) + "\"}\n";
}

size_t findKeyColon(const std::string& json, const std::string& key) {
    const std::string quoted = "\"" + key + "\"";
    size_t pos = json.find(quoted);
    while (pos != std::string::npos) {
        size_t after = pos + quoted.size();
        size_t next = json.find_first_not_of(" \t\n\r", after);
        if (next != std::string::npos && json[next] == ':') {
            return next;
        }
        pos = json.find(quoted, pos + 1);
    }
    return std::string::npos;
}

std::string getJsonValue(const std::string& json, const std::string& key) {
    size_t colon_pos = findKeyColon(json, key);
    if (colon_pos == std::string::npos) return "";

    size_t start = json.find_first_not_of(" \t\n", colon_pos + 1);
    if (start == std::string::npos) return "";

    if (json[start] == '"') {
        size_t end = json.find('"', start + 1);
        if (end == std::string::npos) return "";
        return json.substr(start + 1, end - start - 1);
    }

    size_t end = json.find_first_of(",}\n]", start);
    if (end == std::string::npos) end = json.size();
    return json.substr(start, end - start);
}

bool getJsonBool(const std::string& json, const std::string& key, bool default_val) {
    std::string val = getJsonValue(json, key);
    return val == "true" || val == "1";
}

int getJsonInt(const std::string& json, const std::string& key, int default_val) {
    std::string val = getJsonValue(json, key);
    if (val.empty()) return default_val;
    try { return std::stoi(val); } catch (...) { return default_val; }
}

bool parseWholeNumber(const std::string& value, int& out) {
    if (value.empty()) return false;
    const char* begin = value.data();
    const char* end = begin + value.size();
    auto result = std::from_chars(begin, end, out);
    return result.ec == std::errc() && result.ptr == end;
}

bool hasJsonKey(const std::string& json, const std::string& key) {
    return findKeyColon(json, key) != std::string::npos;
}

std::string trimmed(const std::string& value) {
    size_t start = value.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return {};
    size_t end = value.find_last_not_of(" \t\r\n");
    return value.substr(start, end - start + 1);
}

}

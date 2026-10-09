#pragma once

#include <map>
#include <stdexcept>
#include <string>

namespace saxon {

struct JsonValue {
    enum Type { Other, String, Boolean, Number } type = Other;
    std::string text;
    bool boolean = false;
};

// Decode top-level response fields, validating and skipping nested values.
class JsonReader {
public:
    explicit JsonReader(const std::string& input) : input_(input) {}

    std::map<std::string, JsonValue> object() {
        std::map<std::string, JsonValue> fields;
        expect('{');
        if (!take('}')) {
            do {
                std::string key = string();
                expect(':');
                fields[key] = value(0);
            } while (take(','));
            expect('}');
        }
        whitespace();
        if (pos_ != input_.size()) invalid();
        return fields;
    }

private:
    const std::string& input_;
    size_t pos_ = 0;

    [[noreturn]] static void invalid() {
        throw std::runtime_error("invalid JSON response");
    }

    void whitespace() {
        while (pos_ < input_.size() &&
               (input_[pos_] == ' ' || input_[pos_] == '\t' ||
                input_[pos_] == '\r' || input_[pos_] == '\n')) ++pos_;
    }

    bool take(char c) {
        whitespace();
        if (pos_ < input_.size() && input_[pos_] == c) {
            ++pos_;
            return true;
        }
        return false;
    }

    void expect(char c) {
        if (!take(c)) invalid();
    }

    unsigned hex4() {
        unsigned result = 0;
        for (int i = 0; i < 4; ++i) {
            if (pos_ == input_.size()) invalid();
            char c = input_[pos_++];
            unsigned digit;
            if (c >= '0' && c <= '9') digit = c - '0';
            else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
            else invalid();
            result = result * 16 + digit;
        }
        return result;
    }

    static void appendUtf8(std::string& output, unsigned cp) {
        if (cp <= 0x7f) output += static_cast<char>(cp);
        else if (cp <= 0x7ff) {
            output += static_cast<char>(0xc0 | (cp >> 6));
            output += static_cast<char>(0x80 | (cp & 0x3f));
        } else if (cp <= 0xffff) {
            output += static_cast<char>(0xe0 | (cp >> 12));
            output += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
            output += static_cast<char>(0x80 | (cp & 0x3f));
        } else {
            output += static_cast<char>(0xf0 | (cp >> 18));
            output += static_cast<char>(0x80 | ((cp >> 12) & 0x3f));
            output += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
            output += static_cast<char>(0x80 | (cp & 0x3f));
        }
    }

    std::string string() {
        expect('"');
        std::string result;
        while (pos_ < input_.size()) {
            unsigned char c = input_[pos_++];
            if (c == '"') return result;
            if (c < 0x20) invalid();
            if (c != '\\') {
                result += static_cast<char>(c);
                continue;
            }
            if (pos_ == input_.size()) invalid();
            switch (input_[pos_++]) {
                case '"': result += '"'; break;
                case '\\': result += '\\'; break;
                case '/': result += '/'; break;
                case 'b': result += '\b'; break;
                case 'f': result += '\f'; break;
                case 'n': result += '\n'; break;
                case 'r': result += '\r'; break;
                case 't': result += '\t'; break;
                case 'u': {
                    unsigned cp = hex4();
                    if (cp >= 0xd800 && cp <= 0xdbff) {
                        if (input_.compare(pos_, 2, "\\u") != 0) invalid();
                        pos_ += 2;
                        unsigned low = hex4();
                        if (low < 0xdc00 || low > 0xdfff) invalid();
                        cp = 0x10000 + ((cp - 0xd800) << 10) + low - 0xdc00;
                    } else if (cp >= 0xdc00 && cp <= 0xdfff) invalid();
                    appendUtf8(result, cp);
                    break;
                }
                default: invalid();
            }
        }
        invalid();
    }

    bool digit() const {
        return pos_ < input_.size() && input_[pos_] >= '0' && input_[pos_] <= '9';
    }

    void digits() {
        if (!digit()) invalid();
        while (digit()) ++pos_;
    }

    JsonValue value(unsigned depth) {
        if (depth > 128) invalid();
        whitespace();
        if (pos_ == input_.size()) invalid();
        if (input_[pos_] == '"') return {JsonValue::String, string(), false};
        if (take('{')) {
            if (!take('}')) {
                do {
                    string();
                    expect(':');
                    value(depth + 1);
                } while (take(','));
                expect('}');
            }
        } else if (take('[')) {
            if (!take(']')) {
                do { value(depth + 1); } while (take(','));
                expect(']');
            }
        } else if (input_.compare(pos_, 4, "true") == 0) {
            pos_ += 4;
            return {JsonValue::Boolean, {}, true};
        } else if (input_.compare(pos_, 5, "false") == 0) {
            pos_ += 5;
            return {JsonValue::Boolean, {}, false};
        } else if (input_.compare(pos_, 4, "null") == 0) {
            pos_ += 4;
        } else {
            // JSON numbers: optional sign, integer, fraction, exponent.
            const size_t start = pos_;
            if (input_[pos_] == '-') ++pos_;
            if (pos_ < input_.size() && input_[pos_] == '0') ++pos_;
            else digits();
            if (pos_ < input_.size() && input_[pos_] == '.') {
                ++pos_;
                digits();
            }
            if (pos_ < input_.size() && (input_[pos_] == 'e' || input_[pos_] == 'E')) {
                ++pos_;
                if (pos_ < input_.size() && (input_[pos_] == '+' || input_[pos_] == '-')) ++pos_;
                digits();
            }
            return {JsonValue::Number, input_.substr(start, pos_ - start), false};
        }
        return {};
    }
};

} // namespace saxon

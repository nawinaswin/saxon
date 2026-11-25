#include "backends/recognition_delta.h"
#include <algorithm>
#include <cctype>
#include <vector>

namespace saxon {
namespace {
struct Word {
    std::string key;
    size_t end;
};

std::string trim(std::string text) {
    const auto start = text.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return {};
    text.erase(0, start);
    text.erase(text.find_last_not_of(" \t\r\n") + 1);
    return text;
}

std::vector<Word> words(const std::string& text) {
    std::vector<Word> result;
    size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i]))) ++i;
        const size_t start = i;
        while (i < text.size() && !std::isspace(static_cast<unsigned char>(text[i]))) ++i;
        if (i == start) break;
        std::string key;
        for (size_t j = start; j < i; ++j) {
            const auto c = static_cast<unsigned char>(text[j]);
            if (!std::ispunct(c)) key += static_cast<char>(std::tolower(c));
        }
        result.push_back({key, i});
    }
    return result;
}
}

std::string newlyCommittedText(const std::string& previous, const std::string& hypothesis,
                               bool sliding_window) {
    const std::string current = trim(hypothesis);
    if (current.empty()) return {};
    if (previous.empty()) return current;
    if (current.compare(0, previous.size(), previous) == 0) return current.substr(previous.size());
    if (!sliding_window && previous.compare(0, current.size(), current) == 0) return {};

    const auto old_words = words(previous);
    const auto new_words = words(current);
    // Align the previous hypothesis with a prefix of the new one. Substitutions
    // are revisions of text already delivered, not permission to type it twice.
    // A sliding window may drop old leading words at no cost. Positive match
    // scores retain a substantial overlap instead of preferring an empty match.
    std::vector<int> row(new_words.size() + 1), next(row.size());
    for (size_t j = 0; j < row.size(); ++j) row[j] = -2 * static_cast<int>(j);
    for (size_t i = 1; i <= old_words.size(); ++i) {
        next[0] = sliding_window ? 0 : -2 * static_cast<int>(i);
        for (size_t j = 1; j < row.size(); ++j) {
            const bool match = old_words[i - 1].key == new_words[j - 1].key;
            next[j] = std::max({row[j - 1] + (match ? 3 : -2), row[j] - 2, next[j - 1] - 2});
        }
        row.swap(next);
    }
    size_t boundary = 0;
    for (size_t j = 1; j < row.size(); ++j) {
        if (row[j] >= row[boundary]) boundary = j;
    }
    if (!boundary || (sliding_window && row[boundary] <= 0)) return {};
    return current.substr(new_words[boundary - 1].end);
}

}

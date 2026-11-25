#pragma once
#include <string>

namespace saxon {
// Append only new words from a revised hypothesis, including sliding windows.
// Previously delivered words are never deleted or retyped.
std::string newlyCommittedText(const std::string& previous, const std::string& hypothesis,
                               bool sliding_window = false);
}

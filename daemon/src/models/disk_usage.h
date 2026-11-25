#pragma once
#include <filesystem>
#include <cstdint>

namespace saxon {
int64_t fileSizeOrZero(const std::filesystem::path& path);
int64_t directorySizeOrZero(const std::filesystem::path& path);
int64_t availableDiskBytesOrZero(const std::filesystem::path& path);
}

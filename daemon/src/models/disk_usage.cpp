#include "models/disk_usage.h"

namespace saxon {

int64_t fileSizeOrZero(const std::filesystem::path& path) {
    std::error_code error;
    auto size = std::filesystem::file_size(path, error);
    if (error) return 0;
    return static_cast<int64_t>(size);
}

int64_t directorySizeOrZero(const std::filesystem::path& dir) {
    std::error_code error;
    if (!std::filesystem::is_directory(dir, error)) return 0;
    int64_t total = 0;
    std::filesystem::recursive_directory_iterator it(dir, error);
    std::filesystem::recursive_directory_iterator end;
    for (; it != end && !error; it.increment(error)) {
        std::error_code entry_error;
        if (it->is_regular_file(entry_error)) {
            total += fileSizeOrZero(it->path());
        }
    }
    return total;
}

int64_t availableDiskBytesOrZero(const std::filesystem::path& dir) {
    std::error_code error;
    auto space = std::filesystem::space(dir, error);
    if (error) return 0;
    return static_cast<int64_t>(space.available);
}

}

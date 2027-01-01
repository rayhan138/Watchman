#pragma once

#include <windows.h>
#include <filesystem>
#include <iterator>
#include <system_error>

namespace Watchman {

// A reader can briefly hold the new directory without FILE_SHARE_DELETE.
// Retry only the final move. Never repeat the import or replace another profile.
template<class Wait>
void CommitProfileDirectory(const std::filesystem::path& stage,
                            const std::filesystem::path& output, Wait wait) {
    constexpr DWORD delaysMs[] = {50, 100, 200, 400, 800};
    for (size_t attempt = 0; ; ++attempt) {
        if (MoveFileExW(stage.c_str(), output.c_str(), 0)) return;
        const DWORD error = GetLastError();
        const bool possiblyLocked = error == ERROR_ACCESS_DENIED ||
            error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION;
        if (!possiblyLocked || attempt == std::size(delaysMs) ||
            GetFileAttributesW(output.c_str()) != INVALID_FILE_ATTRIBUTES) {
            throw std::filesystem::filesystem_error("Could not finish setting up the Watchman folder",
                stage, output, std::error_code(static_cast<int>(error), std::system_category()));
        }
        wait(delaysMs[attempt]);
    }
}

} // namespace Watchman

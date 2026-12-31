#pragma once
#include <cstdint>
#include <string>

namespace WatchmanApps {
struct Process {
    uint32_t pid = 0;
    uint64_t received = 0, sent = 0;
    bool running = false;
};

inline std::wstring Identity(const std::wstring& path, uint32_t pid, uint64_t created) {
    // Keep different installations of the same filename separate. An unreadable
    // path is never a reason to merge unrelated processes by display name.
    return path.empty() ? L"pid/" + std::to_wstring(pid) + L"/" + std::to_wstring(created) : path;
}
inline std::wstring FileName(const std::wstring& path) {
    return path.substr(path.find_last_of(L"\\/") + 1);
}
inline bool LocalPath(const std::wstring& path) {
    return path.size() > 3 && ((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')) &&
        path[1] == L':' && path[2] == L'\\' && path.find_first_of(L":/\"",2) == path.npos;
}
inline bool PredatesProcess(uint64_t first_event, uint64_t created) {
    return first_event && created && first_event < created;
}
} // namespace WatchmanApps

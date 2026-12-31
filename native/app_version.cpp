#include "app_version.h"

#ifdef _WIN32
#include <windows.h>
#include <winver.h>
#include <vector>
#endif

namespace WatchmanVersion {
namespace {
struct ProductVersion {
    std::optional<Number> number;
    std::wstring label;
};

ProductVersion ReadVersion() {
#ifdef _WIN32
    // Installed/custom paths can exceed MAX_PATH and contain non-ASCII names.
    std::vector<wchar_t> path(32768);
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) return {};

    DWORD unused = 0;
    const DWORD size = GetFileVersionInfoSizeW(path.data(), &unused);
    if (size == 0) return {};
    std::vector<BYTE> resource(size);
    if (!GetFileVersionInfoW(path.data(), 0, size, resource.data())) return {};

    VS_FIXEDFILEINFO* info = nullptr;
    UINT info_size = 0;
    if (!VerQueryValueW(resource.data(), L"\\", reinterpret_cast<void**>(&info), &info_size) ||
        !info || info_size < sizeof(VS_FIXEDFILEINFO) || info->dwSignature != 0xFEEF04BD) {
        return {};
    }
    const Number number{HIWORD(info->dwProductVersionMS), LOWORD(info->dwProductVersionMS),
        HIWORD(info->dwProductVersionLS), LOWORD(info->dwProductVersionLS)};
    auto label = FormatLabel(number);
    // Windows' fixed numeric fields cannot distinguish successive prereleases.
    // Keep the numeric updater value and show the actual test suffix in Settings.
    wchar_t* text = nullptr;
    UINT chars = 0;
    if ((info->dwFileFlags & VS_FF_PRERELEASE) &&
        VerQueryValueW(resource.data(), L"\\StringFileInfo\\040904b0\\ProductVersion",
            reinterpret_cast<void**>(&text), &chars) && text && chars && text[chars - 1] == 0) {
        const auto display = L"Version " + std::wstring(text, chars - 1);
        if (display.rfind(label + L"-", 0) == 0) label = display;
    }
    return {number, label};
#else
    // Portable tests exercise formatting and the honest unversioned fallback.
    return {};
#endif
}
const ProductVersion& Product() {
    static const auto version = ReadVersion();
    return version;
}
} // namespace

const std::optional<Number>& Current() {
    return Product().number;
}

const std::wstring& Label() {
    static const std::wstring unavailable = unavailable_label;
    return Current() ? Product().label : unavailable;
}

} // namespace WatchmanVersion

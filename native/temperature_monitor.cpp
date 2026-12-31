#include "temperature_monitor.h"
#include "temperature_provider.h"
#include <windows.h>
#include <winhttp.h>
#include <roapi.h>
#include <chrono>
#include <memory>

namespace {
using namespace WatchmanSensors;

struct InternetCloser {
    void operator()(void* handle) const { if (handle) WinHttpCloseHandle(handle); }
};
using InternetHandle = std::unique_ptr<void, InternetCloser>;

// Read-only, fixed IPv4 loopback endpoint. Never use the user's HTTP proxy,
// follow redirects to another host, send credentials, or fetch code/drivers.
std::wstring ReadLocalHardwareMonitor() {
    InternetHandle session(WinHttpOpen(L"Watchman/2.0 sensors", WINHTTP_ACCESS_TYPE_NO_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session || !WinHttpSetTimeouts(session.get(), 250, 250, 250, 250)) return {};
    InternetHandle connection(WinHttpConnect(session.get(), L"127.0.0.1", 8085, 0));
    if (!connection) return {};
    InternetHandle request(WinHttpOpenRequest(connection.get(), L"GET", L"/data.json", nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0));
    DWORD disabled = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    if (!request || !WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled))) return {};
    DWORD no_auth = WINHTTP_AUTOLOGON_SECURITY_LEVEL_HIGH;
    if (!WinHttpSetOption(request.get(), WINHTTP_OPTION_AUTOLOGON_POLICY, &no_auth, sizeof(no_auth))) return {};
    const ULONGLONG deadline = GetTickCount64() + 1500;
    if (!WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) || !WinHttpReceiveResponse(request.get(), nullptr)) return {};
    DWORD status = 0, status_size = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size, WINHTTP_NO_HEADER_INDEX) || status != 200) return {};
    std::string response;
    char buffer[8192];
    for (;;) {
        if (GetTickCount64() >= deadline) return {};
        DWORD received = 0;
        if (!WinHttpReadData(request.get(), buffer, sizeof(buffer), &received)) return {};
        if (received == 0) break;
        if (response.size() + received > 1024 * 1024) return {};
        response.append(buffer, received);
    }
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        response.data(), static_cast<int>(response.size()), nullptr, 0);
    if (length <= 0) return {};
    std::wstring json(static_cast<size_t>(length), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, response.data(),
            static_cast<int>(response.size()), json.data(), length) != length) return {};
    return json;
}

} // namespace

TemperatureMonitor::TemperatureMonitor() : worker_([this] { Run(); }) {}

TemperatureMonitor::~TemperatureMonitor() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    if (worker_.joinable()) worker_.join();
}

WatchmanSensors::Snapshot TemperatureMonitor::GetSnapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto snapshot = snapshot_;
    const auto now = GetTickCount64();
    for (auto& reading : snapshot.readings) {
        if (!WatchmanSensors::Fresh(reading, now)) reading = {};
    }
    return snapshot;
}

void TemperatureMonitor::Run() {
    // COM/WinRT objects stay on this worker and are released before uninitializing.
    const HRESULT initialized = RoInitialize(RO_INIT_MULTITHREADED);
    struct RuntimeScope {
        HRESULT result;
        ~RuntimeScope() { if (SUCCEEDED(result)) RoUninitialize(); }
    } runtime{initialized};
    while (true) {
        Snapshot next;
        next.scanning = false;
        try {
            if (SUCCEEDED(initialized)) {
                std::vector<Candidate> sensors;
                const auto json = ReadLocalHardwareMonitor();
                next.provider_connected = ParseLibreHardwareMonitorJson(json, sensors);
                if (next.provider_connected) next.readings = Select(sensors, GetTickCount64(), L"LibreHardwareMonitor", &next.gpus);
            }
        } catch (...) {
            // Optional telemetry must never terminate the application. A failed
            // scan clears readings instead of preserving a frozen high/low temp.
            next = {};
            next.scanning = false;
        }
        std::unique_lock<std::mutex> lock(mutex_);
        snapshot_ = std::move(next);
        if (wake_.wait_for(lock, std::chrono::seconds(3), [this] { return stopping_; })) break;
    }
}

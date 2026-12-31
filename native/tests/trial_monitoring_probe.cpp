// Opt-in Windows engine check. Use only a new, disposable directory.
#include "engine.h"
#include <filesystem>
#include <iostream>
#include <stdexcept>

namespace {
void Require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
template <typename Predicate> void Wait(Predicate condition, const char* message) {
    const auto until = GetTickCount64() + 15000;
    while (!condition()) {
        Require(GetTickCount64() < until, message);
        Sleep(40);
    }
}
}

int wmain(int argc, wchar_t** argv) try {
    Require(argc == 2, "Pass a new disposable folder");
    const auto folder = std::filesystem::absolute(argv[1]);
    Require(std::filesystem::create_directory(folder), "Refusing to reuse a profile");
    Require(SetEnvironmentVariableW(L"APPDATA", folder.c_str()) &&
            SetEnvironmentVariableW(L"LOCALAPPDATA", folder.c_str()), "Could not isolate data");
    WSADATA sockets{};
    Require(WSAStartup(MAKEWORD(2,2), &sockets) == 0, "WinSock startup failed");
    struct Cleanup { ~Cleanup() { WSACleanup(); } } cleanup;
    {
        TrafficStorage history;
        Require(history.GetDatabaseFilePath().find(folder.wstring()) == 0, "Wrong profile");
        Require(history.SaveSessionTraffic(12345,6789), "Cannot seed isolated history");
    }
    WatchmanEngine engine;
    engine.SetMonitoringSeconds(0);
    engine.Start();
    Wait([&] { return engine.GetTrafficHistorySnapshot().all_time_download_bytes == 12345; },
         "Paused startup did not publish saved history");
    Require(!engine.MonitoringAllowed() && engine.GetNetworkAdapters().empty() &&
        !engine.RunDiagnostics(), "Collectors or tools active before permission");
    const auto initial = engine.GetDashboardSnapshot().sample_sequence;
    Sleep(1200);
    Require(engine.GetDashboardSnapshot().sample_sequence == initial, "Sampled during startup pause");
    engine.SetMonitoringSeconds(5);
    Wait([&] { return engine.GetDashboardSnapshot().sample_sequence >= initial + 2; },
         "Monitoring did not start");
    // Deliberately send no UI updates. The engine must enforce its own deadline.
    Wait([&] { return !engine.MonitoringAllowed() && engine.GetDashboardSnapshot().cpu_core_count == 0; },
         "Automatic stop failed");
    const auto paused = engine.GetDashboardSnapshot();
    const auto history = engine.GetTrafficHistorySnapshot();
    Require(history.all_time_download_bytes >= 12345 && !paused.history_save_pending &&
        paused.history_save_error.empty() && engine.GetAppActivitySnapshot().active_apps.empty(),
        "Pending samples or stale readings after pause");
    Sleep(1500);
    Require(engine.GetDashboardSnapshot().sample_sequence == paused.sample_sequence,
        "Sampling continued during pause");
    engine.SetNetworkAdapterId(L"{WATCHMAN-MISSING-TEST-ADAPTER}");
    engine.SetMonitoringSeconds(30);
    Wait([&] { return engine.GetDashboardSnapshot().sample_sequence > paused.sample_sequence; },
         "Monitoring did not resume");
    Require(engine.GetTrafficHistorySnapshot().all_time_download_bytes == history.all_time_download_bytes &&
        !engine.GetNetworkSnapshot().is_connected, "Resume added paused traffic or lost the adapter choice");
    engine.SetMonitoringSeconds(0);
    Wait([&] { return engine.GetDashboardSnapshot().cpu_core_count == 0; }, "Manual pause failed");
    engine.Stop();
    std::cout << "Paused startup, saved history, timed stop, resume and shutdown passed.\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << "\n";
    return 1;
}

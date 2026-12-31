// Optional, passive comparison with independent Windows samples. No engine,
// traffic generator, history, registry writes or location-triggering Wi-Fi calls.
#include "metrics.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>

namespace {
struct Reference {
    uint64_t total = 0, idle = 0, used = 0, rx = 0, tx = 0;
    uint32_t index = 0;
    bool cpu = false, memory = false, network = false;
    std::chrono::steady_clock::time_point at;
};

Reference Read(uint32_t index) {
    Reference r;
    FILETIME idle{}, kernel{}, user{};
    auto ticks = [](FILETIME t) { return (uint64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
    if (GetActiveProcessorGroupCount() == 1 && GetSystemTimes(&idle, &kernel, &user)) {
        r.idle = ticks(idle);
        r.total = ticks(kernel) + ticks(user);
        r.cpu = true;
    }
    MEMORYSTATUSEX m{};
    m.dwLength = sizeof(m);
    if (GlobalMemoryStatusEx(&m)) {
        r.used = m.ullTotalPhys - m.ullAvailPhys;
        r.memory = true;
    }
    r.at = std::chrono::steady_clock::now();
    MIB_IF_ROW2 row{};
    row.InterfaceIndex = index;
    if (index && GetIfEntry2(&row) == NO_ERROR && row.OperStatus == IfOperStatusUp) {
        r.rx = row.InOctets;
        r.tx = row.OutOctets;
        r.index = index;
        r.network = true;
    }
    return r;
}
}

int main(int argc, char* argv[]) {
    const bool blocked = argc == 2 && std::string_view(argv[1]) == "--blocked-gpu";
    MetricsManager metrics([blocked](const std::atomic<bool>& stop) {
        while (blocked && !stop) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    });
    auto last = Read(metrics.GetNetwork().adapter_index);
    unsigned cpu_n = 0, ram_n = 0, net_n = 0;
    double cpu_error = 0, ram_error = 0, rx = 0, tx = 0, rx_ref = 0, tx_ref = 0;
    for (int i = 0; i < 12; ++i) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        metrics.Update();
        const auto network = metrics.GetNetwork();
        const auto now = Read(network.adapter_index);
        const auto cpu = metrics.GetCpu();
        const auto ram = metrics.GetRam();
        if (last.cpu && now.cpu && now.total > last.total && cpu.sample_available) {
            const double busy = 100.0 * (1.0 - double(now.idle - last.idle) / double(now.total - last.total));
            cpu_error += std::abs(cpu.percent_used - busy);
            ++cpu_n;
        }
        if (now.memory && ram.sample_available && ram.total_bytes) {
            ram_error += std::abs(ram.percent_used - 100.0 * double(now.used) / double(ram.total_bytes));
            ++ram_n;
        }
        if (last.network && now.network && network.connected && last.index == now.index &&
            now.rx >= last.rx && now.tx >= last.tx) {
            const double seconds = std::chrono::duration<double>(now.at - last.at).count();
            rx += network.download_speed_bps * seconds / 8.0;
            tx += network.upload_speed_bps * seconds / 8.0;
            rx_ref += double(now.rx - last.rx);
            tx_ref += double(now.tx - last.tx);
            ++net_n;
        }
        last = now;
    }
    if (cpu_n) std::printf("CPU mean absolute difference %.4f percentage points (%u samples)\n", cpu_error / cpu_n, cpu_n);
    if (ram_n) std::printf("RAM mean absolute difference %.4f percentage points (%u samples)\n", ram_error / ram_n, ram_n);
    std::printf("Watchman integrated rates / independent adapter bytes (%u intervals): RX %.0f / %.0f, TX %.0f / %.0f\n",
        net_n, rx, rx_ref, tx, tx_ref);
    auto gpu = metrics.GetGpu();
    auto sensors = metrics.GetTemperatures();
    gpu.MergeTemperatures(sensors, GetTickCount64());
    std::printf("GPU devices: %zu (discovery %s)\n", gpu.devices.size(), blocked ? "blocked" : "enabled");
    for (const auto& device : gpu.devices) {
        std::printf("  type=%ls, identity=%s, counters=%s, temperature=%s\n",
            device.type.c_str(), gpu.Find(device.id) ? "unique" : "ambiguous",
            device.available ? "available" : "unavailable", device.temperature.available ? "available" : "unavailable");
    }
    if (blocked && !gpu.devices.empty()) return 1;
    return ram_n && net_n && (cpu_n || GetActiveProcessorGroupCount() > 1) ? 0 : 1;
}

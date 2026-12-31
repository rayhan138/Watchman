#include "gpu_policy.h"
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace WatchmanGpu;
using namespace WatchmanSensors;
void Check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }

Device Make(Key key, std::wstring name, float use) {
    Device d;
    d.key = key;
    d.id = L"persist-" + name;
    d.name = name;
    d.percent_used = use;
    d.available = true;
    return d;
}

void CounterIdentity() {
    const auto a = ParseEngine(L"pid_4_luid_0x00000000_0x0000030a_phys_0_eng_0_engtype_3D");
    const auto b = ParseEngine(L"pid_5_luid_0x80000000_0x0000030A_phys_0_eng_0_engtype_3D");
    const auto c = ParseEngine(L"pid_6_luid_0x00000000_0x0000030a_phys_1_eng_0_engtype_VideoDecode#2");
    const auto d = ParseEngine(L"pid_7_luid_0x00000000_0x0000030a_phys_0_eng_1_engtype_3D");
    Check(a && b && c && d && c->name == L"Video Decode", "Real PDH instance names must retain full identity");
    Check(!ParseEngine(L"pid_1_phys_0_eng_0_engtype_3D") &&
          !ParseEngine(L"luid_0x0_0x100000000_phys_0_eng_0_engtype_3D") &&
          !ParseEngine(L"luid_0x0_0x1_phys__eng_0_engtype_3D"), "Malformed instances must not collide");
    Usage usage;
    usage.Add(*a, 12); usage.Add(*a, 15); usage.Add(*d, 19);
    usage.Add(*b, 87); usage.Add(*c, 0);
    usage.Add(*a, -9); usage.Add(*a, std::numeric_limits<double>::infinity());
    auto device = Make({0x30a, 0}, L"iGPU", 0);
    usage.Apply(device);
    Check(device.percent_used == 27 && device.active_engine == L"3D", "Sum processes on one engine, never engines or adapters");
    device.key = {0x800000000000030aULL, 0};
    usage.Apply(device);
    Check(device.percent_used == 87, "High LUID bits distinguish two phys_0 counters");
    usage.Add(*b, 29);
    usage.Apply(device);
    Check(device.percent_used == 100, "Clamp measured engine total");
    device.key = {0x30a, 1};
    usage.Apply(device);
    Check(device.available && device.percent_used == 0 && device.active_engine == L"Idle", "Zero usage is real idle");
    device.key = {0x30a, 2};
    usage.Apply(device);
    Check(!device.available && device.active_engine == L"Unavailable", "No counter is not idle");
}

void Selection() {
    Automatic automatic;
    GpuMetrics gpu;
    auto& devices = gpu.devices;
    devices = {Make({1,0}, L"A", 12), Make({2,0}, L"B", 87)};
    auto update = [&](uint64_t now) { gpu.automatic = automatic.Update(devices, now); };
    update(1000);
    Check(gpu.Selected().name == L"B" && gpu.Selected(L"persist-A").name == L"A", "Automatic and pinned choices");
    devices[0].percent_used = 99;
    for (int i = 2; i < 7; ++i) { update(i * 1000); Check(gpu.Selected().name == L"B", "Short burst switched too soon"); }
    update(7000);
    Check(gpu.Selected().name == L"A", "Five seconds of sustained load should switch");
    devices[0].percent_used = devices[1].percent_used = 0;
    std::swap(devices[0], devices[1]);
    update(8000);
    Check(gpu.Selected().name == L"A", "Idle or reordering must not change selection");
    devices[0].percent_used = 80;
    update(9000); update(25000);
    Check(gpu.Selected().name == L"A", "Sleeping is not sustained load");
    devices.pop_back();
    update(26000);
    Check(!gpu.Find(L"persist-A") && gpu.Selected(L"persist-A").name == L"B", "Unplug must temporarily fall back");
    devices.push_back(Make({33,0}, L"A", 5));
    update(27000);
    Check(gpu.Selected(L"persist-A").key.luid == 33, "Pin survives new LUID");
    devices.clear(); update(28000);
    Check(!gpu.Selected().available && gpu.Selected().name.empty(), "No phantom device after removal");
}

void Temperatures() {
    GpuMetrics gpu;
    gpu.devices = {Make({1,0}, L"A", 12), Make({2,0}, L"B", 87)};
    gpu.automatic = 1;
    Snapshot sensors;
    sensors.readings = Select({{Kind::Gpu, L"gpu0", L"A", L"GPU Core", 68},
                               {Kind::Gpu, L"gpu1", L"B", L"GPU Hot Spot", 99},
                               {Kind::Cpu, L"cpu0", L"CPU", L"CPU Package", 49}}, 5000, L"Test", &sensors.gpus);
    gpu.MergeTemperatures(sensors, 5000);
    Check(!gpu.Selected().temperature.available && gpu.Selected(L"persist-A").temperature.celsius == 68,
          "A busy GPU without a reading cannot borrow another temperature");
    gpu.devices[1].temperature = {true, 59, 5000, L"GPU", L"B", L"Windows GPU driver"};
    gpu.MergeTemperatures(sensors, 5000);
    Check(gpu.Selected().temperature.celsius == 59 && sensors.readings[1].celsius == 68 &&
          sensors.readings[1].hardware_name == L"A" && sensors.readings[0].celsius == 49,
          "Keep selection, hottest alert source and CPU independent");
    gpu.devices[1].temperature.celsius = 85;
    gpu.MergeTemperatures(sensors, 5000);
    Check(sensors.readings[1].hardware_name == L"B", "Driver alerts must also work with a connected provider");
    gpu.devices[0].temperature = {};
    gpu.devices[1].name = L"A";
    DistinguishModels(gpu.devices);
    Check(gpu.devices[0].DisplayName() == L"#1 A" && gpu.devices[1].DisplayName() == L"#2 A",
          "Two identical models need distinguishable labels");
    gpu.MergeTemperatures(sensors, 5000);
    Check(!gpu.devices[0].temperature.available, "Never infer between identical GPU names");
    gpu.devices[1].name = L"B";
    DistinguishModels(gpu.devices);
    Check(gpu.devices[0].DisplayName() == L"A", "A unique GPU needs no number");
    sensors.gpus.push_back(sensors.gpus.front());
    gpu.MergeTemperatures(sensors, 5000);
    Check(!gpu.devices[0].temperature.available, "Ambiguous LHM devices cannot be matched");
    gpu.MergeTemperatures(sensors, 21000);
    Check(!gpu.Selected().temperature.available && !sensors.readings[1].available, "Expire both display and alert readings");
}
} // namespace

int main() {
    try { CounterIdentity(); Selection(); Temperatures(); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    std::cout << "GPU identity, aggregation, switching, pinning and temperatures passed\n";
}

#include "gpu_monitor.h"
#include "startup_diagnostics.h"
#include <windows.h>
#include <winternl.h>
#include <dxgi.h>
#include <dxcore.h>
#include <d3dkmthk.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <objbase.h>
#include <wrl/client.h>
#include <chrono>

namespace {
using Microsoft::WRL::ComPtr;
using WatchmanGpu::Device;

struct Adapter {
    D3DKMT_HANDLE handle = 0;
    explicit Adapter(LUID luid) {
        D3DKMT_OPENADAPTERFROMLUID open{};
        open.AdapterLuid = luid;
        if (D3DKMTOpenAdapterFromLuid(&open) >= 0) handle = open.hAdapter;
    }
    Adapter(const Adapter&) = delete;
    Adapter& operator=(const Adapter&) = delete;
    ~Adapter() {
        if (handle) {
            D3DKMT_CLOSEADAPTER close{};
            close.hAdapter = handle;
            D3DKMTCloseAdapter(&close);
        }
    }
    template<class T> bool Query(KMTQUERYADAPTERINFOTYPE type, T& data) const {
        D3DKMT_QUERYADAPTERINFO query{};
        query.hAdapter = handle;
        query.Type = type;
        query.pPrivateDriverData = &data;
        query.PrivateDriverDataSize = sizeof(data);
        return handle && D3DKMTQueryAdapterInfo(&query) >= 0;
    }

    std::wstring Identity(const DXGI_ADAPTER_DESC1& desc, UINT physical) const {
        wchar_t key[1024]{};
        UINT length = ARRAYSIZE(key);
        D3DKMT_QUERY_PHYSICAL_ADAPTER_PNP_KEY pnp{};
        pnp.PhysicalAdapterIndex = physical;
        pnp.PnPKeyType = D3DKMT_PNP_KEY_HARDWARE;
        pnp.pDest = key;
        pnp.pCchDest = &length;
        if (Query(KMTQAITYPE_PHYSICALADAPTERPNPKEY, pnp) && key[0] && !key[ARRAYSIZE(key)-1])
            return key;

        // Drivers without a PnP key may expose a stable PCI slot. Never save a
        // DXGI ordinal or an LUID, both of which may change across reboots.
        auto id = std::to_wstring(desc.VendorId) + L"/" + std::to_wstring(desc.DeviceId) +
            L"/" + std::to_wstring(desc.SubSysId) + L"/" + std::to_wstring(physical);
        D3DKMT_ADAPTERADDRESS address{};
        if (Query(KMTQAITYPE_ADAPTERADDRESS, address))
            id += L"/" + std::to_wstring(address.BusNumber) + L"/" + std::to_wstring(address.DeviceNumber) +
                  L"/" + std::to_wstring(address.FunctionNumber);
        return id;
    }
};

// Optional on older Windows releases. Never classify by brand or VRAM size.
struct AdapterTypes {
    HMODULE module = LoadLibraryExW(L"dxcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    ComPtr<IDXCoreAdapterFactory> factory;
    AdapterTypes() {
        using Create = HRESULT (WINAPI*)(REFIID, void**);
        if (module) {
            auto create = reinterpret_cast<Create>(GetProcAddress(module, "DXCoreCreateAdapterFactory"));
            if (create) create(IID_PPV_ARGS(&factory));
        }
    }
    ~AdapterTypes() {
        factory.Reset();
        if (module) FreeLibrary(module);
    }
    std::wstring Get(LUID luid, const D3DKMT_ADAPTERTYPE& type) const {
        if (type.HybridIntegrated) return L"Integrated";
        if (type.HybridDiscrete) return L"Dedicated";
        ComPtr<IDXCoreAdapter> adapter;
        bool integrated = false;
        if (factory && SUCCEEDED(factory->GetAdapterByLuid(luid, IID_PPV_ARGS(&adapter))) &&
            SUCCEEDED(adapter->GetProperty(DXCoreAdapterProperty::IsIntegrated, &integrated)))
            return integrated ? L"Integrated" : L"Dedicated";
        return {};
    }
};

void Discover(ComPtr<IDXGIFactory1>& factory, std::vector<Device>& devices) {
    ComPtr<IDXGIFactory1> next;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&next)))) return;
    AdapterTypes types;
    std::vector<Device> found;
    for (UINT i = 0; i < 32; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        if (next->EnumAdapters1(i, &adapter) != S_OK) break;
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc)) ||
            (desc.Flags & (DXGI_ADAPTER_FLAG_SOFTWARE | DXGI_ADAPTER_FLAG_REMOTE))) continue;
        const auto luid = desc.AdapterLuid;
        Adapter handle(luid);
        D3DKMT_ADAPTERTYPE type{};
        if (handle.Query(KMTQAITYPE_ADAPTERTYPE, type) &&
            (type.SoftwareDevice || type.IndirectDisplayDevice || !type.RenderSupported)) continue;
        const auto kind = types.Get(luid, type);
        D3DKMT_PHYSICAL_ADAPTER_COUNT physical{};
        const UINT count = handle.Query(KMTQAITYPE_PHYSICALADAPTERCOUNT, physical) ?
            std::clamp<UINT>(physical.Count, 1, 16) : 1;
        for (UINT j = 0; j < count; ++j) {
            Device d;
            d.key = {(uint64_t(uint32_t(luid.HighPart)) << 32) | luid.LowPart, j};
            d.name = desc.Description;
            d.type = kind;
            d.id = handle.Identity(desc, j);
            found.push_back(std::move(d));
        }
    }
    WatchmanGpu::DistinguishModels(found);
    devices = std::move(found);
    factory = std::move(next);
}

void ReadTemperatures(std::vector<Device>& devices) {
    for (auto& d : devices) {
        d.temperature = {};
        Adapter adapter({static_cast<DWORD>(d.key.luid), static_cast<LONG>(d.key.luid >> 32)});
        D3DKMT_ADAPTER_PERFDATA data{};
        data.PhysicalAdapterIndex = d.key.physical;
        if (!adapter.Query(KMTQAITYPE_ADAPTERPERFDATA, data)) continue;
        const double celsius = data.Temperature / 10.0;
        if (WatchmanSensors::ValidCelsius(celsius))
            d.temperature = {true, celsius, GetTickCount64(), L"GPU temperature", d.DisplayName(), L"Windows GPU driver"};
    }
}
} // namespace

GpuMonitor::GpuMonitor(InitializationHook before_initialize)
    : before_initialize_(std::move(before_initialize)) {
    try { worker_ = std::thread([this] { Run(); }); }
    catch (...) { WatchmanStartupDiagnostics::Record("gpu-counters", "worker-unavailable"); }
}

GpuMonitor::~GpuMonitor() {
    stopping_ = true;
    wake_.notify_all();
    if (worker_.joinable()) worker_.join();
}

GpuMetrics GpuMonitor::GetSnapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto result = snapshot_;
    const auto now = GetTickCount64();
    if (!sampled_at_ms_ || now < sampled_at_ms_ || now - sampled_at_ms_ > 5000)
        for (auto& d : result.devices) WatchmanGpu::Usage{}.Apply(d);
    return result;
}

void GpuMonitor::Run() noexcept {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    struct Scope { HRESULT result; ~Scope() { if (SUCCEEDED(result)) CoUninitialize(); } } scope{com};
    try {
        WatchmanStartupDiagnostics::Record("gpu-counters", "starting");
        if (before_initialize_) before_initialize_(stopping_);
        ComPtr<IDXGIFactory1> factory;
        WatchmanGpu::Automatic automatic;
        GpuMetrics gpu;
        uint64_t scan_at = 0;
        while (!stopping_) {
            const auto now = GetTickCount64();
            if (now >= scan_at) {
                if (!factory || !factory->IsCurrent() || gpu.devices.empty()) Discover(factory, gpu.devices);
                ReadTemperatures(gpu.devices);
                scan_at = now + 3000;
            }
            WatchmanGpu::Usage usage;
            SampleUsage(usage, now);
            for (auto& d : gpu.devices) usage.Apply(d);
            gpu.automatic = automatic.Update(gpu.devices, now);
            std::unique_lock<std::mutex> lock(mutex_);
            snapshot_ = gpu;
            sampled_at_ms_ = GetTickCount64();
            if (wake_.wait_for(lock, std::chrono::seconds(1), [this] { return stopping_.load(); })) break;
        }
    } catch (...) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            snapshot_ = {};
            sampled_at_ms_ = 0;
        }
        WatchmanStartupDiagnostics::Record("gpu-counters", "unavailable");
    }
    CloseQuery();
}

void GpuMonitor::CloseQuery() {
    if (query_) PdhCloseQuery(static_cast<HQUERY>(query_));
    query_ = counter_ = nullptr;
    primed_ = false;
}

void GpuMonitor::SampleUsage(WatchmanGpu::Usage& usage, uint64_t now) {
    // A wildcard query lets PDH track processes coming and going without
    // throwing away every other engine's baseline whenever one process exits.
    if (!query_) {
        if (now < retry_at_) return;
        retry_at_ = now + 30000;
        if (PdhOpenQueryW(nullptr, 0, &query_) != ERROR_SUCCESS ||
            PdhAddEnglishCounterW(query_, L"\\GPU Engine(*)\\Utilization Percentage", 0, &counter_) != ERROR_SUCCESS) {
            CloseQuery();
            return;
        }
    }
    if (PdhCollectQueryData(query_) != ERROR_SUCCESS) {
        CloseQuery();
        retry_at_ = now + 5000;
        return;
    }
    if (!primed_) { primed_ = true; return; }
    DWORD bytes = 0, count = 0;
    if (PdhGetFormattedCounterArrayW(counter_, PDH_FMT_DOUBLE, &bytes, &count, nullptr) != PDH_MORE_DATA ||
        bytes == 0 || bytes > 16 * 1024 * 1024) return;
    constexpr size_t item_size = sizeof(PDH_FMT_COUNTERVALUE_ITEM_W);
    std::vector<PDH_FMT_COUNTERVALUE_ITEM_W> items((bytes + item_size - 1) / item_size);
    if (PdhGetFormattedCounterArrayW(counter_, PDH_FMT_DOUBLE, &bytes, &count, items.data()) != ERROR_SUCCESS ||
        count > items.size()) return;
    for (DWORD i = 0; i < count; ++i) {
        const auto& value = items[i].FmtValue;
        if (!items[i].szName || (value.CStatus != PDH_CSTATUS_VALID_DATA && value.CStatus != PDH_CSTATUS_NEW_DATA))
            continue;
        if (auto engine = WatchmanGpu::ParseEngine(items[i].szName)) usage.Add(*engine, value.doubleValue);
    }
}

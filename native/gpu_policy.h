#pragma once

#include "temperature_sensors.h"
#include <cstdint>
#include <map>
#include <string_view>
#include <tuple>

namespace WatchmanGpu {
// Windows reassigns LUIDs on restart. Only use them to join current samples.
// A physical index is scoped to its adapter, and an engine index to its GPU.
struct Key {
    uint64_t luid = 0;
    uint32_t physical = 0;
    bool operator==(const Key& other) const { return luid == other.luid && physical == other.physical; }
    bool operator<(const Key& other) const {
        return std::tie(luid, physical) < std::tie(other.luid, other.physical);
    }
};

struct Device {
    Key key;
    std::wstring id; // Persistent device identity, independent of enumeration order.
    std::wstring name;
    std::wstring type;
    unsigned copy_number = 0;
    WatchmanSensors::Reading temperature;
    bool available = false;
    float percent_used = 0;
    std::wstring active_engine = L"Unavailable";

    std::wstring DisplayName() const {
        return copy_number ? L"#" + std::to_wstring(copy_number) + L" " + name : name;
    }
    std::wstring Label() const {
        return type.empty() ? DisplayName() : DisplayName() + L" (" + type + L")";
    }
};

// Distinguish identical models in the picker, tooltip and driver alerts.
// Number by persistent ID so a different DXGI order won't reverse the labels.
inline void DistinguishModels(std::vector<Device>& devices) {
    std::map<std::wstring, std::vector<Device*>> models;
    for (auto& d : devices) {
        d.copy_number = 0;
        models[WatchmanSensors::Lower(WatchmanSensors::Trim(d.name))].push_back(&d);
    }
    for (auto& entry : models) {
        auto& group = entry.second;
        if (group.size() < 2) continue;
        std::sort(group.begin(), group.end(), [](const Device* a, const Device* b) { return a->id < b->id; });
        unsigned n = 0;
        for (auto* d : group) d->copy_number = ++n;
    }
}

struct Engine {
    Key key;
    uint32_t index;
    std::wstring name;
};

inline std::optional<Engine> ParseEngine(std::wstring_view instance) {
    const auto marker = instance.find(L"luid_");
    if (marker == instance.npos) return {};
    instance.remove_prefix(marker + 5);
    auto consume = [&](std::wstring_view prefix) {
        if (instance.substr(0, prefix.size()) != prefix) return false;
        instance.remove_prefix(prefix.size());
        return true;
    };
    auto number = [&](uint32_t& result, unsigned base) {
        uint64_t value = 0;
        size_t length = 0;
        while (!instance.empty()) {
            const wchar_t c = instance.front();
            const unsigned digit = c >= L'0' && c <= L'9' ? c - L'0' :
                c >= L'a' && c <= L'f' ? c - L'a' + 10 :
                c >= L'A' && c <= L'F' ? c - L'A' + 10 : 16;
            if (digit >= base) break;
            value = value * base + digit;
            if (value > UINT32_MAX || ++length > 10) return false;
            instance.remove_prefix(1);
        }
        result = static_cast<uint32_t>(value);
        return length != 0;
    };
    uint32_t high{}, low{}, physical{}, engine{};
    if (!consume(L"0x") || !number(high, 16) || !consume(L"_0x") || !number(low, 16) ||
        !consume(L"_phys_") || !number(physical, 10) || !consume(L"_eng_") || !number(engine, 10) ||
        !consume(L"_engtype_") || instance.empty()) return {};
    const auto name = instance.substr(0, instance.find_first_of(L"#)"));
    if (name.empty()) return {};
    std::wstring pretty;
    for (const auto c : name) {
        if (!pretty.empty() && std::iswlower(pretty.back()) && std::iswupper(c)) pretty += L' ';
        pretty += c == L'_' ? L' ' : c;
    }
    return Engine{{(uint64_t(high) << 32) | low, physical}, engine, std::move(pretty)};
}

class Usage {
    struct Total { double value = 0; std::wstring name; };
    std::map<Key, std::map<uint32_t, Total>> totals_;
public:
    void Add(const Engine& engine, double value) {
        if (!std::isfinite(value) || value < 0) return;
        auto& total = totals_[engine.key][engine.index];
        total.value = (std::min)(100.0, total.value + value);
        total.name = engine.name;
    }
    void Apply(Device& device) const {
        const auto found = totals_.find(device.key);
        device.available = found != totals_.end();
        device.percent_used = 0;
        device.active_engine = device.available ? L"Idle" : L"Unavailable";
        if (!device.available) return;
        double busiest = 0;
        for (const auto& [index, total] : found->second) {
            if (total.value > busiest) {
                busiest = total.value;
                device.active_engine = total.name;
            }
        }
        device.percent_used = static_cast<float>(std::round(busiest * 10.0) / 10.0);
    }
};

class Automatic {
    std::optional<Key> selected_, challenger_;
    uint64_t since_ = 0, last_ = 0;
public:
    size_t Update(const std::vector<Device>& devices, uint64_t now) {
        if (now < last_ || now - last_ > 2500) challenger_.reset();
        last_ = now;
        size_t current = devices.size(), best = devices.size();
        for (size_t i = 0; i < devices.size(); ++i) {
            const auto& d = devices[i];
            if (selected_ && d.key == *selected_) current = i;
            if (d.available && (best == devices.size() || d.percent_used > devices[best].percent_used)) best = i;
        }
        // Missing counters never count as idle. Keep the device during a full
        // counter outage. A removed device, however, must be replaced immediately.
        if (current == devices.size() || (!devices[current].available && best < devices.size())) {
            current = best < devices.size() ? best : 0;
            challenger_.reset();
        } else if (best == devices.size() || devices[best].percent_used <= devices[current].percent_used) {
            challenger_.reset();
        } else if (!challenger_ || !(*challenger_ == devices[best].key)) {
            challenger_ = devices[best].key;
            since_ = now;
        } else if (now - since_ >= 5000) {
            current = best;
            challenger_.reset();
        }
        if (devices.empty()) selected_.reset();
        else if (devices[current].available || selected_) selected_ = devices[current].key;
        return current;
    }
};
} // namespace WatchmanGpu

struct GpuMetrics {
    using Device = WatchmanGpu::Device;
    std::vector<Device> devices;
    size_t automatic = 0;

    const Device* Find(const std::wstring& id) const {
        if (id.empty()) return nullptr;
        const Device* match = nullptr;
        for (const auto& d : devices) {
            if (id != d.id) continue;
            if (match) return nullptr; // Never guess between identical fallback identities.
            match = &d;
        }
        return match;
    }
    const Device& Selected(const std::wstring& id = {}) const {
        static const Device missing{};
        if (const auto* pinned = Find(id)) return *pinned;
        return automatic < devices.size() ? devices[automatic] : missing;
    }

    // Windows samples have an exact adapter key. LHM's local JSON only has
    // provider IDs and names. Use it as a fallback on an unambiguous match.
    void MergeTemperatures(WatchmanSensors::Snapshot& sensors, uint64_t now) {
        using namespace WatchmanSensors;
        auto& hottest = sensors.readings[static_cast<size_t>(Kind::Gpu)];
        if (!Fresh(hottest, now)) hottest = {};
        for (auto& d : devices) {
            if (!Fresh(d.temperature, now)) {
                d.temperature = {};
                if (sensors.gpus.empty()) continue;
                const auto name = Lower(Trim(d.name));
                if (name.empty() || std::count_if(devices.begin(), devices.end(), [&](const Device& other) {
                    return Lower(Trim(other.name)) == name;
                }) != 1) continue;
                const Reading* match = nullptr;
                for (const auto& reading : sensors.gpus) {
                    if (!Fresh(reading, now) || Lower(Trim(reading.hardware_name)) != name) continue;
                    if (match) { match = nullptr; break; }
                    match = &reading;
                }
                if (match) d.temperature = *match;
            }
            if (Fresh(d.temperature, now) && (!hottest.available || d.temperature.celsius > hottest.celsius))
                hottest = d.temperature;
        }
    }
};

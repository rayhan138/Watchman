#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "gpu_policy.h"

// Optional GPU discovery/PDH work must not gate the first network/RAM sample
// or stall their one-second loop. All native handles stay on this owned worker;
// the short snapshot lock is never held across DXGI/PDH calls.
class GpuMonitor {
public:
    using InitializationHook = std::function<void(const std::atomic<bool>& stopping)>;
    explicit GpuMonitor(InitializationHook before_initialize = {});
    ~GpuMonitor();
    GpuMetrics GetSnapshot() const;
private:
    void Run() noexcept;
    void SampleUsage(WatchmanGpu::Usage& usage, uint64_t now);
    void CloseQuery();
    void* query_ = nullptr;
    void* counter_ = nullptr;
    uint64_t retry_at_ = 0;
    bool primed_ = false;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::atomic<bool> stopping_{false};
    GpuMetrics snapshot_;
    uint64_t sampled_at_ms_ = 0;
    InitializationHook before_initialize_;
    std::thread worker_;
};

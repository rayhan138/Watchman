#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string_view>

namespace WatchmanActivation {
inline constexpr int64_t TrialDay = 86400;
inline constexpr int64_t TrialLength = 30 * TrialDay;
inline constexpr int64_t TrialOffline = 7 * TrialDay;
inline constexpr int64_t ClockTolerance = 300;

enum class TrialState { Start, Active, Expired, Offline, Clock, Storage, Ineligible };
struct TrialInfo {
    TrialState state = TrialState::Start;
    int days = 0;
    int64_t ends = 0;
    int64_t remaining = 0; // Seconds of authorized monitoring, including the offline limit.
    bool checking = false;
};

struct TrialReceipt {
    int64_t started = 0;
    int64_t verified = 0;
};
std::optional<TrialReceipt> VerifyTrial(std::string_view wire, std::string_view device,
    std::string_view issuer, std::string_view expected_challenge);

// UTC seconds determine the calendar. A monotonic counter also advances while
// the app runs. A backward clock jump requires a fresh signed server time.
class TrialClock {
public:
    void Reset(TrialReceipt receipt, int64_t saved, int64_t ticks) {
        receipt_ = receipt;
        high_ = base_ = (std::max)(receipt.verified, saved);
        tick_base_ = ticks;
        suspect_ = false;
    }
    TrialInfo Advance(int64_t now, int64_t ticks) {
        const auto ends = receipt_.started + TrialLength;
        const auto offline = receipt_.verified + TrialOffline;
        const auto elapsed = (std::max)(int64_t{0}, ticks - tick_base_);
        high_ = (std::max)(high_, base_ + elapsed);
        if (now < high_ - ClockTolerance) suspect_ = true;
        if (now > high_) {
            high_ = base_ = now;
            tick_base_ = ticks;
        }
        if (suspect_) return {TrialState::Clock, 0, ends};
        if (high_ >= ends) return {TrialState::Expired, 0, ends};
        if (high_ >= offline) return {TrialState::Offline, 0, ends};
        const int days = static_cast<int>((ends - high_ + TrialDay - 1) / TrialDay);
        return {TrialState::Active, days, ends, (std::min)(ends, offline) - high_};
    }
    int64_t High() const { return high_; }
    TrialReceipt Receipt() const { return receipt_; }

private:
    TrialReceipt receipt_{};
    int64_t high_ = 0, base_ = 0, tick_base_ = 0;
    bool suspect_ = false;
};
} // namespace WatchmanActivation

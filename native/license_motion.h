#pragma once

#include <algorithm>
#include <cstdint>

namespace WatchmanLicense {
enum class Reveal { Hidden, Badge, ActivatedCard, Offer };

// Only replay on entry or after a new verification. Periodic monitoring
// updates must not restart the animation or keep the frame timer running.
class LicenseMotion {
public:
    void Advance(Reveal surface, uint64_t now, bool enabled) {
        if (surface != current_ || now < started_) {
            started_ = now;
            current_ = surface;
            progress_ = 0.f;
        }
        if (!enabled || surface == Reveal::Hidden) progress_ = 1.f;
        if (progress_ < 1.f) {
            const float duration = surface == Reveal::Badge ? 720.f : 1400.f;
            progress_ = (std::min)(1.f, (now - started_) / duration);
        }
    }
    float Progress() const { return progress_; }
    bool Running() const { return progress_ < 1.f; }

private:
    Reveal current_ = Reveal::Hidden;
    uint64_t started_ = 0;
    float progress_ = 1.f;
};
} // namespace WatchmanLicense

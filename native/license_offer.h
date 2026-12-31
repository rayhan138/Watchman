#pragma once

#include <cstdint>
#include <future>
#include <optional>
#include <string>

namespace WatchmanLicense {
enum class Motion { None, Wave, Fade, Confetti, Snow, Crescent, Lights };
enum class Palette { Rose, Ocean, Apricot, Mint };

// Presentation only. The feed has no authority over access, purchases, or URLs.
struct Offer {
    int cents = 499;
    int regular = 999;
    std::wstring message = L"Launch offer";
    Motion motion = Motion::Wave;
    Palette palette = Palette::Rose;
    std::wstring spotlight_title, spotlight_text;
    bool checkout_enabled = false;
    static Offer Unavailable() { return {0,0,L"WATCHMAN",Motion::None,Palette::Rose,{},{}}; }
    static bool ValidPrice(int amount) { return amount >= 1 && amount <= 99999; }
    static std::wstring Dollars(int amount) {
        return L"$" + std::to_wstring(amount / 100) + L"." +
            (amount % 100 < 10 ? L"0" : L"") + std::to_wstring(amount % 100);
    }
    std::wstring Price() const { return Dollars(cents); }
    bool operator==(const Offer& other) const {
        return cents == other.cents && regular == other.regular && message == other.message &&
            motion == other.motion && palette == other.palette &&
            spotlight_title == other.spotlight_title && spotlight_text == other.spotlight_text &&
            checkout_enabled == other.checkout_enabled;
    }
};

// One request at a time, polled from the normal UI timer only on the offer page.
class OfferFeed {
public:
    bool Refresh(uint64_t now, Offer& current);
private:
    uint64_t next_ = 0;
    uint64_t valid_until_ = 0;
    std::future<std::optional<Offer>> request_;
};

#ifdef WATCHMAN_OFFER_TEST
std::optional<Offer> FetchLoopbackOffer(unsigned short port);
#endif
} // namespace WatchmanLicense

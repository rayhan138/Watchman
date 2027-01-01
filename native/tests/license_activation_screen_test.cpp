#include <windows.h>
#include "license_activation_screen.h"
#include "license_layout.h"
#include "license_motion.h"
#include <iostream>

using namespace WatchmanLicense;
using WatchmanActivation::Status;

// Use the real input validator but complete requests explicitly, without a network or profile.
struct TestClient {
    explicit TestClient(const std::string&) {}
    bool Ready() const { return true; }
    static inline WatchmanActivation::TrialInfo trial{};
    WatchmanActivation::TrialInfo Trial() const { return trial; }
    bool CheckTrial(int64_t) { trial.checking = true; return true; }
    bool Busy() const { return result == Status::Working; }
    bool HasGrant() const { return saved; }
    bool Activated(int64_t now) const { return saved && !Ended(now); }
    bool Ended(int64_t now) const { return saved && deadline && now >= deadline; }
    static inline int64_t deadline = 0;
    int64_t LastVerified() const { return 1798689600; }
    int64_t OfflineUntil() const { return LastVerified() + WatchmanActivation::OfflineSeconds; }
    Status Result() const { return result; }
    bool Activate(std::wstring_view text, int64_t) {
        if (WatchmanActivation::NormalizeKey(text).empty()) {
            result = Status::InvalidFormat;
            return false;
        }
        ++requests;
        result = Status::Working;
        return true;
    }
    bool Refresh(int64_t) { result = Status::Working; return true; }
    void Tick(int64_t) {
        if (!Busy()) return;
        result = response;
        if (result == Status::Idle) saved = true;
    }
    static inline Status response = Status::Working;
    static inline int requests = 0;
    Status result = Status::Idle;
    bool saved = false;
};

#define CHECK(expr) do { if (!(expr)) { std::cerr << "failed at line " << __LINE__ << '\n'; return 1; } } while (false)
int main() {
    LicenseMotion motion;
    motion.Advance(Reveal::Badge, 1000, true);
    CHECK(motion.Running() && motion.Progress() == 0.f);
    motion.Advance(Reveal::Badge, 1360, true);
    CHECK(motion.Progress() == .5f);
    motion.Advance(Reveal::Badge, 1720, true);
    CHECK(!motion.Running());
    motion.Advance(Reveal::Badge, 2720, true);
    CHECK(!motion.Running());
    motion.Advance(Reveal::ActivatedCard, 3000, true);
    CHECK(motion.Running());
    motion.Advance(Reveal::ActivatedCard, 3700, true);
    CHECK(motion.Progress() == .5f);
    motion.Advance(Reveal::ActivatedCard, 4400, true);
    CHECK(!motion.Running());
    motion.Advance(Reveal::Hidden, 5000, true);
    motion.Advance(Reveal::ActivatedCard, 6000, false);
    CHECK(!motion.Running() && motion.Progress() == 1.f);
    motion.Advance(Reveal::Offer, 6500, true);
    CHECK(motion.Running());
    motion.Advance(Reveal::Hidden, 6800, true);
    CHECK(!motion.Running());

    ActivationScreenModel<TestClient> screen("");
    auto fits = [&] {
        for (auto size : {D2D1::SizeF(460,650),D2D1::SizeF(560,820)}) {
            const auto modal = SettingsLayout::Get(size);
            const auto geometry = Arrange(modal,screen,screen.Content(),0);
            if (geometry.maximum > 0 || geometry.buttons.empty() ||
                geometry.buttons.back().bottom > modal.Bottom()) return false;
        }
        return true;
    };
    auto paste = [&](std::wstring_view text) { for (auto c : text) screen.Type(c); };
    using WatchmanActivation::TrialState;
    constexpr int64_t start = 1798689600;
    CHECK(screen.Paused() && screen.MonitoringSeconds() == 0);
    for (int elapsed = 0; elapsed < 30; ++elapsed) {
        WatchmanActivation::TrialClock clock;
        const auto at = start + elapsed*86400;
        clock.Reset({start,at},at,0);
        TestClient::trial = clock.Advance(at,0);
        screen.Tick(at);
        CHECK(!screen.Paused() && screen.ShowTrial() && screen.ShowOffer() && screen.days == 30 - elapsed && fits());
        CHECK(screen.Color() == (elapsed < 20 ? Tone::Blue : elapsed < 27 ? Tone::Amber : Tone::Red));
        CHECK(screen.MonitoringSeconds() == (std::min)(7,30-elapsed)*86400);
    }
    CHECK(screen.Status() == L"1 day left");
    CHECK(!Offer::ValidPrice(screen.offer.cents));
    screen.offer = {499,999,L"Launch price",Motion::Confetti,Palette::Rose,L"Blink Eye",L"Take a screen break."};
    CHECK(screen.offer.Price()==L"$4.99" && screen.ShowOffer());
    CHECK(!screen.CanBuy() && screen.CheckoutAddress().empty());
    screen.offer.checkout_enabled=true;
    CHECK(screen.CanBuy() && screen.CheckoutAddress()==L"https://" WATCHMAN_HOST L"/v1/checkout?cents=499");
    CHECK(screen.Content().actions[1].action==Action::Buy);
#ifdef WATCHMAN_CHECKOUT_REHEARSAL
    CHECK(screen.Content().actions[1].label == L"Test checkout  \u00B7  $4.99");
    CHECK(screen.CheckoutAddress() == L"https://watchman-staging.rayhankhan138.workers.dev/v1/checkout?cents=499");
    CHECK(std::wstring(WATCHMAN_PROFILE).find(L"CheckoutRehearsal16") != std::wstring::npos);
#elif defined(WATCHMAN_PRODUCTION)
    CHECK(screen.Content().actions[1].label == L"Buy Premium  \u00B7  $4.99");
    CHECK(screen.CheckoutAddress() == L"https://watchman-production.rayhankhan138.workers.dev/v1/checkout?cents=499");
    CHECK(std::wstring(WATCHMAN_PROFILE) == L"Software\\Dhoni Labs\\Watchman\\ActivationProduction");
#endif
    screen.CheckoutOpened(true);
    CHECK(!screen.Activated() && screen.Content().lines.back().find(L"email")!=std::wstring::npos);
    screen.CheckoutOpened(false);
    CHECK(screen.Content().lines.back().find(L"Browser")!=std::wstring::npos);
    screen.Leave();
    for (auto size : {D2D1::SizeF(460,650),D2D1::SizeF(560,820)}) {
        const auto modal = SettingsLayout::Get(size);
        const auto top = Arrange(modal,screen,screen.Content(),0);
        const auto end = Arrange(modal,screen,screen.Content(),top.maximum);
        CHECK(top.buttons.back().bottom <= modal.Bottom() && end.spotlight.bottom <= modal.Bottom());
        CHECK(top.spotlight.top > top.buttons.back().bottom);
    }
    screen.offer = Offer::Unavailable();
    TestClient::trial = {TrialState::Expired};
    screen.Tick(start + 30*86400);
    CHECK(screen.Paused() && screen.ShowOffer() && screen.Status() == L"Trial ended" && screen.Color() == Tone::Red);
    CHECK(screen.Content().actions.front().action == Action::Enter && fits());
    screen.offer = {499,999,L"Launch price",Motion::Confetti,Palette::Rose,L"",L"",true};
    CHECK(screen.CanBuy() && screen.Content().actions.back().action==Action::History && fits());
    screen.offer = Offer::Unavailable();
    for (auto condition : {TrialState::Start, TrialState::Offline, TrialState::Clock, TrialState::Storage}) {
        TestClient::trial = {condition};
        screen.Tick(start);
        CHECK(screen.Paused() && fits() && screen.Apply(Action::Check,start));
        CHECK(screen.Content().title == L"Checking trial..." && fits());
    }
    TestClient::trial = {};
    const auto key = L"WTCH-00000000-11111111-22222222-33333333";
    CHECK(screen.Apply(Action::Enter,1));
    CHECK(screen.Apply(Action::Verify,1));
    CHECK(screen.Content().title == L"Enter a key first");
    paste(L"wtch-example1-example2-example3-example4");
    CHECK(screen.Apply(Action::Verify,1));
    CHECK(screen.Content().title == L"Sample key only" && screen.Content().tone == Tone::Red);
    CHECK(screen.selected && screen.editing && screen.Entry() && !screen.Busy());
    CHECK(screen.Apply(Action::Home,1) && screen.Apply(Action::Enter,1));
    CHECK(screen.input.empty() && screen.Content().tone == Tone::Default);
    paste(L"WTCH-1");
    CHECK(screen.Apply(Action::Verify,1));
    CHECK(screen.Content().title == L"Invalid key format" && TestClient::requests == 0);
    paste(key);
    CHECK(screen.input == key && screen.Content().tone == Tone::Default);
    CHECK(screen.Apply(Action::Verify,1));
    CHECK(screen.Content().title == L"Connecting..." && screen.Busy() && !screen.Entry());
    CHECK(!screen.Apply(Action::Verify,1) && TestClient::requests == 1);
    screen.Tick(2);
    CHECK(screen.Busy());
    TestClient::response = Status::Unavailable;
    screen.Tick(3);
    CHECK(screen.Entry() && screen.editing && screen.selected && screen.Content().tone == Tone::Red);
    CHECK(screen.Apply(Action::Verify,4));
    screen.Leave();
    CHECK(screen.Busy() && screen.Content().actions.size() == 1);
    CHECK(screen.Content().actions.front().action == Action::Dashboard);
    TestClient::response = Status::InvalidKey;
    screen.Tick(5);
    CHECK(screen.Content().tone == Tone::Red && screen.Apply(Action::Enter,5));
    paste(key);
    CHECK(screen.Apply(Action::Verify,6));
    TestClient::response = Status::Idle;
    screen.Tick(7);
    CHECK(screen.Activated() && !screen.ShowOffer() && screen.input.empty() && !screen.Entry());
    CHECK(screen.Content().title == L"Activated" && screen.Content().tone == Tone::Green);
    CHECK(fits() && screen.Content().lines.size() == 5);
    CHECK(screen.Content().lines[3].find(LocalLicenseTime(1798689600)) != std::wstring::npos);
    CHECK(screen.Content().actions.front().action == Action::Manage);
    screen.offer = {499,999,L"Launch price",Motion::Confetti,Palette::Rose,L"Blink Eye",L"Take screen breaks with Blink Eye"};
    const auto owner_view = SettingsLayout::Get(D2D1::SizeF(560,820));
    screen.offer.checkout_enabled=true;
    CHECK(!screen.ShowOffer() && !screen.CanBuy() && screen.Content().title == L"Activated");
    CHECK(Arrange(owner_view,screen,screen.Content(),0).spotlight.top > 0);
    CHECK(screen.Apply(Action::Manage,8) && screen.page == Page::Manage && fits());
    CHECK(Arrange(owner_view,screen,screen.Content(),0).spotlight.top == 0);
    screen.offer = Offer::Unavailable();
    CHECK(screen.Content().actions.front().action == Action::Check);
    CHECK(screen.Apply(Action::Home,8) && screen.page == Page::Overview);
    CHECK(screen.Apply(Action::Manage,8) && screen.Apply(Action::Check,8));
    CHECK(screen.Content().title == L"Connecting..." && fits());
    TestClient::response = Status::Unavailable;
    screen.Tick(9);
    CHECK(screen.Activated() && screen.Content().tone == Tone::Amber && screen.page == Page::Manage);
    CHECK(screen.Apply(Action::Home,10) && screen.Content().lines.size() == 6 && fits());
    CHECK(screen.Apply(Action::Manage,11) && screen.Apply(Action::Check,11));
    TestClient::response = Status::Idle;
    screen.Tick(12);
    CHECK(screen.Activated() && !screen.Busy() && screen.page == Page::Overview);
    CHECK(screen.Content().title == L"Activated" && screen.Content().lines.size() == 5);
    const auto permanent = screen.Content();
    TestClient::deadline = 100;
    screen.Tick(99);
    CHECK(screen.Status() == L"Activated" && !screen.Paused() && screen.Content().lines == permanent.lines);
    screen.Tick(100);
    CHECK(screen.Paused() && !screen.Activated() && screen.Status() == L"Access ended");
    CHECK(screen.Content().actions.front().action == Action::Enter && fits());
    CHECK(screen.Apply(Action::History,100) && screen.Paused());
    CHECK(screen.Apply(Action::Enter,100));
    paste(key);
    CHECK(screen.Apply(Action::Verify,101));
    TestClient::response = Status::Expired;
    screen.Tick(102);
    CHECK(!screen.Activated() && screen.Entry() && screen.selected && screen.editing);
    CHECK(screen.Content().lines.front().find(L"expired") != std::wstring::npos && fits());
    paste(key);
    CHECK(screen.Apply(Action::Verify,103));
    TestClient::response = Status::Idle;
    TestClient::deadline = 0;
    screen.Tick(104);
    CHECK(screen.Activated() && !screen.Paused());
    return 0;
}

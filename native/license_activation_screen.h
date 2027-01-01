#pragma once

#include "license_activation.h"
#include "license_service.h"
#include "license_preview.h"
#include <ctime>

namespace WatchmanLicense {
// Show only dates from the verified grant. The server does not send the buyer's
// email or key, and the offline renewal date is not a subscription expiry.
inline std::wstring LocalLicenseTime(int64_t timestamp) {
    const std::time_t time = static_cast<std::time_t>(timestamp);
    std::tm local{};
    wchar_t text[32]{};
    if (timestamp <= 0 || localtime_s(&local, &time) ||
        !std::wcsftime(text, std::size(text), L"%d %b %Y  %H:%M", &local)) return L"Unavailable";
    return text;
}

inline View ActiveLicenseView(int64_t verified, int64_t offline_until) {
    return {L"Activated",
        {L"Watchman Premium",
         L"Device\tThis PC", L"Activation\tVerified",
         L"Last checked\t" + LocalLicenseTime(verified),
         L"Offline until\t" + LocalLicenseTime(offline_until)},
        {{Action::Manage, L"Manage license"}, {Action::Dashboard, L"Go to dashboard"}}, Tone::Green};
}

template<class Client>
class ActivationScreenModel {
public:
    explicit ActivationScreenModel(const std::string& issuer) : client_(issuer) {}
    void Load() { client_.Load(); }
    bool Busy() const { return client_.Busy(); }
    bool Activated() const { return client_.Activated(now_); }
    bool TrialEligible() const { return !client_.HasGrant() && !client_.Ended(now_); }
    bool TrialActive() const {
        return TrialEligible() && client_.Trial().state == WatchmanActivation::TrialState::Active;
    }
    bool Paused() const { return !Activated() && !TrialActive(); }
    int64_t MonitoringSeconds() const {
        if (Activated()) return client_.OfflineUntil() - now_;
        return TrialActive() ? client_.Trial().remaining : 0;
    }
    bool Refunded() const { return false; }
    bool ShowOffer() const {
        return page == Page::Overview && client_.Ready() && !Busy() && TrialEligible() &&
            (TrialActive() || client_.Trial().state == WatchmanActivation::TrialState::Expired);
    }
    bool ShowTrial() const { return page == Page::Overview && TrialActive() && !Busy(); }
    bool Entry() const { return page == Page::Enter && !client_.Busy(); }
    Tone Color() const {
        if (Busy()) return Tone::Blue;
        if (Activated()) return Tone::Green;
        if (TrialActive()) return TrialTone(days);
        if (TrialEligible() && client_.Trial().state == WatchmanActivation::TrialState::Start) return Tone::Blue;
        return Tone::Red;
    }
    std::wstring Status() const {
        if (Busy()) return L"Checking...";
        if (Activated()) return L"Activated";
        if (client_.Ended(now_)) return L"Access ended";
        if (client_.HasGrant()) return L"Reconnect";
        using WatchmanActivation::TrialState;
        const auto trial = client_.Trial();
        switch (trial.state) {
            case TrialState::Active: return std::to_wstring(days) + (days == 1 ? L" day left" : L" days left");
            case TrialState::Expired: return L"Trial ended";
            case TrialState::Clock: return L"Check clock";
            case TrialState::Ineligible: return L"Access ended";
            case TrialState::Storage: return L"Check setup";
            default: return trial.checking ? L"Checking..." : L"Reconnect";
        }
    }
    const wchar_t* KeyPlaceholder() const { return L"WTCH-XXXXXXXX-XXXXXXXX-XXXXXXXX-XXXXXXXX"; }

    void Tick(int64_t now) {
        now_ = now;
        const bool checking = client_.Busy();
        client_.Tick(now);
        days = TrialActive() ? client_.Trial().days : 0;
        if (Activated() && (page == Page::Enter || (checking && !Busy() &&
            client_.Result() == WatchmanActivation::Status::Idle))) Leave();
        else if (checking && !Busy() && Entry()) editing = selected = true;
    }

    void Leave() {
        page = Page::Overview;
        checkout_notice_.clear();
        attempted_ = false;
        input.clear();
        editing = selected = false;
    }

    void Type(wchar_t c) {
        if (!Entry() || !editing) return;
        if (c >= L'a' && c <= L'z') c -= L'a' - L'A';
        if (!(c == L'-' || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'\b')) return;
        attempted_ = false;
        if (selected) input.clear();
        selected = false;
        if (c == L'\b') {
            if (!input.empty()) input.pop_back();
        } else if (input.size() < 64) {
            input.push_back(c);
        }
    }

    bool CanBuy() const {
        return ShowOffer() && offer.checkout_enabled && Offer::ValidPrice(offer.cents);
    }
    std::wstring CheckoutAddress() const {
        if (!CanBuy()) return {};
        return L"https://" WATCHMAN_HOST L"/v1/checkout?cents=" + std::to_wstring(offer.cents);
    }
    void CheckoutOpened(bool opened) {
        checkout_notice_ = opened ? L"After payment, check your email for a key." :
            L"Browser did not open. Try again.";
    }
    View Content() const {
        const Button home{Action::Home, L"Back to license"};
        if (!client_.Ready()) {
            return {L"Watchman activation", {L"Verification key is missing from this build."},
                {{Action::Dashboard, L"Go to dashboard"}}, Tone::Amber};
        }
        // The request belongs to the client, even after navigating away and back.
        if (Busy()) {
            return {L"Connecting...", {L"Checking your license with Watchman.",
                L"You can leave this page while we check."},
                {{Action::Dashboard, L"Go to dashboard"}}, Tone::Blue};
        }
        if (page == Page::Enter) {
            View form{L"Activate Watchman", {L"Paste the Watchman license key you received."},
                {{Action::Verify, L"Activate on this PC"}, home}, Tone::Default};
            if (attempted_) {
                form.tone = Tone::Red;
                form.title = L"Activation failed";
                form.lines = {Message()};
                if (client_.Result() == WatchmanActivation::Status::InvalidFormat) {
                    if (input == L"WTCH-EXAMPLE1-EXAMPLE2-EXAMPLE3-EXAMPLE4" || input == sample_key) {
                        form.title = L"Sample key only";
                        form.lines = {L"Use the real key from your original email."};
                    } else {
                        form.title = input.empty() ? L"Enter a key first" : L"Invalid key format";
                    }
                }
            }
            return form;
        }
        if (Activated()) {
            const bool failed = client_.Result() != WatchmanActivation::Status::Idle;
            if (page == Page::Manage) {
                return {L"Manage license",
                    {L"There is no automatic charge.",
                     L"Online checks renew offline access.",
                     L"Device\tThis PC", L"Offline until\t" + LocalLicenseTime(client_.OfflineUntil()),
                     failed ? Message() : L"Your activation is saved on this PC."},
                    {{Action::Check, L"Check activation"}, home}, failed ? Tone::Amber : Tone::Default};
            }
            auto view = ActiveLicenseView(client_.LastVerified(), client_.OfflineUntil());
            if (failed) {
                view.lines[2] = L"Activation\tSaved on this PC";
                view.lines.push_back(Message());
            }
            return view;
        }
        if (client_.Ended(now_)) {
            return {L"Access ended", {L"Enter a new key to resume monitoring.", L"Your saved history is still available."},
                {{Action::Enter, L"Enter license key"}, {Action::History, L"View saved data"}}, Tone::Red};
        }
        if (client_.HasGrant()) {
            return {L"Reconnect to verify", {L"The saved offline period has ended.", Message()},
                {{Action::Check, L"Check activation"}, {Action::Dashboard, L"Go to dashboard"}}, Tone::Amber};
        }
        const bool failed = client_.Result() != WatchmanActivation::Status::Idle &&
            client_.Result() != WatchmanActivation::Status::InvalidFormat;
        const Button enter{Action::Enter, L"Enter license key"};
        const Button history{Action::History, L"View saved data"};
        const auto trial = client_.Trial();
        using WatchmanActivation::TrialState;
        if (CanBuy()) {
#ifdef WATCHMAN_CHECKOUT_REHEARSAL
            const Button buy{Action::Buy, L"Test checkout  \u00B7  " + offer.Price()};
            const auto notice = checkout_notice_.empty() ? L"Use a test card only. No real charge." : checkout_notice_;
#else
            const Button buy{Action::Buy, L"Buy Premium  \u00B7  " + offer.Price()};
            const auto notice = checkout_notice_.empty() ? L"Pay once through Polar in your browser." : checkout_notice_;
#endif
            if (TrialActive()) {
                return {L"Watchman Premium", {L"Trial ends\t" + LocalLicenseTime(trial.ends), notice},
                    {enter, buy}, Tone::Default};
            }
            return {L"Watchman Premium", {notice}, {enter, buy, history}, Tone::Default};
        }
        if (TrialActive()) {
            return {L"Watchman Premium",
                {L"Trial ends\t" + LocalLicenseTime(trial.ends),
                 L"All features on one PC"},
                {enter, {Action::Dashboard, L"Go to dashboard"}}, Tone::Default};
        }
        if (ShowOffer()) {
            return {L"Watchman Premium", {L"Enter a key to resume monitoring."},
                {enter, history}, Tone::Default};
        }
        if (trial.state == TrialState::Expired || trial.state == TrialState::Ineligible) {
            return {Status(), {L"Monitoring has stopped.", L"Your saved history is still available."},
                {enter, history}, Tone::Red};
        }
        if (failed) return {L"Activation failed", {Message()}, {enter, history}, Tone::Red};
        if (trial.checking) return {L"Checking trial...", {L"Connecting to Watchman."},
            {enter, history}, Tone::Blue};
        const bool clock = trial.state == TrialState::Clock;
        const bool storage = trial.state == TrialState::Storage;
        const bool start = trial.state == TrialState::Start;
        return {clock ? L"Check your clock" : storage ? L"Storage unavailable" :
                    start ? L"Start your trial" : L"Reconnect to verify",
                {clock ? L"Check your Windows date and time." :
                 storage ? L"Could not save access on this PC." :
                 start ? L"Connect to start 30 days free." : L"Connect to check your trial."},
                {{Action::Check,L"Try again"}, enter, history}, Tone::Amber};
    }

    bool Apply(Action action, int64_t now) {
        if (action == Action::Home || action == Action::Dashboard || action == Action::History) {
            Leave();
            return true;
        }
        if (action == Action::Enter && client_.Ready() && !Busy() && (!client_.HasGrant() || client_.Ended(now_))) {
            checkout_notice_.clear();
            page = Page::Enter;
            attempted_ = false;
            editing = true;
            selected = false;
            return true;
        }
        if (action == Action::Verify && Entry()) {
            attempted_ = true;
            if (client_.Activate(input, now)) editing = selected = false;
            else editing = selected = true;
            return true;
        }
        if (action == Action::Manage && Activated() && !Busy()) {
            page = Page::Manage;
            return true;
        }
        if (action == Action::Check && TrialEligible() && !Busy()) {
            return client_.CheckTrial(now);
        }
        if (action == Action::Check && client_.HasGrant() && !client_.Busy()) {
            client_.Refresh(now);
            return true;
        }
        return false;
    }

    Page page = Page::Overview;
    std::wstring input;
    bool editing = false;
    bool selected = false;
    int days = 0;
    Offer offer = Offer::Unavailable();

private:
    std::wstring checkout_notice_;
    const wchar_t* Message() const {
        using WatchmanActivation::Status;
        switch (client_.Result()) {
            case Status::Working: return L"Checking with Watchman.";
            case Status::InvalidFormat: return L"Enter the full WTCH license key.";
            case Status::InvalidKey: return L"Key not recognized. Check it and retry.";
            case Status::OtherPC: return L"This key is already active on another PC.";
            case Status::Expired: return L"This key has expired. Enter a new key.";
            case Status::Rejected: return L"The server no longer accepts this activation.";
            case Status::Clock: return L"Check your Windows date and time.";
            case Status::Throttled: return L"Too many attempts. Try again in a minute.";
            case Status::Unavailable: return L"Could not connect. Try again later.";
            case Status::Untrusted: return L"Could not verify the activation response.";
            case Status::Storage: return L"Could not read or save activation on this PC.";
            case Status::Setup: return L"Verification key is missing from this build.";
            default:
                return Activated() ? L"Signed activation saved on this PC." : L"Enter your Watchman license key.";
        }
    }

    Client client_;
    bool attempted_ = false;
    int64_t now_ = 0;
};

#ifdef WATCHMAN_LICENSE_ACTIVATION
class ActivationScreen : public ActivationScreenModel<WatchmanActivation::Client> {
public:
    ActivationScreen() : ActivationScreenModel(WATCHMAN_ACTIVATION_PUBLIC_KEY) {}
};
#endif
} // namespace WatchmanLicense

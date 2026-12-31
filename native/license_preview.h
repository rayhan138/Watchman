#pragma once

// Offline fixtures for the private test build. No production entitlement,
// secret, customer record, checkout URL or payment API belongs in this model.
#include "license_offer.h"
#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace WatchmanLicense {
constexpr int trial_days = 30;
constexpr int64_t day = 86400;
constexpr wchar_t sample_key[] = L"WTCH-DEMO-4K7P-9RX2";
enum class State : uint32_t { Trial, Pending, Paid, Activated, Released, Refunded, OtherPC };
enum class Page {
    Overview, Checkout, Pending, Declined, Paid, Email, Enter, Invalid, Offline,
    Recover, Resent, InUse, ConfirmMove, Manage, Disconnect, Scenarios
};
enum class Action {
    None, Home, Buy, Cancel, Pay, Wait, Decline, Check, Email, Enter, Fill, Verify,
    Recover, Resend, Manage, Disconnect, Release, ConfirmMove, Approve, Scenarios,
    StartOver, LastWeek, LastDays, Expire, Offline, InUse, Refund, Dashboard, History
};
enum class Tone { Default, Blue, Amber, Red, Green };
inline Tone TrialTone(int days_left) {
    return days_left <= 3 ? Tone::Red : days_left <= 10 ? Tone::Amber : Tone::Blue;
}

struct Button {
    Action action;
    std::wstring label;
};

struct View {
    std::wstring title;
    std::vector<std::wstring> lines;
    std::vector<Button> actions;
    Tone tone = Tone::Default;
};

struct Record {
    int64_t started = 0;
    State state = State::Trial;
    bool Valid(int64_t now) const {
        return started > 0 && started <= now && state <= State::OtherPC;
    }
    uint64_t Pack() const {
        return (static_cast<uint64_t>(started) << 8) | static_cast<uint32_t>(state);
    }
    static Record Unpack(uint64_t packed) {
        return {static_cast<int64_t>(packed >> 8), static_cast<State>(packed & 255)};
    }
};
inline int DaysLeft(int64_t started, int64_t now) {
    if (started <= 0 || now < started) return trial_days;
    return static_cast<int>((std::max)(int64_t{0}, trial_days - (now - started) / day));
}

class Preview {
public:
    Record record{};
    Offer offer{};
    Offer checkout{}; // Freeze the displayed amount on Buy, including retries and pending orders.
    Page page = Page::Overview;
    std::wstring input;
    bool editing = false, selected = false, storage_error = false;
    int days = trial_days;
    bool Activated() const { return record.state == State::Activated; }
    bool Busy() const { return false; }
    bool Refunded() const { return record.state == State::Refunded; }
    const wchar_t* KeyPlaceholder() const { return L"WTCH-XXXX-XXXX-XXXX"; }
    bool Paused() const {
        return !Activated() && (days == 0 || record.state == State::Released || record.state == State::Refunded);
    }
    bool Entry() const { return page == Page::Enter || page == Page::Invalid || page == Page::Offline; }
    bool ShowOffer() const {
        return page == Page::Overview && (record.state == State::Trial || record.state == State::Refunded);
    }
    bool ShowTrial() const { return ShowOffer() && !Paused(); }
    Tone Color() const {
        if (Activated()) return Tone::Green;
        return Paused() ? Tone::Red : TrialTone(days);
    }
    std::wstring Status() const {
        if (Activated()) return L"Activated";
        if (Paused()) return days == 0 && record.state != State::Released && record.state != State::Refunded
            ? L"Trial ended" : L"Paused";
        return std::to_wstring(days) + (days == 1 ? L" day left" : L" days left");
    }
    void Tick(int64_t now) {
        if (!record.started) record.started = now;
        days = DaysLeft(record.started, now);
    }
    void Leave() {
        page = Page::Overview;
        editing = selected = false;
        input.clear();
    }
    void Type(wchar_t c) {
        if (!Entry() || !editing) return;
        if (c >= L'a' && c <= L'z') c -= L'a' - L'A';
        if (!(c == L'-' || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'\b')) return;
        if (selected) input.clear();
        selected = false;
        if (c == L'\b') { if (!input.empty()) input.pop_back(); }
        else if (input.size() < 23) input += c;
        if (page == Page::Invalid) page = Page::Enter;
    }
    View Content() const {
        using A = Action;
        using P = Page;
        const Button home{A::Home, L"Back to license"}, enter{A::Enter, L"Enter license key"};
        switch (page) {
        case P::Overview:
            if (Activated()) return {L"Activated",
                {L"Watchman Premium   /   One-time purchase", L"Owner\ta\u2022\u2022\u2022@example.com", L"Device\tThis PC",
                 L"Key\t\u2022\u2022\u2022\u2022  9RX2", L"Expires\tNever"},
                {{A::Manage,L"Manage license"}, {A::Dashboard,L"Go to dashboard"}}, Tone::Green};
            if (record.state == State::Pending) return Pending();
            if (record.state == State::Paid) return Paid();
            if (record.state == State::OtherPC) return InUse();
            if (record.state == State::Released) return {L"PC disconnected",
                {L"Your key is ready for another PC.", L"History and settings remain on this PC."},
                {enter,{A::Email,L"Open sample email"},{A::History,L"View saved data"}},Tone::Amber};
            return {L"Watchman Premium",
                {L"All Watchman features", L"One active PC, transferable", L"Works offline after activation"},
                {{A::Buy,L"Buy Premium  \u00B7  " + offer.Price()}, record.state == State::Refunded
                    ? Button{A::History,L"View saved data"} : enter}};
        case P::Checkout: return {L"Polar checkout",
            {L"Watchman Premium   /   One PC", L"Regular price\t" + Offer::Dollars(checkout.regular),
             L"Discount\t" + std::wstring(checkout.regular > checkout.cents ? L"\u2212" : L"") +
                 Offer::Dollars(checkout.regular - checkout.cents),
             L"Total today\t" + checkout.Price() + L" USD", L"Sample card\t\u2022\u2022\u2022\u2022 4242", L"Send key to alex@example.com"},
            {{A::Pay,L"Simulate payment  \u00B7  " + checkout.Price()}, {A::Wait,L"Preview pending payment"},
             {A::Decline,L"Preview declined payment"},{A::Cancel,L"Cancel checkout"}}};
        case P::Pending: return Pending();
        case P::Declined: return {L"Payment declined",
            {L"No payment was taken.",L"Try another method or return to Watchman."},
            {{A::Buy,L"Return to checkout"}, home},Tone::Red};
        case P::Paid: return Paid();
        case P::Email: return {L"Your license key",
            {L"From\tDhoni Labs", L"To\talex@example.com", L"Watchman Premium", sample_key,
             L"Keep this email for future installations."},
            {{A::Fill,L"Use demo key in Watchman"}, enter,home}};
        case P::Enter: case P::Invalid: case P::Offline:
            return {L"Activate Watchman",
                {L"Use the sample key only.", page == P::Invalid ? L"Key not recognized. Check the characters." :
                page == P::Offline ? L"Offline. Reconnect and try again." : L"Activation is simulated on this PC."},
                {{A::Verify,page == P::Offline ? L"Retry activation" : L"Activate on this PC"},
                 {A::Fill,L"Fill demo key"},{A::Recover,L"Recover missing email"}, home},
                page == P::Invalid ? Tone::Red : page == P::Offline ? Tone::Amber : Tone::Default};
        case P::Recover: return {L"Recover your key",
            {L"Use your purchase email.",L"alex@example.com",L"The original license stays the same."},
            {{A::Resend,L"Simulate sending a copy"},enter, home}};
        case P::Resent: return {L"Check your inbox",
            {L"If this address matches a purchase,",L"you\u2019ll receive a copy of the same key.",L"Check your spam folder too."},
            {{A::Email,L"Open sample email"},enter,home},Tone::Green};
        case P::Manage: return {L"Manage license",
            {L"Activated   \u00B7   1 of 1 PCs", L"Device\tThis PC", L"Order\tWM-DEMO-042", L"Paid once\t" + checkout.Price() + L" USD",
             L"Transfer your key when changing PCs."},
            {{A::Disconnect,L"Transfer license"},home},Tone::Green};
        case P::Disconnect: return {L"Disconnect this PC?",
            {L"Your license will be available on a new PC.", L"Your history and settings stay here.",
             L"Enter the same key on the new PC."},
            {{A::Release,L"Disconnect this PC"}, {A::Manage,L"Cancel"}},Tone::Amber};
        case P::InUse: return InUse();
        case P::ConfirmMove: return {L"Confirm transfer",
            {L"Sample email to a\u2022\u2022\u2022@example.com", L"Approving removes access on HOME-PC",L"when that PC reconnects."},
            {{A::Approve,L"Simulate approval"}, home}};
        case P::Scenarios: return {L"Preview controls",
            {L"Test only. No charges or messages.", L"Background recording continues."},
            {{A::StartOver,L"Reset demo  \u00B7  30 days"}, {A::LastWeek,L"7 days remaining"},
             {A::LastDays,L"2 days remaining"}, {A::Expire,L"Trial expired"},
             {A::Offline,L"Offline activation"}, {A::InUse,L"Key on another PC"}, {A::Refund,L"Refunded purchase"}, home}};
        }
        return {};
    }

    // Dispatch only actions offered by the current screen. A pending order
    // must be reconciled before another checkout can be offered.
    bool Apply(Action action, int64_t now) {
        using A = Action;
        using P = Page;
        const auto view = Content();
        if (action != A::Scenarios && action != A::Home &&
            std::none_of(view.actions.begin(), view.actions.end(),
                [action](const Button& b){ return b.action == action; })) return false;
        editing = selected = false;
        switch (action) {
        case A::Home: case A::Cancel: Leave(); break;
        case A::Buy:
            if (ShowOffer()) checkout = offer;
            page = P::Checkout;
            break;
        case A::Wait: record.state = State::Pending; page = P::Pending; break;
        case A::Check: case A::Pay: record.state = State::Paid; page = P::Paid; break;
        case A::Decline: page = P::Declined; break;
        case A::Email: page = P::Email; break;
        case A::Enter: page = P::Enter; editing = true; break;
        case A::Fill: input = sample_key; page = P::Enter; editing = selected = true; break;
        case A::Verify:
            if (input != sample_key) { page = P::Invalid; editing = selected = true; break; }
            if (record.state == State::Refunded) { page = P::Invalid; editing = selected = true; break; }
            [[fallthrough]];
        case A::Approve: record.state = State::Activated; Leave(); break;
        case A::Recover: page = P::Recover; break;
        case A::Resend: page = P::Resent; break;
        case A::Manage: page = P::Manage; break;
        case A::Disconnect: page = P::Disconnect; break;
        case A::Release: record.state = State::Released; Leave(); break;
        case A::ConfirmMove: page = P::ConfirmMove; break;
        case A::Scenarios: Leave(); page = P::Scenarios; break;
        case A::StartOver: case A::LastWeek: case A::LastDays: case A::Expire: {
            const int remaining = action == A::LastWeek ? 7 : action == A::LastDays ? 2 :
                action == A::Expire ? 0 : trial_days;
            checkout = {};
            record = {now - (trial_days - remaining) * day, State::Trial};
            Leave(); break;
        }
        case A::Offline: record.state = State::Paid; input = sample_key; page = P::Offline; editing = true; break;
        case A::InUse: record.state = State::OtherPC; page = P::InUse; break;
        case A::Refund: record.state = State::Refunded; Leave(); break;
        case A::Dashboard: case A::History: Leave(); break;
        default: return false;
        }
        Tick(now);
        return true;
    }
private:
    static View InUse() {
        return {L"Key already in use",
            {L"Your key is active on HOME-PC.",L"Confirm the move through your email."},
            {{Action::ConfirmMove,L"Send sample transfer link"}},Tone::Amber};
    }
    View Pending() const {
        return {L"Payment pending", {L"Order\tWM-DEMO-042   \u00B7   " + checkout.Price() + L" USD",
            L"We\u2019re checking the original payment.",L"Please don\u2019t pay again."}, {{Action::Check,L"Check payment status"}},Tone::Amber};
    }
    View Paid() const {
        return {L"Payment received", {L"Order\tWM-DEMO-042   \u00B7   " + checkout.Price() + L" USD",
            L"Your sample email is ready.", L"alex@example.com"},
            {{Action::Email,L"Open sample email"}, {Action::Enter,L"Enter license key"}, {Action::Recover,L"My key hasn\u2019t arrived"}}, Tone::Green};
    }
};
} // namespace WatchmanLicense

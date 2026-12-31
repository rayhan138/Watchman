#include <windows.h>
#include "license_layout.h"
#include <iostream>
#include <stdexcept>

namespace {
using namespace WatchmanLicense;
constexpr int64_t start = 1700000000;
void Require(bool ok, const char* what) { if (!ok) throw std::runtime_error(what); }
void Go(Preview& p, Action a) { Require(p.Apply(a,start),"Missing preview action"); }

void CheckLayout(const Preview& p) {
    const auto view = p.Content();
    Require(view.title.find(L'\t')==std::wstring::npos, "Unexpected tab in page heading");
    for (const auto& b : view.actions)
        Require(b.label.find(L'\t')==std::wstring::npos, "Unexpected tab in button label");
    for (float w : {460.f, 550.f, 560.f, 630.f, 960.f}) {
        for (float h : {650.f, 820.f}) {
            const auto m = SettingsLayout::Get(D2D1::SizeF(w,h));
            const auto top = Arrange(m,p,view,0);
            const auto end = Arrange(m,p,view,top.maximum);
            Require(m.Navigation(SettingsLayout::license).bottom < m.Bottom(),"License tab outside window");
            Require(top.card.top >= m.Top() && end.buttons.back().bottom <= m.Bottom(),"Unreachable buttons");
            if (p.page==Page::Overview || p.page==Page::Checkout)
                Require(top.maximum==0, "Price and purchase actions must fit the minimum height");
            Require(!p.Entry() || top.input.bottom < top.buttons.front().top,"Input overlaps button");
            for (size_t i=1; i<view.actions.size(); ++i)
                Require(top.buttons[i].top > top.buttons[i-1].bottom,"Buttons overlap");
        }
    }
}
void Test() {
    using A = Action;
    Preview p;
    p.Tick(start);
    Require(p.days==30 && p.Color()==Tone::Blue,"Initial trial");
    p.Tick(start+23*day);
    Require(p.days==7 && p.Color()==Tone::Amber,"Final week");
    p.Tick(start+27*day);
    Require(p.days==3 && p.Color()==Tone::Red,"Final three days");
    p.Tick(start+30*day-1);
    Require(p.Status()==L"1 day left" && !p.Paused(),"Partial day must stay usable");
    p.Tick(start+30*day);
    Require(p.Paused() && p.days==0,"Expiry boundary");
    Require(!Record{start+1,State::Trial}.Valid(start) &&
        !Record{start,static_cast<State>(250)}.Valid(start),"Malformed local record");
    for (int i=0; i<=static_cast<int>(Page::Scenarios); ++i) {
        p.page = static_cast<Page>(i);
        CheckLayout(p);
    }
    Go(p,A::StartOver);
    Go(p,A::Scenarios); Go(p,A::LastWeek);
    Require(p.days==7 && p.Color()==Tone::Amber,"Seven-day demo shortcut");
    Go(p,A::Scenarios); Go(p,A::StartOver);
    p.offer = {749,1299,L"Winter offer",Motion::Fade,Palette::Ocean};
    Require(p.Content().actions.front().label.find(L"$7.49")!=std::wstring::npos,"Buy uses the displayed price");
    Go(p,A::Buy);
    p.offer = {899,899,L"Standard price",Motion::None,Palette::Rose};
    Require(p.Content().lines[2].find(L"$5.50")!=std::wstring::npos &&
        p.Content().actions.front().label.find(L"$7.49")!=std::wstring::npos,"Lock amount and discount on checkout");
    Go(p,A::Cancel);
    Require(p.Content().actions.front().label.find(L"$8.99")!=std::wstring::npos,"Show latest offer after cancellation");
    Require(p.record.state==State::Trial,"Checkout cancellation");
    Go(p,A::Buy); Go(p,A::Decline); Go(p,A::Buy); Go(p,A::Wait); Go(p,A::Home);
    p.offer = {};
    Require(p.Content().lines.front().find(L"$8.99")!=std::wstring::npos,"Pending order keeps its price");
    Preview restart;
    restart.record = Record::Unpack(p.record.Pack());
    restart.Tick(start+day);
    Require(restart.record.Valid(start+day) && restart.days==29 && restart.record.state==State::Pending &&
        !restart.ShowOffer(),"Restart lost the pending order or reset the trial");
    Require(!p.Apply(A::Buy,start) && !p.Apply(A::Pay,start) && !p.Activated(),"Repeat charge offered");
    Go(p,A::Check); Go(p,A::Recover); Go(p,A::Resend); Go(p,A::Email);
    Require(!p.Activated(),"Email is not activation");
    Go(p,A::Enter);
    p.Type(L'x'); Go(p,A::Verify);
    Require(!p.Activated() && p.page==Page::Invalid,"Invalid key activated");
    Go(p,A::Fill); Go(p,A::Verify);
    p.Tick(start+365*day);
    Require(p.Activated() && !p.Paused() && p.Status()==L"Activated" && p.input.empty(),"Activation after trial");
    CheckLayout(p);
    Go(p,A::Manage);
    Require(p.Content().lines[3].find(L"$8.99")!=std::wstring::npos,"Paid receipt keeps the checkout price");
    Go(p,A::Disconnect); Go(p,A::Manage);
    Require(p.Activated(),"Transfer canceled");
    Go(p,A::Disconnect); Go(p,A::Release);
    Require(p.Paused(),"Disconnected device still showing readings");
    CheckLayout(p);
    Go(p,A::Scenarios); Go(p,A::Offline);
    Require(!p.Activated() && !p.input.empty(),"Offline retry lost the key");
    Go(p,A::Verify); Go(p,A::Scenarios); Go(p,A::Refund);
    Require(p.Paused(),"Refund should pause display");
    Require(!p.Apply(A::Enter,start) && !p.Activated(),"Refunded sample unlocked");
    Go(p,A::Scenarios); Go(p,A::InUse); Go(p,A::Home);
    Require(!p.Apply(A::Enter,start) && !p.Apply(A::Approve,start),"Move needs explicit confirmation");
    Go(p,A::ConfirmMove); Go(p,A::Approve);
    Require(p.Activated(),"Device transfer");
    restart.record=Record::Unpack(p.record.Pack());
    restart.Tick(start+90*day);
    Require(restart.Activated() && !restart.Paused(),"Restart lost activation");
}
}

int main() {
    try { Test(); std::cout<<"License preview checks passed\n"; return 0; }
    catch (const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
}

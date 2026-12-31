#include "watchman_popup.h"
#include <d2d1helper.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cwchar>
#include <utility>

namespace {
using Microsoft::WRL::ComPtr;
using namespace D2D1;
using Rect = D2D1_RECT_F;
constexpr int colors = 10;
constexpr COLORREF presets[colors] = {
    RGB(255,255,255), RGB(24,24,27), RGB(144,151,165), RGB(240,125,172), RGB(251,94,81),
    RGB(243,182,74), RGB(128,255,128), RGB(99,214,255), RGB(66,123,255), RGB(169,123,250)
};
bool Inside(Rect r, float x, float y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }
float Width(Rect r) { return r.right - r.left; }
float Height(Rect r) { return r.bottom - r.top; }
std::wstring Hex(COLORREF c) {
    wchar_t text[7]{};
    swprintf_s(text, L"%02X%02X%02X", GetRValue(c), GetGValue(c), GetBValue(c));
    return text;
}
bool Digit(wchar_t c) { return (c >= L'0' && c <= L'9') || (c >= L'A' && c <= L'F') || (c >= L'a' && c <= L'f'); }
COLORREF Hsv(float hue, float saturation, float value) {
    auto channel = [&](float n) {
        const float k = std::fmod(n + hue * 6.f, 6.f);
        const float amount = std::clamp(std::min(k, 4.f - k), 0.f, 1.f);
        return int(std::lround(255.f * value * (1.f - saturation * amount)));
    };
    return RGB(channel(5), channel(3), channel(1));
}
D2D1_COLOR_F ColorOf(COLORREF c) {
    return ColorF(GetRValue(c)/255.f, GetGValue(c)/255.f, GetBValue(c)/255.f);
}
struct Painter {
    ID2D1RenderTarget* target;
    IDWriteFactory* factory;
    ID2D1SolidColorBrush* brush;
    IDWriteInlineObject* ellipsis;
    ID2D1SolidColorBrush* Ink(D2D1_COLOR_F c) { brush->SetColor(c); return brush; }
    void Fill(Rect r, D2D1_COLOR_F c, float radius = 0) {
        target->FillRoundedRectangle(RoundedRect(r, radius, radius), Ink(c));
    }
    void Edge(Rect r, D2D1_COLOR_F c, float radius = 0, float stroke = 1) {
        target->DrawRoundedRectangle(RoundedRect(r, radius, radius), Ink(c), stroke);
    }
    void Line(float x, float y, float ex, float ey, D2D1_COLOR_F c, float width = 1.5f) {
        target->DrawLine(Point2F(x,y), Point2F(ex,ey), Ink(c), width);
    }
    void Text(const std::wstring& s, Rect r, IDWriteTextFormat* font, D2D1_COLOR_F c,
              bool center = false, bool wrap = false) {
        if (s.empty() || Width(r) <= 0 || Height(r) <= 0) return;
        ComPtr<IDWriteTextLayout> layout;
        if (FAILED(factory->CreateTextLayout(s.data(), static_cast<UINT32>(s.size()), font, Width(r), Height(r), &layout))) return;
        layout->SetTextAlignment(center ? DWRITE_TEXT_ALIGNMENT_CENTER : DWRITE_TEXT_ALIGNMENT_LEADING);
        layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        layout->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
        const DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        if (ellipsis) layout->SetTrimming(&trim, ellipsis);
        target->DrawTextLayout(Point2F(r.left,r.top), layout.Get(), Ink(c), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
    void Gradient(Rect r, const D2D1_GRADIENT_STOP* stops, UINT count, bool vertical, float radius) {
        ComPtr<ID2D1GradientStopCollection> collection;
        ComPtr<ID2D1LinearGradientBrush> gradient;
        if (SUCCEEDED(target->CreateGradientStopCollection(stops, count, &collection)) &&
            SUCCEEDED(target->CreateLinearGradientBrush(LinearGradientBrushProperties(
                Point2F(r.left, r.top), vertical ? Point2F(r.left,r.bottom) : Point2F(r.right,r.top)),
                collection.Get(), &gradient))) target->FillRoundedRectangle(RoundedRect(r,radius,radius),gradient.Get());
    }
};
}

void WatchmanPopup::Close() {
    mode_ = Mode::Closed;
    pick_ = {};
    color_pick_ = {};
    options_.clear();
    subtitle_.clear();
    detail_.clear();
    focus_ = offset_ = visible_ = wheel_ = drag_ = 0;
    x_ = y_ = -1;
    panel_ = thumb_ = {};
}

void WatchmanPopup::List(std::wstring title, std::vector<Option> items, Pick pick,
                         std::wstring subtitle, std::wstring detail) {
    Close();
    mode_ = Mode::List;
    title_ = std::move(title);
    subtitle_ = std::move(subtitle);
    detail_ = std::move(detail);
    options_ = std::move(items);
    pick_ = std::move(pick);
    for (int i = 0; i < int(options_.size()); ++i) {
        if (options_[i].selected && options_[i].enabled) { focus_ = i; break; }
    }
}

void WatchmanPopup::Color(std::wstring title, COLORREF initial, std::function<void(COLORREF)> pick) {
    Close();
    mode_ = Mode::Color;
    title_ = std::move(title);
    original_ = initial;
    hue_ = 0;
    SetRgb(initial);
    select_all_ = true;
    color_pick_ = std::move(pick);
}

void WatchmanPopup::SetRgb(COLORREF color) {
    rgb_ = color;
    digits_ = Hex(rgb_);
    const float r = GetRValue(color)/255.f, g = GetGValue(color)/255.f, b = GetBValue(color)/255.f;
    value_ = std::max({r,g,b});
    const float span = value_ - std::min({r,g,b});
    saturation_ = value_ > 0 ? span / value_ : 0;
    if (span > 0) {
        float sector = value_ == r ? (g-b)/span : value_ == g ? (b-r)/span + 2 : (r-g)/span + 4;
        hue_ = (sector < 0 ? sector + 6 : sector) / 6;
    }
}

void WatchmanPopup::UpdateHsv() {
    if (digits_.size() != 6) return;
    const auto v = std::wcstoul(digits_.c_str(), nullptr, 16);
    SetRgb(RGB(v >> 16, v >> 8, v));
}

void WatchmanPopup::CommitColor() {
    if (digits_.size() != 6) return;
    auto pick = std::move(color_pick_);
    Close();
    if (pick) pick(rgb_);
}

void WatchmanPopup::Activate(int index) {
    if (index < 0 || index >= int(options_.size()) || !options_[index].enabled) return;
    const auto result = options_[index].value;
    auto pick = std::move(pick_);
    Close();
    if (pick) pick(result);
}

D2D1_RECT_F WatchmanPopup::Swatch(int i) const {
    const float x = sv_.left + i * (Width(sv_) - 24) / (colors - 1);
    return RectF(x, panel_.top + 266, x + 24, panel_.top + 290);
}
D2D1_RECT_F WatchmanPopup::Row(int i) const {
    const float y = rows_top_ + (i - offset_) * row_height_;
    return RectF(panel_.left + 12, y + 2, panel_.right - 12, y + row_height_ - 2);
}
void WatchmanPopup::Reveal() {
    if (!visible_) return;
    offset_ = std::max(0, std::min(offset_, focus_));
    if (focus_ >= offset_ + visible_) offset_ = focus_ - visible_ + 1;
}

void WatchmanPopup::Paint(ID2D1RenderTarget* target, IDWriteFactory* factory, IDWriteTextFormat* title,
        IDWriteTextFormat* body, IDWriteTextFormat* caption, bool dark, D2D1_SIZE_F size) {
    if (!Open()) return;
    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(target->CreateSolidColorBrush(ColorF(0), &brush))) return;
    ComPtr<IDWriteInlineObject> ellipsis;
    factory->CreateEllipsisTrimmingSign(body, &ellipsis);
    Painter p{target, factory, brush.Get(), ellipsis.Get()};
    const auto surface = ColorF(dark ? 0x151515 : 0xFFFFFF);
    const auto ink = ColorF(dark ? 0xFAFAFA : 0x101010);
    const auto note = ColorF(dark ? 0xBEBEC3 : 0x56565F);
    const auto edge = ColorF(dark ? 0x46464B : 0xD0D0D6);
    const auto hover = ColorF(dark ? 0x29292C : 0xF3F3F5);
    const auto focus = ColorF(dark ? 0x95BBFF : 0x245CCF);
    const bool color = EditingColor();
    const float width = std::min(size.width - 28, color ? 366.f : 420.f);
    const float header = 60.f + (subtitle_.empty() ? 0.f : 19.f) + (detail_.empty() ? 0.f : 46.f);
    row_height_ = std::any_of(options_.begin(),options_.end(),[](const auto& row) {return !row.note.empty();}) ? 60.f : 46.f;
    const bool long_names = row_height_ == 60 && std::any_of(options_.begin(),options_.end(),
        [](const auto& row){return row.title.size() > 43;});
    if (long_names) row_height_ = 72.f;
    const int capacity = std::max(1, std::min(8,int((size.height - 64 - header) / row_height_)));
    const int shown = std::min(capacity, int(options_.size()));
    if (shown != visible_) {
        visible_ = shown;
        offset_ = std::min(offset_, int(options_.size()) - shown);
        Reveal();
    }
    const float height = color ? 444.f : header + 14.f + shown * row_height_;
    const float left = std::floor((size.width-width)/2), top = std::floor((size.height-height)/2);
    const float right = left+width, bottom = top+height;
    panel_ = RectF(left,top,right,bottom);
    close_ = RectF(right-48, top+12, right-12, top+48);
    p.Fill(RectF(0,0,size.width,size.height), ColorF(0x090914, dark ? .62f : .31f));
    for (float i = 9; i >= 2; i -= 2)
        p.Fill(RectF(left-i,top-i+4,right+i,bottom+i+4), ColorF(0, .034f), 21+i);
    p.Fill(panel_, surface, 21);
    p.Edge(panel_, edge, 21);
    p.Text(title_, RectF(left+22,top+9,right-50,top+51), title, ink);
    if (Inside(close_,x_,y_)) p.Fill(close_,hover,18);
    p.Line(right-35,top+25,right-25,top+35,ink);
    p.Line(right-25,top+25,right-35,top+35,ink);
    if (!color) {
        p.Text(subtitle_, RectF(left+22,top+43,right-20,top+64),caption,note);
        p.Text(detail_, RectF(left+22,top+65,right-20,top+107),caption,note,false,true);
        rows_top_ = top+header;
        p.Line(left+20,rows_top_-3,right-20,rows_top_-3,edge,1);
        for (int i = offset_; i < offset_ + visible_; ++i) {
            const auto r = Row(i);
            const auto& item = options_[i];
            const bool selected = item.selected && item.enabled;
            const bool hot = Inside(r,x_,y_) && item.enabled;
            if (selected || hot) p.Fill(r,selected ? ink : hover,12);
            if (i == focus_ && item.enabled && !selected) p.Edge(r,edge,12);
            const float mid = (r.top+r.bottom)*.5f;
            const float end = r.right-40;
            const bool action = !detail_.empty();
            const float start = r.left + (action ? 45 : 12);
            auto text = selected ? surface : item.enabled ? ink : note;
            if (action) {
                const float x = r.left + 23;
                const auto c = hot ? ink : note;
                if (item.value == L"search") {
                    target->DrawEllipse(Ellipse(Point2F(x-2,mid-2),5.6f,5.6f),p.Ink(c),1.6f);
                    p.Line(x+2,mid+2,x+8,mid+8,c,1.8f);
                } else if (item.value == L"reveal") {
                    p.Edge(RectF(x-9,mid-5,x+9,mid+7),c,2,1.5f);
                    p.Line(x-8,mid-5,x-8,mid-8,c);
                    p.Line(x-8,mid-8,x-2,mid-8,c);
                    p.Line(x-2,mid-8,x+1,mid-5,c);
                } else if (item.value == L"processes") {
                    for (int n=-1;n<=1;++n) {
                        p.Fill(RectF(x-8,mid+6*n-1,x-6,mid+6*n+1),c,1);
                        p.Line(x-3,mid+6*n,x+8,mid+6*n,c);
                    }
                } else {
                    p.Edge(RectF(x-3,mid-4,x+8,mid+8),c,2,1.5f);
                    p.Line(x-8,mid+3,x-8,mid-8,c);
                    p.Line(x-8,mid-8,x+3,mid-8,c);
                }
            }
            if (item.note.empty()) p.Text(item.title,RectF(start,r.top,end,r.bottom),body,text);
            else {
                const bool wrap = long_names && item.title.size()>43;
                p.Text(item.title,RectF(start,mid-(wrap?30.f:22.f),end,mid+(wrap?10.f:2.f)),body,text,false,wrap);
                p.Text(item.note,RectF(start,mid+(wrap?10.f:1.f),end,mid+(wrap?29.f:22.f)),caption,selected ? surface : note);
            }
            if (selected) {
                p.Line(end+7,mid,end+12,mid+5,text,2);
                p.Line(end+12,mid+5,end+21,mid-5,text,2);
            }
        }
        if (visible_ < int(options_.size())) {
            const auto range = int(options_.size()) - visible_;
            const float track = visible_*row_height_, h = std::max(26.f,track*visible_/options_.size());
            const float y = rows_top_+(track-h)*offset_/range;
            thumb_ = RectF(right-8,y,right-4,y+h);
            p.Fill(thumb_,note,2);
        } else thumb_ = {};
        return;
    }
    const float l = left+22, r = right-22;
    sv_ = RectF(l,top+59,r,top+213);
    hue_bar_ = RectF(l,top+231,r,top+245);
    const D2D1_GRADIENT_STOP horizontal[] = {{0,ColorF(0xffffff)}, {1,ColorOf(Hsv(hue_,1,1))}};
    const D2D1_GRADIENT_STOP shade[] = {{0,ColorF(0,0.f)}, {1,ColorF(0)}};
    p.Gradient(sv_,horizontal,2,false,11);
    p.Gradient(sv_,shade,2,true,11);
    p.Edge(sv_,edge,11);
    D2D1_GRADIENT_STOP hues[7]{};
    for (int i=0; i<7; ++i) hues[i] = {i/6.f, ColorOf(Hsv(i/6.f,1,1))};
    p.Gradient(hue_bar_,hues,7,false,7);
    const auto handle = [&](float x, float y, COLORREF c) {
        const auto circle = Ellipse(Point2F(x,y),8,8);
        target->FillEllipse(circle,p.Ink(ColorOf(c)));
        target->DrawEllipse(circle,p.Ink(ColorF(0)),3.5f);
        target->DrawEllipse(circle,p.Ink(ColorF(0xffffff)),2.f);
    };
    handle(l+saturation_*Width(sv_),sv_.bottom-value_*Height(sv_),rgb_);
    handle(l+hue_*Width(hue_bar_),top+238,Hsv(hue_,1,1));
    for (int i=0;i<colors;++i) {
        const auto sw = Swatch(i);
        p.Fill(sw,ColorOf(presets[i]),12);
        p.Edge(sw,edge,12);
        if (Inside(sw,x_,y_) || presets[i] == rgb_)
            p.Edge(RectF(sw.left-3,sw.top-3,sw.right+3,sw.bottom+3),ink,15,1.5f);
    }
    hex_ = RectF(l,top+325,l+128,top+363);
    const bool valid = digits_.size()==6;
    p.Text(valid ? L"HEX" : L"Enter 6 hex digits",RectF(l,top+300,l+140,top+324),caption,valid ? note : ColorF(dark ? 0xFF9E99 : 0xAA2525));
    p.Fill(hex_,hover,10);
    p.Edge(hex_,focus_==0 ? focus : edge,10,1.3f);
    if (focus_==0 && select_all_) p.Fill(RectF(l+25,top+332,l+102,top+356), ColorF(0x448AFF,.24f),5);
    p.Text(L"#  "+digits_+(focus_==0 && !select_all_ && !valid ? L"|" : L""),RectF(l+11,hex_.top,hex_.right,hex_.bottom),body,ink);
    for (int i=0;i<2;++i) {
        const float start = r-142+76*i;
        p.Text(i ? L"New" : L"Current",RectF(start,top+300,start+66,top+324),caption,note,true);
        const auto preview = RectF(start,hex_.top,start+66,hex_.bottom);
        p.Fill(preview,ColorOf(i ? rgb_ : original_),10);
        p.Edge(preview,edge,10);
    }
    cancel_ = RectF(l,top+384,l+Width(sv_)*.45f,top+422);
    apply_ = RectF(cancel_.right+10,top+384,r,top+422);
    p.Fill(cancel_, Inside(cancel_,x_,y_) ? hover : surface,19);
    p.Edge(cancel_,focus_==1 ? focus : edge,19);
    p.Text(L"Cancel",cancel_,body,ink,true);
    p.Fill(apply_,valid ? ink : hover,19);
    if (focus_==2 || Inside(apply_,x_,y_)) p.Edge(apply_,focus,19,2);
    p.Text(L"Use color",apply_,body,valid ? surface : note,true);
}

void WatchmanPopup::Move(float x, float y) {
    x_ = x; y_ = y;
    if (!drag_) return;
    if (drag_ == 3) {
        const float track = visible_*row_height_-Height(thumb_);
        if (track > 0) offset_ = int(std::round(std::clamp((y-rows_top_-Height(thumb_)*.5f)/track,0.f,1.f) *
            (int(options_.size())-visible_)));
        return;
    }
    if (drag_ == 1) {
        saturation_ = std::clamp((x-sv_.left)/Width(sv_),0.f,1.f);
        value_ = std::clamp((sv_.bottom-y)/Height(sv_),0.f,1.f);
    } else hue_ = std::clamp((x-hue_bar_.left)/Width(hue_bar_),0.f,1.f);
    rgb_ = Hsv(hue_,saturation_,value_);
    digits_ = Hex(rgb_);
    select_all_ = true;
}
void WatchmanPopup::Down(HWND hwnd, float x, float y) {
    if (!Inside(panel_,x,y) || Inside(close_,x,y)) { Close(); return; }
    if (EditingColor()) {
        if (Inside(cancel_,x,y)) { Close(); return; }
        if (Inside(apply_,x,y)) { CommitColor(); return; }
        focus_ = 0;
        select_all_ = true;
        if (Inside(hex_,x,y)) return;
        for (int i=0;i<colors;++i) if (Inside(Swatch(i),x,y)) { SetRgb(presets[i]); return; }
        if (Inside(sv_,x,y)) drag_ = 1;
        if (y >= hue_bar_.top-6 && y <= hue_bar_.bottom+6) drag_ = 2;
    } else {
        if (Width(thumb_) > 0 && x >= thumb_.left-4 && y >= rows_top_) drag_ = 3;
        else for (int i=offset_;i<offset_+visible_;++i) if (Inside(Row(i),x,y)) { Activate(i); return; }
    }
    if (drag_) { SetCapture(hwnd); Move(x,y); }
}
void WatchmanPopup::Wheel(short delta) {
    if (mode_ != Mode::List) return;
    wheel_ += delta;
    offset_ = std::clamp(offset_ - wheel_/WHEEL_DELTA,0,int(options_.size())-visible_);
    wheel_ %= WHEEL_DELTA;
}
void WatchmanPopup::Character(wchar_t c) {
    if (!EditingColor() || focus_ != 0 || !Digit(c)) return;
    if (select_all_) digits_.clear();
    select_all_ = false;
    if (digits_.size()<6) digits_ += c;
    UpdateHsv();
}
bool WatchmanPopup::Copy(HWND hwnd, const std::wstring& text) {
    if (text.empty()) return false;
    const auto size = (text.size()+1)*sizeof(wchar_t);
    const auto memory = GlobalAlloc(GMEM_MOVEABLE,size);
    if (!memory) return false;
    void* dest = GlobalLock(memory);
    if (!dest) { GlobalFree(memory); return false; }
    memcpy(dest,text.c_str(),size);
    GlobalUnlock(memory);
    bool done = false;
    if (OpenClipboard(hwnd)) {
        done = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT,memory);
        CloseClipboard();
    }
    if (!done) GlobalFree(memory);
    return done;
}
void WatchmanPopup::Key(HWND hwnd, WPARAM key) {
    if (key == VK_ESCAPE) { Close(); return; }
    const bool shift = GetKeyState(VK_SHIFT)<0;
    if (EditingColor()) {
        if (key == VK_TAB) { focus_ = (focus_+(shift?2:1))%3; select_all_ = true; }
        else if (key == VK_RETURN || (key == VK_SPACE && focus_ != 0)) {
            if (focus_ == 1) Close(); else CommitColor();
        } else if (focus_ == 0) {
            if (key == VK_BACK || key == VK_DELETE) {
                if (select_all_ || key == VK_DELETE) digits_.clear();
                else if (!digits_.empty()) digits_.pop_back();
                select_all_ = false;
            } else if (GetKeyState(VK_CONTROL)<0) {
                if (key == 'A') select_all_ = true;
                if (key == 'C') Copy(hwnd,L"#"+digits_);
                if (key == 'V' && OpenClipboard(hwnd)) {
                    if (HANDLE data = GetClipboardData(CF_UNICODETEXT)) {
                        if (auto* text = static_cast<const wchar_t*>(GlobalLock(data))) {
                            const size_t length = wcsnlen_s(text,std::min<size_t>(8,GlobalSize(data)/sizeof(wchar_t)));
                            std::wstring input(text,length);
                            GlobalUnlock(data);
                            if (!input.empty() && input[0]==L'#') input.erase(0,1);
                            if (input.size()==6 && std::all_of(input.begin(),input.end(),Digit)) {
                                digits_ = input; UpdateHsv(); select_all_ = true;
                            }
                        }
                    }
                    CloseClipboard();
                }
            }
        }
        return;
    }
    if (options_.empty()) return;
    if (key==VK_RETURN || key==VK_SPACE) { Activate(focus_); return; }
    const int end = int(options_.size())-1;
    int direction = 1;
    switch(key) {
    case VK_HOME: focus_=0; break;
    case VK_END: focus_=end; direction=-1; break;
    case VK_PRIOR: focus_=std::max(0,focus_-visible_); direction=-1; break;
    case VK_NEXT: focus_=std::min(end,focus_+visible_); break;
    case VK_UP: case VK_DOWN: case VK_TAB:
        direction = key==VK_UP || (key==VK_TAB && shift) ? -1 : 1;
        focus_=(focus_+direction+end+1)%(end+1); break;
    default: return;
    }
    for (int i=0;i<=end && !options_[focus_].enabled;++i)
        focus_=(focus_+direction+end+1)%(end+1);
    Reveal();
}

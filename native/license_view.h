#pragma once
#include "license_layout.h"
#include "promotion_art.h"

// Draw using the existing native settings painter and the dashboard's fonts.
// Colors are paired with labels, so neither theme depends on hue alone.
namespace WatchmanLicense {
// Draw the two strokes in order, with rounded ends at both icon sizes.
inline void Checkmark(ID2D1RenderTarget* target, ID2D1Brush* brush, float x, float y,
                      float size, float weight, float progress) {
    const float t = std::clamp(progress, 0.f, 1.f);
    const auto line = [&](float ax, float ay, float bx, float by, float fraction) {
        if (fraction <= 0.f) return;
        const auto a = D2D1::Point2F(x + ax * size, y + ay * size);
        const auto b = D2D1::Point2F(a.x + (bx-ax) * size * fraction, a.y + (by-ay) * size * fraction);
        target->DrawLine(a,b,brush,weight);
        target->FillEllipse(D2D1::Ellipse(a,weight*.5f,weight*.5f),brush);
        target->FillEllipse(D2D1::Ellipse(b,weight*.5f,weight*.5f),brush);
    };
    line(-1,0,-.32f,.67f,(std::min)(1.f,3*t));
    line(-.32f,.67f,1,-.67f,(3*t-1)*.5f);
}

inline D2D1_COLOR_F Ink(Tone tone, bool dark) {
    switch (tone) {
    case Tone::Blue: return D2D1::ColorF(dark ? 0x85B8FF : 0x165BC3);
    case Tone::Amber: return D2D1::ColorF(dark ? 0xFFC36B : 0x984800);
    case Tone::Red: return D2D1::ColorF(dark ? 0xFF929E : 0xBD203D);
    case Tone::Green: return D2D1::ColorF(dark ? 0x5DE0AD : 0x007451);
    default: return D2D1::ColorF(dark ? 0xFFFFFF : 0x000000);
    }
}

template<typename Painter, typename LicenseScreen>
void Draw(Painter& ui, const LicenseScreen& preview, const View& view, const Layout& l,
          IDWriteTextFormat* large, ID2D1Bitmap* logo, int focus, float progress, float checking = -1.f) {
    const auto& c = l.card;
    const bool compact = c.right - c.left < 360;
    const auto tone = Ink(preview.Color(),ui.dark);
    if (preview.ShowOffer() || preview.ShowTrial()) {
        const auto& t = l.trial;
        ui.Card(t);
        const bool refund = preview.Refunded();
        const auto top = SettingsLayout::Row(t,10,34);
        ui.Text(top,refund ? L"Order refunded" : L"Free trial",ui.bold,ui.ink);
        ui.Text(top,preview.Status(),compact ? ui.bold : large,tone,DWRITE_TEXT_ALIGNMENT_TRAILING);
        auto track = SettingsLayout::Row(t,51,6);
        ui.Fill(track,ui.line,3);
        if (preview.ShowTrial()) {
            track.right = track.left + (track.right-track.left)*preview.days/trial_days;
            ui.Fill(track,tone,3);
        }
        ui.Text(SettingsLayout::Row(t,62,22),
            preview.Paused() ? L"Live displays paused. History is safe." :
            (compact ? L"30 days free. No automatic charge." : L"All features for 30 days. No automatic charge."),
            ui.note_format,ui.muted);
    }
    ui.Card(c);
    const auto& header = l.header;
    const float x = c.left + 18, y = c.top;
    const auto radius = UIStyle::CORNER_RADIUS_LARGE;
    auto brand = ui.dark ? D2D1::ColorF(0x18302F) : D2D1::ColorF(0xE2F7F0);
    auto blush = ui.dark ? D2D1::ColorF(0x37202D) : D2D1::ColorF(0xFCE6ED);
    const bool spotlight = l.spotlight.bottom > l.spotlight.top;
    auto accent = Ink(Tone::Green,ui.dark);
    if (preview.ShowOffer() || spotlight) {
        if (preview.offer.palette == Palette::Ocean) {
            blush = D2D1::ColorF(ui.dark ? 0x16263B : 0xE0F0FF);
            brand = D2D1::ColorF(ui.dark ? 0x183637 : 0xC4F2E6);
            accent = Ink(Tone::Blue,ui.dark);
        } else if (preview.offer.palette == Palette::Apricot) {
            blush = D2D1::ColorF(ui.dark ? 0x36231F : 0xFFE7D6);
            brand = D2D1::ColorF(ui.dark ? 0x413126 : 0xFFEDAB);
            accent = Ink(Tone::Amber,ui.dark);
        } else if (preview.offer.palette == Palette::Mint) {
            blush = D2D1::ColorF(ui.dark ? 0x102E28 : 0xD8F7E9);
            brand = D2D1::ColorF(ui.dark ? 0x213929 : 0xEFFABF);
        }
    }
    const auto motion = preview.offer.motion;
    const bool illustrated = motion == Motion::Confetti || motion == Motion::Snow ||
        motion == Motion::Crescent || motion == Motion::Lights;
    const float wave = motion == Motion::Wave ? (1.f - progress) * 3.f : 0.f;
    if (spotlight) {
        const auto& s = l.spotlight;
        ui.Fill(s,blush,radius);
        ui.Stroke(s,ui.border,radius);
        ui.Text(RectF(x,s.top+6,s.right-15,s.top+24),L"DHONI LABS",ui.note_format,accent);
        ui.Text(RectF(x,s.top+24,s.right-15,s.top+48),preview.offer.spotlight_title,compact ? ui.note_format : ui.bold,ui.ink);
        ui.Text(RectF(x,s.top+46,s.right-12,s.top+81),preview.offer.spotlight_text,ui.note_format,ui.muted,
            DWRITE_TEXT_ALIGNMENT_LEADING,DWRITE_WORD_WRAPPING_WRAP);
    }
    ui.Fill(header,blush,radius);
    ui.Fill(RectF(header.left,header.top+radius,header.right,header.bottom),blush,0);
    ui.target->PushAxisAlignedClip(RectF(header.left,header.top+radius,header.right,header.bottom),D2D1_ANTIALIAS_MODE_ALIASED);
    const float w = c.right - c.left;
    const float h = header.bottom - y;
    const bool art = preview.ShowOffer() && illustrated;
    if (!art) {
        ui.target->FillEllipse(D2D1::Ellipse(D2D1::Point2F(c.right,header.bottom+16),w*.52f,h*.81f),ui.Color(brand));
    }
    auto stroke = ui.ink;
    stroke.a = .23f * (preview.offer.motion == Motion::Fade ? progress : 1.f);
    for (int line=0; !art && line<14; ++line) {
        D2D1_POINT_2F prev{};
        for (int i=0; i<=48; ++i) {
            const float t = i/48.f;
            const auto p = D2D1::Point2F(c.right-w*.41f*(1-t),
                header.bottom+6-t*(24+line*2.f)+std::sin(t*8.5f+line*.095f+wave)*t*19.f);
            if (i) ui.target->DrawLine(prev,p,ui.Color(stroke),.65f);
            prev=p;
        }
    }
    ui.target->PopAxisAlignedClip();
    if (art) {
        const float side = compact ? 70.f : 92.f;
        ui.target->FillEllipse(D2D1::Ellipse(D2D1::Point2F(c.right-side/2-10,y+h/2),side*.46f,side*.46f),ui.Color(brand));
        DrawMotif(ui,RectF(c.right-side-10,y+6,c.right-10,header.bottom-6),motion,progress,brand,accent);
    }
    ui.Line(c.left,header.bottom,c.right,header.bottom,ui.border);
    if (checking >= 0.f) {
        // A moving segment signals activity without inventing a completion percentage.
        const float start = c.left + w * .72f * checking;
        ui.Fill(RectF(start,header.bottom-2,start+w*.28f,header.bottom+2),Ink(Tone::Blue,ui.dark),2);
    }
    ui.Stroke(c,ui.border,radius);
    if (logo) ui.target->DrawBitmap(logo,RectF(x,y+13,x+22,y+35));
    const float label_right = c.right - 14.f - (art ? (compact ? 70.f : 92.f) : 0.f);
    ui.Text(RectF(x+(logo?29.f:0.f),y+6,label_right,y+41),
        preview.ShowOffer() ? preview.offer.message : preview.page==Page::Email ? L"DHONI LABS   /   SAMPLE EMAIL" : L"WATCHMAN",
        ui.note_format,ui.ink,DWRITE_TEXT_ALIGNMENT_LEADING,DWRITE_WORD_WRAPPING_WRAP);
    ui.Text(SettingsLayout::Row(c,39,32),view.title,compact && preview.ShowOffer() ? ui.bold : large,Ink(view.tone,ui.dark));
    if (preview.ShowOffer()) {
#ifdef WATCHMAN_CHECKOUT_REHEARSAL
        ui.Text(SettingsLayout::Row(c,69,21),L"Polar Sandbox. No real charge.",ui.note_format,ui.muted);
#else
        ui.Text(SettingsLayout::Row(c,69,21),L"One payment. No renewals.",ui.note_format,ui.muted);
#endif
        if (Offer::ValidPrice(preview.offer.cents)) {
            ui.Text(SettingsLayout::Row(c,109,31),preview.offer.Price(),large,ui.ink);
            const auto note = preview.offer.regular > preview.offer.cents ?
                L"Planned price  " + Offer::Dollars(preview.offer.regular) : std::wstring(L"One-time price");
            ui.Text(RectF(x+100,y+109,c.right-15,y+140),note,ui.note_format,ui.muted,DWRITE_TEXT_ALIGNMENT_TRAILING);
        } else {
            ui.Text(SettingsLayout::Row(c,109,31),L"Connect to check the price",ui.choice,ui.muted);
        }
    } else if (preview.page == Page::Overview && preview.Activated() && !preview.Busy()) {
        ui.Text(SettingsLayout::Row(c,69,21),L"Access on this PC",ui.note_format,ui.muted);
        const auto center = D2D1::Point2F(c.right-46, y+46);
        const float pulse = 4.f * progress * (1.f-progress);
        const float ring = 18.f + 1.5f * pulse;
        auto halo = tone;
        halo.a = .10f + .09f * pulse;
        ui.target->FillEllipse(D2D1::Ellipse(center,ring+6,ring+6),ui.Color(halo));
        ui.target->FillEllipse(D2D1::Ellipse(center,ring,ring),ui.Color(brand));
        ui.target->DrawEllipse(D2D1::Ellipse(center,ring,ring),ui.Color(tone),1.8f);
        Checkmark(ui.target,ui.Color(tone),center.x,center.y,8,2.6f,(progress-.08f)*2.4f);
    }
    float row = l.lines_y;
    for (const auto& line : view.lines) {
        const auto split = line.find(L'\t');
        if (split!=std::wstring::npos) {
            const Rect info = RectF(x,row,c.right-18,row+l.detail_height-1);
            ui.Text(info,line.substr(0,split),ui.choice,ui.muted);
            ui.Text(info,line.substr(split+1),ui.choice,ui.ink,DWRITE_TEXT_ALIGNMENT_TRAILING);
            ui.Divider(info);
            row+=l.detail_height;
            continue;
        }
        const bool check = preview.ShowOffer();
        if (check) {
            const auto good = Ink(Tone::Green,ui.dark);
            const float center = row+l.line_height/2;
            ui.Line(x,center,x+4,center+4,good,1.65f);
            ui.Line(x+4,center+4,x+12,center-5,good,1.65f);
        }
        if (line == sample_key) {
            const auto value = RectF(x,row,c.right-18,row+l.line_height);
            ui.Fill(value,ui.hover,6);
            ui.Text(value,line,ui.bold,ui.ink,DWRITE_TEXT_ALIGNMENT_CENTER);
        } else {
            ui.Text(RectF(x+(check?22.f:0.f),row,c.right-13,row+l.line_height),line,
                compact ? ui.note_format : ui.choice,ui.ink);
        }
        row+=l.line_height;
    }
    if (preview.Entry()) {
        const Rect r=l.input;
        ui.Fill(r,preview.selected ? ui.hover : ui.field);
        const auto outline = view.tone == Tone::Red ? Ink(Tone::Red,ui.dark) : (preview.editing ? ui.accent : ui.border);
        ui.Stroke(r,outline,8,preview.editing?1.6f:1.f);
        std::wstring value = preview.KeyPlaceholder();
        if (!preview.input.empty()) {
            value = preview.input;
#ifdef WATCHMAN_LICENSE_ACTIVATION
            // Keep the grouping visible without displaying the purchase key on screen.
            for (auto& glyph : value) if (glyph != L'-') glyph = L'\u2022';
#endif
            if (preview.editing && !preview.selected) value += L"|";
        }
        ui.Text(RectF(r.left+9,r.top,r.right-9,r.bottom),value,ui.choice,
            preview.input.empty() ? ui.muted : ui.ink,DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    for (size_t i=0; i<view.actions.size(); ++i) {
        const auto& r=l.buttons[i];
        const bool primary=i==0 && preview.page!=Page::Scenarios && preview.page!=Page::Disconnect;
        ui.Button(r,view.actions[i].label.c_str(),primary);
        if (focus==static_cast<int>(i)) {
            ui.Stroke(RectF(r.left-3,r.top-3,r.right+3,r.bottom+3),ui.accent,22,1.6f);
        }
    }
}
} // namespace WatchmanLicense

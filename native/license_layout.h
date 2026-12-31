#pragma once
#include "license_preview.h"
#include "settings_layout.h"
#include "main_content_layout.h"

namespace WatchmanLicense {
using SettingsLayout::Rect;
using D2D1::RectF;
inline Rect Badge(float width) {
    const float end = MainContentLayout::GetTitlebar(width).feedback_left - 6;
    if (end < 206) return RectF(0, 0, 0, 0);
    const float left = end < 242 ? 132.f : 143.f;
    return RectF(left, 10, (std::min)(left + 108.f, end), 38);
}
inline Rect ScenarioButton(const SettingsLayout::Modal& m) {
    return RectF(m.Right() - 115, m.Bottom() + 22, m.Right(), m.Bottom() + 58);
}
inline Rect PausedButton(float width) { return RectF(44,241,width - 44,283); }
inline Rect HistoryButton(float width) { return RectF(44,295,width - 44,337); }
struct Layout {
    Rect trial{}, card{}, header{}, input{}, spotlight{};
    std::vector<Rect> buttons;
    float lines_y{}, maximum{}, line_height{}, detail_height{};
};
template<typename LicenseScreen>
inline Layout Arrange(const SettingsLayout::Modal& m, const LicenseScreen& preview, const View& view, float offset) {
    Layout l;
    const auto count = view.actions.size();
    const bool short_window = m.Bottom() - m.Top() < 510;
    const float gap = short_window ? 6.f : 10.f;
    const float bh = short_window ? 32.f : 38.f;
    const float intro = (preview.ShowOffer() || preview.ShowTrial()) ? (short_window ? 100.f : 118.f) : 0.f;
    const float banner = (preview.ShowOffer() || (preview.Activated() && preview.page == Page::Overview)) ? 99.f : 79.f;
    l.line_height = short_window ? 19.f : 26.f;
    l.detail_height = short_window ? 26.f : 37.f;
    const float lines = l.line_height * view.lines.size() + (l.detail_height - l.line_height) *
        std::count_if(view.lines.begin(),view.lines.end(),[](const auto& line){return line.find(L'\t') != std::wstring::npos;});
    const float field = preview.Entry() ? 54.f : 0;
    const float price_space = preview.ShowOffer() ? 43.f : 0;
    const bool outside = preview.ShowOffer();
    const float card_h = banner + price_space + 13 + lines + field + 13 + (bh + gap) * (count - outside) + 8;
    const float top = m.Top() + 4;
    const float external_gap = short_window ? 9.f : 15.f;
    const bool extra = !preview.offer.spotlight_title.empty() && preview.page == Page::Overview &&
        !preview.Busy() && (preview.ShowOffer() || preview.Activated());
    const float bottom = top + intro + card_h + (outside ? external_gap + bh : 0);
    l.maximum = (std::max)(0.f,bottom + (extra ? external_gap + 86.f : 0.f) + 6 - m.Bottom());
    const float start = top - std::clamp(offset, 0.f, l.maximum);
    const float y = start + intro;
    const float left = m.Left(), right = m.Right();
    if (extra) {
        const float strip = bottom + start - top + external_gap;
        l.spotlight = RectF(left,strip,right,strip+86);
    }
    l.trial = RectF(left,start,right,start+(short_window ? 91.f : 102.f));
    l.card = RectF(left,y,right,y+card_h);
    l.header = RectF(left,y,right,y+banner);
    l.lines_y = y + banner + price_space + 13;
    float item = l.lines_y + lines + 13;
    if (preview.Entry()) {
        l.input = RectF(left+17,item,right-17,item+40);
        item += field;
    }
    for (size_t i=0; i<count; ++i) {
        if (outside && i+1 == count) item = l.card.bottom + external_gap;
        l.buttons.push_back(RectF(left+17,item,right-17,item+bh));
        item += bh + gap;
    }
    return l;
}
} // namespace WatchmanLicense

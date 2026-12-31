#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>

#include "floating_monitor_layout.h"
#include "taskbar_widget_layout.h"

// A small, offline introduction inside the existing EXE. It is not an
// installer, an elevation prompt, or a set of live monitoring controls.
namespace WatchmanWelcome {
inline constexpr uint32_t version = 1;
inline constexpr float title_font_size = 24.0f;
inline constexpr float description_size = 16.0f;
inline constexpr float description_line_height = 24.0f;
inline constexpr float button_font_size = 13.0f;
enum Text { Title, Description, text_count };
struct Page {
    std::array<const wchar_t*, text_count> text;
    std::array<const wchar_t*, 2> emphasis;
    unsigned animation_ms;
};
inline constexpr Page pages[] = {
    {{L"Welcome to Watchman",
      L"Check live download and upload speeds on the Dashboard. Open Data to compare daily, monthly or yearly usage."},
     {L"Dashboard", L"Data"}, 900},
    {{L"Which app is using your data?",
      L"In Apps, choose Run as administrator for each app's upload and download speeds. Right-click for file details when available."},
     {L"Apps", L"Run as administrator"}, 1000},
    {{L"Keep your speeds in sight",
      L"Double-click the taskbar widget to open Data. In Settings \u2192 Floating, turn on a monitor you can move around your desktop."},
     {L"taskbar widget", L"Settings \u2192 Floating"}, 1050},
    {{L"Keep tracking in the tray",
      L"Closing the window keeps Watchman running. Right-click its tray icon to reopen it or choose Exit to stop monitoring."},
     {L"Right-click", L"Exit"}, 1400}
};
inline constexpr int page_count = static_cast<int>(std::size(pages));

// All timings are relative to the first painted frame of the current page.
// Reduced motion draws the final state immediately.
inline float Progress(float elapsed, float start, float duration) {
    const float t = std::clamp((elapsed - start) / duration, 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
}

enum class Control { None, Skip, Back, Next };
inline bool IsInteractiveLaunch(bool startup, uint32_t replace_pid) { return !startup && replace_pid == 0; }

class Tour {
public:
    void LoadSeenVersion(uint32_t value) { seen_version_ = value; }
    uint32_t SeenVersion() const { return seen_version_; }
    bool IsOpen() const { return open_; }
    int PageIndex() const { return page_; }
    Control Focused() const { return focused_; }
    bool CanGoBack() const { return page_ > 0; }
    const wchar_t* NextLabel(bool dashboard = true) const {
        return page_ + 1 < page_count ? L"Next" : dashboard ? L"Open dashboard" : L"Done";
    }

    // Quiet sign-in/replacement launches must not steal focus or consume the
    // welcome. Offer it at the next deliberate, visible opening instead.
    bool Offer(bool interactive) {
        if (!interactive || open_ || offered_ || seen_version_ >= version) return false;
        Open();
        return true;
    }
    void Open() { open_ = true; offered_ = true; page_ = 0; focused_ = Control::Next; }

    // Returns true only when a deliberate Skip/Finish needs persisting.
    bool Activate(Control control) {
        if (!open_) return false;
        if (control == Control::Skip || (control == Control::Next && page_ + 1 == page_count)) {
            open_ = false;
            seen_version_ = (std::max)(seen_version_, version);
            return true;
        }
        if (control == Control::Next) { ++page_; focused_ = Control::Next; }
        else if (control == Control::Back && CanGoBack()) { --page_; focused_ = Control::Back; }
        if (!CanGoBack() && focused_ == Control::Back) focused_ = Control::Next;
        return false;
    }
    void MoveFocus(bool backwards) {
        if (!open_) return;
        const Control controls[] = {Control::Skip, Control::Back, Control::Next};
        int index = focused_ == Control::Skip ? 0 : focused_ == Control::Back ? 1 : 2;
        do { index = (index + (backwards ? 2 : 1)) % 3; }
        while (controls[index] == Control::Back && !CanGoBack());
        focused_ = controls[index];
    }
private:
    uint32_t seen_version_ = 0;
    bool open_ = false, offered_ = false;
    int page_ = 0;
    Control focused_ = Control::Next;
};

struct Rect { float left = 0, top = 0, right = 0, bottom = 0; };
inline float Width(const Rect& rect) { return rect.right - rect.left; }
inline float Height(const Rect& rect) { return rect.bottom - rect.top; }
inline bool Contains(const Rect& rect, float x, float y) {
    return x >= rect.left && x < rect.right && y >= rect.top && y < rect.bottom;
}
struct Layout {
    Rect card, brand, step, illustration, body, skip, back, next;
};
inline Layout GetLayout(float width, float height, int page = 0) {
    const float card_width = (std::min)(488.0f, (std::max)(1.0f, width - 32.0f));
    const float card_height = (std::min)(550.0f, (std::max)(1.0f, height - 32.0f));
    const float x = (width - card_width) / 2, y = (height - card_height) / 2;
    const bool compact = card_width < 380;
    const float pad = compact ? 14.0f : 26.0f;
    const float right = x + card_width - pad, left = x + pad;
    const float art_height = std::clamp(card_height - 328, 0.f, 222.f);
    Layout layout;
    layout.card = {x, y, x + card_width, y + card_height};
    layout.brand = {left, y + 22, right - 88, y + 46};
    layout.skip = {right - 76, y + 15, right, y + 53};
    layout.illustration = {left, y + 72, right, y + 72 + art_height};
    layout.body = {left, layout.illustration.bottom + 22, right, layout.card.bottom - 90};
    const float top = layout.card.bottom - 61;
    const float next_width = page + 1 == page_count ? (compact ? 146.f : 162.f) : 96.f;
    layout.next = {right - next_width, top, right, top + 44};
    layout.back = {layout.next.left - (compact ? 62 : 86), top, layout.next.left - 8, top + 44};
    layout.step = {left, top + 3, left + (compact ? 46 : 68), top + 41};
    return layout;
}
// Sample readings are explicitly labelled, never presented as live telemetry.
inline constexpr wchar_t sample_upload[] = L"1.2 MB/s";
inline constexpr wchar_t sample_download[] = L"8.6 MB/s";
inline constexpr wchar_t sample_cpu[] = L"24%";
inline constexpr wchar_t sample_memory[] = L"58%";
inline constexpr wchar_t taskbar_caption[] = L"Taskbar (sample)";
inline constexpr wchar_t floating_caption[] = L"Floating monitor (sample)";
struct MonitorPreviews {
    Rect taskbar_label, taskbar, floating_label, floating, strip;
    float scale = 0;
};
inline MonitorPreviews GetMonitorPreviews(const Rect& area, float progress = 1) {
    const auto taskbar = TaskbarWidgetLayout::PreferredSize(TaskbarWidgetMode::All, false, 36, 96);
    const float fw = static_cast<float>(FloatingMonitorLayout::Width(FloatingMonitorLayout::default_font_size));
    const float tw = static_cast<float>(taskbar.width);
    const float scale = (std::max)(0.f, (std::min)({1.f, Width(area) / 356, Height(area) / 222}));
    const float cx = (area.left + area.right) / 2;
    const float top = (area.top + area.bottom - 222 * scale) / 2;
    const auto bounds = [&](float x, float y, float w, float h) {
        return Rect{cx + x * scale, top + y * scale, cx + (x + w) * scale, top + (y + h) * scale};
    };
    const float fx = (progress - 1.f) * 56 - fw / 2;
    return {bounds(-90, 124, 180, 18),
        bounds(-tw / 2 - 45, 176 - taskbar.height / 2.f, tw, static_cast<float>(taskbar.height)),
        bounds(-90, 8, 180, 18),
        bounds(fx, 34 + (1 - progress) * 13, fw, static_cast<float>(FloatingMonitorLayout::Height())),
        bounds(-tw / 2 - 57, 149, tw + 114, 54), scale};
}
inline Control HitTest(const Layout& layout, int page, float x, float y) {
    if (Contains(layout.skip, x, y)) return Control::Skip;
    if (page > 0 && Contains(layout.back, x, y)) return Control::Back;
    if (Contains(layout.next, x, y)) return Control::Next;
    return Control::None;
}
struct Content {
    std::array<Rect, text_count> text{};
    float scroll = 0, scroll_max = 0;
};
inline Content GetContent(const Layout& layout, const std::array<float, text_count>& heights, float scroll) {
    Content content;
    float y = layout.body.top;
    for (size_t index = 0; index < heights.size(); ++index) {
        if (index) y += 10;
        const float h = (std::max)(0.0f, heights[index]);
        content.text[index] = {layout.body.left, y, layout.body.right, y + h};
        y += h;
    }
    content.scroll_max = (std::max)(0.0f, y - layout.body.bottom);
    content.scroll = std::clamp(scroll, 0.0f, content.scroll_max);
    for (auto& rect : content.text) { rect.top -= content.scroll; rect.bottom -= content.scroll; }
    return content;
}
} // namespace WatchmanWelcome

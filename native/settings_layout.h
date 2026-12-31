#pragma once

#include "settings_header_layout.h"
#include "theme_picker_layout.h"
#include <algorithm>
#include <array>
#include <d2d1helper.h>

// The dashboard and tray entry points both use this geometry. All coordinates
// are client pixels, including the scrolled controls used for hit testing.
namespace SettingsLayout {
using Rect = D2D1_RECT_F;
using D2D1::RectF;

inline constexpr int general = 0, taskbar = 1, alerts = 2, floating = 3;
inline constexpr int license = 4;
#if defined(WATCHMAN_LICENSE_PREVIEW) || defined(WATCHMAN_LICENSE_ACTIVATION)
inline constexpr std::array<int, 5> navigation{general, alerts, taskbar, floating, license};
#else
inline constexpr std::array<int, 4> navigation{general, alerts, taskbar, floating};
#endif

struct Modal {
    float x, y, width, height, navigation_width;
    float Left() const { return x + navigation_width + 20; }
    float Right() const { return x + width - 20; }
    float Bottom() const { return y + height - 72; }
    float Top() const { return y + 148; }
    Rect Navigation(int section) const {
        // Leave a group heading above the two widgets and room below for future pages.
        constexpr float tops[] = {80, 218, 128, 266, 356};
        const float top = y + tops[section];
        return RectF(x + 10, top, x + navigation_width - 10, top + 42);
    }
    Rect Back() const {
        const auto area = SettingsHeaderLayout::GetActions(x, y, width).back;
        return RectF(area.left, area.top, area.right, area.bottom);
    }
    Rect QuickTour() const {
        const auto area = SettingsHeaderLayout::GetActions(x, y, width).quick_tour;
        return RectF(area.left, area.top, area.right, area.bottom);
    }
    Rect Defaults() const { return RectF(Left(), Bottom() + 22, Left() + 84, Bottom() + 58); }
    Rect Save() const {
        const float w = Right() - Left() < 318 ? 82.0f : 122.0f;
        return RectF(Right() - w, Bottom() + 22, Right(), Bottom() + 58);
    }
    Rect Undo() const {
        const auto save = Save();
        return RectF(save.left - 76, save.top, save.left - 10, save.bottom);
    }
};

inline Modal Get(D2D1_SIZE_F client) {
    const float nav = client.width >= 630 ? 158.0f : (client.width < 420 ? 74.0f : 124.0f);
    return {0, 0, client.width, client.height, nav};
}

inline Rect Row(const Rect& card, float offset, float height, float padding = 18) {
    return RectF(card.left + padding, card.top + offset, card.right - padding, card.top + offset + height);
}

inline Rect Option(const Rect& row, int index, int count) {
    constexpr float gap = 6;
    const float w = (row.right - row.left - (count - 1) * gap) / count;
    const float x = row.left + index * (w + gap);
    return RectF(x, row.top, x + w, row.bottom);
}

struct General {
    Rect behavior, network, appearance;
    Rect startup, units, gauges, gpu, limit, adapter;
    ThemePickerLayout::Layout theme;
    float scroll_max;
};

inline General GetGeneral(const Modal& m, float offset, bool show_gpu = false) {
    General g{};
    const float first = m.Top() + 4;
    const float extra = show_gpu ? 78.f : 0.f;
    const float bottom = first + extra + 204 + 16 + 184 + 16 + ThemePickerLayout::card_height;
    g.scroll_max = (std::max)(0.0f, bottom - m.Bottom() + 4);
    const float y = first - std::clamp(offset, 0.0f, g.scroll_max);
    g.behavior = RectF(m.Left(), y, m.Right(), y + 204 + extra);
    g.startup = Row(g.behavior, 34, 54);
    g.units = Row(g.behavior, 88, 54);
    g.gauges = Row(g.behavior, 142, 54);
    if (show_gpu) g.gpu = Row(g.behavior, 228, 38);
    g.network = RectF(m.Left(), y + 220 + extra, m.Right(), y + 404 + extra);
    g.limit = Row(g.network, 40, 50);
    g.adapter = Row(g.network, 130, 38);
    g.theme = ThemePickerLayout::Get(m.Left(), m.Right(), y + 420 + extra);
    g.appearance = RectF(m.Left(), y + 420 + extra, m.Right(), g.theme.bottom);
    return g;
}

struct Taskbar {
    Rect display, enabled, mode, font, preview, colors;
    float scroll_max;
};

inline Taskbar GetTaskbar(const Modal& m, float offset) {
    Taskbar w{};
    const float first = m.Top() + 4;
    w.scroll_max = (std::max)(0.0f, first + 298 + 16 + 272 + 4 - m.Bottom());
    const float y = first - std::clamp(offset, 0.0f, w.scroll_max);
    w.display = RectF(m.Left(), y, m.Right(), y + 298);
    w.enabled = Row(w.display, 4, 52);
    w.mode = Row(w.display, 90, 36);
    w.font = Row(w.display, 162, 36);
    w.preview = Row(w.display, 212, 70);
    w.colors = RectF(m.Left(), y + 314, m.Right(), y + 586);
    return w;
}

inline Rect ColorRow(const Rect& card, int index) {
    return Row(card, 40.0f + index * 44.0f, 44.0f);
}

inline Rect ColorPicker(const Rect& row) {
    return RectF(row.right - 114, row.top + 5, row.right, row.bottom - 5);
}

inline Rect ResetColor(const Rect& row) {
    return RectF(row.right - 165, row.top + 5, row.right - 119, row.bottom - 5);
}

inline Rect ScrollThumb(const Modal& m, float offset, float maximum) {
    const float track = m.Bottom() - m.Top();
    const float height = (std::max)(32.0f, track * track / (track + maximum));
    const float top = m.Top() + (track - height) * (maximum > 0 ? offset / maximum : 0);
    return RectF(m.Right() + 8, top, m.Right() + 13, top + height);
}
} // namespace SettingsLayout

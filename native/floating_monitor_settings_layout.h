#pragma once

#include <algorithm>
#include <array>
#include <d2d1helper.h>

#include "floating_monitor_text.h"
#include "settings_layout.h"

struct FloatingMonitorSettingsLayout {
    static constexpr size_t color_count = 5;
    static constexpr float row_height = 44.0f;

    float view_top = 0.0f;
    float view_bottom = 0.0f;
    float scroll_max = 0.0f;
    float scroll_offset = 0.0f;
    D2D1_RECT_F readings_card{};
    D2D1_RECT_F enabled_row{};
    D2D1_RECT_F cpu_row{};
    D2D1_RECT_F memory_row{};
    D2D1_RECT_F font_card{};
    D2D1_RECT_F font_description{};
    D2D1_RECT_F weight_label{};
    std::array<D2D1_RECT_F, FloatingMonitorText::weights.size()> weight_controls{};
    D2D1_RECT_F font_minus{};
    D2D1_RECT_F font_value{};
    D2D1_RECT_F font_plus{};
    D2D1_RECT_F preview{};
    D2D1_RECT_F preview_caption{};
    D2D1_RECT_F colors_card{};
    std::array<D2D1_RECT_F, color_count> color_rows{};
    std::array<D2D1_RECT_F, color_count> color_controls{};
    D2D1_RECT_F controls_card{};
    D2D1_RECT_F topmost_row{};
    D2D1_RECT_F click_through_row{};
    D2D1_RECT_F display{};
    D2D1_RECT_F lock_row{};
    D2D1_RECT_F transparent_row{};
    D2D1_RECT_F opacity_minus{};
    D2D1_RECT_F opacity_value{};
    D2D1_RECT_F opacity_plus{};
    D2D1_RECT_F reset_position{};
};

// Readings -> Text style -> Colors -> Position & transparency. The common
// typography controls are near the top, not below five swatches. Drawing and
// hit testing use the same unclipped rectangles; only the viewport scrolls.
inline FloatingMonitorSettingsLayout GetFloatingMonitorSettingsLayout(
    float left, float right, float modal_top, float modal_height, float requested_scroll
) {
    FloatingMonitorSettingsLayout layout;
    layout.view_top = modal_top + 148.0f;
    layout.view_bottom = modal_top + modal_height - 72.0f;
    const float readings_top = modal_top + 152.0f;
    const float cpu_top = readings_top + 60.0f;
    const float memory_top = cpu_top + 48.0f;
    const float readings_bottom = memory_top + 48.0f + 12.0f;
    const float font_top = readings_bottom + 16.0f;
    const float font_description_top = font_top + 42.0f;
    const float weight_label_top = font_description_top + 28.0f;
    const float weight_top = weight_label_top + 24.0f;
    const float font_size_top = weight_top + 44.0f + 16.0f;
    const float preview_top = font_size_top + 40.0f + 16.0f;
    constexpr float preview_height = 82.0f;
    const float font_bottom = preview_top + preview_height + 48.0f;
    const float colors_top = font_bottom + 16.0f;
    const float colors_bottom = colors_top + 272.0f;
    const float controls_top = colors_bottom + 16.0f;
    const float topmost_top = controls_top + 40.0f;
    const float click_through_top = topmost_top + 48.0f;
    const float lock_top = click_through_top + 48.0f;
    const float transparent_top = lock_top + 48.0f;
    const float opacity_top = transparent_top + 48.0f;
    const float display_top = opacity_top + 76.0f;
    const float reset_top = display_top + 50.0f;
    const float controls_bottom = reset_top + 34.0f + 16.0f;
    const float content_bottom = controls_bottom + 14.0f;
    layout.scroll_max = std::max(0.0f, content_bottom - layout.view_bottom);
    layout.scroll_offset = std::clamp(requested_scroll, 0.0f, layout.scroll_max);
    const float offset = layout.scroll_offset;
    layout.readings_card = D2D1::RectF(left, readings_top - offset, right, readings_bottom - offset);
    layout.enabled_row = SettingsLayout::Row(layout.readings_card, 4, 54);
    layout.cpu_row = D2D1::RectF(left + 18.0f, cpu_top - offset, right - 18.0f, cpu_top + 48.0f - offset);
    layout.memory_row = D2D1::RectF(left + 18.0f, memory_top - offset, right - 18.0f, memory_top + 48.0f - offset);
    layout.font_card = D2D1::RectF(left, font_top - offset, right, font_bottom - offset);
    layout.font_description = D2D1::RectF(left + 18.0f, font_description_top - offset, right - 18.0f, font_description_top + 24.0f - offset);
    layout.weight_label = D2D1::RectF(left + 18.0f, weight_label_top - offset, right - 18.0f, weight_label_top + 20.0f - offset);
    const float weight_width = (right - left - 36.0f - 16.0f) / static_cast<float>(layout.weight_controls.size());
    for (size_t index = 0; index < layout.weight_controls.size(); ++index) {
        const float x = left + 18.0f + static_cast<float>(index) * (weight_width + 8.0f);
        layout.weight_controls[index] = D2D1::RectF(x, weight_top - offset, x + weight_width, weight_top + 44.0f - offset);
    }
    layout.font_minus = D2D1::RectF(right - 174.0f, font_size_top - offset, right - 134.0f, font_size_top + 40.0f - offset);
    layout.font_value = D2D1::RectF(right - 128.0f, font_size_top - offset, right - 64.0f, font_size_top + 40.0f - offset);
    layout.font_plus = D2D1::RectF(right - 58.0f, font_size_top - offset, right - 18.0f, font_size_top + 40.0f - offset);
    layout.preview = D2D1::RectF(left + 18.0f, preview_top - offset, right - 18.0f, preview_top + preview_height - offset);
    layout.preview_caption = D2D1::RectF(left + 18.0f, preview_top + preview_height + 8.0f - offset, right - 18.0f, font_bottom - 12.0f - offset);
    layout.colors_card = D2D1::RectF(left, colors_top - offset, right, colors_bottom - offset);
    for (size_t index = 0; index < layout.color_count; ++index) {
        layout.color_rows[index] = SettingsLayout::ColorRow(layout.colors_card, static_cast<int>(index));
        layout.color_controls[index] = SettingsLayout::ColorPicker(layout.color_rows[index]);
    }
    layout.controls_card = D2D1::RectF(left, controls_top - offset, right, controls_bottom - offset);
    layout.topmost_row = SettingsLayout::Row(layout.controls_card, 40, 48);
    layout.click_through_row = SettingsLayout::Row(layout.controls_card, 88, 48);
    layout.display = D2D1::RectF(left + 18, display_top - offset, right - 18, display_top + 38 - offset);
    layout.lock_row = D2D1::RectF(left + 18.0f, lock_top - offset, right - 18.0f, lock_top + 48.0f - offset);
    layout.transparent_row = D2D1::RectF(left + 18.0f, transparent_top - offset, right - 18.0f, transparent_top + 48.0f - offset);
    layout.opacity_minus = D2D1::RectF(right - 144.0f, opacity_top + 6.0f - offset, right - 110.0f, opacity_top + 40.0f - offset);
    layout.opacity_value = D2D1::RectF(right - 104.0f, opacity_top + 6.0f - offset, right - 58.0f, opacity_top + 40.0f - offset);
    layout.opacity_plus = D2D1::RectF(right - 52.0f, opacity_top + 6.0f - offset, right - 18.0f, opacity_top + 40.0f - offset);
    layout.reset_position = D2D1::RectF(left + 18.0f, reset_top - offset, right - 18.0f, reset_top + 34.0f - offset);
    return layout;
}

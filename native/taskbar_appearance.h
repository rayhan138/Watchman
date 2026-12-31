#pragma once

#include <array>
#include <cstdint>

// Taskbar-only appearance preferences. No Windows handles or renderer state are
// kept here, so saved-value validation and default behavior can be tested on
// every platform. The automatic color sentinel deliberately leaves the existing
// light/dark palette in charge until a user chooses a color.
namespace TaskbarAppearance {
// Keep the persisted IDs. The retired Segoe UI choice (1) resolves to the default.
enum class Font : int { JetBrainsMono = 0, Bahnschrift = 2 };
inline constexpr std::uint32_t automatic_color = 0xffffffffu;

enum class Color : unsigned { Value, Upload, Download, Cpu, Memory, Count };
inline constexpr unsigned color_count = static_cast<unsigned>(Color::Count);

constexpr Font ReadFont(int value) {
    return value == static_cast<int>(Font::Bahnschrift) ? Font::Bahnschrift : Font::JetBrainsMono;
}
// Windows COLORREF is 0x00bbggrr; any other high byte is invalid, except
// the reserved automatic sentinel. In particular, black (zero) is valid.
constexpr std::uint32_t ReadColor(std::uint32_t value) {
    return value == automatic_color || (value & 0xff000000u) == 0 ? value : automatic_color;
}

struct Preferences {
    Font font = Font::JetBrainsMono;
    std::array<std::uint32_t, color_count> colors{
        automatic_color, automatic_color, automatic_color, automatic_color, automatic_color
    };
};

constexpr bool operator==(const Preferences& a, const Preferences& b) {
    if (a.font != b.font) return false;
    for (unsigned i = 0; i < color_count; ++i) if (a.colors[i] != b.colors[i]) return false;
    return true;
}
constexpr bool operator!=(const Preferences& a, const Preferences& b) { return !(a == b); }

inline Preferences Normalize(Preferences value) {
    value.font = ReadFont(static_cast<int>(value.font));
    for (auto& color : value.colors) color = ReadColor(color);
    return value;
}
} // namespace TaskbarAppearance

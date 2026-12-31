#include "taskbar_appearance.h"
#include "taskbar_widget_layout.h"

#include <stdexcept>
#include <iostream>

using namespace TaskbarAppearance;

static void Check(bool condition) {
    if (!condition) throw std::runtime_error("Taskbar appearance preference check failed");
}

int main() {
    constexpr Preferences defaults{};
    static_assert(defaults.font == Font::JetBrainsMono);
    for (auto color : defaults.colors) Check(color == automatic_color);

    Check(ReadFont(0) == Font::JetBrainsMono);
    Check(ReadFont(1) == Font::JetBrainsMono);
    Check(ReadFont(2) == Font::Bahnschrift);
    Check(ReadFont(-1) == Font::JetBrainsMono);
    Check(ReadFont(999) == Font::JetBrainsMono);

    using TaskbarWidgetLayout::GetTypography;
    static_assert(GetTypography(Font::JetBrainsMono, 11.0f, 96).weight == 700);
    static_assert(GetTypography(Font::JetBrainsMono, 18.0f, 144).pixels == 18.0f);
    const auto original_horizontal = TaskbarWidgetLayout::Get(148, 32, TaskbarWidgetMode::All, false, 96);
    const auto scaled_horizontal = TaskbarWidgetLayout::Get(222, 48, TaskbarWidgetMode::All, false, 144);
    Check(original_horizontal.font_size == 11.0f && scaled_horizontal.font_size == 16.5f);
    static_assert(GetTypography(Font::Bahnschrift, 11.0f, 96).weight == 300);
    static_assert(GetTypography(Font::Bahnschrift, 11.0f, 96).pixels == 13.0f);
    static_assert(GetTypography(Font::Bahnschrift, 9.0f, 0).pixels == 13.0f);
    static_assert(GetTypography(Font::Bahnschrift, 18.0f, 144).pixels == 19.5f);
    Check(ReadColor(automatic_color) == automatic_color);
    Check(ReadColor(0) == 0); // A user's explicit black is not automatic.
    Check(ReadColor(0x00ffffffu) == 0x00ffffffu);
    Check(ReadColor(0x01000000u) == automatic_color);
    Check(ReadColor(0xfeffffffu) == automatic_color);

    Preferences draft = defaults;
    draft.font = Font::Bahnschrift;
    draft.colors[static_cast<unsigned>(Color::Upload)] = 0x000000ffu;
    Check(draft != defaults);
    Check(Normalize(draft) == draft);
    draft = defaults; // Undo/defaults restore all fields together.
    Check(draft == defaults);

    draft.font = static_cast<Font>(900);
    draft.colors[static_cast<unsigned>(Color::Value)] = 0x00000000u;
    draft.colors[static_cast<unsigned>(Color::Memory)] = 0x80000001u;
    draft = Normalize(draft);
    Check(draft.font == Font::JetBrainsMono);
    Check(draft.colors[static_cast<unsigned>(Color::Value)] == 0x00000000u);
    Check(draft.colors[static_cast<unsigned>(Color::Memory)] == automatic_color);
    std::cout << "Taskbar appearance preference tests passed\n";
}

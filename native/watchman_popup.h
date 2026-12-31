#pragma once
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <functional>
#include <string>
#include <vector>

// Transient UI owned by the existing main window. Items and callbacks outlive
// the frame, so a refreshed device list cannot redirect a pending selection.
class WatchmanPopup {
public:
    struct Option {
        std::wstring title, note, value;
        bool selected = false, enabled = true;
    };
    using Pick = std::function<void(const std::wstring&)>;
    void List(std::wstring title, std::vector<Option> items, Pick pick,
              std::wstring subtitle = {}, std::wstring detail = {});
    void Color(std::wstring title, COLORREF initial, std::function<void(COLORREF)> pick);
    bool Open() const { return mode_ != Mode::Closed; }
    bool EditingColor() const { return mode_ == Mode::Color; }
    void Close();
    void Paint(ID2D1RenderTarget* target, IDWriteFactory* factory, IDWriteTextFormat* title,
        IDWriteTextFormat* body, IDWriteTextFormat* caption, bool dark, D2D1_SIZE_F size);
    void Move(float x, float y);
    void Down(HWND hwnd, float x, float y);
    void EndDrag() { drag_ = 0; }
    void Wheel(short delta);
    void Key(HWND hwnd, WPARAM key);
    void Character(wchar_t c);
    static bool Copy(HWND hwnd, const std::wstring& text);

private:
    enum class Mode { Closed, List, Color };
    Mode mode_ = Mode::Closed;
    std::wstring title_, subtitle_, detail_;
    std::vector<Option> options_;
    Pick pick_;
    std::function<void(COLORREF)> color_pick_;
    int focus_ = 0, offset_ = 0, visible_ = 0, wheel_ = 0, drag_ = 0;
    float x_ = -1, y_ = -1, row_height_ = 0, rows_top_ = 0;
    D2D1_RECT_F panel_{}, close_{}, sv_{}, hue_bar_{}, hex_{}, cancel_{}, apply_{}, thumb_{};
    COLORREF original_ = 0, rgb_ = 0;
    float hue_ = 0, saturation_ = 0, value_ = 0;
    bool select_all_ = false;
    std::wstring digits_;
    void SetRgb(COLORREF color);
    void UpdateHsv();
    void CommitColor();
    void Activate(int i);
    void Reveal();
    D2D1_RECT_F Swatch(int index) const;
    D2D1_RECT_F Row(int index) const;
};

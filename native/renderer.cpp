#include <winsock2.h>
#include <ws2tcpip.h>
#include "renderer.h"
#include "startup_diagnostics.h"
#include <d2d1helper.h>
#include <wincodec.h>
#include "speed_tester.h"
#include <commdlg.h>
#include <sstream>
#include <iomanip>
#include <cmath>
#include <shellapi.h>
#include <algorithm>
#include <ctime>
#include <cstdint>
#include <cwchar>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <map>
#include <limits>
#include <utility>



#include "engine.h"
#include "taskbar_embed.h"
#include "widget_compositor.h"
#include "resource.h"
#include "app_version.h"
#ifdef WATCHMAN_INSTALLED_TEST
#include "update.h"
#endif
#include "update_preferences.h"
#include "settings_header_layout.h"
#include "settings_layout.h"
#if defined(WATCHMAN_LICENSE_PREVIEW) || defined(WATCHMAN_LICENSE_ACTIVATION)
#include "license_view.h"
#endif
#include "floating_monitor_settings_layout.h"
#include "floating_monitor_layout.h"
#include "taskbar_widget_layout.h"
#include "light_theme_reference.h"
#include "main_content_layout.h"
#include "theme_picker_layout.h"
#include "app_traffic_presentation.h"
#include "warnings_settings_layout.h"
#include "speed_test_presentation.h"
#include "speed_test_view.h"
#include "window_lifecycle.h"
#include "welcome_tour_preferences.h"
#include "scoped_handle.h"

namespace {

bool ReadWindowsLightTaskbarTheme();

std::array<COLORREF, FloatingMonitorSettingsLayout::color_count> GetFloatingMonitorDefaultColors() {
    constexpr COLORREF white = FloatingMonitorLayout::default_text_color;
    return { white, white, white, white, white };
}

constexpr const wchar_t* kShortMonthNames[] = {
    L"Jan", L"Feb", L"Mar", L"Apr", L"May", L"Jun",
    L"Jul", L"Aug", L"Sep", L"Oct", L"Nov", L"Dec",
};

constexpr const wchar_t* kLongMonthNames[] = {
    L"January", L"February", L"March", L"April", L"May", L"June",
    L"July", L"August", L"September", L"October", L"November", L"December",
};

std::wstring EncodePowerShellCommand(const std::wstring& script) {
    static constexpr wchar_t kBase64[] =
        L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    const auto* bytes = reinterpret_cast<const unsigned char*>(script.data());
    const size_t byte_count = script.size() * sizeof(wchar_t);
    std::wstring encoded;
    encoded.reserve(((byte_count + 2) / 3) * 4);

    for (size_t offset = 0; offset < byte_count; offset += 3) {
        const size_t remaining = byte_count - offset;
        const unsigned int first = bytes[offset];
        const unsigned int second = remaining > 1 ? bytes[offset + 1] : 0;
        const unsigned int third = remaining > 2 ? bytes[offset + 2] : 0;
        const unsigned int block = (first << 16) | (second << 8) | third;
        encoded.push_back(kBase64[(block >> 18) & 0x3f]);
        encoded.push_back(kBase64[(block >> 12) & 0x3f]);
        encoded.push_back(remaining > 1 ? kBase64[(block >> 6) & 0x3f] : L'=');
        encoded.push_back(remaining > 2 ? kBase64[block & 0x3f] : L'=');
    }
    return encoded;
}

bool LaunchHiddenPowerShell(const std::wstring& script) {
    std::wstring command_line =
        L"powershell.exe -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -EncodedCommand " +
        EncodePowerShellCommand(script);
    std::vector<wchar_t> mutable_command(command_line.begin(), command_line.end());
    mutable_command.push_back(L'\0');

    STARTUPINFOW startup_info{};
    startup_info.cb = sizeof(startup_info);
    startup_info.dwFlags = STARTF_USESHOWWINDOW;
    startup_info.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION process_info{};
    if (!CreateProcessW(
            nullptr,
            mutable_command.data(),
            nullptr,
            nullptr,
            FALSE,
            CREATE_NO_WINDOW,
            nullptr,
            nullptr,
            &startup_info,
            &process_info)) {
        return false;
    }

    CloseHandle(process_info.hThread);
    CloseHandle(process_info.hProcess);
    return true;
}

void OpenWindowsDataUsageSettings(HWND hwnd) {
    std::wstring script = LR"PS(
$ErrorActionPreference = 'SilentlyContinue'
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
$nativeCode = @'
using System;
using System.Runtime.InteropServices;
public static class WatchmanSettingsWindow {
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr hWnd);
  [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);
}
'@
Add-Type -TypeDefinition $nativeCode

function Open-WatchmanSettingsUri($uri) {
  Start-Process $uri
  Start-Sleep -Milliseconds 1200
}

function Get-WatchmanSettingsRoot {
  # Modern Windows can leave ApplicationFrameHost with an empty main-window
  # title.  Locate the visible automation window instead of trusting that
  # title, then make sure its owning process is the Settings app.
  $desktop = [System.Windows.Automation.AutomationElement]::RootElement
  $windows = $desktop.FindAll(
    [System.Windows.Automation.TreeScope]::Children,
    [System.Windows.Automation.Condition]::TrueCondition
  )
  foreach ($window in $windows) {
    try {
      $process = Get-Process -Id $window.Current.ProcessId -ErrorAction Stop
      $windowName = [string]$window.Current.Name
      $isSettings = $process.ProcessName -eq 'SystemSettings' -or
        ($process.ProcessName -eq 'ApplicationFrameHost' -and (
          $windowName -like '*Settings*' -or $windowName -like '*Network*'
        ))
      if (-not $isSettings) { continue }
      $handle = [intptr]$window.Current.NativeWindowHandle
      if ($handle -ne [intptr]::Zero) {
        [WatchmanSettingsWindow]::ShowWindow($handle, 9) | Out-Null
        [WatchmanSettingsWindow]::SetForegroundWindow($handle) | Out-Null
      }
      return $window
    } catch {}
  }

  $process = Get-Process -Name SystemSettings,ApplicationFrameHost -ErrorAction SilentlyContinue |
    Where-Object {
      $_.MainWindowHandle -ne 0 -and
      ($_.ProcessName -eq 'SystemSettings' -or
        $_.MainWindowTitle -like '*Settings*' -or $_.MainWindowTitle -like '*Network*')
    } |
    Sort-Object StartTime -Descending |
    Select-Object -First 1
  if (-not $process) { return $null }
  [WatchmanSettingsWindow]::ShowWindow([intptr]$process.MainWindowHandle, 9) | Out-Null
  [WatchmanSettingsWindow]::SetForegroundWindow([intptr]$process.MainWindowHandle) | Out-Null
  return [System.Windows.Automation.AutomationElement]::FromHandle([intptr]$process.MainWindowHandle)
}

function Invoke-WatchmanElement($element) {
  if (-not $element) { return $false }
  $walker = [System.Windows.Automation.TreeWalker]::ControlViewWalker
  $candidate = $element
  for ($i = 0; $i -lt 8 -and $candidate; $i++) {
    try {
      $scroll = $candidate.GetCurrentPattern([System.Windows.Automation.ScrollItemPattern]::Pattern)
      if ($scroll) { $scroll.ScrollIntoView(); Start-Sleep -Milliseconds 120 }
    } catch {}
    try {
      $invoke = $candidate.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern)
      if ($invoke) { $invoke.Invoke(); Start-Sleep -Milliseconds 700; return $true }
    } catch {}
    try {
      $selection = $candidate.GetCurrentPattern([System.Windows.Automation.SelectionItemPattern]::Pattern)
      if ($selection) { $selection.Select(); Start-Sleep -Milliseconds 700; return $true }
    } catch {}
    try {
      $legacy = $candidate.GetCurrentPattern([System.Windows.Automation.LegacyIAccessiblePattern]::Pattern)
      if ($legacy) { $legacy.DoDefaultAction(); Start-Sleep -Milliseconds 700; return $true }
    } catch {}
    $candidate = $walker.GetParent($candidate)
  }
  return $false
}

function Find-WatchmanDataUsage($root) {
  if (-not $root) { return $null }
  $condition = New-Object System.Windows.Automation.PropertyCondition(
    [System.Windows.Automation.AutomationElement]::NameProperty,
    'Data usage'
  )
  return $root.FindFirst([System.Windows.Automation.TreeScope]::Descendants, $condition)
}

function Try-OpenWatchmanDataUsage {
  for ($i = 0; $i -lt 8; $i++) {
    $root = Get-WatchmanSettingsRoot
    if ($root) {
      $target = Find-WatchmanDataUsage $root
      if (Invoke-WatchmanElement $target) {
        return $true
      }
    }
    Start-Sleep -Milliseconds 250
  }
  return $false
}

# Windows' Network & internet home page exposes Data usage for the active
# connection.  Invoking that card lets Settings choose Wi-Fi or Ethernet
# itself, without Watchman moving focus through the adapter controls.
Open-WatchmanSettingsUri 'ms-settings:network'
if (Try-OpenWatchmanDataUsage) { exit 0 }

Open-WatchmanSettingsUri 'ms-settings:network-advancedsettings'
if (Try-OpenWatchmanDataUsage) { exit 0 }

exit 1
)PS";

    if (!LaunchHiddenPowerShell(script)) {
        ShellExecuteW(hwnd, L"open", L"ms-settings:network", nullptr, nullptr, SW_SHOWNORMAL);
    }
}

struct DataChartBucket {
    std::wstring key;
    std::wstring label;
    uint64_t download = 0;
    uint64_t upload = 0;
};

struct DataTabLayout {
    float start_x = 16.0f;
    float start_y = UIStyle::TITLEBAR_HEIGHT + UIStyle::TABBAR_HEIGHT + 18.0f;
    float content_w = 0.0f;
    float usage_filter_y = 0.0f;
    float usage_summary_y = 0.0f;
    float usage_summary_h = 64.0f;
    float outer_y = 0.0f;
    float outer_bottom = 0.0f;
    float filter_y = 0.0f;
    float summary_y = 0.0f;
    float summary_h = 68.0f;
    float range_y = 0.0f;
    float chart_y = 0.0f;
    float chart_h = 0.0f;
    float comparison_y = 0.0f;
    float comparison_h = 78.0f;
    float limit_y = 0.0f;
    float limit_h = 114.f;
    D2D1_RECT_F LimitButton() const {
        const float right = start_x + content_w - 16.f;
        return D2D1::RectF(right - 100.f, limit_y + 64.f, right, limit_y + 98.f);
    }
    D2D1_RECT_F LimitField() const {
        const auto button = LimitButton();
        return D2D1::RectF(start_x + 16.f, button.top, button.left - 10.f, button.bottom);
    }
};

DataTabLayout GetDataTabLayout(float render_width, float /*render_height*/) {
    DataTabLayout layout;
    layout.content_w = std::max(0.0f, render_width - layout.start_x * 2.0f);
    layout.usage_filter_y = layout.start_y;
    layout.usage_summary_y = layout.usage_filter_y + 52.0f;
    layout.outer_y = layout.usage_summary_y + layout.usage_summary_h + 16.0f;
    layout.filter_y = layout.outer_y + 20.0f;
    layout.summary_y = layout.filter_y + 56.0f;
    layout.range_y = layout.summary_y + layout.summary_h + 16.0f;
    layout.chart_y = layout.range_y + 60.0f;
    layout.chart_h = 248.0f;
    layout.outer_bottom = layout.chart_y + layout.chart_h + 20.0f;
    layout.comparison_y = layout.outer_bottom + 16.0f;
    layout.limit_y = layout.comparison_y + layout.comparison_h + 16.0f;
    return layout;
}

D2D1_RECT_F GetDataPeriodButton(const DataTabLayout& layout, bool monthly) {
    const float width = monthly ? 168.0f : 104.0f;
    const float left = layout.start_x + (layout.content_w - width) * 0.5f;
    return D2D1::RectF(left, layout.range_y, left + width, layout.range_y + 38.0f);
}

D2D1_RECT_F GetDataPickerRect(const DataTabLayout& layout, bool monthly, size_t available_year_count,
                             float viewport_top, float viewport_bottom) {
    const float picker_width = std::min(304.0f, layout.content_w - 20.0f);
    const float picker_x = layout.start_x + (layout.content_w - picker_width) * 0.5f;
    const size_t visible_years = std::min<size_t>(12, std::max<size_t>(1, available_year_count));
    const size_t year_rows = (visible_years + 2) / 3;
    const float populated_height = monthly ? 254.0f : 310.0f + static_cast<float>(year_rows - 1) * 50.0f;
    const float picker_height = available_year_count ? populated_height : 116.0f;
    const auto trigger = GetDataPeriodButton(layout, monthly);
    constexpr float gap = 10.0f;
    const float top_limit = viewport_top + gap;
    const float bottom_limit = std::max(top_limit, viewport_bottom - gap - picker_height);
    const float below = trigger.bottom + gap;
    const float above = trigger.top - gap - picker_height;
    const float preferred = below > bottom_limit && above >= top_limit ? above : below;
    const float picker_y = std::clamp(preferred, top_limit, bottom_limit);
    return D2D1::RectF(picker_x, picker_y, picker_x + picker_width, picker_y + picker_height);
}

struct DataPickerNavigation {
    D2D1_RECT_F previous, next, label;
};

DataPickerNavigation GetDataPickerNavigation(const D2D1_RECT_F& picker) {
    const float top = picker.top + 68.0f;
    const float bottom = top + 28.0f;
    return {D2D1::RectF(picker.left + 14, top, picker.left + 42, bottom),
            D2D1::RectF(picker.right - 42, top, picker.right - 14, bottom),
            D2D1::RectF(picker.left + 50, top, picker.right - 50, bottom)};
}

bool IsLeapYear(int year) {
    return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

int DaysInMonth(int year, int month) {
    static constexpr int kDaysPerMonth[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (month < 1 || month > 12) {
        return 0;
    }
    return month == 2 && IsLeapYear(year) ? 29 : kDaysPerMonth[month - 1];
}

bool ParseIsoDate(const std::wstring& value, int* year, int* month, int* day = nullptr) {
    int parsed_year = 0;
    int parsed_month = 0;
    int parsed_day = 0;
    const int expected = day != nullptr ? 3 : 2;
    const int parsed = day != nullptr
        ? swscanf_s(value.c_str(), L"%d-%d-%d", &parsed_year, &parsed_month, &parsed_day)
        : swscanf_s(value.c_str(), L"%d-%d", &parsed_year, &parsed_month);
    if (parsed != expected) {
        return false;
    }
    if (year != nullptr) *year = parsed_year;
    if (month != nullptr) *month = parsed_month;
    if (day != nullptr) *day = parsed_day;
    return true;
}

std::wstring MakeDateKey(int year, int month, int day) {
    wchar_t buffer[16]{};
    swprintf_s(buffer, L"%04d-%02d-%02d", year, month, day);
    return buffer;
}

std::wstring MakeMonthKey(int year, int month) {
    wchar_t buffer[8]{};
    swprintf_s(buffer, L"%04d-%02d", year, month);
    return buffer;
}

std::wstring DateDaysAgo(int days_ago) {
    time_t now = time(nullptr);
    tm local{};
    localtime_s(&local, &now);
    local.tm_mday -= days_ago;
    mktime(&local);
    return MakeDateKey(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
}

struct DashboardLayout {
    float start_x = 16.0f;
    float start_y = UIStyle::TITLEBAR_HEIGHT + UIStyle::TABBAR_HEIGHT + 16.0f;
    float content_w = 0.0f;
    float gap = 16.0f;
    float speed_h = 112.0f;
    float session_y = 0.0f;
    float session_h = 140.0f;
    float snapshot_y = 0.0f;
    float snapshot_h = 140.0f;
    float status_y = 0.0f;
    float status_h = 60.0f;
    float gauges_y = 0.0f;
    float gauges_h = 156.0f;
    float network_y = 0.0f;
    float network_h = 56.0f;
    float system_y = 0.0f;
    float system_h = 56.0f;
    float bottom = 0.0f;
};

using TitlebarLayout = MainContentLayout::Titlebar;
using MainContentLayout::GetTitlebar;

TitlebarLayout GetTitlebarLayout(float render_width) {
    return GetTitlebar(render_width);
}

bool IsPointInside(const D2D1_RECT_F& rect, int x, int y) {
    return static_cast<float>(x) >= rect.left && static_cast<float>(x) <= rect.right &&
        static_cast<float>(y) >= rect.top && static_cast<float>(y) <= rect.bottom;
}

int GetTitlebarButtonAt(float render_width, int x, int y) {
    return MainContentLayout::TitlebarButtonAt(render_width, static_cast<float>(x), static_cast<float>(y));
}

using TabbarItemLayout = MainContentLayout::TabItem;
using TabbarLayout = MainContentLayout::Tabbar;

std::array<COLORREF, TaskbarAppearance::color_count> GetTaskbarDefaultColors(bool light) {
    if (light) return { RGB(38, 49, 58), RGB(209, 63, 131), RGB(0, 120, 212), RGB(164, 95, 0), RGB(22, 122, 56) };
    return { RGB(255, 255, 255), RGB(240, 125, 172), RGB(99, 214, 255), RGB(243, 182, 74), RGB(134, 217, 108) };
}

constexpr TaskbarWidgetMode settings_modes[] = {TaskbarWidgetMode::Network, TaskbarWidgetMode::System, TaskbarWidgetMode::All};
constexpr TaskbarAppearance::Font settings_fonts[] = {TaskbarAppearance::Font::JetBrainsMono, TaskbarAppearance::Font::Bahnschrift};

std::wstring LimitInGiB(uint64_t bytes) {
    std::wostringstream out;
    out << std::setprecision(10) << static_cast<double>(bytes) / (1024 * 1024 * 1024);
    return out.str();
}

TabbarLayout GetTabbarLayout(float render_width) {
    return MainContentLayout::GetTabbar(render_width);
}

int GetTabbarItemAt(float render_width, int x) {
    const TabbarLayout layout = GetTabbarLayout(render_width);
    for (int index = 0; index < 5; ++index) {
        const TabbarItemLayout& item = layout.items[index];
        if (static_cast<float>(x) >= item.left && static_cast<float>(x) <= item.left + item.width) {
            return index;
        }
    }
    return -1;
}

// One set of circular arcs for the tab strip, signal tile, tools and tour.
// The dot and the round ends remain visible at small icon sizes.
void DrawWifiSymbol(ID2D1RenderTarget* target, D2D1_POINT_2F center, float size,
                    ID2D1Brush* brush, float stroke) {
    using namespace D2D1;
    const auto dot = Point2F(center.x, center.y + size * .315f);
    const float cap = stroke * .5f;
    Microsoft::WRL::ComPtr<ID2D1Factory> factory;
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> arcs;
    Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
    target->GetFactory(&factory);
    if (!factory || FAILED(factory->CreatePathGeometry(&arcs)) || FAILED(arcs->Open(&sink))) return;
    for (int i = 1; i <= 3; ++i) {
        const float radius = size * .212f * i;
        const float dx = radius * .70710678f;
        const auto a = Point2F(dot.x - dx, dot.y - dx);
        const auto b = Point2F(dot.x + dx, dot.y - dx);
        sink->BeginFigure(a, D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddArc(ArcSegment(b, SizeF(radius, radius), 0.f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
        target->FillEllipse(Ellipse(a, cap, cap), brush);
        target->FillEllipse(Ellipse(b, cap, cap), brush);
    }
    if (SUCCEEDED(sink->Close())) target->DrawGeometry(arcs.Get(), brush, stroke);
    const float r = std::max(.95f, size * .065f);
    target->FillEllipse(Ellipse(dot, r, r), brush);
}

void DrawTauriTabIcon(
    ID2D1RenderTarget* target,
    int tab_index,
    float left,
    float top,
    ID2D1Brush* brush
) {
    constexpr float kIconSize = 15.0f;
    constexpr float kSvgSize = 24.0f;
    constexpr float kStrokeWidth = 1.25f;
    const float scale = kIconSize / kSvgSize;
    const auto point = [left, top, scale](float x, float y) {
        return D2D1::Point2F(left + x * scale, top + y * scale);
    };
    const auto rect = [&point](float left_x, float top_y, float right_x, float bottom_y) {
        const D2D1_POINT_2F a = point(left_x, top_y);
        const D2D1_POINT_2F b = point(right_x, bottom_y);
        return D2D1::RectF(a.x, a.y, b.x, b.y);
    };
    switch (tab_index) {
    case 0: // Dashboard: source SVG grid
        target->DrawRectangle(rect(3.0f, 3.0f, 10.0f, 12.0f), brush, kStrokeWidth);
        target->DrawRectangle(rect(14.0f, 3.0f, 21.0f, 8.0f), brush, kStrokeWidth);
        target->DrawRectangle(rect(14.0f, 12.0f, 21.0f, 21.0f), brush, kStrokeWidth);
        target->DrawRectangle(rect(3.0f, 16.0f, 10.0f, 21.0f), brush, kStrokeWidth);
        break;
    case 1: // Data: source SVG bars
        target->DrawLine(point(12.0f, 20.0f), point(12.0f, 10.0f), brush, kStrokeWidth);
        target->DrawLine(point(6.0f, 20.0f), point(6.0f, 4.0f), brush, kStrokeWidth);
        target->DrawLine(point(18.0f, 20.0f), point(18.0f, 16.0f), brush, kStrokeWidth);
        break;
    case 2: // Apps: source SVG monitor
        target->DrawRoundedRectangle(
            D2D1::RoundedRect(rect(2.0f, 3.0f, 22.0f, 17.0f), 1.2f, 1.2f),
            brush,
            kStrokeWidth
        );
        target->DrawLine(point(8.0f, 21.0f), point(16.0f, 21.0f), brush, kStrokeWidth);
        target->DrawLine(point(12.0f, 17.0f), point(12.0f, 21.0f), brush, kStrokeWidth);
        break;
    case 3:
        DrawWifiSymbol(target, point(12,12), kIconSize - 1, brush, kStrokeWidth);
        break;
    case 4: { // Tools: exact curved outline from the Tauri wrench SVG.
        // The earlier polyline joined the SVG arc endpoints with straight
        // diagonals, which reduced the wrench to something pencil-like.
        ID2D1Factory* factory = nullptr;
        target->GetFactory(&factory);
        ID2D1PathGeometry* geometry = nullptr;
        ID2D1GeometrySink* sink = nullptr;
        if (!factory || FAILED(factory->CreatePathGeometry(&geometry)) ||
            FAILED(geometry->Open(&sink))) {
            if (sink) sink->Release();
            if (geometry) geometry->Release();
            if (factory) factory->Release();
            break;
        }

        const auto add_arc = [&sink, &point, scale](
            float end_x,
            float end_y,
            float radius,
            D2D1_SWEEP_DIRECTION sweep
        ) {
            D2D1_ARC_SEGMENT segment{};
            segment.point = point(end_x, end_y);
            segment.size = D2D1::SizeF(radius * scale, radius * scale);
            segment.rotationAngle = 0.0f;
            segment.sweepDirection = sweep;
            segment.arcSize = D2D1_ARC_SIZE_SMALL;
            sink->AddArc(segment);
        };

        sink->BeginFigure(point(14.7f, 6.3f), D2D1_FIGURE_BEGIN_HOLLOW);
        add_arc(14.7f, 7.7f, 1.0f, D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE);
        sink->AddLine(point(16.3f, 9.3f));
        add_arc(17.7f, 9.3f, 1.0f, D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE);
        sink->AddLine(point(21.47f, 5.53f));
        add_arc(13.53f, 13.47f, 6.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE);
        sink->AddLine(point(6.62f, 20.38f));
        add_arc(3.62f, 17.38f, 2.12f, D2D1_SWEEP_DIRECTION_CLOCKWISE);
        sink->AddLine(point(10.53f, 10.47f));
        add_arc(18.47f, 2.53f, 6.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE);
        sink->AddLine(point(14.7f, 6.3f));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);

        if (SUCCEEDED(sink->Close())) {
            target->DrawGeometry(geometry, brush, kStrokeWidth);
        }
        sink->Release();
        geometry->Release();
        factory->Release();
        break;
    }
    default:
        break;
    }
}

// The Tauri app draws these controls from inline SVG paths.  Draw the native
// equivalents with Direct2D instead of relying on optional Windows icon fonts:
// missing Fluent glyphs otherwise show as empty square boxes on clean PCs.
enum class VectorIcon {
    Globe,
    Gear,
    Sun,
    Moon,
    Download,
    Upload,
    Calendar,
    Bars,
    Wifi,
    Ethernet,
    Vpn,
    Offline,
    Close,
    ChevronDown,
    Undo,
    Save,
};

void DrawVectorIcon(
    ID2D1RenderTarget* target,
    VectorIcon icon,
    const D2D1_RECT_F& bounds,
    ID2D1Brush* brush,
    float stroke_width = 1.35f
) {
    const float width = bounds.right - bounds.left;
    const float height = bounds.bottom - bounds.top;
    const float unit = std::max(1.0f, std::min(width, height));
    const float cx = (bounds.left + bounds.right) * 0.5f;
    const float cy = (bounds.top + bounds.bottom) * 0.5f;
    const auto p = [cx, cy, unit](float x, float y) {
        return D2D1::Point2F(cx + x * unit, cy + y * unit);
    };
    const auto r = [cx, cy, unit](float left, float top, float right, float bottom) {
        return D2D1::RectF(cx + left * unit, cy + top * unit, cx + right * unit, cy + bottom * unit);
    };
    const auto draw_path = [target, brush, stroke_width](std::initializer_list<D2D1_POINT_2F> points) {
        auto current = points.begin();
        if (current == points.end()) {
            return;
        }
        auto previous = current++;
        for (; current != points.end(); ++current, ++previous) {
            target->DrawLine(*previous, *current, brush, stroke_width);
        }
    };

    switch (icon) {
    case VectorIcon::Globe:
        target->DrawEllipse(D2D1::Ellipse(p(0, 0), unit * 0.41f, unit * 0.41f), brush, stroke_width);
        target->DrawEllipse(D2D1::Ellipse(p(0, 0), unit * 0.17f, unit * 0.41f), brush, stroke_width);
        target->DrawLine(p(-0.41f, 0), p(0.41f, 0), brush, stroke_width);
        break;
    case VectorIcon::Gear: {
        Microsoft::WRL::ComPtr<ID2D1Factory> factory;
        Microsoft::WRL::ComPtr<ID2D1PathGeometry> geometry;
        Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
        target->GetFactory(factory.GetAddressOf());
        if (factory && SUCCEEDED(factory->CreatePathGeometry(&geometry)) && SUCCEEDED(geometry->Open(&sink))) {
            // A fine eight-tooth outline with rounded shoulders and an open center.
            constexpr int teeth = 8;
            std::array<D2D1_POINT_2F, teeth * 4> corners{};
            constexpr float offsets[] = {-0.21f, -0.135f, 0.135f, 0.21f};
            for (int tooth = 0; tooth < teeth; ++tooth) {
                const float center = tooth * (2.0f * 3.14159265f / teeth);
                for (int vertex = 0; vertex < 4; ++vertex) {
                    const float angle = center + offsets[vertex];
                    const float radius = vertex == 1 || vertex == 2 ? 0.465f : 0.345f;
                    corners[tooth * 4 + vertex] = p(std::cos(angle) * radius, std::sin(angle) * radius);
                }
            }
            const auto round_corner = [](D2D1_POINT_2F corner, D2D1_POINT_2F neighbor) {
                constexpr float trim = 0.36f;
                return D2D1::Point2F(corner.x + (neighbor.x - corner.x) * trim,
                    corner.y + (neighbor.y - corner.y) * trim);
            };
            for (size_t i = 0; i < corners.size(); ++i) {
                const auto corner = corners[i];
                const auto before = round_corner(corner, corners[(i + corners.size() - 1) % corners.size()]);
                const auto after = round_corner(corner, corners[(i + 1) % corners.size()]);
                if (i == 0) sink->BeginFigure(before, D2D1_FIGURE_BEGIN_HOLLOW);
                else sink->AddLine(before);
                sink->AddQuadraticBezier({corner, after});
            }
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            if (SUCCEEDED(sink->Close())) target->DrawGeometry(geometry.Get(), brush, stroke_width);
        }
        target->DrawEllipse(D2D1::Ellipse(p(0, 0), unit * 0.175f, unit * 0.175f), brush, stroke_width);
        break;
    }
    case VectorIcon::Sun:
        target->DrawEllipse(D2D1::Ellipse(p(0, 0), unit * 0.19f, unit * 0.19f), brush, stroke_width);
        for (int index = 0; index < 8; ++index) {
            const float angle = static_cast<float>(index) * 3.14159265f / 4.0f;
            const float x = std::cos(angle);
            const float y = std::sin(angle);
            target->DrawLine(p(x * 0.33f, y * 0.33f), p(x * 0.45f, y * 0.45f), brush, stroke_width);
        }
        break;
    case VectorIcon::Moon: {
        Microsoft::WRL::ComPtr<ID2D1Factory> factory;
        Microsoft::WRL::ComPtr<ID2D1PathGeometry> geometry;
        Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
        target->GetFactory(factory.GetAddressOf());
        if (!factory || FAILED(factory->CreatePathGeometry(&geometry)) || FAILED(geometry->Open(&sink))) break;
        const auto top_tip = p(0.03f, -0.42f);
        const auto right_tip = p(0.40f, 0.16f);
        sink->BeginFigure(top_tip, D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddBezier(D2D1::BezierSegment(p(-0.22f, -0.45f), p(-0.43f, -0.25f), p(-0.43f, 0)));
        sink->AddBezier(D2D1::BezierSegment(p(-0.43f, 0.46f), p(0.20f, 0.60f), right_tip));
        sink->AddBezier(D2D1::BezierSegment(p(0.03f, 0.25f), p(-0.20f, -0.10f), top_tip));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        if (SUCCEEDED(sink->Close())) target->DrawGeometry(geometry.Get(), brush, stroke_width);
        break;
    }
    case VectorIcon::Download:
    case VectorIcon::Upload: {
        const float direction = icon == VectorIcon::Download ? 1.0f : -1.0f;
        target->DrawLine(p(0.0f, -0.36f * direction), p(0.0f, 0.20f * direction), brush, stroke_width + 0.3f);
        target->DrawLine(p(-0.18f, 0.02f * direction), p(0.0f, 0.20f * direction), brush, stroke_width + 0.3f);
        target->DrawLine(p(0.18f, 0.02f * direction), p(0.0f, 0.20f * direction), brush, stroke_width + 0.3f);
        target->DrawLine(p(-0.30f, 0.36f * direction), p(0.30f, 0.36f * direction), brush, stroke_width);
        break;
    }
    case VectorIcon::Calendar:
        target->DrawRoundedRectangle(D2D1::RoundedRect(r(-0.38f, -0.31f, 0.38f, 0.34f), unit * 0.07f, unit * 0.07f), brush, stroke_width);
        target->DrawLine(p(-0.38f, -0.10f), p(0.38f, -0.10f), brush, stroke_width);
        target->DrawLine(p(-0.19f, -0.41f), p(-0.19f, -0.21f), brush, stroke_width);
        target->DrawLine(p(0.19f, -0.41f), p(0.19f, -0.21f), brush, stroke_width);
        target->FillEllipse(D2D1::Ellipse(p(-0.15f, 0.09f), unit * 0.04f, unit * 0.04f), brush);
        target->FillEllipse(D2D1::Ellipse(p(0.12f, 0.09f), unit * 0.04f, unit * 0.04f), brush);
        break;
    case VectorIcon::Bars:
        target->DrawLine(p(-0.30f, 0.32f), p(-0.30f, -0.12f), brush, stroke_width + 0.2f);
        target->DrawLine(p(0.0f, 0.32f), p(0.0f, -0.34f), brush, stroke_width + 0.2f);
        target->DrawLine(p(0.30f, 0.32f), p(0.30f, 0.06f), brush, stroke_width + 0.2f);
        break;
    case VectorIcon::Wifi:
        DrawWifiSymbol(target, p(0,0), unit, brush, stroke_width);
        break;
    case VectorIcon::Ethernet: {
        // Network jack with four contact pins and the recessed cable latch.
        target->DrawRoundedRectangle(D2D1::RoundedRect(r(-.43f,-.36f,.43f,.36f), unit*.09f,unit*.09f),brush,stroke_width);
        for (int i=0; i<4; ++i) {
            const float x = -.21f + i*.14f;
            target->DrawLine(p(x,-.22f),p(x,-.065f),brush,stroke_width);
        }
        draw_path({p(-.28f,.09f),p(-.14f,.09f),p(-.14f,.21f),p(.14f,.21f),p(.14f,.09f),p(.28f,.09f)});
        break;
    }
    case VectorIcon::Vpn:
        draw_path({p(0,-.45f),p(.37f,-.30f),p(.36f,.04f),p(.30f,.21f),p(.18f,.33f),
            p(0,.44f),p(-.18f,.33f),p(-.30f,.21f),p(-.36f,.04f),p(-.37f,-.30f),p(0,-.45f)});
        target->FillEllipse(D2D1::Ellipse(p(0,-.065f),unit*.09f,unit*.09f),brush);
        target->DrawLine(p(0,0),p(0,.15f),brush,stroke_width);
        break;
    case VectorIcon::Offline:
        target->DrawEllipse(D2D1::Ellipse(p(0,0),unit*.395f,unit*.395f),brush,stroke_width);
        target->DrawLine(p(-.28f,-.28f),p(.28f,.28f),brush,stroke_width);
        break;
    case VectorIcon::Close:
        target->DrawLine(p(-0.31f, -0.31f), p(0.31f, 0.31f), brush, stroke_width);
        target->DrawLine(p(0.31f, -0.31f), p(-0.31f, 0.31f), brush, stroke_width);
        break;
    case VectorIcon::ChevronDown:
        target->DrawLine(p(-0.24f, -0.10f), p(0.0f, 0.15f), brush, stroke_width);
        target->DrawLine(p(0.0f, 0.15f), p(0.24f, -0.10f), brush, stroke_width);
        break;
    case VectorIcon::Undo:
        draw_path({ p(-0.32f, -0.05f), p(-0.05f, -0.27f), p(0.27f, -0.14f), p(0.34f, 0.15f), p(0.16f, 0.34f), p(-0.07f, 0.31f) });
        target->DrawLine(p(-0.32f, -0.05f), p(-0.05f, 0.13f), brush, stroke_width);
        target->DrawLine(p(-0.32f, -0.05f), p(-0.12f, -0.27f), brush, stroke_width);
        break;
    case VectorIcon::Save:
        target->DrawRoundedRectangle(D2D1::RoundedRect(r(-0.34f, -0.36f, 0.34f, 0.36f), unit * 0.05f, unit * 0.05f), brush, stroke_width);
        target->DrawRectangle(r(-0.19f, -0.33f, 0.18f, -0.06f), brush, stroke_width);
        target->DrawRectangle(r(-0.20f, 0.08f, 0.20f, 0.33f), brush, stroke_width);
        break;
    }
}

DashboardLayout GetDashboardLayout(float render_width, bool network_open, bool system_open, bool hide_gauges, size_t gpu_rows = 0) {
    DashboardLayout layout;
    layout.start_x = std::clamp(render_width * 0.03f, 12.0f, 16.0f);
    layout.content_w = std::max(0.0f, render_width - layout.start_x * 2.0f);
    layout.session_y = layout.start_y + layout.speed_h + layout.gap;
    layout.snapshot_y = layout.session_y + layout.session_h + layout.gap;
    layout.status_y = layout.snapshot_y + layout.snapshot_h + layout.gap;
    layout.gauges_y = layout.status_y + layout.status_h + layout.gap;
    if (hide_gauges) {
        layout.gauges_h = 0.0f;
        layout.network_y = layout.gauges_y;
    } else {
        layout.network_y = layout.gauges_y + layout.gauges_h + layout.gap;
    }
    layout.network_h = 56.0f + (network_open ? 9.0f * 51.0f + 10.0f : 0.0f);
    layout.system_y = layout.network_y + layout.network_h + layout.gap;
    layout.system_h = 56.0f + (system_open ? (12.0f + static_cast<float>(gpu_rows)) * 51.0f + 10.0f : 0.0f);
    layout.bottom = layout.system_y + layout.system_h + 20.0f;
    return layout;
}

struct NetworkTabLayout {
    float side = 16.0f;
    float content_w = 0.0f;
    float start_y = UIStyle::TITLEBAR_HEIGHT + UIStyle::TABBAR_HEIGHT + 16.0f;
    float gap = 16.0f;
    float quality_h = 84.0f;
    float metrics_y = 0.0f;
    float metrics_h = 104.0f;
    float connection_y = 0.0f;
    float connection_h = 214.0f;
    float signal_w = 116.0f;
    float signal_h = 92.0f;
    float speed_test_y = 0.0f;
    float speed_test_h = 300.0f;
    float bottom = 0.0f;
};

NetworkTabLayout GetNetworkTabLayout(float render_width) {
    NetworkTabLayout layout;
    layout.side = std::clamp(render_width * 0.035f, 16.0f, 20.0f);
    layout.content_w = std::max(0.0f, render_width - layout.side * 2.0f);
    // The source UI reserves a 120px connection visual. It must remain large
    // enough for the signal glyph and two-line badge to breathe.
    layout.signal_w = std::clamp(layout.content_w * 0.27f, 108.0f, 120.0f);
    layout.metrics_y = layout.start_y + layout.quality_h + layout.gap;
    layout.connection_y = layout.metrics_y + layout.metrics_h + layout.gap;
    layout.speed_test_y = layout.connection_y + layout.connection_h + layout.gap;
    layout.bottom = layout.speed_test_y + layout.speed_test_h + 20.0f;
    return layout;
}

D2D1_RECT_F SpeedActionBounds(const NetworkTabLayout& layout) {
    const float right = layout.side + layout.content_w - 16.f;
    return D2D1::RectF(right - 104.f, layout.speed_test_y + 12.f, right, layout.speed_test_y + 44.f);
}

D2D1_RECT_F GetNetworkAdapterRowRect(const NetworkTabLayout& layout) {
    return D2D1::RectF(
        layout.side + 16.0f,
        layout.connection_y + layout.connection_h - 50.0f,
        layout.side + layout.content_w - 16.0f,
        layout.connection_y + layout.connection_h - 16.0f
    );
}

bool ToolsExportUsesMonth(int period_index) {
    return period_index == 0 || period_index == 1;
}

const wchar_t* ToolsExportPeriodLabel(int period_index) {
    static constexpr const wchar_t* kLabels[] = {
        L"Daily", L"Weekly", L"Monthly", L"Yearly",
    };
    return kLabels[std::clamp(period_index, 0, 3)];
}

TrafficExportPeriod ToTrafficExportPeriod(int period_index) {
    switch (std::clamp(period_index, 0, 3)) {
    case 0: return TrafficExportPeriod::Daily;
    case 1: return TrafficExportPeriod::Weekly;
    case 2: return TrafficExportPeriod::Monthly;
    default: return TrafficExportPeriod::Yearly;
    }
}

std::vector<std::wstring> GetToolsSavedMonths(const TrafficHistorySnapshot& history) {
    std::vector<std::wstring> months;
    months.reserve(history.history.size());
    for (const TrafficHistoryItem& item : history.history) {
        int year = 0;
        int month = 0;
        if (item.date.size() >= 7 && ParseIsoDate(item.date.substr(0, 7), &year, &month) &&
            month >= 1 && month <= 12) {
            months.push_back(item.date.substr(0, 7));
        }
    }
    std::sort(months.begin(), months.end(), std::greater<>());
    months.erase(std::unique(months.begin(), months.end()), months.end());
    return months;
}

std::vector<int> GetToolsSavedYears(const TrafficHistorySnapshot& history) {
    std::vector<int> years = history.available_years;
    for (const TrafficHistoryItem& item : history.history) {
        int year = 0;
        int month = 0;
        if (item.date.size() >= 4 && ParseIsoDate(item.date.substr(0, 7), &year, &month) && year > 0) {
            years.push_back(year);
        }
    }
    std::sort(years.begin(), years.end(), std::greater<>());
    years.erase(std::unique(years.begin(), years.end()), years.end());
    return years;
}

std::wstring FormatToolsMonthLabel(const std::wstring& key) {
    int year = 0;
    int month = 0;
    if (ParseIsoDate(key, &year, &month) && month >= 1 && month <= 12) {
        return std::wstring(kLongMonthNames[month - 1]) + L" " + std::to_wstring(year);
    }
    return key;
}

struct ToolsTabLayout {
    float side = 16.0f;
    float content_w = 0.0f;
    float start_y = UIStyle::TITLEBAR_HEIGHT + UIStyle::TABBAR_HEIGHT + 16.0f;
    float gap = 16.0f;
    float diagnostics_y = 0.0f;
    float diagnostics_h = 112.0f;
    float updates_y = 0.0f;
    float updates_h = 134.0f;
    float export_y = 0.0f;
    float export_h = 230.0f;
    float bottom = 0.0f;
};

constexpr float kToolsCardInset = 18.0f;

D2D1_RECT_F GetToolsHeaderButtonRect(const ToolsTabLayout& layout, float card_top) {
    const float width = std::clamp(layout.content_w * 0.29f, 124.0f, 136.0f);
    const float right = layout.side + layout.content_w - kToolsCardInset;
    return D2D1::RectF(right - width, card_top + 15.0f, right, card_top + 45.0f);
}

D2D1_RECT_F GetToolsDownloadButtonRect(const ToolsTabLayout& layout) {
    return D2D1::RectF(
        layout.side + kToolsCardInset, layout.export_y + 182.0f,
        layout.side + layout.content_w - kToolsCardInset, layout.export_y + 218.0f
    );
}

ToolsTabLayout GetToolsTabLayout(
    float render_width,
    const DiagnosticsSnapshot& diagnostics,
    bool export_has_status
) {
    ToolsTabLayout layout;
    layout.side = std::clamp(render_width * 0.03f, 12.0f, 16.0f);
    layout.content_w = std::max(0.0f, render_width - layout.side * 2.0f);
    if (diagnostics.has_run) {
        size_t failed_count = 0;
        for (const DiagnosticTestResult& test : diagnostics.tests) {
            failed_count += test.status == DiagnosticStatus::Failed && !test.suggestion.empty();
        }
        layout.diagnostics_h = 60.0f + static_cast<float>(diagnostics.tests.size()) * 43.0f +
            static_cast<float>(failed_count) * 38.0f + 14.0f;
    }
    layout.diagnostics_y = layout.start_y;
    layout.updates_y = layout.diagnostics_y + layout.diagnostics_h + layout.gap;
    layout.export_y = layout.updates_y + layout.updates_h + layout.gap;
    layout.export_h += export_has_status ? 34.0f : 0.0f;
    layout.bottom = layout.export_y + layout.export_h + 20.0f;
    return layout;
}

std::wstring FormatNetworkLinkSpeed(uint64_t receive_bps, uint64_t transmit_bps) {
    const auto unit = [](uint64_t bits_per_second) {
        return bits_per_second >= 1'000'000'000ULL ? L"Gbps" : L"Mbps";
    };
    const auto value = [](uint64_t bits_per_second) {
        return bits_per_second >= 1'000'000'000ULL
            ? bits_per_second / 1'000'000'000ULL
            : bits_per_second / 1'000'000ULL;
    };

    if (receive_bps == 0 && transmit_bps == 0) {
        return L"Unavailable";
    }
    if (receive_bps == 0) {
        return std::to_wstring(value(transmit_bps)) + L" " + unit(transmit_bps);
    }
    if (transmit_bps == 0) {
        return std::to_wstring(value(receive_bps)) + L" " + unit(receive_bps);
    }
    const bool receive_is_gigabit = receive_bps >= 1'000'000'000ULL;
    const bool transmit_is_gigabit = transmit_bps >= 1'000'000'000ULL;
    if (receive_is_gigabit == transmit_is_gigabit) {
        return std::to_wstring(value(receive_bps)) + L" / " +
            std::to_wstring(value(transmit_bps)) + L" " + unit(receive_bps);
    }
    return std::to_wstring(value(receive_bps)) + L" " + unit(receive_bps) + L" / " +
        std::to_wstring(value(transmit_bps)) + L" " + unit(transmit_bps);
}

std::wstring FormatSpeedTestTimestamp(uint64_t unix_seconds) {
    if (unix_seconds == 0) {
        return L"Never";
    }

    const time_t timestamp = static_cast<time_t>(unix_seconds);
    tm local{};
    if (localtime_s(&local, &timestamp) != 0) {
        return L"Never";
    }

    const int display_hour = local.tm_hour % 12 == 0 ? 12 : local.tm_hour % 12;
    std::wostringstream stream;
    stream << (local.tm_mon + 1) << L"/" << local.tm_mday << L"/" << (local.tm_year + 1900)
           << L", " << display_hour << L":" << std::setw(2) << std::setfill(L'0') << local.tm_min
           << L":" << std::setw(2) << std::setfill(L'0') << local.tm_sec
           << (local.tm_hour < 12 ? L" AM" : L" PM");
    return stream.str();
}

struct ConnectionBadge {
    VectorIcon icon;
    std::wstring title;
    std::wstring detail;
};

ConnectionBadge GetConnectionBadge(const NetworkSnapshot& snapshot) {
    if (!snapshot.is_connected) return {VectorIcon::Offline, L"Offline", L""};
    if (snapshot.active_adapter_type == L"Wi-Fi") {
        const auto signal = snapshot.wifi_signal_percent;
        if (!signal) return {VectorIcon::Wifi, L"Wi-Fi", L"Connected"};
        const auto* quality = signal >= 80 ? L"Excellent" : signal >= 60 ? L"Good" :
                              signal >= 40 ? L"Fair" : L"Weak";
        return {VectorIcon::Wifi, quality, std::to_wstring(signal) + L"% signal"};
    }
    if (snapshot.active_adapter_type == L"Ethernet") return {VectorIcon::Ethernet, L"Ethernet", L"Connected"};
    if (snapshot.active_adapter_type == L"VPN") return {VectorIcon::Vpn, L"VPN", L"Connected"};
    return {VectorIcon::Globe, L"Connected", L""};
}

struct DashboardUsageTotals {
    uint64_t download = 0;
    uint64_t upload = 0;
};

std::wstring GetWeekStartKey(const std::wstring& date) {
    int year = 0;
    int month = 0;
    int day = 0;
    if (!ParseIsoDate(date, &year, &month, &day)) {
        return date;
    }

    tm local{};
    local.tm_year = year - 1900;
    local.tm_mon = month - 1;
    local.tm_mday = day;
    local.tm_isdst = -1;
    if (mktime(&local) == static_cast<time_t>(-1)) {
        return date;
    }
    local.tm_mday -= (local.tm_wday + 6) % 7; // Monday starts the Tauri ISO week.
    mktime(&local);
    return MakeDateKey(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
}

DashboardUsageTotals GetDashboardUsageTotals(
    int period_index,
    const TrafficHistorySnapshot& history,
    const DashboardSnapshot& dashboard
) {
    if (history.history.empty()) {
        return { dashboard.today_download_bytes, dashboard.today_upload_bytes };
    }

    const auto newest = std::max_element(
        history.history.begin(),
        history.history.end(),
        [](const TrafficHistoryItem& left, const TrafficHistoryItem& right) {
            return left.date < right.date;
        }
    );
    if (newest == history.history.end()) {
        return {};
    }

    const std::wstring newest_day = newest->date;
    const std::wstring newest_week = GetWeekStartKey(newest_day);
    const std::wstring newest_month = newest_day.size() >= 7 ? newest_day.substr(0, 7) : newest_day;

    DashboardUsageTotals totals;
    for (const auto& record : history.history) {
        bool belongs_to_period = false;
        if (period_index == 0) {
            belongs_to_period = record.date == newest_day;
        } else if (period_index == 1) {
            belongs_to_period = GetWeekStartKey(record.date) == newest_week;
        } else {
            belongs_to_period = record.date.rfind(newest_month, 0) == 0;
        }
        if (belongs_to_period) {
            totals.download += record.rx_bytes;
            totals.upload += record.tx_bytes;
        }
    }
    return totals;
}

const wchar_t* DashboardUsagePeriodLabel(int period_index) {
    switch (period_index) {
    case 1: return L"This Week";
    case 2: return L"This Month";
    default: return L"Today";
    }
}

float DashboardUsageChipWidth(int period_index) {
    return period_index == 0 ? 76.0f : 106.0f;
}

std::wstring TruncateDashboardText(const std::wstring& value, size_t maximum_length = 42) {
    if (value.empty()) {
        return L"N/A";
    }
    if (value.size() <= maximum_length) {
        return value;
    }
    return value.substr(0, maximum_length - 3) + L"...";
}

std::wstring FormatDashboardLinkSpeed(uint64_t bits_per_second) {
    if (bits_per_second >= 1'000'000'000ULL) {
        return std::to_wstring(bits_per_second / 1'000'000'000ULL) + L" Gbps";
    }
    if (bits_per_second > 0) {
        return std::to_wstring(bits_per_second / 1'000'000ULL) + L" Mbps";
    }
    return L"N/A";
}

std::wstring FormatDashboardUptime(uint64_t seconds) {
    const uint64_t days = seconds / 86400ULL;
    const uint64_t hours = (seconds % 86400ULL) / 3600ULL;
    const uint64_t minutes = (seconds % 3600ULL) / 60ULL;
    std::wstringstream stream;
    if (days > 0) {
        stream << days << L"d ";
    }
    stream << hours << L"h " << minutes << L"m";
    return stream.str();
}

float EaseInOutQuart(float progress) {
    const float t = std::clamp(progress, 0.0f, 1.0f);
    if (t < 0.5f) {
        return 8.0f * t * t * t * t;
    }
    const float inverse = -2.0f * t + 2.0f;
    return 1.0f - (inverse * inverse * inverse * inverse) / 2.0f;
}

float EaseOutCubic(float progress) {
    const float t = std::clamp(progress, 0.0f, 1.0f);
    const float inverse = 1.0f - t;
    return 1.0f - inverse * inverse * inverse;
}

bool CpuReadingAvailable(const DashboardSnapshot& sample) {
    return Telemetry::FreshCpuSample(sample.cpu_sample_available, sample.cpu_sampled_at_ms, GetTickCount64()) &&
        std::isfinite(sample.cpu_usage_percent) && sample.cpu_usage_percent >= 0.0f && sample.cpu_usage_percent <= 100.0f;
}

std::wstring FormatCpuUsage(const DashboardSnapshot& sample) {
    if (!CpuReadingAvailable(sample)) return L"--";
    std::wostringstream text;
    text << std::fixed << std::setprecision(0) << sample.cpu_usage_percent << L"%";
    return text.str();
}

std::wstring FormatSourcePercentage(double value) {
    const double rounded = std::round(value * 10.0) / 10.0;
    const bool whole_number = std::abs(rounded - std::round(rounded)) < 0.0001;
    std::wstringstream stream;
    stream << std::fixed << std::setprecision(whole_number ? 0 : 1) << rounded << L"%";
    return stream.str();
}

}  // namespace

AppRenderer::AppRenderer() {
    RefreshAnimationPreference();
    palette_ = UIStyle::GetPalette(current_theme_);
}

AppRenderer::~AppRenderer() {
    Cleanup();
}

uint64_t AppRenderer::MainGraphicsTime() const {
#ifdef WATCHMAN_RENDER_TESTING
    if (test_main_time_) return test_main_time_;
#endif
    return GetTickCount64();
}

HRESULT AppRenderer::Initialize(HWND hwnd) {
    // Even an accidental hidden-window paint/initialize request must not pull
    // dashboard D2D/DWrite/fonts into the quiet widget-first startup path.
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return S_FALSE;
    const uint64_t now = MainGraphicsTime();
    if (!main_graphics_retry_.Due(now)) return main_initialization_error_;
    HRESULT hr = S_OK;
    if (!main_resources_initialized_) {
#ifdef WATCHMAN_RENDER_TESTING
        ++test_main_initialization_attempts_;
#endif
        hr = CreateDeviceIndependentResources();
        main_resources_initialized_ = SUCCEEDED(hr);
        if (FAILED(hr)) ReleaseMainDeviceIndependentResources(); // Includes partial font/factory setup.
        WatchmanStartupDiagnostics::Record("main-graphics", SUCCEEDED(hr) ? "initialized" : "failed",
                                           static_cast<uint32_t>(hr));
    }
    if (SUCCEEDED(hr)) {
        hr = CreateDeviceResources(hwnd);
        if (FAILED(hr)) WatchmanStartupDiagnostics::Record("main-graphics", "target-failed", static_cast<uint32_t>(hr));
    }
    main_initialization_error_ = hr;
    if (FAILED(hr)) {
        ReleaseMainWindowResources();
        main_graphics_retry_.Failed(now);
    }
    return hr;
}

void AppRenderer::DrawMainGraphicsFallback(HWND hwnd) {
    // No D2D, DWrite, bundled-font or GPU dependency. A deliberately opened
    // dashboard should explain failure, not leave a featureless white HWND.
    HDC dc = GetDC(hwnd);
    if (!dc) return;
    const int saved = SaveDC(dc);
    RECT client{};
    GetClientRect(hwnd, &client);
    const bool dark = effective_theme_ == ThemeMode::Dark;
    SetDCBrushColor(dc, dark ? RGB(24, 26, 32) : RGB(245, 246, 249));
    const bool filled = FillRect(dc, &client, static_cast<HBRUSH>(GetStockObject(DC_BRUSH))) != 0;
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, dark ? RGB(240, 241, 245) : RGB(32, 34, 42));
    SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
    RECT title{24, 12, client.right - 100, 38};
    DrawTextW(dc, L"WATCHMAN", -1, &title, DT_SINGLELINE | DT_VCENTER);
    const auto bar = MainContentLayout::GetTitlebar(static_cast<float>(client.right));
    RECT minimize{static_cast<LONG>(bar.minimize_left), 8, static_cast<LONG>(bar.minimize_left + bar.action_size), 40};
    RECT close{static_cast<LONG>(bar.close_left), 8, static_cast<LONG>(bar.close_left + bar.action_size), 40};
    DrawFrameControl(dc, &minimize, DFC_CAPTION, DFCS_CAPTIONMIN);
    DrawFrameControl(dc, &close, DFC_CAPTION, DFCS_CAPTIONCLOSE);
    RECT text{24, 80, client.right - 24, 190};
    const int drawn = DrawTextW(dc,
        L"Dashboard graphics are temporarily unavailable. Watchman will retry automatically.\n\n"
        L"Monitoring and taskbar recovery run independently of this window.",
        -1, &text, DT_WORDBREAK | DT_NOPREFIX);
    wchar_t error[64]{};
    swprintf_s(error, L"Graphics error: 0x%08lX", static_cast<unsigned long>(main_initialization_error_));
    RECT detail{24, 198, client.right - 24, 226};
    DrawTextW(dc, error, -1, &detail, DT_SINGLELINE | DT_NOPREFIX);
    RECT exit{24, 240, 174, 274};
    DrawFrameControl(dc, &exit, DFC_BUTTON, DFCS_BUTTONPUSH);
    DrawTextW(dc, L"Exit Watchman", -1, &exit, DT_SINGLELINE | DT_CENTER | DT_VCENTER);
#ifdef WATCHMAN_RENDER_TESTING
    if (filled && drawn) ++test_main_fallback_paints_;
#else
    (void)filled; (void)drawn;
#endif
    if (saved) RestoreDC(dc, saved);
    ReleaseDC(hwnd, dc);
}

void AppRenderer::Cleanup() {
    widget_compositor_.reset();
    widget_composition_failed_ = false;
    limit_editor_ = {};
    ReleaseDeviceResources();
    ReleaseMainDeviceIndependentResources();
    main_initialization_error_ = S_OK;
    main_graphics_retry_.Succeeded();
}

void AppRenderer::ReleaseMainDeviceIndependentResources() {
    if (format_unit_speed_) { format_unit_speed_->Release(); format_unit_speed_ = nullptr; }
    if (format_title_) { format_title_->Release(); format_title_ = nullptr; }
    if (format_sidebar_) { format_sidebar_->Release(); format_sidebar_ = nullptr; }
    if (format_tab_) { format_tab_->Release(); format_tab_ = nullptr; }
    if (format_body_) { format_body_->Release(); format_body_ = nullptr; }
    if (format_body_bold_) { format_body_bold_->Release(); format_body_bold_ = nullptr; }
    if (format_titlebar_title_) { format_titlebar_title_->Release(); format_titlebar_title_ = nullptr; }
    if (format_titlebar_button_) { format_titlebar_button_->Release(); format_titlebar_button_ = nullptr; }
    if (format_status_) { format_status_->Release(); format_status_ = nullptr; }
    if (format_status_mono_) { format_status_mono_->Release(); format_status_mono_ = nullptr; }
    if (format_update_footer_) { format_update_footer_->Release(); format_update_footer_ = nullptr; }
    if (format_update_version_) { format_update_version_->Release(); format_update_version_ = nullptr; }
    if (format_values_) { format_values_->Release(); format_values_ = nullptr; }
    if (format_mono_) { format_mono_->Release(); format_mono_ = nullptr; }
    if (format_chart_tick_) { format_chart_tick_->Release(); format_chart_tick_ = nullptr; }
    if (format_data_label_) { format_data_label_->Release(); format_data_label_ = nullptr; }
    if (format_dashboard_label_) { format_dashboard_label_->Release(); format_dashboard_label_ = nullptr; }
    settings_cpu_help_text_.Reset();
    settings_sensor_setup_text_.Reset();
    settings_warning_details_text_.Reset();
    settings_warning_text_width_ = -1.0f;
    if (format_dashboard_note_) { format_dashboard_note_->Release(); format_dashboard_note_ = nullptr; }
    if (format_theme_choice_) { format_theme_choice_->Release(); format_theme_choice_ = nullptr; }
    for (auto& paragraph : welcome_text_) paragraph.Reset();
    welcome_text_width_ = -1;
    welcome_text_page_ = -1;
    if (format_welcome_title_) { format_welcome_title_->Release(); format_welcome_title_ = nullptr; }
    if (format_welcome_body_) { format_welcome_body_->Release(); format_welcome_body_ = nullptr; }
    if (format_welcome_button_) { format_welcome_button_->Release(); format_welcome_button_ = nullptr; }
    settings_preview_font_.Reset();
    if (format_floating_preview_) { format_floating_preview_->Release(); format_floating_preview_ = nullptr; }
    if (settings_version_layout_) { settings_version_layout_->Release(); settings_version_layout_ = nullptr; }
    settings_version_text_width_ = settings_title_text_width_ = 0;
    if (format_settings_version_) { format_settings_version_->Release(); format_settings_version_ = nullptr; }
    if (format_dashboard_value_) { format_dashboard_value_->Release(); format_dashboard_value_ = nullptr; }
    if (format_dashboard_gauge_) { format_dashboard_gauge_->Release(); format_dashboard_gauge_ = nullptr; }
    if (format_picker_title_) { format_picker_title_->Release(); format_picker_title_ = nullptr; }
    if (format_picker_subtitle_) { format_picker_subtitle_->Release(); format_picker_subtitle_ = nullptr; }
    if (format_picker_range_) { format_picker_range_->Release(); format_picker_range_ = nullptr; }
    if (format_picker_year_) { format_picker_year_->Release(); format_picker_year_ = nullptr; }
    if (format_picker_month_) { format_picker_month_->Release(); format_picker_month_ = nullptr; }
    if (format_picker_section_) { format_picker_section_->Release(); format_picker_section_ = nullptr; }
    if (format_picker_nav_) { format_picker_nav_->Release(); format_picker_nav_ = nullptr; }
    if (format_comparison_label_) { format_comparison_label_->Release(); format_comparison_label_ = nullptr; }
    if (format_comparison_detail_) { format_comparison_detail_->Release(); format_comparison_detail_ = nullptr; }
    if (format_limit_status_) { format_limit_status_->Release(); format_limit_status_ = nullptr; }
    if (format_limit_pct_) { format_limit_pct_->Release(); format_limit_pct_ = nullptr; }
    if (format_limit_input_) { format_limit_input_->Release(); format_limit_input_ = nullptr; }
    if (format_limit_button_) { format_limit_button_->Release(); format_limit_button_ = nullptr; }
    if (format_tooltip_title_) { format_tooltip_title_->Release(); format_tooltip_title_ = nullptr; }
    if (format_tooltip_body_) { format_tooltip_body_->Release(); format_tooltip_body_ = nullptr; }
    if (format_app_header_) { format_app_header_->Release(); format_app_header_ = nullptr; }
    if (format_app_subtitle_) { format_app_subtitle_->Release(); format_app_subtitle_ = nullptr; }
    if (format_app_label_) { format_app_label_->Release(); format_app_label_ = nullptr; }
    if (format_app_body_) { format_app_body_->Release(); format_app_body_ = nullptr; }
    if (format_app_body_bold_) { format_app_body_bold_->Release(); format_app_body_bold_ = nullptr; }
    if (format_app_icon_) { format_app_icon_->Release(); format_app_icon_ = nullptr; }
    if (format_app_mono_) { format_app_mono_->Release(); format_app_mono_ = nullptr; }
    if (format_app_badge_) { format_app_badge_->Release(); format_app_badge_ = nullptr; }
    if (format_app_conns_) { format_app_conns_->Release(); format_app_conns_ = nullptr; }
    if (format_network_quality_) { format_network_quality_->Release(); format_network_quality_ = nullptr; }
    if (format_network_quality_sub_) { format_network_quality_sub_->Release(); format_network_quality_sub_ = nullptr; }
    if (format_network_metric_label_) { format_network_metric_label_->Release(); format_network_metric_label_ = nullptr; }
    if (format_network_metric_value_) { format_network_metric_value_->Release(); format_network_metric_value_ = nullptr; }
    if (format_network_metric_detail_) { format_network_metric_detail_->Release(); format_network_metric_detail_ = nullptr; }
    if (format_network_row_label_) { format_network_row_label_->Release(); format_network_row_label_ = nullptr; }
    if (format_network_row_value_) { format_network_row_value_->Release(); format_network_row_value_ = nullptr; }
    if (format_network_signal_label_) { format_network_signal_label_->Release(); format_network_signal_label_ = nullptr; }
    if (format_network_speed_label_) { format_network_speed_label_->Release(); format_network_speed_label_ = nullptr; }
    if (format_network_speed_value_) { format_network_speed_value_->Release(); format_network_speed_value_ = nullptr; }
    if (format_data_period_) { format_data_period_->Release(); format_data_period_ = nullptr; }
    if (format_data_filter_) { format_data_filter_->Release(); format_data_filter_ = nullptr; }
    if (format_data_range_) { format_data_range_->Release(); format_data_range_ = nullptr; }
    if (format_widget_) { format_widget_->Release(); format_widget_ = nullptr; }
    if (format_large_speed_) { format_large_speed_->Release(); format_large_speed_ = nullptr; }
    if (format_speed_label_) { format_speed_label_->Release(); format_speed_label_ = nullptr; }
    
    bundled_fonts_.Reset();
    if (dwrite_factory_) { dwrite_factory_->Release(); dwrite_factory_ = nullptr; }
    if (d2d_factory_) { d2d_factory_->Release(); d2d_factory_ = nullptr; }
    main_resources_initialized_ = false;
}

HRESULT AppRenderer::CreateDeviceIndependentResources() {
    HRESULT hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2d_factory_);
    if (SUCCEEDED(hr)) {
        hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dwrite_factory_));
    }
    if (FAILED(hr)) {
        return hr;
    }

    hr = bundled_fonts_.Initialize(dwrite_factory_);
    if (FAILED(hr)) return hr;
    const auto create_format = [&](const wchar_t* family, DWRITE_FONT_WEIGHT weight, float size, IDWriteTextFormat** format) {
        return bundled_fonts_.CreateTextFormat(family, weight, size, format);
    };

    if (FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_NORMAL, 14.0f, &format_body_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, 13.0f, &format_body_bold_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_SEMI_BOLD, UIStyle::TEXT_SMALL, &format_status_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MONO, DWRITE_FONT_WEIGHT_MEDIUM, UIStyle::TEXT_SMALL, &format_status_mono_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_SEMI_BOLD, WatchmanUpdates::Presentation::footer_font_size, &format_update_footer_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_SEMI_BOLD, 18.0f, &format_update_version_)) ||
        FAILED(hr = create_format(UIStyle::FONT_VALUES, DWRITE_FONT_WEIGHT_EXTRA_BOLD, 18.0f, &format_values_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MONO, DWRITE_FONT_WEIGHT_MEDIUM, UIStyle::TEXT_SMALL, &format_mono_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MONO, DWRITE_FONT_WEIGHT_MEDIUM, UIStyle::TEXT_SMALL, &format_chart_tick_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, UIStyle::TEXT_SMALL, &format_data_label_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, UIStyle::TEXT_SMALL, &format_dashboard_label_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_SEMI_BOLD, UIStyle::TEXT_SMALL, &format_dashboard_note_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_SEMI_BOLD, UIStyle::TEXT_BODY, &format_theme_choice_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, WatchmanWelcome::title_font_size, &format_welcome_title_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_MEDIUM, WatchmanWelcome::description_size, &format_welcome_body_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_SEMI_BOLD, WatchmanWelcome::button_font_size, &format_welcome_button_)) ||
        FAILED(hr = create_format(UIStyle::FONT_VALUES, DWRITE_FONT_WEIGHT_EXTRA_BOLD, 22.0f, &format_dashboard_value_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, SettingsHeaderLayout::version_font_size, &format_settings_version_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_EXTRA_BOLD, 13.0f, &format_dashboard_gauge_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, 12.0f, &format_data_period_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_SEMI_BOLD, 11.0f, &format_data_filter_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_SEMI_BOLD, 12.0f, &format_data_range_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, 12.0f, &format_picker_title_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_NORMAL, 11.0f, &format_picker_subtitle_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, 11.0f, &format_picker_range_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, 13.0f, &format_picker_year_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, 11.0f, &format_picker_month_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, UIStyle::TEXT_SMALL, &format_picker_section_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_NORMAL, 16.0f, &format_picker_nav_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, UIStyle::TEXT_SMALL, &format_comparison_label_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_MEDIUM, UIStyle::TEXT_SMALL, &format_comparison_detail_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_SEMI_BOLD, 11.0f, &format_limit_status_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MONO, DWRITE_FONT_WEIGHT_BOLD, 11.0f, &format_limit_pct_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MONO, DWRITE_FONT_WEIGHT_NORMAL, 12.0f, &format_limit_input_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, UIStyle::TEXT_SMALL, &format_limit_button_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, 12.0f, &format_tooltip_title_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_NORMAL, 11.0f, &format_tooltip_body_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, 16.0f, &format_app_header_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_MEDIUM, UIStyle::TEXT_BODY, &format_app_subtitle_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, UIStyle::TEXT_SMALL, &format_app_label_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_MEDIUM, UIStyle::TEXT_SMALL, &format_app_body_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_SEMI_BOLD, UIStyle::TEXT_BODY, &format_app_body_bold_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_SEMI_BOLD, 10.0f, &format_app_icon_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MONO, DWRITE_FONT_WEIGHT_MEDIUM, UIStyle::TEXT_SMALL, &format_app_mono_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, UIStyle::TEXT_SMALL, &format_app_badge_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MONO, DWRITE_FONT_WEIGHT_SEMI_BOLD, UIStyle::TEXT_BODY, &format_app_conns_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, 16.0f, &format_network_quality_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MONO, DWRITE_FONT_WEIGHT_MEDIUM, UIStyle::TEXT_SMALL, &format_network_quality_sub_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, UIStyle::TEXT_SMALL, &format_network_metric_label_)) ||
        FAILED(hr = create_format(UIStyle::FONT_VALUES, DWRITE_FONT_WEIGHT_EXTRA_BOLD, 26.0f, &format_network_metric_value_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, UIStyle::TEXT_SMALL, &format_network_metric_detail_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, UIStyle::TEXT_SMALL, &format_network_row_label_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, 12.0f, &format_network_row_value_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, UIStyle::TEXT_SMALL, &format_network_signal_label_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_SEMI_BOLD, 11.0f, &format_network_speed_label_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MONO, DWRITE_FONT_WEIGHT_BOLD, 13.0f, &format_network_speed_value_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MONO, static_cast<DWRITE_FONT_WEIGHT>(TaskbarWidgetLayout::default_font_weight), 11.0f, &format_widget_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, 18.0f, &format_title_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, 14.0f, &format_titlebar_title_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, 11.0f, &format_titlebar_button_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, 11.0f, &format_sidebar_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, 12.0f, &format_tab_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, 36.0f, &format_large_speed_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, 14.0f, &format_unit_speed_)) ||
        FAILED(hr = create_format(UIStyle::FONT_MAIN, DWRITE_FONT_WEIGHT_BOLD, 13.0f, &format_speed_label_))) {
        return hr;
    }

#ifdef WATCHMAN_RENDER_TESTING
    // Fail after real partial allocation so retry tests exercise its cleanup.
    if (FAILED(test_main_initialization_error_)) return test_main_initialization_error_;
#endif
    // Use the same built-in family/default weight as the independent GDI window.
    // This format also supplies the welcome sample; a settings layout overrides
    // its own range, never this shared format or the welcome's default weight.
    hr = dwrite_factory_->CreateTextFormat(FloatingMonitorText::family, nullptr,
        static_cast<DWRITE_FONT_WEIGHT>(FloatingMonitorText::Value(FloatingMonitorText::default_weight)),
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
        static_cast<float>(FloatingMonitorLayout::default_font_size), L"", &format_floating_preview_);
    if (FAILED(hr)) return hr;
    format_floating_preview_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_floating_preview_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);

    if (FAILED(hr = SettingsText::ConfigureThemeChoice(format_theme_choice_))) return hr;
    if (FAILED(hr = SettingsText::ConfigureThemeChoice(format_welcome_button_))) return hr;
    format_welcome_button_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);

    format_values_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    format_values_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_values_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_data_label_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    format_data_label_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_data_label_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_dashboard_label_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    format_dashboard_label_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_dashboard_label_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_dashboard_note_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    format_dashboard_note_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_dashboard_note_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_dashboard_value_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    format_dashboard_value_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_dashboard_value_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);

    if (FAILED(hr = SettingsText::ConfigureThemeChoice(format_settings_version_)) ||
        FAILED(hr = format_settings_version_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER))) return hr;
#if defined(WATCHMAN_TASKBAR_PREVIEW) && !defined(WATCHMAN_INSTALLED_TEST)
    const std::wstring version_label = L"TEST " + WatchmanVersion::Label();
#else
    const auto& version_label = WatchmanVersion::Label();
#endif
    if (FAILED(hr = dwrite_factory_->CreateTextLayout(version_label.c_str(),
        static_cast<UINT32>(version_label.size()), format_settings_version_, 4096, 128,
        &settings_version_layout_))) return hr;
    DWRITE_TEXT_METRICS version_metrics{};
    if (FAILED(hr = settings_version_layout_->GetMetrics(&version_metrics))) return hr;
    settings_version_text_width_ = version_metrics.widthIncludingTrailingWhitespace;
    Microsoft::WRL::ComPtr<IDWriteTextLayout> settings_title_measure;
    if (FAILED(hr = dwrite_factory_->CreateTextLayout(L"Settings", 8, format_dashboard_value_,
        4096, 128, settings_title_measure.GetAddressOf()))) return hr;
    DWRITE_TEXT_METRICS title_metrics{};
    if (FAILED(hr = settings_title_measure->GetMetrics(&title_metrics))) return hr;
    settings_title_text_width_ = title_metrics.widthIncludingTrailingWhitespace;
    format_dashboard_gauge_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    format_dashboard_gauge_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_dashboard_gauge_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_status_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_status_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_update_footer_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    format_update_footer_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_update_footer_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_update_version_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_update_version_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_status_mono_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
    format_status_mono_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_status_mono_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_sidebar_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_sidebar_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_tab_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_tab_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    // Measure once, including fallback fonts, so icon and label center as one.
    for (size_t i = 0; i < std::size(MainContentLayout::tab_names); ++i) {
        const auto* name = MainContentLayout::tab_names[i];
        Microsoft::WRL::ComPtr<IDWriteTextLayout> text;
        DWRITE_TEXT_METRICS metrics{};
        if (SUCCEEDED(dwrite_factory_->CreateTextLayout(name, static_cast<UINT32>(wcslen(name)),
                format_tab_, 160, 36, &text)) && SUCCEEDED(text->GetMetrics(&metrics))) {
            tab_label_widths_[i] = metrics.width;
        }
    }
    format_titlebar_title_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_titlebar_title_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_titlebar_button_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    format_titlebar_button_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_titlebar_button_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_speed_label_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_speed_label_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_data_period_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    format_data_period_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_data_period_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_data_filter_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    format_data_filter_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_data_filter_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_data_range_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    format_data_range_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_data_range_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_chart_tick_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    format_chart_tick_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_chart_tick_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_picker_title_->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    format_picker_subtitle_->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    format_picker_range_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    format_picker_range_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_picker_range_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_picker_year_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    format_picker_year_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_picker_year_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_picker_month_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    format_picker_month_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_picker_month_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_picker_section_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_picker_nav_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    format_picker_nav_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_picker_nav_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_comparison_label_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_comparison_detail_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_limit_status_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
    format_limit_status_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_limit_status_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_limit_pct_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
    format_limit_pct_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_limit_pct_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_limit_input_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_limit_input_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_limit_button_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    format_limit_button_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_limit_button_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_tooltip_title_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_tooltip_body_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_app_header_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_app_subtitle_->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    format_app_label_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_app_body_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_app_body_bold_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_app_icon_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    format_app_icon_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_app_icon_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_app_mono_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_app_badge_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    format_app_badge_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_app_badge_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_app_conns_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    format_app_conns_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_app_conns_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_network_quality_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_network_quality_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_network_quality_sub_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_network_quality_sub_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_network_metric_label_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    format_network_metric_label_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_network_metric_label_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_network_metric_value_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    format_network_metric_value_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_network_metric_value_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_network_metric_detail_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    format_network_metric_detail_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_network_metric_detail_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_network_row_label_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_network_row_label_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_network_row_value_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
    format_network_row_value_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_network_row_value_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_network_signal_label_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    format_network_signal_label_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_network_signal_label_->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    format_network_speed_label_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_network_speed_label_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_network_speed_value_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
    format_network_speed_value_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_network_speed_value_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        IDWriteInlineObject* ellipsis = nullptr;
        if (SUCCEEDED(dwrite_factory_->CreateEllipsisTrimmingSign(format_network_speed_value_, &ellipsis))) {
            const DWRITE_TRIMMING trimming{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
            format_network_speed_value_->SetTrimming(&trimming, ellipsis);
            ellipsis->Release();
        }
    format_mono_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_large_speed_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_large_speed_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_unit_speed_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_unit_speed_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format_widget_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_widget_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    return S_OK;
}

HRESULT AppRenderer::CreateDeviceResources(HWND hwnd) {
    if (render_target_) return S_OK;
#ifdef WATCHMAN_RENDER_TESTING
    ++test_main_target_attempts_;
    if (FAILED(test_main_target_error_)) return test_main_target_error_;
#endif
    RECT rc;
    GetClientRect(hwnd, &rc);
    D2D1_SIZE_U size = D2D1::SizeU(rc.right - rc.left, rc.bottom - rc.top);

    HRESULT hr = d2d_factory_->CreateHwndRenderTarget(
        D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
        D2D1::HwndRenderTargetProperties(hwnd, size),
        &render_target_
    );

    if (SUCCEEDED(hr)) {
        UpdatePaletteBrushes();
        LoadTitlebarLogoBitmap();
    }
    return hr;
}

void AppRenderer::LoadTitlebarLogoBitmap() {
    if (!render_target_ || titlebar_logo_bitmap_) {
        return;
    }

    // Decode the same native-size artwork as Explorer. Sampling a larger
    // PNG with a bilinear filter loses the fine pulse and its green dot.
    const auto icon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr),
        MAKEINTRESOURCEW(IDI_WATCHMAN_APP), IMAGE_ICON, 28, 28, LR_DEFAULTCOLOR));
    if (!icon) return;
    Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
    Microsoft::WRL::ComPtr<IWICBitmap> source;
    Microsoft::WRL::ComPtr<IWICBitmapSource> pixels;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(factory->CreateBitmapFromHICON(icon, &source)) &&
        SUCCEEDED(WICConvertBitmapSource(GUID_WICPixelFormat32bppPBGRA, source.Get(), &pixels))) {
        render_target_->CreateBitmapFromWicBitmap(pixels.Get(), nullptr, &titlebar_logo_bitmap_);
    }
    DestroyIcon(icon);
}

void AppRenderer::ReleaseMainWindowResources() {
    speed_labels_ = {};
    if (titlebar_logo_bitmap_) { titlebar_logo_bitmap_->Release(); titlebar_logo_bitmap_ = nullptr; }
    if (app_gradient_brush_) { app_gradient_brush_->Release(); app_gradient_brush_ = nullptr; }
    if (app_gradient_stops_) { app_gradient_stops_->Release(); app_gradient_stops_ = nullptr; }
    if (app_pink_glow_brush_) { app_pink_glow_brush_->Release(); app_pink_glow_brush_ = nullptr; }
    if (app_yellow_glow_brush_) { app_yellow_glow_brush_->Release(); app_yellow_glow_brush_ = nullptr; }
    if (app_peach_glow_brush_) { app_peach_glow_brush_->Release(); app_peach_glow_brush_ = nullptr; }
    if (app_pink_glow_stops_) { app_pink_glow_stops_->Release(); app_pink_glow_stops_ = nullptr; }
    if (app_yellow_glow_stops_) { app_yellow_glow_stops_->Release(); app_yellow_glow_stops_ = nullptr; }
    if (app_peach_glow_stops_) { app_peach_glow_stops_->Release(); app_peach_glow_stops_ = nullptr; }
    if (brush_background_) { brush_background_->Release(); brush_background_ = nullptr; }
    if (brush_sidebar_bg_) { brush_sidebar_bg_->Release(); brush_sidebar_bg_ = nullptr; }
    if (brush_card_bg_) { brush_card_bg_->Release(); brush_card_bg_ = nullptr; }
        if (brush_session_card_) { brush_session_card_->Release(); brush_session_card_ = nullptr; }
        if (brush_snapshot_card_) { brush_snapshot_card_->Release(); brush_snapshot_card_ = nullptr; }
    if (brush_card_border_) { brush_card_border_->Release(); brush_card_border_ = nullptr; }
    if (brush_text_primary_) { brush_text_primary_->Release(); brush_text_primary_ = nullptr; }
    if (brush_text_secondary_) { brush_text_secondary_->Release(); brush_text_secondary_ = nullptr; }
    if (brush_accent_dl_) { brush_accent_dl_->Release(); brush_accent_dl_ = nullptr; }
    if (brush_accent_ul_) { brush_accent_ul_->Release(); brush_accent_ul_ = nullptr; }
    if (brush_accent_sys_) { brush_accent_sys_->Release(); brush_accent_sys_ = nullptr; }
    if (brush_hover_) { brush_hover_->Release(); brush_hover_ = nullptr; }
    if (brush_active_) { brush_active_->Release(); brush_active_ = nullptr; }
    if (brush_popup_bg_) { brush_popup_bg_->Release(); brush_popup_bg_ = nullptr; }
    if (brush_popup_shadow_) { brush_popup_shadow_->Release(); brush_popup_shadow_ = nullptr; }
    if (brush_picker_month_bg_) { brush_picker_month_bg_->Release(); brush_picker_month_bg_ = nullptr; }
    if (brush_picker_month_border_) { brush_picker_month_border_->Release(); brush_picker_month_border_ = nullptr; }
    if (brush_tooltip_bg_) { brush_tooltip_bg_->Release(); brush_tooltip_bg_ = nullptr; }
    if (brush_tooltip_border_) { brush_tooltip_border_->Release(); brush_tooltip_border_ = nullptr; }
    if (brush_tooltip_text_) { brush_tooltip_text_->Release(); brush_tooltip_text_ = nullptr; }
    if (brush_success_) { brush_success_->Release(); brush_success_ = nullptr; }
    if (brush_data_muted_) { brush_data_muted_->Release(); brush_data_muted_ = nullptr; }
    if (brush_limit_normal_) { brush_limit_normal_->Release(); brush_limit_normal_ = nullptr; }
    if (brush_limit_warning_) { brush_limit_warning_->Release(); brush_limit_warning_ = nullptr; }
    if (brush_limit_danger_) { brush_limit_danger_->Release(); brush_limit_danger_ = nullptr; }
    if (brush_limit_track_) { brush_limit_track_->Release(); brush_limit_track_ = nullptr; }
    if (brush_active_text_) { brush_active_text_->Release(); brush_active_text_ = nullptr; }
    if (brush_action_bg_) { brush_action_bg_->Release(); brush_action_bg_ = nullptr; }
    if (brush_chart_download_) { brush_chart_download_->Release(); brush_chart_download_ = nullptr; }
    if (brush_chart_upload_) { brush_chart_upload_->Release(); brush_chart_upload_ = nullptr; }
    if (brush_chart_grid_) { brush_chart_grid_->Release(); brush_chart_grid_ = nullptr; }
    if (brush_chart_tick_) { brush_chart_tick_->Release(); brush_chart_tick_ = nullptr; }
    if (render_target_) { render_target_->Release(); render_target_ = nullptr; }
}

void AppRenderer::ReleaseDeviceResources() {
    ReleaseMainWindowResources();
    if (widget_render_target_) { widget_render_target_->Release(); widget_render_target_ = nullptr; }
}

void AppRenderer::UpdatePaletteBrushes() {
    // Unit runs reference the secondary text brush of this render target.
    speed_labels_ = {};
    if (!render_target_) return;

    if (brush_background_) brush_background_->Release();
    if (brush_sidebar_bg_) brush_sidebar_bg_->Release();
    if (brush_card_bg_) brush_card_bg_->Release();
        if (brush_session_card_) { brush_session_card_->Release(); brush_session_card_ = nullptr; }
        if (brush_snapshot_card_) { brush_snapshot_card_->Release(); brush_snapshot_card_ = nullptr; }
    if (brush_card_border_) brush_card_border_->Release();
    if (brush_text_primary_) brush_text_primary_->Release();
    if (brush_text_secondary_) brush_text_secondary_->Release();
    if (brush_accent_dl_) brush_accent_dl_->Release();
    if (brush_accent_ul_) brush_accent_ul_->Release();
    if (brush_accent_sys_) brush_accent_sys_->Release();
    if (brush_hover_) brush_hover_->Release();
    if (brush_active_) brush_active_->Release();
    if (brush_popup_bg_) brush_popup_bg_->Release();
    if (brush_popup_shadow_) brush_popup_shadow_->Release();
    if (brush_picker_month_bg_) brush_picker_month_bg_->Release();
    if (brush_picker_month_border_) brush_picker_month_border_->Release();
    if (brush_tooltip_bg_) brush_tooltip_bg_->Release();
    if (brush_tooltip_border_) brush_tooltip_border_->Release();
    if (brush_tooltip_text_) brush_tooltip_text_->Release();
    if (brush_success_) brush_success_->Release();
    if (brush_data_muted_) brush_data_muted_->Release();
    if (brush_limit_normal_) brush_limit_normal_->Release();
    if (brush_limit_warning_) brush_limit_warning_->Release();
    if (brush_limit_danger_) brush_limit_danger_->Release();
    if (brush_limit_track_) brush_limit_track_->Release();
    if (brush_active_text_) brush_active_text_->Release();
    if (brush_action_bg_) brush_action_bg_->Release();
    if (brush_chart_download_) brush_chart_download_->Release();
    if (brush_chart_upload_) brush_chart_upload_->Release();
    if (brush_chart_grid_) brush_chart_grid_->Release();
    if (brush_chart_tick_) brush_chart_tick_->Release();
    if (app_gradient_brush_) { app_gradient_brush_->Release(); app_gradient_brush_ = nullptr; }
    if (app_gradient_stops_) { app_gradient_stops_->Release(); app_gradient_stops_ = nullptr; }
    if (app_pink_glow_brush_) { app_pink_glow_brush_->Release(); app_pink_glow_brush_ = nullptr; }
    if (app_yellow_glow_brush_) { app_yellow_glow_brush_->Release(); app_yellow_glow_brush_ = nullptr; }
    if (app_peach_glow_brush_) { app_peach_glow_brush_->Release(); app_peach_glow_brush_ = nullptr; }
    if (app_pink_glow_stops_) { app_pink_glow_stops_->Release(); app_pink_glow_stops_ = nullptr; }
    if (app_yellow_glow_stops_) { app_yellow_glow_stops_->Release(); app_yellow_glow_stops_ = nullptr; }
    if (app_peach_glow_stops_) { app_peach_glow_stops_->Release(); app_peach_glow_stops_ = nullptr; }

    render_target_->CreateSolidColorBrush(palette_.Background, &brush_background_);
    render_target_->CreateSolidColorBrush(palette_.SidebarBackground, &brush_sidebar_bg_);
    render_target_->CreateSolidColorBrush(palette_.CardBackground, &brush_card_bg_);
    render_target_->CreateSolidColorBrush(palette_.CardBorder, &brush_card_border_);
    render_target_->CreateSolidColorBrush(palette_.TextPrimary, &brush_text_primary_);
    render_target_->CreateSolidColorBrush(palette_.TextSecondary, &brush_text_secondary_);
    render_target_->CreateSolidColorBrush(palette_.AccentDownload, &brush_accent_dl_);
    render_target_->CreateSolidColorBrush(palette_.AccentUpload, &brush_accent_ul_);
    render_target_->CreateSolidColorBrush(palette_.AccentSystem, &brush_accent_sys_);
    render_target_->CreateSolidColorBrush(palette_.ControlHover, &brush_hover_);
    render_target_->CreateSolidColorBrush(palette_.ControlActive, &brush_active_);
    render_target_->CreateSolidColorBrush(palette_.ActionBackground, &brush_action_bg_);
    const bool light_theme = effective_theme_ == ThemeMode::Light;
    render_target_->CreateSolidColorBrush(
        light_theme ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f) : D2D1::ColorF(0x18 / 255.0f, 0x18 / 255.0f, 0x18 / 255.0f, 1.0f),
        &brush_popup_bg_
    );
    render_target_->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.18f), &brush_popup_shadow_);
    render_target_->CreateSolidColorBrush(
        light_theme ? D2D1::ColorF(0.067f, 0.094f, 0.153f, 0.03f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.06f),
        &brush_picker_month_bg_
    );
    render_target_->CreateSolidColorBrush(
        light_theme ? D2D1::ColorF(0.067f, 0.094f, 0.153f, 0.08f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f),
        &brush_picker_month_border_
    );
    render_target_->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.80f), &brush_tooltip_bg_);
    render_target_->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.10f), &brush_tooltip_border_);
    render_target_->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), &brush_tooltip_text_);
    render_target_->CreateSolidColorBrush(D2D1::ColorF(0.063f, 0.725f, 0.506f, 1.0f), &brush_success_);
    render_target_->CreateSolidColorBrush(
        light_theme ? D2D1::ColorF(0.20f, 0.20f, 0.20f, 1.0f) : palette_.TextSecondary,
        &brush_data_muted_
    );
    render_target_->CreateSolidColorBrush(D2D1::ColorF(0.231f, 0.510f, 0.965f, 1.0f), &brush_limit_normal_);
    render_target_->CreateSolidColorBrush(D2D1::ColorF(0.961f, 0.620f, 0.043f, 1.0f), &brush_limit_warning_);
    render_target_->CreateSolidColorBrush(D2D1::ColorF(0.937f, 0.267f, 0.267f, 1.0f), &brush_limit_danger_);
    render_target_->CreateSolidColorBrush(
        light_theme ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.10f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.12f),
        &brush_limit_track_
    );
    render_target_->CreateSolidColorBrush(
        light_theme ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f) : D2D1::ColorF(0.02f, 0.02f, 0.03f, 1.0f),
        &brush_active_text_
    );
    const auto history_colors = UIStyle::GetHistoryPalette(effective_theme_);
    render_target_->CreateSolidColorBrush(history_colors.Download, &brush_chart_download_);
    render_target_->CreateSolidColorBrush(history_colors.Upload, &brush_chart_upload_);
    render_target_->CreateSolidColorBrush(history_colors.Grid, &brush_chart_grid_);
    render_target_->CreateSolidColorBrush(history_colors.Tick, &brush_chart_tick_);

    // Share the original gradient positions and stop tables. On black use
    // lower-opacity peach and mint light, leaving the center nearly black.
    {
        const D2D1_COLOR_F night[] = { D2D1::ColorF(0xF4A690), D2D1::ColorF(0x50CFA8), D2D1::ColorF(0x000000) };
        const auto& reference = LightThemeReference::GetPalette();
        const auto color = [](const LightThemeReference::Color& value) {
            return D2D1::ColorF(value.red / 255.0f, value.green / 255.0f,
                               value.blue / 255.0f, static_cast<float>(value.alpha));
        };
        ID2D1GradientStopCollection** collections[] = {
            &app_pink_glow_stops_, &app_yellow_glow_stops_, &app_peach_glow_stops_ };
        ID2D1RadialGradientBrush** brushes[] = {
            &app_pink_glow_brush_, &app_yellow_glow_brush_, &app_peach_glow_brush_ };
        for (size_t i = 0; i < reference.layers.size(); ++i) {
            if (!light_theme && i == 2) break;
            const auto& layer = reference.layers[i];
            std::array<D2D1_GRADIENT_STOP, LightThemeReference::stop_count> stops{};
            for (size_t j = 0; j < stops.size(); ++j) {
                stops[j] = { static_cast<float>(layer.stops[j].position), light_theme ? color(layer.source_color) : night[i] };
                stops[j].color.a = static_cast<float>(layer.stops[j].alpha) * (light_theme ? 1.f : .32f);
            }
            if (SUCCEEDED(render_target_->CreateGradientStopCollection(stops.data(),
                    static_cast<UINT32>(stops.size()), D2D1_GAMMA_2_2,
                    D2D1_EXTEND_MODE_CLAMP, collections[i]))) {
                render_target_->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties(
                    D2D1::Point2F(), D2D1::Point2F(), 1.0f, 1.0f), *collections[i], brushes[i]);
            }
        }
        if (!light_theme) return;
        const auto create_warm_card = [&](const LightThemeReference::CardGradient& card,
                                           ID2D1LinearGradientBrush** brush) {
            const D2D1_GRADIENT_STOP stops[] = { {0.0f, color(card.start)}, {1.0f, color(card.end)} };
            ID2D1GradientStopCollection* collection = nullptr;
            if (SUCCEEDED(render_target_->CreateGradientStopCollection(stops, ARRAYSIZE(stops),
                    D2D1_GAMMA_2_2, D2D1_EXTEND_MODE_CLAMP, &collection))) {
                render_target_->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(
                    D2D1::Point2F(), D2D1::Point2F(1.0f, 1.0f)), collection, brush);
                collection->Release();
            }
        };
        create_warm_card(reference.session_card, &brush_session_card_);
        create_warm_card(reference.snapshot_card, &brush_snapshot_card_);
    }
}

void AppRenderer::DrawAppBackground(D2D1_SIZE_F rt_size, float radius) {
    const D2D1_RECT_F full_rect = D2D1::RectF(0.0f, 0.0f, rt_size.width, rt_size.height);
    const auto fill = [&](ID2D1Brush* brush) {
        if (radius > 0) render_target_->FillRoundedRectangle(D2D1::RoundedRect(full_rect, radius, radius), brush);
        else render_target_->FillRectangle(full_rect, brush);
    };
    fill(brush_background_);

    if (app_pink_glow_brush_ && app_yellow_glow_brush_) {
        const auto& layers = LightThemeReference::GetPalette().layers;
        ID2D1RadialGradientBrush* brushes[] = {
            app_pink_glow_brush_, app_yellow_glow_brush_, app_peach_glow_brush_ };
        for (size_t i = 0; i < layers.size(); ++i) {
            if (!brushes[i]) continue;
            const auto center = layers[i].CenterForCanvas(rt_size.width, rt_size.height);
            brushes[i]->SetCenter(D2D1::Point2F(static_cast<float>(center.x), static_cast<float>(center.y)));
            brushes[i]->SetRadiusX(static_cast<float>(layers[i].support_radius));
            brushes[i]->SetRadiusY(static_cast<float>(layers[i].support_radius));
            fill(brushes[i]);
        }
        return;
    }

    if (effective_theme_ == ThemeMode::Light && app_gradient_brush_) {
        app_gradient_brush_->SetStartPoint(D2D1::Point2F(0.0f, 0.0f));
        app_gradient_brush_->SetEndPoint(D2D1::Point2F(rt_size.width, rt_size.height));
        fill(app_gradient_brush_);
        return;
    }
}

void AppRenderer::SetTheme(ThemeMode mode) {
    current_theme_ = UIStyle::NormalizeTheme(static_cast<int>(mode));
    effective_theme_ = UIStyle::ResolveTheme(current_theme_, ReadWindowsLightTaskbarTheme());
    palette_ = UIStyle::GetPalette(effective_theme_);
    UpdatePaletteBrushes();
}

void AppRenderer::Resize(UINT width, UINT height) {
    render_size_ = D2D1::SizeF(static_cast<float>(width), static_cast<float>(height));
    if (render_target_) {
        render_target_->Resize(D2D1::SizeU(width, height));
    }
    ClampContentScroll(active_tab_);
}

float AppRenderer::ContentViewportTop() const {
    return UIStyle::TITLEBAR_HEIGHT + UIStyle::TABBAR_HEIGHT;
}

float AppRenderer::ContentViewportBottom() const {
    return std::max(ContentViewportTop(), render_size_.height - UIStyle::STATUSBAR_HEIGHT);
}

float AppRenderer::CurrentContentScroll() const {
    return content_scroll_offsets_[static_cast<int>(active_tab_)];
}

float AppRenderer::ContentScrollMax(ActiveTab tab) const {
    const float content_bottom = content_bottoms_[static_cast<int>(tab)];
    return std::max(0.0f, content_bottom - ContentViewportBottom());
}

void AppRenderer::ClampContentScroll(ActiveTab tab) {
    const int index = static_cast<int>(tab);
    content_scroll_offsets_[index] = std::clamp(
        content_scroll_offsets_[index],
        0.0f,
        ContentScrollMax(tab)
    );
}

void AppRenderer::ReportContentBottom(float bottom) {
    const int index = static_cast<int>(active_tab_);
    content_bottoms_[index] = std::max(content_bottoms_[index], bottom);
}

void AppRenderer::SetUpdateResult(const WatchmanUpdates::Result& result) {
    const auto previous = update_notice_.Key();
    update_notice_.Apply(result);
    update_action_status_.clear();
    if (update_notice_.Key() != previous) {
        update_download_error_.clear();
        update_focus_ = 1;
    }
    if (!update_notice_.Available()) update_prompt_open_ = update_prompt_requested_ = false;
}

void AppRenderer::RememberUpdateMarker(const wchar_t* name) {
#ifndef WATCHMAN_RENDER_TESTING
    Watchman::ScopedHKey key;
    const LONG opened = RegCreateKeyExW(HKEY_CURRENT_USER, WatchmanUpdates::preference_path, 0, nullptr,
        REG_OPTION_NON_VOLATILE, KEY_QUERY_VALUE | KEY_SET_VALUE, nullptr, key.Put(), nullptr);
    if (opened != ERROR_SUCCESS || WatchmanUpdates::WriteMarker(key.Get(), name, update_notice_.Key()) != ERROR_SUCCESS)
        OutputDebugStringW(L"Watchman: could not remember an update notice; the in-memory marker remains active.\n");
#else
    (void)name; // Owned-window CTests must not write real update preferences.
#endif
}

void AppRenderer::MarkUpdateNotified() {
    update_notice_.Notified();
    RememberUpdateMarker(WatchmanUpdates::notified_value);
}

void AppRenderer::DismissUpdatePrompt() {
    update_prompt_open_ = update_prompt_requested_ = false;
    update_notice_.Dismissed();
    RememberUpdateMarker(WatchmanUpdates::dismissed_value);
}

void AppRenderer::OfferUpdatePrompt(bool interactive, bool force) {
    if (force) update_prompt_requested_ = true;
    if (!interactive || update_prompt_open_ || !update_notice_.Available() ||
        welcome_tour_.IsOpen() || settings_open_ || speed_consent_open_ || speed_details_open_ ||
        limit_editor_.active) return;
    if (!update_prompt_requested_ && !update_notice_.MayPrompt()) return;
    update_prompt_open_ = true;
    update_prompt_requested_ = false;
    update_focus_ = 1;
    ResetDataChartTooltip();
}

void AppRenderer::OpenUpdateDownload(HWND hwnd) {
    if (!update_notice_.Available()) return;
#ifdef WATCHMAN_INSTALLED_TEST
    // Only the installed package ships the pinned release verifier.
    update_download_error_.clear();
    CheckForUpdate(hwnd);
#else
    const auto url = update_notice_.Available()->Url();
    if (url.empty()) return;
    const auto result = reinterpret_cast<INT_PTR>(ShellExecuteW(hwnd, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
    if (result > 32) {
        update_action_status_ = L"Release page opened. Download and install manually.";
        DismissUpdatePrompt(); // Not an installation-success claim; footer stays.
    } else {
        update_download_error_ = L"Couldn't open your browser. Visit github.com/rayhan138/Watchman/releases to download the update.";
        update_action_status_ = L"Couldn't open the release page in your browser.";
        OfferUpdatePrompt(true, true);
    }
#endif
}

bool AppRenderer::HandleUpdatePromptKeyDown(HWND hwnd, WPARAM key, bool shift) {
    if (!update_prompt_open_) return false;
    if (key == VK_ESCAPE) DismissUpdatePrompt();
    else if (key == VK_TAB) update_focus_ = (update_focus_ + (shift ? 2 : 1)) % 3;
    else if (key == VK_RETURN || key == VK_SPACE) {
        if (update_focus_ == 1) OpenUpdateDownload(hwnd); else DismissUpdatePrompt();
    }
    return true; // Never edit/navigate the page behind a modal notice.
}

void AppRenderer::DrawUpdatePrompt(D2D1_SIZE_F size) {
    using namespace WatchmanUpdates::Presentation;
    if (!update_notice_.Available()) return;
    const auto l = GetLayout(size.width, size.height);
    const auto rect = [](Rect r) { return D2D1::RectF(r.left, r.top, r.right, r.bottom); };
    ID2D1SolidColorBrush* scrim = nullptr;
    if (SUCCEEDED(render_target_->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 0.58f), &scrim))) {
        render_target_->FillRectangle(D2D1::RectF(0, 0, size.width, size.height), scrim);
        scrim->Release();
    }
    ID2D1SolidColorBrush* surface = nullptr;
    auto color = palette_.CardBackground;
    color.a = 1;
    if (SUCCEEDED(render_target_->CreateSolidColorBrush(color, &surface))) {
        render_target_->FillRoundedRectangle(D2D1::RoundedRect(rect(l.card), 22, 22), surface);
        surface->Release();
    }
    render_target_->DrawRoundedRectangle(D2D1::RoundedRect(rect(l.card), 22, 22), brush_accent_dl_, 1);
    render_target_->FillRoundedRectangle(D2D1::RoundedRect(rect(l.icon), 17, 17), brush_action_bg_);
    DrawVectorIcon(render_target_, VectorIcon::Download,
        D2D1::RectF(l.icon.left + 17, l.icon.top + 17, l.icon.right - 17, l.icon.bottom - 17), brush_tooltip_text_, 2.5f);
    const auto text = [&](const std::wstring& value, IDWriteTextFormat* format, Rect area, ID2D1Brush* brush) {
        render_target_->DrawText(value.c_str(), static_cast<UINT32>(value.size()), format, rect(area), brush,
            D2D1_DRAW_TEXT_OPTIONS_CLIP);
    };
    text(L"WATCHMAN  /  NEW RELEASE", format_dashboard_label_, l.eyebrow, brush_accent_dl_);
    text(L"Update available", format_welcome_title_, l.title, brush_text_primary_);
    text(L"Version " + WatchmanUpdates::VersionText(update_notice_.Available()->version), format_update_version_, l.version, brush_text_primary_);
    text(L"Installed: " + WatchmanVersion::Label(), format_dashboard_note_, l.installed, brush_text_secondary_);
    SettingsText::Paragraph body;
    if (SUCCEEDED(SettingsText::CreateParagraph(dwrite_factory_, format_body_,
            update_download_error_.empty() ? body_text : update_download_error_.c_str(), l.body.right - l.body.left, body))) {
        render_target_->PushAxisAlignedClip(rect(l.body), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        render_target_->DrawTextLayout(D2D1::Point2F(l.body.left, l.body.top), body.layout.Get(), brush_text_secondary_);
        render_target_->PopAxisAlignedClip();
    }
    const auto button = [&](Rect area, const wchar_t* label, int focus, bool primary) {
        const auto round = D2D1::RoundedRect(rect(area), 10, 10);
        render_target_->FillRoundedRectangle(round, primary ? brush_action_bg_ :
            (Contains(area, static_cast<float>(mouse_x_), static_cast<float>(mouse_y_)) ? brush_hover_ : brush_popup_bg_));
        render_target_->DrawRoundedRectangle(round, update_focus_ == focus ? brush_accent_dl_ : brush_card_border_,
            update_focus_ == focus ? 2.0f : 1.0f);
        text(label, format_limit_button_, area, primary ? brush_tooltip_text_ : brush_text_primary_);
    };
    button(l.download, L"Download now", 1, true);
    button(l.later, L"Not now", 2, false);
    if (Contains(l.close, static_cast<float>(mouse_x_), static_cast<float>(mouse_y_)) || update_focus_ == 0)
        render_target_->DrawRoundedRectangle(D2D1::RoundedRect(rect(l.close), 10, 10), brush_accent_dl_, 1.5f);
    const float cx = (l.close.left + l.close.right) / 2, cy = (l.close.top + l.close.bottom) / 2;
    render_target_->DrawLine(D2D1::Point2F(cx - 6, cy - 6), D2D1::Point2F(cx + 6, cy + 6), brush_text_secondary_, 2);
    render_target_->DrawLine(D2D1::Point2F(cx + 6, cy - 6), D2D1::Point2F(cx - 6, cy + 6), brush_text_secondary_, 2);
    text(L"Keep monitoring. Update when you're ready.", format_dashboard_note_, l.note, brush_text_secondary_);
}

void AppRenderer::OfferWelcomeTour(bool interactive) {
    if (update_prompt_open_ || settings_open_ || speed_consent_open_ || speed_details_open_) return;
    if (welcome_tour_.Offer(interactive)) {
        welcome_scroll_ = welcome_scroll_max_ = 0;
        welcome_keyboard_focus_ = false;
        welcome_started_ms_ = 0;
        ResetDataChartTooltip();
    }
}

void AppRenderer::OpenWelcomeTour() {
    if (update_prompt_open_ || speed_consent_open_ || speed_details_open_) return;
    // Replay does not apply or discard an unsaved Settings draft.
    wheel_scroll_.Stop();
    CommitVisibleSettingsEditors();
    limit_editor_ = {};
    welcome_tour_.Open();
    welcome_scroll_ = welcome_scroll_max_ = 0;
    welcome_keyboard_focus_ = false;
    welcome_started_ms_ = 0;
    ResetDataChartTooltip();
}

void AppRenderer::ActivateWelcomeControl(WatchmanWelcome::Control control) {
    const int previous_page = welcome_tour_.PageIndex();
    if (welcome_tour_.Activate(control)) {
#ifndef WATCHMAN_RENDER_TESTING
        Watchman::ScopedHKey key;
        const LONG opened = RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Watchman", 0, nullptr,
            REG_OPTION_NON_VOLATILE, KEY_QUERY_VALUE | KEY_SET_VALUE, nullptr, key.Put(), nullptr);
        if (opened != ERROR_SUCCESS ||
            WatchmanWelcome::WriteSeenVersion(key.Get(), welcome_tour_.SeenVersion()) != ERROR_SUCCESS) {
            // No blocking error dialog in a quick introduction. The in-memory
            // marker still prevents another automatic offer this session.
            OutputDebugStringW(L"Watchman: could not remember completion of the welcome tour.\n");
        }
#endif
    }
    if (previous_page != welcome_tour_.PageIndex() || !welcome_tour_.IsOpen()) {
        welcome_started_ms_ = 0;
        welcome_scroll_ = welcome_scroll_max_ = 0;
    }
}

bool AppRenderer::HandleWelcomeTourKeyDown(WPARAM key, bool shift) {
    if (!welcome_tour_.IsOpen()) return false;
    welcome_keyboard_focus_ = true;
    switch (key) {
    case VK_ESCAPE: ActivateWelcomeControl(WatchmanWelcome::Control::Skip); break;
    case VK_TAB: welcome_tour_.MoveFocus(shift); break;
    case VK_RETURN:
    case VK_SPACE: ActivateWelcomeControl(welcome_tour_.Focused()); break;
    case VK_LEFT: ActivateWelcomeControl(WatchmanWelcome::Control::Back); break;
    case VK_RIGHT: ActivateWelcomeControl(WatchmanWelcome::Control::Next); break;
    case VK_UP:
    case VK_PRIOR: welcome_scroll_ = std::max(0.0f, welcome_scroll_ - 48.0f); break;
    case VK_DOWN:
    case VK_NEXT: welcome_scroll_ = std::min(welcome_scroll_max_, welcome_scroll_ + 48.0f); break;
    default: break;
    }
    return true; // Never pass tour keys through to the page behind it.
}

void AppRenderer::OnMouseWheel(short delta, bool foreground) {
    if (MainGraphicsUnavailable()) return;
    if (update_prompt_open_) return;
    if (welcome_tour_.IsOpen()) {
        welcome_scroll_ = std::clamp(welcome_scroll_ - static_cast<float>(delta) / WHEEL_DELTA * 48.0f,
            0.0f, welcome_scroll_max_);
        return;
    }
    ResetDataChartTooltip();
    if (delta == 0) {
        return;
    }
    if (speed_consent_open_ || speed_details_open_) {
        speed_details_scroll_ = std::clamp(speed_details_scroll_ -
            static_cast<float>(delta) / WHEEL_DELTA * 48.0f, 0.0f, speed_details_scroll_max_);
        return;
    }

    const uint64_t now = MainGraphicsTime();
    // Fractional wheel input is already continuous. Large jumps also apply
    // immediately, avoiding a long sweep across several screens at once.
    const bool animate = foreground && animate_navigation_ && delta % WHEEL_DELTA == 0 &&
        std::abs(static_cast<int>(delta)) <= 3 * WHEEL_DELTA;
    if (settings_open_) {
        if (settings_scroll_grab_ < 0) {
            settings_scroll_offset_ = wheel_scroll_.ScrollBy(settings_scroll_offset_,
                -static_cast<float>(delta) / WHEEL_DELTA * 52, settings_scroll_max_, now, animate);
        }
        return;
    }

    reveal_speed_test_ = false; // Explicit navigation always wins over following results.
    float& offset = content_scroll_offsets_[static_cast<int>(active_tab_)];
    offset = wheel_scroll_.ScrollBy(offset, -static_cast<float>(delta) / WHEEL_DELTA * 64,
        ContentScrollMax(active_tab_), now, animate);

}

void AppRenderer::CommitDataLimit() {
    auto& edit = limit_editor_;
    if (!edit.active) return;
    if (edit.text == LimitInGiB(data_limit_bytes_)) { edit = {}; return; }
    wchar_t* end = nullptr;
    const double value = std::wcstod(edit.text.c_str(), &end);
    const double bytes = value * (1024. * 1024. * 1024.);
    if (end == edit.text.c_str() || !end || *end || !std::isfinite(bytes) ||
        bytes < 0 || bytes >= std::ldexp(1., 64) || (value > 0 && bytes < 1)) {
        edit.error = L"Enter GiB or 0 to remove";
        return;
    }
    const auto previous = data_limit_bytes_;
    data_limit_bytes_ = static_cast<uint64_t>(bytes);
    if (!SaveSettings()) {
        data_limit_bytes_ = previous;
        edit.error = L"Save failed. Try again.";
        return;
    }
    edit = {};
}

bool AppRenderer::EditDataLimit(wchar_t ch) {
    auto& edit = limit_editor_;
    const bool decimal = ch == L'.' || ch == L',';
    const bool erase = ch == L'\b' || ch == 127;
    if (!decimal && !erase && !(ch >= L'0' && ch <= L'9')) return true;
    edit.error = nullptr;
    if (edit.selected) {
        edit.text.clear();
        edit.caret = 0;
        edit.selected = false;
    }
    if (erase) {
        if (ch == L'\b' && edit.caret) edit.text.erase(--edit.caret, 1);
        if (ch == 127 && edit.caret < edit.text.size()) edit.text.erase(edit.caret, 1);
    } else if (edit.text.size() < 16 && (!decimal || edit.text.find(L'.') == std::wstring::npos)) {
        edit.text.insert(edit.caret++, 1, decimal ? L'.' : ch);
    }
    return true;
}

bool AppRenderer::HandleSettingsNumericKeyDown(WPARAM key) {
    if (speed_consent_open_ || speed_details_open_) {
        switch (key) {
        case VK_ESCAPE: speed_consent_open_ = false; speed_details_open_ = false; break;
        case VK_UP:
        case VK_PRIOR: speed_details_scroll_ = std::max(0.0f, speed_details_scroll_ - 48.0f); break;
        case VK_DOWN:
        case VK_NEXT: speed_details_scroll_ = std::min(speed_details_scroll_max_, speed_details_scroll_ + 48.0f); break;
        case VK_HOME: speed_details_scroll_ = 0.0f; break;
        case VK_END: speed_details_scroll_ = speed_details_scroll_max_; break;
        default: break;
        }
        // Enter never starts a data-intensive test without a deliberate consent click.
        return true;
    }
    if (!settings_open_) {
        if (active_tab_ == ActiveTab::Data && limit_editor_.active && !data_picker_open_) {
            auto& e = limit_editor_;
            if (key == VK_ESCAPE) { e = {}; return true; }
            if (key == VK_RETURN || key == VK_TAB) { CommitDataLimit(); return true; }
            if (key == VK_DELETE) return EditDataLimit(127);
            if (key == 'A' && (GetKeyState(VK_CONTROL) & 0x8000)) { e.selected = true; return true; }
            if (key == 'V' && (GetKeyState(VK_CONTROL) & 0x8000)) {
                if (!OpenClipboard(nullptr)) return true;
                if (HANDLE data = GetClipboardData(CF_UNICODETEXT)) {
                    if (auto str = static_cast<const wchar_t*>(GlobalLock(data))) {
                        const size_t n = wcsnlen_s(str, (std::min)(size_t{17}, GlobalSize(data)/sizeof(wchar_t)));
                        std::wstring value(str,n);
                        GlobalUnlock(data);
                        std::replace(value.begin(),value.end(), L',', L'.');
                        auto next = e.selected ? std::wstring{} : e.text;
                        next.insert(e.selected ? 0 : e.caret, value);
                        if (n && next.size() <= 16 && next.find_first_not_of(L"0123456789.") == std::wstring::npos &&
                            std::count(next.begin(),next.end(),L'.') <= 1) {
                            e.caret = (e.selected ? 0 : e.caret) + n;
                            e.text = next;
                            e.selected = false;
                            e.error = nullptr;
                        } else e.error = L"Paste a number in GiB";
                    }
                }
                CloseClipboard();
                return true;
            }
            if (key == VK_HOME || key == VK_LEFT) {
                e.caret = key == VK_HOME || e.selected || !e.caret ? 0 : e.caret - 1;
            } else if (key == VK_END || key == VK_RIGHT) {
                e.caret = key == VK_END || e.selected ? e.text.size() : (std::min)(e.text.size(),e.caret+1);
            } else return false;
            e.selected = false;
            return true;
        }
        if (key == VK_ESCAPE && active_tab_ == ActiveTab::Data && data_picker_open_) {
            SetDataPickerOpen(false);
            return true;
        }
        return false;
    }
    if (settings_numeric_field_ == SettingsNumericField::None) {
        const auto m = SettingsLayout::Get(render_size_);
        const float page = m.Bottom() - m.Top() - 32;
        switch (key) {
        case VK_ESCAPE: DismissSettings(); return true;
        case VK_UP: settings_scroll_offset_ -= 52; break;
        case VK_DOWN: settings_scroll_offset_ += 52; break;
        case VK_PRIOR: settings_scroll_offset_ -= page; break;
        case VK_NEXT: settings_scroll_offset_ += page; break;
        case VK_HOME: settings_scroll_offset_ = 0; break;
        case VK_END: settings_scroll_offset_ = settings_scroll_max_; break;
        default: return false;
        }
        wheel_scroll_.Stop();
        settings_scroll_offset_ = std::clamp(settings_scroll_offset_, 0.f, settings_scroll_max_);
        return true;
    }

    switch (key) {
    case VK_RETURN:
    case VK_TAB:
        CommitSettingsNumericInput();
        return true;
    case VK_ESCAPE:
        CancelSettingsNumericInput();
        return true;
    case VK_DELETE:
        if (settings_numeric_select_all_) {
            settings_numeric_text_.clear();
            settings_numeric_select_all_ = false;
        } else if (!settings_numeric_text_.empty()) {
            settings_numeric_text_.pop_back();
        }
        return true;
    default:
        return false;
    }
}

bool AppRenderer::HandleSettingsNumericCharacter(wchar_t character) {
    if (!settings_open_ && active_tab_ == ActiveTab::Data && limit_editor_.active && !data_picker_open_)
        return EditDataLimit(character);
    if (!settings_open_ || settings_numeric_field_ == SettingsNumericField::None) {
        return false;
    }

    if (character == L'\b') {
        if (settings_numeric_select_all_) {
            settings_numeric_text_.clear();
            settings_numeric_select_all_ = false;
        } else if (!settings_numeric_text_.empty()) {
            settings_numeric_text_.pop_back();
        }
        return true;
    }

    const bool allow_decimal = settings_numeric_field_ == SettingsNumericField::MonthlyDataLimit;
    const bool is_decimal = (character == L'.' || character == L',') && allow_decimal;
    const bool is_digit = character >= L'0' && character <= L'9';
    if (!is_digit && !is_decimal) {
        return true;
    }

    if (is_decimal && !settings_numeric_select_all_ && settings_numeric_text_.find(L'.') != std::wstring::npos) {
        return true;
    }
    if (settings_numeric_select_all_) {
        settings_numeric_text_.clear();
        settings_numeric_select_all_ = false;
    }
    if (settings_numeric_text_.size() < 10) {
        settings_numeric_text_.push_back(is_decimal ? L'.' : character);
    }
    return true;
}

void AppRenderer::DrawContentScrollbar(D2D1_SIZE_F rt_size) {
    const float max_scroll = ContentScrollMax(active_tab_);
    if (max_scroll <= 1.0f) {
        return;
    }

    const float viewport_top = ContentViewportTop();
    const float viewport_bottom = ContentViewportBottom();
    const float viewport_height = viewport_bottom - viewport_top;
    const float content_height = std::max(viewport_height, content_bottoms_[static_cast<int>(active_tab_)] - viewport_top);
    const float track_top = viewport_top + 8.0f;
    const float track_bottom = viewport_bottom - 8.0f;
    const float track_height = std::max(1.0f, track_bottom - track_top);
    const float min_thumb_height = std::min(28.0f, track_height);
    const float thumb_height = std::clamp(
        track_height * viewport_height / content_height,
        min_thumb_height,
        track_height
    );
    const float thumb_top = track_top +
        (track_height - thumb_height) * CurrentContentScroll() / max_scroll;
    const D2D1_ROUNDED_RECT thumb = D2D1::RoundedRect(
        D2D1::RectF(rt_size.width - 7.0f, thumb_top, rt_size.width - 3.0f, thumb_top + thumb_height),
        2.0f,
        2.0f
    );
    ID2D1SolidColorBrush* thumb_brush = nullptr;
    const D2D1_COLOR_F thumb_color = effective_theme_ == ThemeMode::Light
        ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.32f)
        : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.32f);
    if (SUCCEEDED(render_target_->CreateSolidColorBrush(thumb_color, &thumb_brush))) {
        render_target_->FillRoundedRectangle(thumb, thumb_brush);
        thumb_brush->Release();
    }
}

namespace {
constexpr uint64_t kSettingsToggleSlideMs = 145;
constexpr uint64_t kSettingsSavedFadeMs = 180;

float FeedbackProgress(uint64_t started, uint64_t now, uint64_t duration) {
    if (!started || now < started || now - started >= duration) return 1.0f;
    return static_cast<float>(now - started) / static_cast<float>(duration);
}
} // namespace

float AppRenderer::SettingsTogglePosition(const bool& value, uint64_t now) const {
    const float target = value ? 1.0f : 0.0f;
    if (settings_sliding_toggle_ != &value) return target;
    const float progress = EaseOutCubic(FeedbackProgress(settings_toggle_at_ms_, now, kSettingsToggleSlideMs));
    return settings_toggle_from_ + (target - settings_toggle_from_) * progress;
}

void AppRenderer::RefreshAnimationPreference() {
    BOOL enabled = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0);
    animate_navigation_ = enabled != FALSE;
    if (!animate_navigation_) {
        page_transition_started_ms_ = 0;
        page_translation_y_ = 0;
        wheel_scroll_.Stop();
        settings_sliding_toggle_ = nullptr;
        settings_saved_at_ms_ = 0;
        data_picker_animating_ = false;
        data_picker_visibility_ = data_picker_open_ ? 1.f : 0.f;
    }
}

void AppRenderer::StartPageTransition() {
    wheel_scroll_.Stop();
    page_transition_started_ms_ = animate_navigation_ ? MainGraphicsTime() : 0;
    page_translation_y_ = 0;
}

void AppRenderer::UpdatePageTransition(uint64_t now) {
    if (page_transition_started_ms_ != 0) {
        constexpr float duration_ms = 150.0f;
        const auto elapsed = now >= page_transition_started_ms_ ? now - page_transition_started_ms_ : 150;
        const float progress = (std::min)(static_cast<float>(elapsed) / duration_ms, 1.0f);
        // Move on whole pixels so the text stays crisp during the slide.
        const float remaining = 1.0f - progress;
        page_translation_y_ = static_cast<int>(std::lround(8.0f * remaining * remaining));
        if (page_translation_y_ == 0) page_transition_started_ms_ = 0;
    }
}

float AppRenderer::ContentDrawOffset() const {
    return std::round(CurrentContentScroll()) - page_translation_y_;
}

void AppRenderer::UpdateContentPointer() {
    if (mouse_client_y_ >= ContentViewportTop() && mouse_client_y_ < ContentViewportBottom()) {
        mouse_y_ = mouse_client_y_ + static_cast<int>(ContentDrawOffset());
    } else {
        mouse_y_ = -10000;
    }
}

void AppRenderer::RestartDataChartAnimation() {
    data_chart_animation_started_ms_ = GetTickCount64();
    data_chart_progress_ = 0.0f;
}

void AppRenderer::SetDataPickerOpen(bool open) {
    if (data_picker_open_ == open) {
        return;
    }

    data_picker_open_ = open;
    if (open) ResetDataChartTooltip();
    data_picker_animation_from_ = data_picker_visibility_;
    data_picker_animation_started_ms_ = MainGraphicsTime();
    data_picker_animating_ = animate_navigation_;
    if (!animate_navigation_) data_picker_visibility_ = open ? 1.f : 0.f;
}

void AppRenderer::UpdateDataPickerAnimation() {
    if (!data_picker_animating_) {
        return;
    }

    const uint64_t now = MainGraphicsTime();
    const float elapsed_ms = static_cast<float>(now >= data_picker_animation_started_ms_
        ? now - data_picker_animation_started_ms_ : 0);
    const float progress = std::clamp(elapsed_ms / 180.0f, 0.0f, 1.0f);
    const float target = data_picker_open_ ? 1.0f : 0.0f;
    data_picker_visibility_ = data_picker_animation_from_ +
        (target - data_picker_animation_from_) * EaseOutCubic(progress);
    if (progress >= 1.0f) {
        data_picker_visibility_ = target;
        data_picker_animating_ = false;
    }
}

void AppRenderer::UpdateDataChartHover() {
    hovered_data_chart_hitbox_ = -1;
    if (active_tab_ != ActiveTab::Data || data_picker_open_ || mouse_x_ < 0 || mouse_y_ < 0) {
        return;
    }

    for (size_t index = 0; index < data_chart_hitboxes_.size(); ++index) {
        const D2D1_RECT_F& rect = data_chart_hitboxes_[index].rect;
        if (mouse_x_ >= rect.left && mouse_x_ <= rect.right &&
            mouse_y_ >= rect.top && mouse_y_ <= rect.bottom) {
            hovered_data_chart_hitbox_ = static_cast<int>(index);
            return;
        }
    }
}

void AppRenderer::ResetDataChartTooltip() {
    hovered_data_chart_hitbox_ = -1;
    displayed_data_chart_hitbox_ = -1;
    data_tooltip_x_ = 0.0f;
    data_tooltip_y_ = 0.0f;
    data_tooltip_position_ready_ = false;
    data_tooltip_last_update_ms_ = 0;
    data_tooltip_last_hover_ms_ = 0;
}

void AppRenderer::ResetDataHistoryToCurrentCalendar() {
    time_t current_time = time(nullptr);
    tm current{};
    localtime_s(&current, &current_time);
    data_history_year_ = current.tm_year + 1900;
    data_history_month_ = current.tm_mon + 1;
    data_picker_page_ = 0;
}

void AppRenderer::SetDataRangeIndex(int index) {
    if (index < 0 || index > 3 || data_range_idx_ == index) {
        return;
    }

    data_range_idx_ = index;
    if (index == 2 || index == 3) {
        // Like the Tauri filter buttons, entering a calendar view begins at
        // the live month/year. Picker navigation remains temporary.
        ResetDataHistoryToCurrentCalendar();
    }
    SetDataPickerOpen(false);
    ResetDataChartTooltip();
    RestartDataChartAnimation();
}

void AppRenderer::SetToolsExportPeriodIndex(int index) {
    const int clamped = std::clamp(index, 0, 3);
    if (tools_export_period_index_ == clamped) {
        return;
    }
    tools_export_period_index_ = clamped;
    tools_export_status_.clear();
    tools_export_status_success_ = false;
}

void AppRenderer::OnMouseMove(int x, int y) {
    mouse_x_ = x;
    mouse_client_y_ = mouse_y_ = y;
    if (update_prompt_open_ || welcome_tour_.IsOpen()) {
        hovered_titlebar_btn_ = -1;
        hovered_tab_item_ = -1;
        return;
    }

    // 1. Title bar buttons hover checks
    hovered_titlebar_btn_ = GetTitlebarButtonAt(
        std::max(render_size_.width, UIStyle::MIN_WINDOW_WIDTH),
        x,
        y
    );

    // 2. Tab Bar items hover
    hovered_tab_item_ = -1;
    if (y >= static_cast<int>(UIStyle::TITLEBAR_HEIGHT) && y <= static_cast<int>(UIStyle::TITLEBAR_HEIGHT + UIStyle::TABBAR_HEIGHT)) {
        const float width = std::max(render_size_.width, UIStyle::MIN_WINDOW_WIDTH);
        hovered_tab_item_ = GetTabbarItemAt(width, x);
    }

    if (settings_open_) {
        const auto m = SettingsLayout::Get(render_size_);
        if (settings_scroll_grab_ >= 0 && settings_scroll_max_ > 0) {
            const auto thumb = SettingsLayout::ScrollThumb(m, 0, settings_scroll_max_);
            const float range = std::max(1.f, m.Bottom() - thumb.bottom);
            settings_scroll_offset_ = std::clamp((y - m.Top() - settings_scroll_grab_) / range, 0.f, 1.f) * settings_scroll_max_;
        }
    }

    if (!settings_open_ && !speed_consent_open_ && !speed_details_open_) {
        UpdateContentPointer();
    }

    UpdateDataChartHover();
}

bool AppRenderer::IsRepeatablePrimaryControl(int x, int y) const {
    if (update_prompt_open_ || welcome_tour_.IsOpen() || speed_consent_open_ || speed_details_open_) return false;
    if (!settings_open_) {
        return MainContentLayout::IsRepeatableTitlebarButton(GetTitlebarButtonAt(
            std::max(render_size_.width, UIStyle::MIN_WINDOW_WIDTH), x, y));
    }
    if (settings_section_ != SettingsLayout::floating) return false;
    const auto m = SettingsLayout::Get(render_size_);
    const auto page = GetFloatingMonitorSettingsLayout(m.Left(), m.Right(), m.y, m.height, settings_scroll_offset_);
    if (y < page.view_top || y >= page.view_bottom) return false;
    y -= page_translation_y_;
    return (IsPointInside(page.font_minus, x, y) || IsPointInside(page.font_plus, x, y) ||
         (!preferences_draft_.floating_monitor_transparent_background &&
             (IsPointInside(page.opacity_minus, x, y) || IsPointInside(page.opacity_plus, x, y))));
}

bool AppRenderer::IsTitlebarDragRegion(int x, int y) const {
    if (popup_.Open()) return false;
    if (FAILED(main_initialization_error_))
        return y >= 0 && y < 48 && GetTitlebarButtonAt(render_size_.width, x, y) < 4;
    if (settings_open_ && !update_prompt_open_ && !welcome_tour_.IsOpen()) {
        const auto m = SettingsLayout::Get(render_size_);
        return x >= m.x && x < m.QuickTour().left && y >= m.y && y < m.y + SettingsHeaderLayout::height &&
            !IsPointInside(m.Back(), x, y);
    }
    if (update_prompt_open_ || welcome_tour_.IsOpen() || settings_open_ || speed_consent_open_ || speed_details_open_ ||
        y < 0 || y > static_cast<int>(UIStyle::TITLEBAR_HEIGHT)) {
        return false;
    }
#if defined(WATCHMAN_LICENSE_PREVIEW) || defined(WATCHMAN_LICENSE_ACTIVATION)
    const auto license_badge = WatchmanLicense::Badge(render_size_.width);
    if (license_badge.right > 0 && IsPointInside(license_badge,x,y)) return false;
#endif
    return GetTitlebarButtonAt(
        std::max(render_size_.width, UIStyle::MIN_WINDOW_WIDTH),
        x,
        y
    ) == -1;
}

void AppRenderer::OnSettingsClick(HWND hwnd, int x, int y, WatchmanEngine& engine) {
    using namespace SettingsLayout;
    const auto m = Get(render_size_);
    auto& d = preferences_draft_;
    const auto hit = [&](const Rect& r) { return IsPointInside(r, x, y); };
    if (!hit(RectF(m.x, m.y, m.x + m.width, m.y + m.height)) || hit(m.Back())) {
        DismissSettings();
        return;
    }
    if (hit(m.QuickTour())) {
        OpenWelcomeTour();
        SetFocus(hwnd);
        return;
    }
    const bool pending = preferences_dirty_ || settings_numeric_field_ != SettingsNumericField::None;
#ifdef WATCHMAN_LICENSE_PREVIEW
    if (settings_section_ == license && !pending && settings_save_status_ != SettingsSaveStatus::Failed) {
        if (hit(WatchmanLicense::ScenarioButton(m))) {
            ApplyLicenseAction(license_.page == WatchmanLicense::Page::Scenarios ?
                WatchmanLicense::Action::Home : WatchmanLicense::Action::Scenarios);
            return;
        }
    } else
#elif defined(WATCHMAN_LICENSE_ACTIVATION)
    if (settings_section_ == license && !pending && settings_save_status_ != SettingsSaveStatus::Failed &&
        y >= m.Bottom()) return;
#endif
    if (hit(m.Defaults())) { UseRecommendedPreferences(); return; }
    if (hit(m.Undo()) && pending) { RestorePreferencesDraft(); return; }
    if (hit(m.Save()) && (pending || settings_save_status_ == SettingsSaveStatus::Failed)) {
        CommitPreferencesDraft();
        return;
    }
    CommitVisibleSettingsEditors();
    for (int section : navigation) {
        if (!hit(m.Navigation(section))) continue;
        if (section == general) settings_network_adapters_ = engine.GetNetworkAdapters();
        if (settings_section_ != section) StartPageTransition();
#if defined(WATCHMAN_LICENSE_PREVIEW) || defined(WATCHMAN_LICENSE_ACTIVATION)
        license_.Leave();
        license_focus_ = -1;
#endif
        settings_section_ = section;
        settings_scroll_offset_ = settings_scroll_max_ = 0;
        return;
    }
    if (y < m.Top() || y >= m.Bottom()) return;
    if (x > m.Right() && settings_scroll_max_ > 0) {
        const auto thumb = ScrollThumb(m, settings_scroll_offset_, settings_scroll_max_);
        if (y >= thumb.top && y < thumb.bottom) {
            settings_scroll_grab_ = y - thumb.top;
            SetCapture(hwnd);
        } else {
            const float page = m.Bottom() - m.Top() - 32;
            settings_scroll_offset_ = std::clamp(settings_scroll_offset_ + (y < thumb.top ? -page : page), 0.f, settings_scroll_max_);
        }
        return;
    }
    y -= page_translation_y_;
#if defined(WATCHMAN_LICENSE_PREVIEW) || defined(WATCHMAN_LICENSE_ACTIVATION)
    if (settings_section_ == license) {
        const auto view = license_.Content();
        const auto layout = WatchmanLicense::Arrange(m,license_,view,settings_scroll_offset_);
        license_focus_ = -1;
        license_.editing = license_.Entry() && hit(layout.input);
        license_.selected = license_.editing;
        if (license_.editing) SetFocus(hwnd);
        for (size_t i=0; i<layout.buttons.size(); ++i) {
            if (!hit(layout.buttons[i])) continue;
            ApplyLicenseAction(view.actions[i].action);
            SetFocus(hwnd);
            break;
        }
        return;
    }
#endif
    const auto toggle = [&](const Rect& row, bool& value) {
        if (!hit(row)) return false;
        if (animate_navigation_ && &value != &d.traffic_warning_gigabytes) {
            const auto now = MainGraphicsTime();
            settings_toggle_from_ = SettingsTogglePosition(value, now);
            settings_sliding_toggle_ = &value;
            settings_toggle_at_ms_ = now;
        }
        value = !value;
        MarkPreferencesDirty();
        return true;
    };
    if (settings_section_ == general) {
        const auto g = GetGeneral(m, settings_scroll_offset_, show_gpu_picker_);
        if (toggle(g.startup, d.autostart_enabled) || toggle(g.units, d.use_bits_per_second) ||
            toggle(g.gauges, d.hide_hardware_gauges)) return;
        const int theme = ThemePickerLayout::HitTest(g.theme, float(x), float(y));
        if (hit(g.limit)) {
            SetFocus(hwnd);
            BeginSettingsNumericInput(SettingsNumericField::MonthlyDataLimit, 0);
            settings_numeric_text_ = LimitInGiB(d.monthly_data_limit_bytes);
        } else if (theme >= 0 && d.theme != static_cast<ThemeMode>(theme)) {
            d.theme = static_cast<ThemeMode>(theme);
            MarkPreferencesDirty();
        } else if (show_gpu_picker_ && hit(g.gpu)) {
            gpu_picker_requested_ = true;
        } else if (hit(g.adapter)) {
            settings_network_adapters_ = engine.GetNetworkAdapters();
            network_adapter_picker_requested_ = true;
        }
        return;
    }
    if (settings_section_ == alerts) {
        const auto w = GetMeasuredWarningsLayout(m.Left(), m.Right(), m.y, settings_scroll_offset_);
        const float link_top = w.CpuSetupLinkTop(), link_left = w.CpuSetupLinkLeft();
        if (settings_cpu_unavailable_ && hit(RectF(link_left, link_top, link_left + 62, link_top + 20))) {
            settings_cpu_setup_open_ = !settings_cpu_setup_open_;
            if (settings_cpu_setup_open_) {
                const auto expanded = GetMeasuredWarningsLayout(m.Left(), m.Right(), m.y, settings_scroll_offset_);
                settings_scroll_offset_ += std::max(0.0f, expanded.cpu_help_bottom + page_translation_y_ - m.Bottom() + 8.0f);
            }
            return;
        }
        if (toggle(RectF(m.Left(), w.alert_top, m.Right(), w.alert_bot), d.alerts_enabled)) return;
        const auto rules = d.Rules();
        for (int i = 0; i < w.rule_count; ++i) {
            const auto& rule = rules[i];
            const float top = w.row[i], input = top + w.input_offset;
            if (toggle(RectF(m.Left(), top, w.compact ? w.input_left - 4 : m.Right(),
                    top + (w.compact ? w.row_h : w.input_offset)), rule.enabled)) return;
            if (w.compact && toggle(RectF(w.unit_right + 4, top, m.Right(), top + w.row_h), rule.enabled)) return;
            if (hit(RectF(w.input_left, input, w.input_right, input + w.control_h))) {
                SetFocus(hwnd);
                BeginSettingsNumericInput(rule.field, rule.threshold);
                return;
            }
            if (i == 0 && toggle(RectF(w.unit_left, input, w.unit_right, input + w.control_h), d.traffic_warning_gigabytes)) return;
        }
        return;
    }

    const auto edit_colors = [&](Rect card, const auto& defaults, auto color_at) {
        for (int i = 0; i < static_cast<int>(defaults.size()); ++i) {
            const auto row = ColorRow(card, i);
            auto& value = color_at(i);
            if (hit(ColorPicker(row))) {
#ifdef WATCHMAN_STARTUP_RECOVERY_TESTING
                if (test_selected_color_ != CLR_INVALID) {
                    value = std::exchange(test_selected_color_, CLR_INVALID);
                    MarkPreferencesDirty();
                    return true;
                }
#endif
                static constexpr const wchar_t* names[] = {L"Value color", L"Upload color", L"Download color", L"CPU color", L"Memory color"};
                const bool taskbar_page = settings_section_ == taskbar;
                popup_.Color(names[i], value == CLR_INVALID ? defaults[i] : value,
                    [this, taskbar_page, i](COLORREF color) {
                        if (!settings_open_) return;
                        if (taskbar_page) preferences_draft_.taskbar_appearance.colors[i] = color;
                        else *preferences_draft_.FloatingColors()[i] = color;
                        MarkPreferencesDirty();
                    });
                return true;
            }
            if (hit(ResetColor(row)) && value != CLR_INVALID) {
                value = CLR_INVALID;
                MarkPreferencesDirty();
                return true;
            }
        }
        return false;
    };
    if (settings_section_ == taskbar) {
        const auto page = GetTaskbar(m, settings_scroll_offset_);
        if (toggle(page.enabled, d.widget_enabled)) return;
        for (int i = 0; i < std::size(settings_modes); ++i) {
            if (hit(Option(page.mode, i, 3)) && d.widget_mode != settings_modes[i]) {
                d.widget_mode = settings_modes[i];
                MarkPreferencesDirty();
                return;
            }
        }
        for (int i = 0; i < std::size(settings_fonts); ++i) {
            if (hit(Option(page.font, i, 2)) && d.taskbar_appearance.font != settings_fonts[i]) {
                d.taskbar_appearance.font = settings_fonts[i];
                MarkPreferencesDirty();
                return;
            }
        }
        edit_colors(page.colors, GetTaskbarDefaultColors(settings_light_taskbar_),
            [&](int i) -> auto& { return d.taskbar_appearance.colors[i]; });
        return;
    }

    const auto p = GetFloatingMonitorSettingsLayout(m.Left(), m.Right(), m.y, m.height, settings_scroll_offset_);
    if (toggle(p.enabled_row, d.floating_monitor_enabled) ||
        toggle(p.cpu_row, d.floating_monitor_show_cpu) || toggle(p.memory_row, d.floating_monitor_show_memory) ||
        toggle(p.topmost_row, d.floating_monitor_always_on_top) || toggle(p.click_through_row, d.floating_monitor_click_through) ||
        toggle(p.lock_row, d.floating_monitor_lock_position) || toggle(p.transparent_row, d.floating_monitor_transparent_background)) return;
    const auto colors = d.FloatingColors();
    if (edit_colors(p.colors_card, GetFloatingMonitorDefaultColors(), [&](int i) -> auto& { return *colors[i]; })) return;
    for (size_t i = 0; i < p.weight_controls.size(); ++i) {
        if (hit(p.weight_controls[i]) && d.floating_monitor_text_weight != FloatingMonitorText::weights[i]) {
            d.floating_monitor_text_weight = FloatingMonitorText::weights[i];
            MarkPreferencesDirty();
            return;
        }
    }
    const auto change = [&](int& current, int value) {
        if (value != current) {
            current = value;
            MarkPreferencesDirty();
        }
    };
    if (hit(p.font_minus) || hit(p.font_plus)) {
        change(d.floating_monitor_font_size, FloatingMonitorLayout::ClampFontSize(
            d.floating_monitor_font_size + (hit(p.font_minus) ? -1 : 1)));
    } else if (!d.floating_monitor_transparent_background && (hit(p.opacity_minus) || hit(p.opacity_plus))) {
        change(d.floating_monitor_opacity, FloatingMonitorLayout::ClampOpacity(
            d.floating_monitor_opacity + (hit(p.opacity_minus) ? -5 : 5)));
    } else if (hit(p.display)) {
        floating_monitor_display_picker_requested_ = true;
    } else if (hit(p.reset_position)) {
        floating_monitor_reset_position_requested_ = !floating_monitor_reset_position_requested_;
        MarkPreferencesDirty();
    }
}

void AppRenderer::OnLButtonDown(HWND hwnd, int x, int y, WatchmanEngine& engine) {
    wheel_scroll_.Stop();
    if (FAILED(main_initialization_error_)) {
        const int button = GetTitlebarButtonAt(render_size_.width, x, y);
        if (button == 4) ShowWindow(hwnd, SW_MINIMIZE);
        else if (button == 5) PostMessageW(hwnd, WM_CLOSE, 0, 0);
        else if (x >= 24 && x < 174 && y >= 240 && y < 274)
            PostMessageW(hwnd, WatchmanWindowLifecycle::ExitMessage, 0, 0);
        return; // Never activate controls hidden behind the failure surface.
    }
    if (update_prompt_open_) {
        const auto layout = WatchmanUpdates::Presentation::GetLayout(render_size_.width, render_size_.height);
        if (WatchmanUpdates::Presentation::Contains(layout.close, static_cast<float>(x), static_cast<float>(y)) ||
            WatchmanUpdates::Presentation::Contains(layout.later, static_cast<float>(x), static_cast<float>(y))) DismissUpdatePrompt();
        else if (WatchmanUpdates::Presentation::Contains(layout.download, static_cast<float>(x), static_cast<float>(y))) OpenUpdateDownload(hwnd);
        SetFocus(hwnd);
        return; // Modal: no click-through, including the titlebar controls.
    }
    if (!settings_open_ && !welcome_tour_.IsOpen() && !speed_consent_open_ && !speed_details_open_ && update_footer_visible_ &&
        WatchmanUpdates::Presentation::Contains(WatchmanUpdates::Presentation::FooterLink(render_size_.width, render_size_.height),
            static_cast<float>(x), static_cast<float>(y))) {
        OpenUpdateDownload(hwnd);
        return;
    }
    if (welcome_tour_.IsOpen()) {
        welcome_keyboard_focus_ = false;
        const auto layout = WatchmanWelcome::GetLayout(render_size_.width, render_size_.height, welcome_tour_.PageIndex());
        ActivateWelcomeControl(WatchmanWelcome::HitTest(layout, welcome_tour_.PageIndex(),
            static_cast<float>(x), static_cast<float>(y)));
        SetFocus(hwnd);
        return;
    }
    if (speed_consent_open_ || speed_details_open_) {
        const auto dialog = SpeedTestPresentation::GetDialog(render_size_.width, render_size_.height);
        if (IsPointInside(dialog.cancel, x, y) || !IsPointInside(dialog.card, x, y)) {
            speed_consent_open_ = false;
            speed_details_open_ = false;
        } else if (speed_consent_open_ && IsPointInside(dialog.confirm, x, y)) {
            speed_consent_open_ = false;
            if (engine.IsReady() && !engine.IsSpeedTestRunning()) {
                engine.RunSpeedTest();
                reveal_speed_test_ = true;
            }
        } else if (speed_consent_open_ && IsPointInside(dialog.privacy, x, y)) {
            ShellExecuteW(hwnd, L"open", L"https://www.measurementlab.net/privacy/", nullptr, nullptr, SW_SHOWNORMAL);
        }
        return;
    }
    if (settings_open_) {
        OnSettingsClick(hwnd, x, y, engine);
        return;
    }

#if defined(WATCHMAN_LICENSE_PREVIEW) || defined(WATCHMAN_LICENSE_ACTIVATION)
    const auto license_badge = WatchmanLicense::Badge(render_size_.width);
    if (license_badge.right > 0 && IsPointInside(license_badge,x,y)) { OpenLicensePreview(); return; }
#endif
    // 2. Title bar buttons clicks
    if (y >= 0 && y <= static_cast<int>(UIStyle::TITLEBAR_HEIGHT)) {
        const int titlebar_button = GetTitlebarButtonAt(
            std::max(render_size_.width, UIStyle::MIN_WINDOW_WIDTH),
            x,
            y
        );
        if (titlebar_button == 0) { // Feedback
            ShellExecuteW(nullptr, L"open", L"https://tally.so/r/81WZrx", nullptr, nullptr, SW_SHOWNORMAL);
        } else if (titlebar_button == 1) { // Globe (website)
            ShellExecuteW(nullptr, L"open", L"https://watchman.blinkeye.app/", nullptr, nullptr, SW_SHOWNORMAL);
        } else if (titlebar_button == 2) { // Gear (settings modal)
            limit_editor_ = {};
            settings_open_ = true;
            settings_section_ = SettingsLayout::general;
            settings_network_adapters_ = engine.GetNetworkAdapters();
            BeginSettingsSession();
        } else if (titlebar_button == 3) { // Theme
            SetTheme(UIStyle::ThemeOnQuickToggle(effective_theme_));
        } else if (titlebar_button == 4) { // Minimize
            ShowWindow(hwnd, SW_MINIMIZE);
        } else if (titlebar_button == 5) { // Close
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
        }
        return;
    }

    // 3. Tab clicks
    if (y >= static_cast<int>(UIStyle::TITLEBAR_HEIGHT) && y <= static_cast<int>(UIStyle::TITLEBAR_HEIGHT + UIStyle::TABBAR_HEIGHT)) {
        const int clicked_tab = GetTabbarItemAt(
            std::max(render_size_.width, UIStyle::MIN_WINDOW_WIDTH),
            x
        );
        if (clicked_tab >= 0) {
            const ActiveTab next_tab = static_cast<ActiveTab>(clicked_tab);
            SetActiveTab(next_tab);
            if (next_tab == ActiveTab::Network) {
                settings_network_adapters_ = engine.GetNetworkAdapters();
            }
        }
        return;
    }

    if (y < ContentViewportTop() || y >= ContentViewportBottom()) {
        return;
    }
#if defined(WATCHMAN_LICENSE_PREVIEW) || defined(WATCHMAN_LICENSE_ACTIVATION)
    if (LicensePaused() && active_tab_ != ActiveTab::Data && active_tab_ != ActiveTab::Tools) {
        if (IsPointInside(WatchmanLicense::PausedButton(render_size_.width),x,y)) OpenLicensePreview();
        else if (IsPointInside(WatchmanLicense::HistoryButton(render_size_.width),x,y)) SetActiveTab(ActiveTab::Data);
        return;
    }
#endif
    y += static_cast<int>(ContentDrawOffset());

    // 4. Tab specific contents clicks
    if (active_tab_ == ActiveTab::Dashboard) {
        const DashboardLayout layout = GetDashboardLayout(
            render_size_.width,
            dashboard_network_details_open_,
            dashboard_system_info_open_,
            hide_hardware_gauges_
        );
        const auto contains = [x, y](const D2D1_RECT_F& rect) {
            return x >= rect.left && x <= rect.right && y >= rect.top && y <= rect.bottom;
        };

        const D2D1_RECT_F reset_rect = D2D1::RectF(
            layout.start_x + layout.content_w - 122.0f,
            layout.session_y + 13.0f,
            layout.start_x + layout.content_w - 16.0f,
            layout.session_y + 41.0f
        );
        if (contains(reset_rect)) {
            engine.ResetSession();
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }

        const float chip_w = DashboardUsageChipWidth(dashboard_usage_period_idx_);
        const D2D1_RECT_F chip_rect = D2D1::RectF(
            layout.start_x + layout.content_w - chip_w - 16.0f,
            layout.snapshot_y + 14.0f,
            layout.start_x + layout.content_w - 16.0f,
            layout.snapshot_y + 42.0f
        );
        if (contains(chip_rect)) {
            dashboard_usage_period_idx_ = (dashboard_usage_period_idx_ + 1) % 3;
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }

        const D2D1_RECT_F network_toggle = D2D1::RectF(
            layout.start_x,
            layout.network_y,
            layout.start_x + layout.content_w,
            layout.network_y + 56.0f
        );
        if (contains(network_toggle)) {
            dashboard_network_details_open_ = !dashboard_network_details_open_;
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }

        const D2D1_RECT_F system_toggle = D2D1::RectF(
            layout.start_x,
            layout.system_y,
            layout.start_x + layout.content_w,
            layout.system_y + 56.0f
        );
        if (contains(system_toggle)) {
            dashboard_system_info_open_ = !dashboard_system_info_open_;
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }
    }

    if (active_tab_ == ActiveTab::Data) {
        const DataTabLayout layout = GetDataTabLayout(
            render_size_.width,
            render_size_.height
        );
        const auto& years = data_picker_years_;

        auto invalidate_data = [&]() {
            InvalidateRect(hwnd, nullptr, FALSE);
        };
        auto set_picker_year_index = [&]() {
            const auto it = std::find(
                years.begin(),
                years.end(),
                data_history_year_
            );
            const int selected_index = it == years.end()
                ? 0
                : static_cast<int>(std::distance(years.begin(), it));
            data_picker_page_ = data_range_idx_ == 3 ? selected_index / 12 : selected_index;
        };
        if (data_picker_open_ || data_picker_visibility_ > 0.001f) {
            // Keep a closing popover modal until its hide animation completes.
            if (!data_picker_open_) {
                return;
            }
            const bool monthly_picker = data_range_idx_ == 2;
            const bool yearly_picker = data_range_idx_ == 3;
            if (!monthly_picker && !yearly_picker) {
                SetDataPickerOpen(false);
                invalidate_data();
                return;
            }

            const float offset = ContentDrawOffset();
            const D2D1_RECT_F picker = GetDataPickerRect(layout, monthly_picker, years.size(),
                ContentViewportTop() + offset, ContentViewportBottom() + offset);
            if (x < picker.left || x > picker.right || y < picker.top || y > picker.bottom) {
                SetDataPickerOpen(false);
                invalidate_data();
                return;
            }

            if (years.empty()) {
                return;
            }

            const auto navigation = GetDataPickerNavigation(picker);
            const bool previous_clicked = IsPointInside(navigation.previous, x, y);
            const bool next_clicked = IsPointInside(navigation.next, x, y);

            if (monthly_picker) {
                data_picker_page_ = std::clamp(
                    data_picker_page_,
                    0,
                    static_cast<int>(years.size()) - 1
                );
                if (previous_clicked && data_picker_page_ + 1 < static_cast<int>(years.size())) {
                    ++data_picker_page_;
                    invalidate_data();
                    return;
                }
                if (next_clicked && data_picker_page_ > 0) {
                    --data_picker_page_;
                    invalidate_data();
                    return;
                }

                const int picker_year = years[data_picker_page_];
                const float grid_x = picker.left + 14.0f;
                const float grid_y = picker.top + 126.0f;
                const float grid_w = picker.right - picker.left - 28.0f;
                const float cell_gap = 6.0f;
                const float cell_w = (grid_w - cell_gap * 3.0f) / 4.0f;
                const float cell_h = 34.0f;
                for (int month = 1; month <= 12; ++month) {
                    const int column = (month - 1) % 4;
                    const int row = (month - 1) / 4;
                    const float cell_left = grid_x + column * (cell_w + cell_gap);
                    const float cell_top = grid_y + row * (cell_h + cell_gap);
                    if (x >= cell_left && x <= cell_left + cell_w &&
                        y >= cell_top && y <= cell_top + cell_h) {
                        data_history_year_ = picker_year;
                        data_history_month_ = month;
                        SetDataPickerOpen(false);
                        RestartDataChartAnimation();
                        invalidate_data();
                        return;
                    }
                }
                return;
            }

            constexpr int kYearsPerPage = 12;
            const int page_count = std::max(
                1,
                static_cast<int>((years.size() + kYearsPerPage - 1) / kYearsPerPage)
            );
            data_picker_page_ = std::clamp(data_picker_page_, 0, page_count - 1);
            if (previous_clicked && data_picker_page_ + 1 < page_count) {
                ++data_picker_page_;
                invalidate_data();
                return;
            }
            if (next_clicked && data_picker_page_ > 0) {
                --data_picker_page_;
                invalidate_data();
                return;
            }

            const int first_year_index = data_picker_page_ * kYearsPerPage;
            const int last_year_index = std::min(
                static_cast<int>(years.size()),
                first_year_index + kYearsPerPage
            );
            const float grid_x = picker.left + 14.0f;
            const float grid_y = picker.top + 106.0f;
            const float grid_w = picker.right - picker.left - 28.0f;
            const float cell_gap = 8.0f;
            const float cell_w = (grid_w - cell_gap * 2.0f) / 3.0f;
            const float cell_h = 42.0f;
            for (int index = first_year_index; index < last_year_index; ++index) {
                const int visible_index = index - first_year_index;
                const int column = visible_index % 3;
                const int row = visible_index / 3;
                const float cell_left = grid_x + column * (cell_w + cell_gap);
                const float cell_top = grid_y + row * (cell_h + cell_gap);
                if (x >= cell_left && x <= cell_left + cell_w &&
                    y >= cell_top && y <= cell_top + cell_h) {
                    data_history_year_ = years[index];
                    SetDataPickerOpen(false);
                    RestartDataChartAnimation();
                    invalidate_data();
                    return;
                }
            }

            const int visible_year_count = last_year_index - first_year_index;
            const int visible_year_rows = std::max(1, (visible_year_count + 2) / 3);
            const float months_grid_y = grid_y + visible_year_rows * cell_h +
                (visible_year_rows - 1) * cell_gap + 34.0f;
            const float month_grid_w = picker.right - picker.left - 28.0f;
            const float month_gap = 6.0f;
            const float month_w = (month_grid_w - month_gap * 3.0f) / 4.0f;
            const float month_h = 34.0f;
            for (int month = 1; month <= 12; ++month) {
                const int column = (month - 1) % 4;
                const int row = (month - 1) / 4;
                const float month_left = grid_x + column * (month_w + month_gap);
                const float month_top = months_grid_y + row * (month_h + month_gap);
                if (x >= month_left && x <= month_left + month_w &&
                    y >= month_top && y <= month_top + month_h) {
                    data_range_idx_ = 2;
                    data_history_month_ = month;
                    SetDataPickerOpen(false);
                    RestartDataChartAnimation();
                    invalidate_data();
                    return;
                }
            }
            return;
        }

        const float usage_period_width = layout.content_w / 3.0f;
        if (y >= layout.usage_filter_y && y <= layout.usage_filter_y + 36.0f &&
            x >= layout.start_x && x <= layout.start_x + layout.content_w) {
            const int index = static_cast<int>((x - layout.start_x) / usage_period_width);
            if (index >= 0 && index < 3 && index != data_usage_period_idx_) {
                data_usage_period_idx_ = index;
                invalidate_data();
            }
            return;
        }

        const float history_x = layout.start_x + 20.0f;
        const float history_width = layout.content_w - 40.0f;
        const float range_width = history_width / 4.0f;
        if (y >= layout.filter_y && y <= layout.filter_y + 40.0f &&
            x >= history_x && x <= history_x + history_width) {
            const int index = static_cast<int>((x - history_x) / range_width);
            if (index >= 0 && index < 4) {
                if (index != data_range_idx_) {
                    SetDataRangeIndex(index);
                    limit_editor_ = {};
                }
                if (index >= 2) {
                    set_picker_year_index();
                }
                // Selecting a range never opens the picker. The date trigger
                // below is the explicit action that opens it.
                SetDataPickerOpen(false);
                invalidate_data();
            }
            return;
        }

        if ((data_range_idx_ == 2 || data_range_idx_ == 3) &&
            IsPointInside(GetDataPeriodButton(layout, data_range_idx_ == 2), x, y)) {
            limit_editor_ = {};
            set_picker_year_index();
            SetDataPickerOpen(true);
            invalidate_data();
            return;
        }

        const auto input = layout.LimitField();
        const bool button = IsPointInside(layout.LimitButton(), x, y);
        if (button && limit_editor_.active) {
            CommitDataLimit();
        } else if (button || IsPointInside(input, x, y)) {
            // The first press always starts an edit. It must never remove an existing cap.
            SetFocus(hwnd);
            if (!limit_editor_.active) {
                limit_editor_ = {};
                limit_editor_.active = true;
                if (data_limit_bytes_) limit_editor_.text = LimitInGiB(data_limit_bytes_);
                limit_editor_.selected = !limit_editor_.text.empty();
                limit_editor_.caret = limit_editor_.text.size();
            } else {
                limit_editor_.selected = false;
                const float column = (x - input.left - 12.f) / 7.2f;
                limit_editor_.caret = (std::min)(limit_editor_.text.size(),
                    static_cast<size_t>((std::max)(0.f, std::round(column))));
            }
        } else {
            limit_editor_ = {};
        }
        invalidate_data();
        return;
    }

    if (active_tab_ == ActiveTab::Apps) {
        const float side = std::clamp(render_size_.width * 0.032f, 16.0f, 30.0f);
        const float start_y = UIStyle::TITLEBAR_HEIGHT + UIStyle::TABBAR_HEIGHT + 16.0f;
        const float usage_y = start_y + 80.0f;
        const float badge_width = 26.0f;
        const float button_right = render_size_.width - side - badge_width - 8.0f;
        // y was already translated from viewport to content coordinates above.
        const float content_y = static_cast<float>(y);

        const auto app_snapshot = engine.GetAppActivitySnapshot();
        if (!app_snapshot.is_admin) {
            constexpr float restart_width = MainContentLayout::app_admin_button_width;
            constexpr float restart_height = 24.0f;
            const float restart_x = render_size_.width - side - restart_width;
            const float restart_y = start_y - 2.0f;
            if (x >= restart_x && x <= restart_x + restart_width &&
                content_y >= restart_y && content_y <= restart_y + restart_height) {
                wchar_t path[MAX_PATH]{};
                GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
                const std::wstring parameters = L"--replace-pid " + std::to_wstring(GetCurrentProcessId());
                const HINSTANCE launched = ShellExecuteW(hwnd, L"runas", path, parameters.c_str(), nullptr, SW_SHOWNORMAL);
                if (reinterpret_cast<INT_PTR>(launched) > 32) {
                    PostMessageW(hwnd, WatchmanWindowLifecycle::ExitMessage, 0, 0);
                }
                return;
            }
        }

        // Source Watchman opens Windows' own Data Usage page from this control.
        if (x >= side && x <= button_right && content_y >= usage_y && content_y <= usage_y + 28.0f) {
            OpenWindowsDataUsageSettings(hwnd);
            return;
        }
    }

    if (active_tab_ == ActiveTab::Network) {
        // Keep this hit target in lockstep with the responsive Network layout.
        const NetworkTabLayout layout = GetNetworkTabLayout(render_size_.width);
        const D2D1_RECT_F adapter_row = GetNetworkAdapterRowRect(layout);
        if (x >= adapter_row.left && x <= adapter_row.right &&
            y >= adapter_row.top && y <= adapter_row.bottom) {
            settings_network_adapters_ = engine.GetNetworkAdapters();
            network_adapter_picker_requested_ = true;
            return;
        }

        if (IsPointInside(SpeedActionBounds(layout), x, y)) {
            if (!engine.IsReady()) return;
            if (engine.IsSpeedTestRunning()) {
                engine.CancelSpeedTest();
            } else {
                speed_details_scroll_ = speed_details_scroll_max_ = 0.0f;
                speed_consent_open_ = true;
            }
            return;
        }
        const auto result = engine.GetSpeedTestResult();
        const auto status = SpeedTestPresentation::GetStatus(result.download_state, result.upload_state,
            result.upload_server_confirmed, !result.error_message.empty(), !result.warning_message.empty());
        if (!engine.IsSpeedTestRunning() && status.notice && IsPointInside(
                SpeedTestPresentation::DetailsButton(layout.side, layout.side + layout.content_w, layout.speed_test_y), x, y)) {
            speed_details_result_ = result;
            speed_details_scroll_ = 0.0f;
            speed_details_open_ = true;
            return;
        }
    }

    if (active_tab_ == ActiveTab::Tools) {
        const DiagnosticsSnapshot diagnostics = engine.GetDiagnosticsSnapshot();
        const ToolsTabLayout layout = GetToolsTabLayout(
            render_size_.width,
            diagnostics,
            !tools_export_status_.empty()
        );
        const auto contains = [x, y](const D2D1_RECT_F& rect) {
            return x >= rect.left && x <= rect.right && y >= rect.top && y <= rect.bottom;
        };
        const float value_w = std::min(180.0f, std::max(134.0f, layout.content_w * 0.37f));
        const float value_x = layout.side + layout.content_w - 20.0f - value_w;
        const float first_row_y = layout.export_y + 53.0f;
        const D2D1_RECT_F diagnostics_button = GetToolsHeaderButtonRect(layout, layout.diagnostics_y);
        const D2D1_RECT_F updates_button = GetToolsHeaderButtonRect(layout, layout.updates_y);
        const D2D1_RECT_F period_rect = D2D1::RectF(
            value_x, first_row_y + 36.0f, value_x + value_w, first_row_y + 64.0f
        );
        const D2D1_RECT_F scope_rect = D2D1::RectF(
            value_x, first_row_y + 72.0f, value_x + value_w, first_row_y + 100.0f
        );
        const D2D1_RECT_F export_button = GetToolsDownloadButtonRect(layout);

        if (contains(diagnostics_button)) {
            engine.RunDiagnostics();
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }
        if (contains(updates_button)) {
            if (update_notice_.Last().status != WatchmanUpdates::Status::Checking) update_check_requested_ = true;
            return;
        }
        if (contains(period_rect)) {
            tools_export_picker_request_ = ToolsExportPicker::Period;
            return;
        }
        if (contains(scope_rect)) {
            tools_export_picker_request_ = ToolsExportUsesMonth(tools_export_period_index_)
                ? ToolsExportPicker::Month
                : ToolsExportPicker::Year;
            return;
        }
        if (contains(export_button)) {
            TrafficExportOptions options;
            options.period = ToTrafficExportPeriod(tools_export_period_index_);
            options.month = tools_export_month_;
            options.year = tools_export_year_;
            const TrafficExportResult result = engine.ExportTrafficCsv(options);
            tools_export_status_success_ = result.success;
            tools_export_status_ = result.success
                ? L"Report saved: " + result.filepath
                : L"Export failed: " + result.error;
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }
    }
}

void AppRenderer::Render(HWND hwnd, 
                         const DashboardSnapshot& dash_snap, 
                         const NetworkSnapshot& net_snap, 
                         const AppActivitySnapshot& app_snap,
                         const TrafficHistorySnapshot& hist_snap,
                         const SpeedTestSnapshot& speed,
                         const DiagnosticsSnapshot& diagnostics_snap) {
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return;
    if (FAILED(Initialize(hwnd))) {
        main_animation_active_ = false;
        DrawMainGraphicsFallback(hwnd);
        return;
    }
#ifdef WATCHMAN_RENDER_TESTING
    ++test_main_paints_;
#endif
    // Animation duration is independent of paint count, input rate or refresh
    // rate. Numeric readings still show their real sampled values.
    animation_alpha_ = animate_navigation_ ? animation_clock_.Advance(GetTickCount64()) : 1.f;
    anim_cpu_usage_ += ((CpuReadingAvailable(dash_snap) ? dash_snap.cpu_usage_percent : 0.0f) - anim_cpu_usage_) * animation_alpha_;
    const float ram_target = WatchmanLiveReadings::MemoryReady(dash_snap, GetTickCount64()) ? dash_snap.ram_usage_percent : 0.0f;
    const auto& gpu = dash_snap.gpu.Selected(monitored_gpu_id_);
    const float gpu_target = WatchmanLiveReadings::GpuReady(dash_snap, monitored_gpu_id_) ? gpu.percent_used : 0.0f;
    if (!(gpu.key == displayed_gpu_)) {
        displayed_gpu_ = gpu.key;
        anim_gpu_usage_ = gpu_target; // Never animate from a different device's value.
    }
    anim_ram_usage_ += (ram_target - anim_ram_usage_) * animation_alpha_;
    anim_gpu_usage_ += (gpu_target - anim_gpu_usage_) * animation_alpha_;
    const uint64_t frame_time = MainGraphicsTime();
    UpdatePageTransition(frame_time);
    if (!settings_open_ || FeedbackProgress(settings_toggle_at_ms_, frame_time, kSettingsToggleSlideMs) >= 1.0f)
        settings_sliding_toggle_ = nullptr;
    if (!settings_open_ || FeedbackProgress(settings_saved_at_ms_, frame_time, kSettingsSavedFadeMs) >= 1.0f)
        settings_saved_at_ms_ = 0;
    UpdateDataPickerAnimation();
    if (active_tab_ == ActiveTab::Data) {
        if (data_chart_animation_started_ms_ == 0) {
            RestartDataChartAnimation();
        }
        const float elapsed_ms = static_cast<float>(GetTickCount64() - data_chart_animation_started_ms_);
        data_chart_progress_ = animate_navigation_ ? EaseInOutQuart(elapsed_ms / 400.0f) : 1.f;
    } else {
        data_chart_progress_ = 0.0f;
    }
    
    render_target_->BeginDraw();
    render_target_->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));

    D2D1_SIZE_F rt_size = render_target_->GetSize();
    render_size_ = rt_size;

#if defined(WATCHMAN_LICENSE_PREVIEW) || defined(WATCHMAN_LICENSE_ACTIVATION)
    using WatchmanLicense::Reveal;
    Reveal reveal = Reveal::Hidden;
    if (settings_open_ && settings_section_ == SettingsLayout::license) {
#ifndef WATCHMAN_RENDER_TESTING
        const bool on_activated_card = license_.page == WatchmanLicense::Page::Overview &&
            license_.Activated() && !license_.Busy();
        if ((license_.ShowOffer() || on_activated_card) && offer_feed_.Refresh(frame_time, license_.offer)) {
            if (license_.ShowOffer() || !license_.offer.spotlight_title.empty()) license_motion_ = {};
        }
#endif
        if (license_.ShowOffer()) {
            if (license_.offer.motion != WatchmanLicense::Motion::None) reveal = Reveal::Offer;
        } else if (license_.page == WatchmanLicense::Page::Overview && license_.Activated() && !license_.Busy()) {
            reveal = Reveal::ActivatedCard;
        }
    } else if (!settings_open_ && !welcome_tour_.IsOpen() && license_.Activated() && !license_.Busy()) {
        reveal = Reveal::Badge;
    }
    license_motion_.Advance(reveal, frame_time, animate_navigation_);
#endif

    // 1. Draw the single app-level gradient before every translucent surface.
    DrawAppBackground(rt_size);

    if (settings_open_) {
        settings_scroll_offset_ = wheel_scroll_.Advance(settings_scroll_offset_, settings_scroll_max_, frame_time);
        mouse_y_ = mouse_client_y_;
        update_footer_visible_ = false;
        DrawSettingsModal(rt_size, dash_snap, frame_time);
    } else {
        // 2. Render only the active tab inside the scrolling content viewport.
        const int active_tab_index = static_cast<int>(active_tab_);
        if (active_tab_ == ActiveTab::Network && reveal_speed_test_) {
            const auto network_layout = GetNetworkTabLayout(rt_size.width);
            const auto status = SpeedTestPresentation::GetStatus(speed.result.download_state, speed.result.upload_state,
                speed.result.upload_server_confirmed, !speed.result.error_message.empty(), !speed.result.warning_message.empty());
            const float height = !speed.Running() && status.notice ? 396.0f : network_layout.speed_test_h;
            content_bottoms_[active_tab_index] = (std::max)(content_bottoms_[active_tab_index], network_layout.speed_test_y + height + 20.0f);
            content_scroll_offsets_[active_tab_index] = SpeedTestView::RevealOffset(network_layout.speed_test_y, height + 20.0f,
                ContentViewportTop(), ContentViewportBottom(), CurrentContentScroll());
            if (!speed.Running()) reveal_speed_test_ = false;
        }
        // A collapsed panel or a removed GPU shortens the page immediately.
        // Bound the drawing transform and the hit targets before painting that frame.
        if (active_tab_ == ActiveTab::Dashboard) {
            content_bottoms_[active_tab_index] = GetDashboardLayout(rt_size.width,
                dashboard_network_details_open_, dashboard_system_info_open_, hide_hardware_gauges_,
                dash_snap.gpu.devices.size()).bottom;
            ClampContentScroll(active_tab_);
        }
        float& offset = content_scroll_offsets_[active_tab_index];
        offset = wheel_scroll_.Advance(offset, ContentScrollMax(active_tab_), frame_time);
        UpdateContentPointer();
        content_bottoms_[active_tab_index] = ContentViewportBottom();
        const D2D1_RECT_F content_clip = D2D1::RectF(
            0.0f,
            ContentViewportTop(),
            rt_size.width,
            ContentViewportBottom()
        );
        render_target_->PushAxisAlignedClip(content_clip, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
#ifdef WATCHMAN_RENDER_TESTING
        test_painted_offset_ = ContentDrawOffset();
#endif
        render_target_->SetTransform(D2D1::Matrix3x2F::Translation(0.0f, -ContentDrawOffset()));
#if defined(WATCHMAN_LICENSE_PREVIEW) || defined(WATCHMAN_LICENSE_ACTIVATION)
        if (LicensePaused() && active_tab_ != ActiveTab::Data && active_tab_ != ActiveTab::Tools) {
            render_target_->SetTransform(D2D1::Matrix3x2F::Identity());
            visible_app_rows_.clear();
            DrawLicensePause(rt_size);
        } else
#endif
        switch (active_tab_) {
        case ActiveTab::Dashboard:
            DrawDashboard(rt_size, dash_snap, net_snap, hist_snap);
            break;
        case ActiveTab::Data:
            DrawData(rt_size, hist_snap);
            break;
        case ActiveTab::Apps:
            DrawAppMonitor(rt_size, app_snap);
            break;
        case ActiveTab::Network:
            DrawNetworkHealth(rt_size, net_snap, dash_snap, speed);
            break;
        case ActiveTab::Tools:
            DrawTools(rt_size, hist_snap, diagnostics_snap);
            break;
        }
        render_target_->SetTransform(D2D1::Matrix3x2F::Identity());
        render_target_->PopAxisAlignedClip();

        ClampContentScroll(active_tab_);
        DrawContentScrollbar(rt_size);

        // 3. Draw Header and Footer Components after content clip so dividers stay solid
        DrawTitlebar(rt_size);
        DrawTabbar(rt_size);
        DrawStatusbar(rt_size, net_snap, dash_snap);
        if (hovered_titlebar_btn_ == 0 && !speed_consent_open_ && !speed_details_open_ &&
            !welcome_tour_.IsOpen() && !update_prompt_open_ && !popup_.Open()) {
            const auto controls = GetTitlebarLayout(rt_size.width);
            const float x = (controls.feedback_left + controls.feedback_right) * .5f;
            const auto hint = D2D1::RectF(x - 53, 44, x + 53, 70);
            render_target_->FillRoundedRectangle(D2D1::RoundedRect(hint, 8, 8), brush_text_primary_);
            render_target_->DrawText(L"Send feedback", 13, format_titlebar_button_, hint, brush_active_text_);
        }
    }
    if (speed_consent_open_ || speed_details_open_ || welcome_tour_.IsOpen() || update_prompt_open_) {
        mouse_y_ = mouse_client_y_;
    }
    if (speed_consent_open_ || speed_details_open_) DrawSpeedDialog(rt_size);
    const bool tour_animating = welcome_tour_.IsOpen() && DrawWelcomeTour(rt_size, frame_time);
    if (update_prompt_open_) DrawUpdatePrompt(rt_size);
    if (active_tab_ == ActiveTab::Apps && !settings_open_ && !popup_.Open() &&
        !welcome_tour_.IsOpen() && !update_prompt_open_ && GetTickCount64() < app_action_until_) {
        const auto area = D2D1::RectF(24, ContentViewportBottom()-54, rt_size.width-24, ContentViewportBottom()-12);
        render_target_->FillRoundedRectangle(D2D1::RoundedRect(area,16,16),brush_text_primary_);
        render_target_->DrawText(app_action_status_.c_str(),static_cast<UINT32>(app_action_status_.size()),
            format_theme_choice_,area,brush_active_text_,D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
    if (popup_.Open()) {
        if (welcome_tour_.IsOpen() || update_prompt_open_ || speed_consent_open_ || speed_details_open_) popup_.Close();
        else {
            render_target_->SetTransform(D2D1::Matrix3x2F::Identity());
            popup_.Paint(render_target_, dwrite_factory_, format_dashboard_value_, format_body_bold_,
                format_dashboard_note_, effective_theme_ == ThemeMode::Dark, rt_size);
        }
    }

    const bool dashboard_animating = active_tab_ == ActiveTab::Dashboard && !hide_hardware_gauges_ &&
        (std::abs(anim_cpu_usage_ - (CpuReadingAvailable(dash_snap) ? dash_snap.cpu_usage_percent : 0.0f)) > 0.1f ||
         std::abs(anim_ram_usage_ - ram_target) > 0.1f ||
         std::abs(anim_gpu_usage_ - gpu_target) > 0.1f);
    const bool data_animating = active_tab_ == ActiveTab::Data && (data_chart_progress_ < 1.0f || data_limit_animating_);
    const bool tab_animating = !settings_open_ && (dashboard_animating || data_animating || data_picker_animating_);
    bool settings_animating = settings_open_ && (settings_sliding_toggle_ || settings_saved_at_ms_);
#if defined(WATCHMAN_LICENSE_PREVIEW) || defined(WATCHMAN_LICENSE_ACTIVATION)
    settings_animating |= license_motion_.Running();
    settings_animating |= settings_open_ && settings_section_ == SettingsLayout::license &&
        animate_navigation_ && license_.Busy();
#endif
    main_animation_active_ = welcome_tour_.IsOpen() ? tour_animating :
        page_transition_started_ms_ != 0 || wheel_scroll_.Active() || tab_animating || settings_animating;
    HRESULT hr = render_target_->EndDraw();
    if (FAILED(hr)) {
        popup_.Close();
        ReleaseMainWindowResources();
        main_initialization_error_ = hr;
        main_graphics_retry_.Failed(MainGraphicsTime());
        main_animation_active_ = false;
        WatchmanStartupDiagnostics::Record("main-graphics", "presentation-failed", static_cast<uint32_t>(hr));
        DrawMainGraphicsFallback(hwnd);
    } else main_graphics_retry_.Succeeded(); // Only an accepted dashboard frame clears repeated device failures.
}

void AppRenderer::DrawWelcomeMonitorPreviews(const WatchmanWelcome::MonitorPreviews& previews, ID2D1SolidColorBrush* ink) {
    using namespace WatchmanWelcome;
    if (previews.scale <= 0) return;
    const auto color = [](COLORREF value, float alpha = 1.0f) {
        return D2D1::ColorF(GetRValue(value) / 255.0f, GetGValue(value) / 255.0f, GetBValue(value) / 255.0f, alpha);
    };
    D2D1_MATRIX_3X2_F previous{};
    render_target_->GetTransform(&previous);
    const auto at = [&](const Rect& bounds) {
        render_target_->SetTransform(D2D1::Matrix3x2F::Scale(previews.scale, previews.scale) *
            D2D1::Matrix3x2F::Translation(bounds.left, bounds.top) * previous);
    };
    const auto caption = [&](const Rect& bounds, const wchar_t* text) {
        at(bounds);
        render_target_->DrawText(text, static_cast<UINT32>(wcslen(text)), format_dashboard_note_,
            D2D1::RectF(0, 0, Width(bounds) / previews.scale, Height(bounds) / previews.scale),
            brush_text_secondary_, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    };
    const auto alignment_note = format_dashboard_note_->GetTextAlignment();
    format_dashboard_note_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    caption(previews.taskbar_label, taskbar_caption);
    caption(previews.floating_label, floating_caption);
    format_dashboard_note_->SetTextAlignment(alignment_note);

    const bool light = effective_theme_ == ThemeMode::Light;
    const COLORREF shadow = light ? RGB(255, 255, 255) : RGB(0, 0, 0);
    const auto draw = [&](const wchar_t* text, const auto& bounds, IDWriteTextFormat* format,
                          COLORREF value, bool with_shadow) {
        const auto rect = D2D1::RectF(static_cast<float>(bounds.left), static_cast<float>(bounds.top),
            static_cast<float>(bounds.right), static_cast<float>(bounds.bottom));
        const UINT32 length = static_cast<UINT32>(wcslen(text));
        if (with_shadow) {
            auto shadow_rect = rect;
            shadow_rect.top += 1;
            shadow_rect.bottom += 1;
            ink->SetColor(color(shadow, 0.90f));
            render_target_->DrawText(text, length, format, shadow_rect, ink, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        ink->SetColor(color(value));
        render_target_->DrawText(text, length, format, rect, ink, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    };

    // Use the real taskbar geometry, font, colors and two rows of numbers.
    const auto size = TaskbarWidgetLayout::PreferredSize(TaskbarWidgetMode::All, false, 36, 96);
    const auto taskbar = TaskbarWidgetLayout::Get(size.width, size.height, TaskbarWidgetMode::All, false, 96);
    at(previews.taskbar);
    ink->SetColor(D2D1::ColorF(light ? 0xF3F3F3 : 0x202020));
    render_target_->FillRoundedRectangle(D2D1::RoundedRect(
        D2D1::RectF(0, 0, static_cast<float>(size.width), static_cast<float>(size.height)), 4, 4), ink);
    const auto alignment = format_widget_->GetTextAlignment();
    format_widget_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    const COLORREF values = light ? RGB(38, 49, 58) : RGB(255, 255, 255);
    draw(L"\u2191", taskbar.upload_arrow, format_widget_, light ? RGB(209, 63, 131) : RGB(240, 125, 172), true);
    draw(L"\u2193", taskbar.download_arrow, format_widget_, light ? RGB(0, 120, 212) : RGB(99, 214, 255), true);
    auto upload = taskbar.upload_value;
    upload.right = taskbar.upload_unit.right;
    auto download = taskbar.download_value;
    download.right = taskbar.download_unit.right;
    draw(sample_upload, upload, format_widget_, values, true);
    draw(sample_download, download, format_widget_, values, true);
    const COLORREF cpu = light ? RGB(164, 95, 0) : RGB(243, 182, 74);
    const COLORREF memory = light ? RGB(22, 122, 56) : RGB(134, 217, 108);
    draw(L"CPU", taskbar.cpu_label, format_widget_, cpu, true);
    draw(sample_cpu, taskbar.cpu_value, format_widget_, cpu, true);
    draw(L"MEM", taskbar.memory_label, format_widget_, memory, true);
    draw(sample_memory, taskbar.memory_value, format_widget_, memory, true);
    format_widget_->SetTextAlignment(alignment);

    // Match the real default floating monitor, including its CPU/memory row.
    at(previews.floating);
    const int floating_width = FloatingMonitorLayout::Width(FloatingMonitorLayout::default_font_size);
    const int floating_height = FloatingMonitorLayout::Height();
    ink->SetColor(color(FloatingMonitorLayout::panel_background_color, 0.92f));
    render_target_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0, 0,
        static_cast<float>(floating_width), static_cast<float>(floating_height)), 6, 6), ink);
    const auto floating = FloatingMonitorLayout::Get(floating_width, floating_height);
    const COLORREF white = FloatingMonitorLayout::default_text_color;
    draw(L"UP", floating.upload_label, format_floating_preview_, white, false);
    draw(sample_upload, floating.upload_value, format_floating_preview_, white, false);
    draw(L"DN", floating.download_label, format_floating_preview_, white, false);
    draw(sample_download, floating.download_value, format_floating_preview_, white, false);
    draw(L"CPU", floating.cpu_label, format_floating_preview_, white, false);
    draw(sample_cpu, floating.cpu_value, format_floating_preview_, white, false);
    draw(L"MEM", floating.memory_label, format_floating_preview_, white, false);
    draw(sample_memory, floating.memory_value, format_floating_preview_, white, false);
    render_target_->SetTransform(previous);
}

void AppRenderer::DrawSpeedDialog(D2D1_SIZE_F rt_size) {
    const auto dialog = SpeedTestPresentation::GetDialog(rt_size.width, rt_size.height);
    ID2D1SolidColorBrush* overlay = nullptr;
    if (SUCCEEDED(render_target_->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.65f), &overlay))) {
        render_target_->FillRectangle(D2D1::RectF(0, 0, rt_size.width, rt_size.height), overlay);
        overlay->Release();
    }
    ID2D1SolidColorBrush* surface = nullptr;
    auto surface_color = palette_.CardBackground;
    surface_color.a = 1.0f;
    if (SUCCEEDED(render_target_->CreateSolidColorBrush(surface_color, &surface))) {
        render_target_->FillRoundedRectangle(D2D1::RoundedRect(dialog.card, 16.0f, 16.0f), surface);
        surface->Release();
    }
    render_target_->DrawRoundedRectangle(D2D1::RoundedRect(dialog.card, 16.0f, 16.0f), brush_card_border_, 1.0f);
    const wchar_t* title = speed_consent_open_ ? L"Run a speed test?" : L"Measurement details";
    render_target_->DrawText(title, static_cast<UINT32>(wcslen(title)), format_dashboard_value_, dialog.title, brush_text_primary_);
    std::wstring text;
    auto body = dialog.body;
    if (speed_consent_open_) {
        text = SpeedTestPresentation::consent_text;
    } else {
        body.bottom = dialog.cancel.top - 18.0f;
        if (!speed_details_result_.error_message.empty()) text = L"Errors\n" + speed_details_result_.error_message;
        if (!speed_details_result_.warning_message.empty()) {
            if (!text.empty()) text += L"\n\n";
            text += L"Measurement notes\n" + speed_details_result_.warning_message;
        }
        if (text.empty()) text = L"A measurement did not complete normally. No further details were returned.";
    }
    // The compact app-row format is NO_WRAP. Copy it into an explicitly
    // wrapped, measured paragraph rather than silently clipping the privacy
    // disclosure (or long error details) at the right edge of the dialog.
    SettingsText::Paragraph paragraph;
    if (SUCCEEDED(SettingsText::CreateParagraph(dwrite_factory_, format_app_body_, text.c_str(),
            body.right - body.left, paragraph))) {
        speed_details_scroll_max_ = std::max(0.0f, paragraph.height - (body.bottom - body.top));
        speed_details_scroll_ = std::clamp(speed_details_scroll_, 0.0f, speed_details_scroll_max_);
        render_target_->PushAxisAlignedClip(body, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        render_target_->DrawTextLayout(D2D1::Point2F(body.left, body.top - speed_details_scroll_),
            paragraph.layout.Get(), brush_text_secondary_);
        render_target_->PopAxisAlignedClip();
        if (speed_details_scroll_max_ > 0.0f) {
            render_target_->DrawText(L"Scroll for more", 15, format_dashboard_note_,
                D2D1::RectF(body.left, body.bottom, body.right, body.bottom + 16.0f), brush_text_secondary_);
        }
    }
    const auto button = [&](const D2D1_RECT_F& rect, const wchar_t* label, bool primary) {
        render_target_->FillRoundedRectangle(D2D1::RoundedRect(rect, 9.0f, 9.0f), primary ? brush_action_bg_ :
            (IsPointInside(rect, mouse_x_, mouse_y_) ? brush_hover_ : brush_popup_bg_));
        render_target_->DrawRoundedRectangle(D2D1::RoundedRect(rect, 9.0f, 9.0f), brush_card_border_, 1.0f);
        render_target_->DrawText(label, static_cast<UINT32>(wcslen(label)), format_limit_button_, rect,
            primary ? brush_tooltip_text_ : brush_text_primary_);
    };
    if (speed_consent_open_) {
        button(dialog.privacy, L"Read M-Lab privacy policy", false);
        button(dialog.cancel, L"Cancel", false);
        button(dialog.confirm, L"Agree & run", true);
    } else {
        button(dialog.cancel, L"Close", false);
    }
}

void AppRenderer::DrawTitlebar(D2D1_SIZE_F rt_size) {
    D2D1_RECT_F bar_rect = D2D1::RectF(0.0f, 0.0f, rt_size.width, UIStyle::TITLEBAR_HEIGHT);
    render_target_->FillRectangle(bar_rect, brush_sidebar_bg_);

    const TitlebarLayout layout = GetTitlebarLayout(rt_size.width);

    const D2D1_RECT_F logo_rect = D2D1::RectF(10.0f, 10.0f, 38.0f, 38.0f);
    if (titlebar_logo_bitmap_) {
        render_target_->DrawBitmap(
            titlebar_logo_bitmap_,
            logo_rect,
            1.0f,
            D2D1_BITMAP_INTERPOLATION_MODE_LINEAR
        );
    }

    render_target_->DrawText(L"WATCHMAN", 8, format_titlebar_title_,
        D2D1::RectF(45, 10, 132, 38), brush_text_primary_);
#if defined(WATCHMAN_LICENSE_PREVIEW) || defined(WATCHMAN_LICENSE_ACTIVATION)
    DrawLicenseBadge(rt_size.width);
#endif
    brush_card_border_->SetOpacity(effective_theme_ == ThemeMode::Light ? .2f : 1.f);
    render_target_->DrawLine(D2D1::Point2F(layout.minimize_left - 4.5f, 15),
        D2D1::Point2F(layout.minimize_left - 4.5f, 33), brush_card_border_);
    brush_card_border_->SetOpacity(1.f);
    const auto feed_rect = D2D1::RectF(layout.feedback_left, 8, layout.feedback_right, 40);
    const float fx = feed_rect.left + 9;
    const bool feedback_hot = hovered_titlebar_btn_ == 0;
    auto* feedback_ink = feedback_hot ? brush_active_text_ : brush_text_primary_;
    if (feedback_hot) render_target_->FillRoundedRectangle(D2D1::RoundedRect(feed_rect, 16, 16), brush_text_primary_);
    render_target_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(fx,17.5f,fx+14,28.5f),3,3),
        feedback_ink,1.3f);
    render_target_->DrawLine(D2D1::Point2F(fx+6,28.5f),D2D1::Point2F(fx+2.5f,32),feedback_ink,1.3f);
    for (int i=0; i<3; ++i) render_target_->FillEllipse(
        D2D1::Ellipse(D2D1::Point2F(fx+3.5f+3.5f*i,23),.85f,.85f),feedback_ink);
    const float action_center_y = (feed_rect.top + feed_rect.bottom) / 2.0f;
    const auto draw_action = [&](float left, int hover_index, VectorIcon icon) {
        const D2D1_RECT_F rect = D2D1::RectF(left, 8.0f, left + layout.action_size, 40.0f);
        const bool hot = hovered_titlebar_btn_ == hover_index;
        const bool invert = hot && hover_index <= 3;
        const auto button = D2D1::RoundedRect(rect, 16.f, 16.f);
        if (hot) render_target_->FillRoundedRectangle(button, invert ? brush_text_primary_ : brush_hover_);

        const float center_x = left + layout.action_size / 2.0f;
        if (hover_index == 4) {
            render_target_->DrawLine(
                D2D1::Point2F(center_x - 5.0f, 24.0f),
                D2D1::Point2F(center_x + 5.0f, 24.0f),
                brush_text_primary_,
                1.2f
            );
        } else if (hover_index == 5) {
            render_target_->DrawLine(D2D1::Point2F(center_x - 5.0f, 19.0f), D2D1::Point2F(center_x + 5.0f, 29.0f), brush_text_primary_, 1.2f);
            render_target_->DrawLine(D2D1::Point2F(center_x + 5.0f, 19.0f), D2D1::Point2F(center_x - 5.0f, 29.0f), brush_text_primary_, 1.2f);
        } else {
            const float icon_half = icon == VectorIcon::Gear ? 8.0f : 7.0f;
            DrawVectorIcon(
                render_target_,
                icon,
                D2D1::RectF(center_x - icon_half, action_center_y - icon_half,
                    center_x + icon_half, action_center_y + icon_half),
                invert ? brush_active_text_ : brush_text_primary_,
                1.2f
            );
        }
    };
    draw_action(layout.globe_left, 1, VectorIcon::Globe);
    draw_action(layout.gear_left, 2, VectorIcon::Gear);
    draw_action(layout.theme_left, 3, effective_theme_ == ThemeMode::Light ? VectorIcon::Moon : VectorIcon::Sun);
    draw_action(layout.minimize_left, 4, VectorIcon::Close);
    draw_action(layout.close_left, 5, VectorIcon::Close);

}

void AppRenderer::DrawTabbar(D2D1_SIZE_F rt_size) {
    float bar_y = UIStyle::TITLEBAR_HEIGHT;
    D2D1_RECT_F bar_rect = D2D1::RectF(0.0f, bar_y, rt_size.width, bar_y + UIStyle::TABBAR_HEIGHT);
    render_target_->FillRectangle(bar_rect, brush_sidebar_bg_);

    const float bottom = bar_y + UIStyle::TABBAR_HEIGHT;
    render_target_->DrawLine(D2D1::Point2F(0, bottom + .5f),
        D2D1::Point2F(rt_size.width, bottom + .5f), brush_card_border_);
    const TabbarLayout layout = GetTabbarLayout(rt_size.width);

    for (int i = 0; i < 5; ++i) {
        bool is_selected = (active_tab_ == static_cast<ActiveTab>(i));
        bool is_hovered = (hovered_tab_item_ == i);
        const float tab_left = layout.items[i].left;
        const float tab_width = layout.items[i].width;
        // Let the capsule settle with the page. Labels and click targets stay fixed.
        const float inset = is_selected ? std::min(page_translation_y_ * .75f,
            std::max(0.f, (tab_width - tab_label_widths_[i] - 30) * .5f)) : 0.f;
        const auto rect = D2D1::RectF(tab_left + inset, bar_y + 3, tab_left + tab_width - inset, bottom - 5);
        if (is_selected || is_hovered) {
            render_target_->FillRoundedRectangle(D2D1::RoundedRect(rect, 14.5f, 14.5f),
                is_selected ? brush_text_primary_ : brush_hover_);
        }
        auto* ink = is_selected ? brush_active_text_ : is_hovered ? brush_text_primary_ : brush_text_secondary_;
        const float center = (rect.top + rect.bottom) * .5f;
        const float x = std::round(tab_left + (tab_width - tab_label_widths_[i] - 20) * .5f);
        DrawTauriTabIcon(render_target_, i, x, center - 7.5f, ink);
        render_target_->DrawText(MainContentLayout::tab_names[i], static_cast<UINT32>(wcslen(MainContentLayout::tab_names[i])), format_tab_,
            D2D1::RectF(x + 20, rect.top, rect.right, rect.bottom), ink);
    }
}

void AppRenderer::DrawStatusbar(D2D1_SIZE_F rt_size, const NetworkSnapshot& net_snap, const DashboardSnapshot& dash_snap) {
    update_footer_visible_ = false;
    float bar_y = rt_size.height - UIStyle::STATUSBAR_HEIGHT;
    D2D1_RECT_F bar_rect = D2D1::RectF(0.0f, bar_y, rt_size.width, rt_size.height);
    render_target_->FillRectangle(bar_rect, brush_sidebar_bg_);

    // Divider top line
    render_target_->DrawLine(
        D2D1::Point2F(0.0f, bar_y),
        D2D1::Point2F(rt_size.width, bar_y),
        brush_card_border_,
        1.0f
    );

#if defined(WATCHMAN_LICENSE_PREVIEW) || defined(WATCHMAN_LICENSE_ACTIVATION)
    if (LicensePaused() && dash_snap.history_save_error.empty()) {
#ifdef WATCHMAN_LICENSE_ACTIVATION
        const auto text = std::wstring(L"Monitoring paused  /  Saved history and export available");
#else
        const auto text = std::wstring(L"Live displays paused  /  Background recording continues");
#endif
        render_target_->DrawText(text.c_str(),static_cast<UINT32>(text.size()),format_status_,
            D2D1::RectF(16,bar_y,rt_size.width-16,rt_size.height),brush_text_secondary_,D2D1_DRAW_TEXT_OPTIONS_CLIP);
        return;
    }
#endif
    // Only transient startup/widget problems replace the ordinary footer.
    // Full status and numeric errors are available from the tray on demand.
    if (!runtime_status_.empty() && dash_snap.history_save_error.empty()) {
        const auto text_bounds = D2D1::RectF(16.0f, bar_y + 1.0f, rt_size.width - 16.0f, rt_size.height - 1.0f);
        render_target_->DrawText(runtime_status_.c_str(), static_cast<UINT32>(runtime_status_.size()),
            format_status_, text_bounds, brush_text_primary_, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        return;
    }

    // Tauri keeps this footer compact: an 8px dot, 10px label, and mono uptime.
    const bool is_connected = net_snap.is_connected;
    ID2D1SolidColorBrush* status_dot_brush = brush_accent_sys_;
    if (!is_connected) {
        render_target_->CreateSolidColorBrush(D2D1::ColorF(1.0f, 0.2f, 0.2f), &status_dot_brush);
    }

    render_target_->FillEllipse(
        D2D1::Ellipse(
            D2D1::Point2F(20.0f, bar_y + UIStyle::STATUSBAR_HEIGHT / 2.0f),
            4.0f,
            4.0f
        ),
        status_dot_brush
    );

    const bool history_failed = !dash_snap.history_save_error.empty();
        const std::wstring status_wstr = history_failed ? L"History unsaved"
            : (is_connected ? L"Connected" : L"Disconnected");
    const D2D1_RECT_F conn_rect = D2D1::RectF(32.0f, bar_y + 1.0f, 160.0f, rt_size.height - 1.0f);
    render_target_->DrawText(status_wstr.c_str(), static_cast<UINT32>(status_wstr.length()), format_status_, conn_rect, history_failed && effective_theme_ == ThemeMode::Dark ? brush_limit_warning_ : brush_text_primary_);

    if (!is_connected) {
        status_dot_brush->Release();
    }

    const uint64_t uptime_sec = dash_snap.uptime_seconds;
    const int hours = static_cast<int>(uptime_sec / 3600);
    const int mins = static_cast<int>((uptime_sec % 3600) / 60);

    std::wstringstream ss;
    ss << L"Uptime  " << hours << L"h " << mins << L"m";

    const D2D1_RECT_F uptime_rect = D2D1::RectF(rt_size.width - 140.0f, bar_y + 1.0f, rt_size.width - 16.0f, rt_size.height - 1.0f);
    render_target_->DrawText(ss.str().c_str(), static_cast<UINT32>(ss.str().length()), format_status_mono_, uptime_rect, brush_text_primary_);

    if (update_notice_.Available()) {
        const auto link = WatchmanUpdates::Presentation::FooterLink(rt_size.width, rt_size.height);
        if (link.right - link.left >= 120) {
            update_footer_visible_ = true;
            const auto* label = WatchmanUpdates::Presentation::FooterText(rt_size.width);
            ID2D1SolidColorBrush* link_brush = brush_accent_dl_;
            if (effective_theme_ == ThemeMode::Light) {
                ID2D1SolidColorBrush* contrast = nullptr;
                if (SUCCEEDED(render_target_->CreateSolidColorBrush(D2D1::ColorF(0x165CC5), &contrast))) link_brush = contrast;
            }
            render_target_->DrawText(label, static_cast<UINT32>(wcslen(label)), format_update_footer_,
                D2D1::RectF(link.left, link.top, link.right, link.bottom), link_brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
            if (link_brush != brush_accent_dl_) link_brush->Release();
        }
    }
}

void AppRenderer::FormatSpeedWithUnit(double bytesPerSec, std::wstring& valStr, std::wstring& unitStr) {
    double val = std::max(0.0, bytesPerSec);
    std::wstring units[] = { L"B/s", L"KB/s", L"MB/s", L"GB/s", L"TB/s" };
    double div = 1024.0;
    if (use_bits_per_second_) {
        val *= 8.0;
        units[0] = L"bps";
        units[1] = L"Kbps";
        units[2] = L"Mbps";
        units[3] = L"Gbps";
        units[4] = L"Tbps";
        div = 1000.0;
    }

    std::wstringstream ss;
    ss << std::fixed;

    if (val < (div * div)) {
        // Less than 1MB/s -> format as KB/s with 1 decimal place
        ss << std::setprecision(1) << (val / div);
        valStr = ss.str();
        unitStr = units[1];
    } else if (val < (div * div * div)) {
        // Less than 1GB/s -> format as MB/s with 2 decimal places
        ss << std::setprecision(2) << (val / (div * div));
        valStr = ss.str();
        unitStr = units[2];
    } else {
        ss << std::setprecision(2) << (val / (div * div * div));
        valStr = ss.str();
        unitStr = units[3];
    }
}

void AppRenderer::DrawDashboard(
    D2D1_SIZE_F rt_size,
    const DashboardSnapshot& dash_snap,
    const NetworkSnapshot& net_snap,
    const TrafficHistorySnapshot& hist_snap
) {
    const DashboardLayout layout = GetDashboardLayout(
        rt_size.width,
        dashboard_network_details_open_,
        dashboard_system_info_open_,
        hide_hardware_gauges_, dash_snap.gpu.devices.size()
    );
    const float start_x = layout.start_x;
    const float content_w = layout.content_w;
    const auto is_hovered = [this](const D2D1_RECT_F& rect) {
        return mouse_x_ >= rect.left && mouse_x_ <= rect.right &&
               mouse_y_ >= rect.top && mouse_y_ <= rect.bottom;
    };
    using namespace D2D1;
    const bool dark = effective_theme_ == ThemeMode::Dark;
    const bool ready = WatchmanLiveReadings::NetworkReady(dash_snap);
    const bool history_failed = !dash_snap.history_save_error.empty();
    const auto draw_speed_card = [&](bool upload, ID2D1SolidColorBrush* accent, double bps) {
        const float width = (content_w - 12) / 2;
        const float left = start_x + (upload ? width + 12 : 0);
        const float top = layout.start_y;
        const auto card = RectF(left, top, left + width, top + layout.speed_h);
        const auto outline = RoundedRect(card, 20, 20);
        brush_card_bg_->SetOpacity(dark ? .96f : .68f);
        render_target_->FillRoundedRectangle(outline, brush_card_bg_);
        brush_card_bg_->SetOpacity(1);
        render_target_->DrawRoundedRectangle(outline, brush_card_border_);

        const float x = left + 30, y = top + 29, dir = upload ? -1.f : 1.f;
        accent->SetOpacity(dark ? .16f : .11f);
        render_target_->FillEllipse(Ellipse(Point2F(x,y), 14,14), accent);
        accent->SetOpacity(1);
        const auto tip = Point2F(x, y + dir * 6);
        render_target_->DrawLine(Point2F(x, y - dir * 6), tip, accent, 2);
        render_target_->DrawLine(Point2F(x - 5.5f,y), tip, accent, 2);
        render_target_->DrawLine(Point2F(x + 5.5f,y), tip, accent, 2);
        render_target_->DrawText(upload ? L"Upload" : L"Download", upload ? 6 : 8, format_speed_label_,
            RectF(x + 23, y - 12, card.right - 12, y + 12), brush_text_primary_);

        // Do not reshape text on hover, gauge animation or wheel paints.
        const float available = width - 32;
        const double rate = ready ? bps : -1;
        auto& label = speed_labels_[upload ? 1 : 0];
        if (!label.line || label.bps != rate || label.width != available || label.bits != use_bits_per_second_) {
            label = {};
            label.bps = rate;
            label.width = available;
            label.bits = use_bits_per_second_;
            std::wstring value = L"--", unit;
            if (ready) FormatSpeedWithUnit(bps / 8, value, unit);
            const auto text = unit.empty() ? value : value + L" " + unit;
            if (SUCCEEDED(dwrite_factory_->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()),
                    format_large_speed_, available, 52, &label.line))) {
                // Mixed-size runs share one baseline. Reserve the full unit at narrow widths.
                const auto numbers = static_cast<UINT32>(value.size());
                if (!unit.empty()) {
                    const DWRITE_TEXT_RANGE suffix{numbers, static_cast<UINT32>(text.size()) - numbers};
                    label.line->SetFontSize(format_unit_speed_->GetFontSize(), suffix);
                    label.line->SetDrawingEffect(brush_text_secondary_, suffix);
                }
                DWRITE_TEXT_METRICS metrics{};
                if (SUCCEEDED(label.line->GetMetrics(&metrics)) && metrics.width > available && available > 50) {
                    label.line->SetFontSize(format_large_speed_->GetFontSize() * (available - 50) / (metrics.width - 50),
                        DWRITE_TEXT_RANGE{0, numbers});
                }
            }
        }
        if (label.line) render_target_->DrawTextLayout(Point2F(left + 16, top + 44), label.line.Get(), brush_text_primary_);
    };
    draw_speed_card(false, brush_accent_dl_, dash_snap.download_speed_bps);
    draw_speed_card(true, brush_accent_ul_, dash_snap.upload_speed_bps);

    const auto draw_totals = [&](bool session, uint64_t down, uint64_t up) {
        const float top = session ? layout.session_y : layout.snapshot_y;
        const float height = session ? layout.session_h : layout.snapshot_h;
        const float right = start_x + content_w - 16, left = start_x + 16;
        const auto card = RectF(start_x, top, start_x + content_w, top + height);
        DrawCard(card, false, session ? CardSurface::Session : CardSurface::Snapshot);
        const float button_width = session ? 106 : DashboardUsageChipWidth(dashboard_usage_period_idx_);
        const float by = top + (session ? 13 : 14);
        const auto button = RectF(right - button_width, by, right, by + 28);
        const bool hot = is_hovered(button);
        const auto round = RoundedRect(button, 14, 14);
        render_target_->FillRoundedRectangle(round, hot ? brush_text_primary_ : brush_hover_);
        render_target_->DrawRoundedRectangle(round, brush_card_border_);
        auto* ink = hot ? brush_active_text_ : brush_text_primary_;
        const auto* action = session ? L"Reset session" : DashboardUsagePeriodLabel(dashboard_usage_period_idx_);
        render_target_->DrawText(action, static_cast<UINT32>(wcslen(action)), format_data_filter_,
            RectF(button.left, by, right - (session ? 0 : 15), by + 28), ink);
        if (!session) {
            const float y = by + 14;
            render_target_->DrawLine(Point2F(right - 17,y - 3),Point2F(right - 14,y),ink,1.4f);
            render_target_->DrawLine(Point2F(right - 14,y),Point2F(right - 17,y + 3),ink,1.4f);
        }
        const auto* title = session ? L"Current session" : L"Usage snapshot";
        const auto* note = session ? L"Since launch or last reset" :
            history_failed ? L"Unable to save history. Retrying..." : L"Saved history updates periodically";
        render_target_->DrawText(title, static_cast<UINT32>(wcslen(title)), format_body_bold_,
            RectF(left, top + 12, button.left - 6, top + 32), brush_text_primary_);
        render_target_->DrawText(note, static_cast<UINT32>(wcslen(note)), format_dashboard_note_,
            RectF(left, top + 31, button.left - 6, top + 49), brush_text_secondary_);

        const float row = top + (height - 132) / 2 + 59.5f;
        brush_card_border_->SetOpacity(dark ? 1.f : .16f);
        render_target_->DrawLine(Point2F(left, row), Point2F(right, row), brush_card_border_);
        brush_card_border_->SetOpacity(1.f);
        const float column = (right - left + 12) / 3;
        const auto stat = [&](int i, const wchar_t* label, uint64_t bytes, ID2D1SolidColorBrush* dot) {
            const float x = left + column * i;
            if (dot) render_target_->FillEllipse(Ellipse(Point2F(x + 3, row + 21), 3, 3), dot);
            render_target_->DrawText(label, static_cast<UINT32>(wcslen(label)), format_dashboard_note_,
                RectF(x + (dot ? 12 : 0), row + 11, x + column, row + 31), brush_text_secondary_);
            const auto text = FormatBytes(bytes);
            auto* format = column < 148 && text.size() > 8 ? format_values_ : format_dashboard_value_;
            if (format == format_values_) format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            render_target_->DrawText(text.c_str(), static_cast<UINT32>(text.size()), format,
                RectF(x, row + 29, x + column - 4, row + 59), brush_text_primary_);
            if (format == format_values_) format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        };
        stat(0, L"Download", down, brush_accent_dl_);
        stat(1, L"Upload", up, brush_accent_ul_);
        stat(2, L"Total", down + up, nullptr);
    };
    draw_totals(true, dash_snap.session_download_bytes, dash_snap.session_upload_bytes);
    const auto usage = GetDashboardUsageTotals(dashboard_usage_period_idx_, hist_snap, dash_snap);
    draw_totals(false, usage.download, usage.upload);

    const auto status_rect = RectF(start_x, layout.status_y, start_x + content_w, layout.status_y + layout.status_h);
    const auto status = RoundedRect(status_rect, 17, 17);
    auto* indicator = history_failed ? brush_accent_ul_ : ready ? brush_accent_sys_ : brush_limit_warning_;
    indicator->SetOpacity(dark ? .11f : .075f);
    render_target_->FillRoundedRectangle(status, indicator);
    const auto point = Point2F(start_x + 28, layout.status_y + 30);
    indicator->SetOpacity(.16f);
    render_target_->FillEllipse(Ellipse(point, 11,11), indicator);
    indicator->SetOpacity(1);
    render_target_->FillEllipse(Ellipse(point, 5,5), indicator);
    const std::wstring status_title = history_failed ? L"History save failed" : ready ? L"Monitoring" : L"Starting";
    const std::wstring status_note = history_failed
        ? L"Unsaved usage is in memory. Keep Watchman open."
        : ready ? L"Traffic is measured on the selected adapter."
        : L"Waiting for the first monitoring sample.";
    render_target_->DrawText(status_title.c_str(), static_cast<UINT32>(status_title.size()), format_body_bold_,
        RectF(start_x + 51, layout.status_y + 10, status_rect.right - 12, layout.status_y + 31), brush_text_primary_);
    render_target_->DrawText(status_note.c_str(), static_cast<UINT32>(status_note.size()), format_dashboard_note_,
        RectF(start_x + 51, layout.status_y + 30, status_rect.right - 12, layout.status_y + 50), brush_text_secondary_);

    if (!hide_hardware_gauges_) {
    const float gauge_gap = 10.0f;
    const float gauge_w = (content_w - gauge_gap * 2.0f) / 3.0f;
    const auto draw_gauge_card = [&](int index,
                                     float display_value,
                                     float animated_fill_value,
                                     const wchar_t* label,
                                     const std::wstring& subtitle,
                                     D2D1_COLOR_F fill_color,
                                     bool available = true) {
        const float left = start_x + static_cast<float>(index) * (gauge_w + gauge_gap);
        const D2D1_RECT_F card = D2D1::RectF(left, layout.gauges_y, left + gauge_w, layout.gauges_y + layout.gauges_h);
        DrawCard(card, false);
        if (is_hovered(card)) render_target_->FillRoundedRectangle(RoundedRect(card, 18, 18), brush_hover_);
        std::wstringstream value_stream;
        value_stream << std::fixed << std::setprecision(0) << std::clamp(display_value, 0.0f, 100.0f) << L"%";
        DrawRadialGauge(
            D2D1::Point2F(left + gauge_w / 2.0f, layout.gauges_y + 53.0f),
            34.0f,
            available ? animated_fill_value / 100.0f : 0.0f,
            fill_color,
            available ? value_stream.str() : L"--",
            label
        );
        render_target_->DrawText(subtitle.c_str(), static_cast<UINT32>(subtitle.size()), format_data_label_, D2D1::RectF(left + 8.0f, layout.gauges_y + 119.0f, left + gauge_w - 8.0f, layout.gauges_y + 137.0f), brush_text_secondary_);
    };

    const auto sensor_now = GetTickCount64();
    const auto& cpu_temperature = dash_snap.temperatures.readings[static_cast<size_t>(WatchmanSensors::Kind::Cpu)];
    const auto& gpu = dash_snap.gpu.Selected(monitored_gpu_id_);
    const auto compact_temperature = [&](const WatchmanSensors::Reading& reading) {
        return WatchmanSensors::Fresh(reading, sensor_now) ? WatchmanSensors::Format(reading, sensor_now) : L"--\u00B0C";
    };
    const std::wstring cpu_subtitle = compact_temperature(cpu_temperature) + L" \u00B7 " +
        (dash_snap.cpu_core_count > 0 ? std::to_wstring(dash_snap.cpu_core_count) + L" threads" : L"-- threads");
    std::wstringstream ram_stream;
    ram_stream << std::fixed << std::setprecision(1)
               << static_cast<double>(dash_snap.ram_used_bytes) / (1024.0 * 1024.0 * 1024.0)
               << L" / "
               << static_cast<double>(dash_snap.ram_total_bytes) / (1024.0 * 1024.0 * 1024.0)
               << L" GB";
    const std::wstring gpu_subtitle = compact_temperature(gpu.temperature) + L" \u00B7 " + gpu.active_engine;
    draw_gauge_card(0, dash_snap.cpu_usage_percent, anim_cpu_usage_, L"CPU", cpu_subtitle, palette_.AccentSystem,
        CpuReadingAvailable(dash_snap));
    draw_gauge_card(1, dash_snap.ram_usage_percent, anim_ram_usage_, L"RAM", WatchmanLiveReadings::MemoryReady(dash_snap, sensor_now) ? ram_stream.str() : L"Waiting for reading",
        palette_.AccentDownload, WatchmanLiveReadings::MemoryReady(dash_snap, sensor_now));
    draw_gauge_card(2, gpu.percent_used, anim_gpu_usage_, L"GPU", gpu_subtitle, D2D1::ColorF(dark ? 0xC19AFB : 0x8954D9),
        WatchmanLiveReadings::GpuReady(dash_snap, monitored_gpu_id_));
    }

    // Expensive strings (adapter details, temperatures and uptime) are only
    // needed while the corresponding disclosure is expanded.
    std::vector<std::pair<std::wstring, std::wstring>> network_rows, system_rows;
    if (dashboard_network_details_open_) {
        network_rows = {
            { L"INTERFACE", net_snap.is_connected ? TruncateDashboardText(net_snap.active_adapter_name) : L"No network found" },
            { L"TYPE", net_snap.is_connected ? net_snap.active_adapter_type : L"N/A" },
            { L"IP ADDRESS", net_snap.is_connected ? net_snap.local_ip : L"N/A" },
            { L"SUBNET MASK", net_snap.is_connected ? net_snap.subnet_mask : L"N/A" },
            { L"IPV6", net_snap.is_connected ? TruncateDashboardText(net_snap.ipv6_address) : L"N/A" },
            { L"MAC ADDRESS", net_snap.is_connected ? net_snap.mac_address : L"N/A" },
            { L"SPEED", net_snap.is_connected ? FormatDashboardLinkSpeed(net_snap.link_speed_bps) : L"N/A" },
            { L"STATUS", net_snap.is_connected ? L"Up" : L"Disconnected" },
            { L"DHCP", net_snap.is_connected ? (net_snap.dhcp_enabled ? L"Yes" : L"No") : L"N/A" },
        };
    }
    const auto& selected_gpu = dash_snap.gpu.Selected(monitored_gpu_id_);
    const auto gpu_summary = [&](const WatchmanGpu::Device& device) {
        const auto percent = device.available ? std::to_wstring(static_cast<int>(std::round(device.percent_used))) + L"%" : L"--";
        return percent + L" \u00B7 " + WatchmanSensors::Format(device.temperature, GetTickCount64()) +
            L" \u00B7 " + device.active_engine;
    };
    if (dashboard_system_info_open_) {
        std::wstringstream cpu_speed;
        if (dash_snap.cpu_speed_ghz > 0.0f) {
            cpu_speed << std::fixed << std::setprecision(2) << dash_snap.cpu_speed_ghz << L" GHz";
        } else {
            cpu_speed << L"N/A";
        }
        const auto temperature_detail = [&](WatchmanSensors::Kind kind) {
            const auto& reading = dash_snap.temperatures.readings[static_cast<size_t>(kind)];
            const auto now = GetTickCount64();
            if (!WatchmanSensors::Fresh(reading, now)) return std::wstring(L"Unavailable - see Settings > Alerts");
            const auto& label = kind == WatchmanSensors::Kind::Gpu && !reading.hardware_name.empty()
                ? reading.hardware_name : reading.sensor_name;
            return WatchmanSensors::Format(reading, now, 1) + L" \u00B7 " + label + L" \u00B7 " + reading.source;
        };
        system_rows = {
            { L"OS", TruncateDashboardText(dash_snap.os_name) },
            { L"ARCHITECTURE", dash_snap.architecture },
            { L"HOSTNAME", dash_snap.hostname },
            { L"CPU", TruncateDashboardText(dash_snap.cpu_name) },
            { L"CPU THREADS", dash_snap.cpu_core_count > 0 ? std::to_wstring(dash_snap.cpu_core_count) : L"N/A" },
            { L"CPU SPEED", cpu_speed.str() },
            { L"CPU TEMPERATURE (MAX)", temperature_detail(WatchmanSensors::Kind::Cpu) },
            { L"GPU TEMPERATURE (MAX)", temperature_detail(WatchmanSensors::Kind::Gpu) },
            { L"DISK TEMPERATURE (MAX)", temperature_detail(WatchmanSensors::Kind::Disk) },
            { L"MAINBOARD TEMPERATURE", temperature_detail(WatchmanSensors::Kind::Mainboard) },
            { L"SENSOR BACKEND", dash_snap.temperatures.scanning ? L"Checking sensors..."
                : (dash_snap.temperatures.provider_connected ? L"LibreHardwareMonitor (local, read-only)"
                    : L"LHM offline; Windows GPU driver if supported") },
            { L"UPTIME", FormatDashboardUptime(dash_snap.uptime_seconds) },
        };
        auto pos = system_rows.begin() + 8; // Directly below GPU TEMPERATURE (MAX).
        for (const auto& device : dash_snap.gpu.devices) {
            const auto label = (&device == &selected_gpu ? L"MONITORED  \u00B7  " : L"GPU  \u00B7  ") + device.DisplayName();
            auto value = gpu_summary(device);
            if (!device.type.empty()) value += L" \u00B7 " + device.type;
            pos = system_rows.insert(pos, {TruncateDashboardText(label, 54), value}) + 1;
        }
    }

    const auto draw_details_panel = [&](float top, bool open, const wchar_t* title, const std::vector<std::pair<std::wstring, std::wstring>>& rows) {
        const float height = 56.0f + (open ? static_cast<float>(rows.size()) * 51.0f + 10.0f : 0.0f);
        const D2D1_RECT_F panel = D2D1::RectF(start_x, top, start_x + content_w, top + height);
        const D2D1_RECT_F toggle = D2D1::RectF(start_x, top, start_x + content_w, top + 56.0f);
        DrawCard(panel, false);
        if (is_hovered(toggle)) render_target_->FillRoundedRectangle(RoundedRect(toggle,18,18), brush_hover_);
        const float x = panel.right - 26, y = top + 28;
        const float sign = open ? -1.f : 1.f;
        render_target_->DrawLine(Point2F(x - 5, y - sign * 2), Point2F(x, y + sign * 3), brush_text_secondary_, 1.6f);
        render_target_->DrawLine(Point2F(x, y + sign * 3), Point2F(x + 5, y - sign * 2), brush_text_secondary_, 1.6f);
        render_target_->DrawText(title, static_cast<UINT32>(wcslen(title)), format_body_bold_,
            RectF(start_x + 18, top + 20, x - 16, top + 40), brush_text_primary_);

        if (!open) {
            return;
        }

        render_target_->DrawLine(D2D1::Point2F(start_x + 1.0f, top + 56.0f), D2D1::Point2F(start_x + content_w - 1.0f, top + 56.0f), brush_chart_grid_, 1.0f);
        float row_y = top + 65.0f;
        for (size_t i = 0; i < rows.size(); ++i) {
            const auto& row = rows[i];
            render_target_->DrawText(row.first.c_str(), static_cast<UINT32>(row.first.size()), format_dashboard_label_, D2D1::RectF(start_x + 20.0f, row_y, start_x + content_w - 20.0f, row_y + 15.0f), brush_text_secondary_);
            const std::wstring value = TruncateDashboardText(row.second, 52);
            render_target_->DrawText(value.c_str(), static_cast<UINT32>(value.size()), format_body_bold_, D2D1::RectF(start_x + 20.0f, row_y + 17.0f, start_x + content_w - 20.0f, row_y + 36.0f), brush_text_primary_);
            if (i + 1 < rows.size()) {
                render_target_->DrawLine(D2D1::Point2F(start_x + 20.0f, row_y + 43.0f), D2D1::Point2F(start_x + content_w - 20.0f, row_y + 43.0f), brush_chart_grid_, 1.0f);
            }
            row_y += 51.0f;
        }
    };

    draw_details_panel(layout.network_y, dashboard_network_details_open_, L"Network details", network_rows);
    draw_details_panel(layout.system_y, dashboard_system_info_open_, L"System information", system_rows);
    ReportContentBottom(layout.bottom);

    if (!hide_hardware_gauges_ && !selected_gpu.name.empty()) {
        const float right = start_x + content_w;
        const float left = right - (content_w - 20.f) / 3.f;
        const float viewport_top = ContentViewportTop() + ContentDrawOffset();
        const float viewport_bottom = ContentViewportBottom() + ContentDrawOffset();
        if (mouse_y_ >= viewport_top && mouse_y_ < viewport_bottom &&
            is_hovered(D2D1::RectF(left, layout.gauges_y, right, layout.gauges_y + layout.gauges_h))) {
            // Keep every gauge visible, even when scrolled near the top.
            const float preferred = layout.gauges_y - 98.f;
            const float top = preferred >= viewport_top + 4.f ? preferred :
                std::min(layout.gauges_y + layout.gauges_h + 10.f, viewport_bottom - 92.f);
            const float x = std::max(start_x, right - 292.f);
            const auto box = D2D1::RoundedRect(D2D1::RectF(x, top, right, top + 88.f), 12.f, 12.f);
            render_target_->FillRoundedRectangle(box, brush_text_primary_);
            render_target_->DrawRoundedRectangle(box, brush_tooltip_border_, 1.f);
            std::wstring mode = monitored_gpu_id_.empty() ? L"Automatic" :
                (dash_snap.gpu.Find(monitored_gpu_id_) ? L"Manual" : L"Saved GPU unavailable - using Auto");
            if (!selected_gpu.type.empty()) mode = selected_gpu.type + L" \u00B7 " + mode;
            const std::wstring rows[] = {selected_gpu.DisplayName(), mode, gpu_summary(selected_gpu)};
            for (int i = 0; i < 3; ++i) {
                const float y = top + 11.f + 23.f * i;
                render_target_->DrawText(rows[i].c_str(), static_cast<UINT32>(rows[i].size()),
                    i == 0 ? format_tooltip_title_ : format_tooltip_body_,
                    D2D1::RectF(x + 12.f, y, right - 12.f, y + 20.f), brush_active_text_, D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
        }
    }
}

void AppRenderer::DrawRadialGauge(D2D1_POINT_2F center, float radius, float percentage, D2D1_COLOR_F color, const std::wstring& value_str, const std::wstring& label_str) {
    percentage = std::clamp(percentage, 0.0f, 1.0f);
    const D2D1_ELLIPSE ellipse = D2D1::Ellipse(center, radius, radius);

    // Clip the filled disk at the current level. No offscreen layer or arc
    // allocation is needed, and the numeric value remains the live reading.
    if (percentage > 0) {
        const float waterline = center.y + radius - 2 * radius * percentage;
        const auto saved = brush_accent_sys_->GetColor();
        color.a = effective_theme_ == ThemeMode::Light ? .20f : .34f;
        brush_accent_sys_->SetColor(color);
        render_target_->PushAxisAlignedClip(D2D1::RectF(center.x - radius - 1, waterline,
            center.x + radius + 1, center.y + radius + 1), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        render_target_->FillEllipse(ellipse, brush_accent_sys_);
        render_target_->PopAxisAlignedClip();
        brush_accent_sys_->SetColor(saved);
    }
    render_target_->DrawEllipse(ellipse, brush_text_primary_, 1.35f);
    render_target_->DrawText(value_str.c_str(), static_cast<UINT32>(value_str.length()), format_values_, D2D1::RectF(center.x - 36.0f, center.y - 13.0f, center.x + 36.0f, center.y + 13.0f), brush_text_primary_);

    render_target_->DrawText(
        label_str.c_str(),
        static_cast<UINT32>(label_str.length()),
        format_dashboard_gauge_,
        D2D1::RectF(center.x - 48.0f, center.y + radius + 7.0f, center.x + 48.0f, center.y + radius + 25.0f),
        brush_text_primary_
    );
}

void AppRenderer::DrawData(D2D1_SIZE_F rt_size, const TrafficHistorySnapshot& hist_snap) {
    data_picker_years_ = hist_snap.available_years;
    const DataTabLayout layout = GetDataTabLayout(
        rt_size.width,
        rt_size.height
    );
    const float start_x = layout.start_x;
    const float content_w = layout.content_w;
    const float history_x = start_x + 20.0f;
    const float history_w = std::max(0.0f, content_w - 40.0f);
    const auto draw_data_surface = [&](const D2D1_RECT_F& rect, float radius) {
        const D2D1_ROUNDED_RECT rounded = D2D1::RoundedRect(rect, radius, radius);
        render_target_->FillRoundedRectangle(rounded, brush_card_bg_);
        render_target_->DrawRoundedRectangle(rounded, brush_card_border_, 1.0f);
    };

    time_t rawtime = time(nullptr);
    tm now_tm{};
    localtime_s(&now_tm, &rawtime);

    const int current_year = now_tm.tm_year + 1900;
    const int current_month = now_tm.tm_mon + 1;
    const std::wstring today_str = MakeDateKey(current_year, current_month, now_tm.tm_mday);

    if (data_history_year_ == 0) {
        data_history_year_ = current_year;
    }
    if (data_history_month_ == 0) {
        data_history_month_ = current_month;
    }

    std::map<std::wstring, std::pair<uint64_t, uint64_t>> daily_totals;
    for (const auto& record : hist_snap.history) {
        auto& totals = daily_totals[record.date];
        totals.first += record.rx_bytes;
        totals.second += record.tx_bytes;
    }

    std::map<std::wstring, std::pair<uint64_t, uint64_t>> monthly_totals;
    for (const auto& record : hist_snap.monthly_history) {
        auto& totals = monthly_totals[record.date];
        totals.first += record.rx_bytes;
        totals.second += record.tx_bytes;
    }

    auto daily_value = [&](const std::wstring& key) {
        const auto it = daily_totals.find(key);
        return it == daily_totals.end() ? std::pair<uint64_t, uint64_t>{0, 0} : it->second;
    };
    auto monthly_value = [&](const std::wstring& key) {
        const auto it = monthly_totals.find(key);
        return it == monthly_totals.end() ? std::pair<uint64_t, uint64_t>{0, 0} : it->second;
    };

    std::vector<DataChartBucket> buckets;
    auto append_bucket = [&](std::wstring key, std::wstring label, uint64_t download, uint64_t upload) {
        buckets.push_back({ std::move(key), std::move(label), download, upload });
    };

    if (data_range_idx_ == 0) {
        const auto [download, upload] = daily_value(today_str);
        append_bucket(today_str, L"Today", download, upload);
    } else if (data_range_idx_ == 1) {
        // TrafficHistoryChart keeps the newest day at the left, matching the
        // source filterData() order for the Last 7 Days view.
        for (int days_ago = 0; days_ago < 7; ++days_ago) {
            const std::wstring key = DateDaysAgo(days_ago);
            const auto [download, upload] = daily_value(key);
            int label_year = 0;
            int label_month = 0;
            int label_day = 0;
            const std::wstring label = ParseIsoDate(key, &label_year, &label_month, &label_day)
                ? std::wstring(kShortMonthNames[label_month - 1]) + L" " + std::to_wstring(label_day)
                : key;
            append_bucket(key, label, download, upload);
        }
    } else if (data_range_idx_ == 2) {
        const int days = DaysInMonth(data_history_year_, data_history_month_);
        for (int day = 1; day <= days; ++day) {
            const std::wstring key = MakeDateKey(data_history_year_, data_history_month_, day);
            const auto [download, upload] = daily_value(key);
            append_bucket(key, std::to_wstring(day), download, upload);
        }
    } else {
        for (int month = 1; month <= 12; ++month) {
            const std::wstring key = MakeMonthKey(data_history_year_, month);
            const auto [download, upload] = monthly_value(key);
            append_bucket(key, kShortMonthNames[month - 1], download, upload);
        }
    }

    uint64_t selected_dl = 0;
    uint64_t selected_ul = 0;
    for (const auto& bucket : buckets) {
        selected_dl += bucket.download;
        selected_ul += bucket.upload;
    }

    const auto [current_month_dl, current_month_ul] = monthly_value(MakeMonthKey(current_year, current_month));
    const uint64_t current_month_total = current_month_dl + current_month_ul;

    const uint64_t selected_total = selected_dl + selected_ul;

    uint64_t usage_download = 0;
    uint64_t usage_upload = 0;
    if (data_usage_period_idx_ == 0) {
        const auto [download, upload] = daily_value(today_str);
        usage_download = download;
        usage_upload = upload;
    } else if (data_usage_period_idx_ == 1) {
        // Watchman-main aggregates `weekly` by ISO week, not a rolling seven
        // days. Summing Monday through today produces the same current week.
        const int days_since_monday = (now_tm.tm_wday + 6) % 7;
        for (int days_ago = 0; days_ago <= days_since_monday; ++days_ago) {
            const auto [download, upload] = daily_value(DateDaysAgo(days_ago));
            usage_download += download;
            usage_upload += upload;
        }
    } else {
        usage_download = current_month_dl;
        usage_upload = current_month_ul;
    }
    const uint64_t usage_total = usage_download + usage_upload;

    // The source comparison follows the outer Daily/Weekly/Monthly selector,
    // while the inner history controls only the chart and its statistics.
    uint64_t previous_total = 0;
    if (data_usage_period_idx_ == 0) {
        const auto [download, upload] = daily_value(DateDaysAgo(1));
        previous_total = download + upload;
    } else if (data_usage_period_idx_ == 1) {
        const int days_since_monday = (now_tm.tm_wday + 6) % 7;
        for (int offset = 0; offset < 7; ++offset) {
            const auto [download, upload] = daily_value(DateDaysAgo(days_since_monday + 7 + offset));
            previous_total += download + upload;
        }
    } else {
        int previous_year = current_year;
        int previous_month = current_month - 1;
        if (previous_month == 0) {
            previous_month = 12;
            --previous_year;
        }
        const auto [download, upload] = monthly_value(MakeMonthKey(previous_year, previous_month));
        previous_total = download + upload;
    }

    const float period_y = layout.usage_filter_y;
    const D2D1_RECT_F period_rect = D2D1::RectF(start_x, period_y, start_x + content_w, period_y + 36.0f);
    const D2D1_ROUNDED_RECT period_round = D2D1::RoundedRect(period_rect, 18.0f, 18.0f);
    render_target_->FillRoundedRectangle(period_round, brush_card_bg_);
    render_target_->DrawRoundedRectangle(period_round, brush_card_border_, 1.0f);

    const wchar_t* usage_periods[] = { L"Daily", L"Weekly", L"Monthly" };
    const float usage_period_width = content_w / 3.0f;
    for (int i = 0; i < 3; ++i) {
        const D2D1_RECT_F segment = D2D1::RectF(
            start_x + i * usage_period_width + 3.0f,
            period_y + 3.0f,
            start_x + (i + 1) * usage_period_width - 3.0f,
            period_y + 33.0f
        );
        const bool selected = i == data_usage_period_idx_;
        const bool hovered = mouse_x_ >= segment.left && mouse_x_ <= segment.right &&
                             mouse_y_ >= segment.top && mouse_y_ <= segment.bottom;
        if (selected || hovered) {
            const D2D1_ROUNDED_RECT segment_round = D2D1::RoundedRect(segment, 15.0f, 15.0f);
            render_target_->FillRoundedRectangle(segment_round, selected ? brush_text_primary_ : brush_hover_);
        }
        render_target_->DrawText(
            usage_periods[i],
            static_cast<UINT32>(wcslen(usage_periods[i])),
            format_data_period_,
            segment,
            selected ? brush_active_text_ : brush_text_primary_
        );
    }

    const float usage_card_y = layout.usage_summary_y;
    const float usage_card_width = (content_w - 12.0f) / 3.0f;
    const auto draw_usage_card = [&](int column, const wchar_t* label, uint64_t value) {
        const float left = start_x + column * (usage_card_width + 6.0f);
        const D2D1_RECT_F card = D2D1::RectF(left, usage_card_y, left + usage_card_width, usage_card_y + layout.usage_summary_h);
        draw_data_surface(card, 16.0f);
        render_target_->DrawText(
            label,
            static_cast<UINT32>(wcslen(label)),
            format_data_label_,
            D2D1::RectF(left + 8.0f, usage_card_y + 10.0f, left + usage_card_width - 8.0f, usage_card_y + 24.0f),
            brush_text_primary_
        );
        const std::wstring formatted = FormatBytes(value);
        render_target_->DrawText(
            formatted.c_str(),
            static_cast<UINT32>(formatted.length()),
            format_values_,
            D2D1::RectF(left + 8.0f, usage_card_y + 25.0f, left + usage_card_width - 8.0f, usage_card_y + layout.usage_summary_h - 7.0f),
            brush_text_primary_
        );
    };
    draw_usage_card(0, L"Total usage", usage_total);
    draw_usage_card(1, L"\u2193 Download", usage_download);
    draw_usage_card(2, L"\u2191 Upload", usage_upload);

    // The history selector is deliberately independent of the usage period above.
    draw_data_surface(D2D1::RectF(start_x, layout.outer_y, start_x + content_w, layout.outer_bottom), 24.0f);

    // Inner history summary: total, download, upload.
    const float cards_y = layout.summary_y;
    const float history_card_width = (history_w - 12.0f) / 3.0f;
    const auto draw_history_card = [&](int column, const wchar_t* label, uint64_t value) {
        const float left = history_x + column * (history_card_width + 6.0f);
        const D2D1_RECT_F card = D2D1::RectF(left, cards_y, left + history_card_width, cards_y + layout.summary_h);
        if (column > 0) {
            brush_card_border_->SetOpacity(effective_theme_ == ThemeMode::Light ? .18f : 1.f);
            render_target_->DrawLine(D2D1::Point2F(card.left - 3, cards_y + 10),
                D2D1::Point2F(card.left - 3, card.bottom - 10), brush_card_border_);
            brush_card_border_->SetOpacity(1.f);
        }
        render_target_->DrawText(
            label,
            static_cast<UINT32>(wcslen(label)),
            format_data_label_,
            D2D1::RectF(left + 8.0f, cards_y + 10.0f, left + history_card_width - 8.0f, cards_y + 24.0f),
            brush_text_primary_
        );
        const std::wstring formatted = FormatBytes(value);
        render_target_->DrawText(
            formatted.c_str(),
            static_cast<UINT32>(formatted.length()),
            format_values_,
            D2D1::RectF(left + 8.0f, cards_y + 25.0f, left + history_card_width - 8.0f, cards_y + layout.summary_h - 7.0f),
            brush_text_primary_
        );
    };
    draw_history_card(0, L"Total traffic", selected_total);
    draw_history_card(1, L"\u2193 Download", selected_dl);
    draw_history_card(2, L"\u2191 Upload", selected_ul);

    // Time period toggle segmented control (TODAY | LAST 7 DAYS | MONTHLY | YEARLY)
    float time_y = layout.filter_y;
    float time_w = history_w;
    D2D1_RECT_F time_rect = D2D1::RectF(history_x, time_y, history_x + time_w, time_y + 40.0f);
    D2D1_ROUNDED_RECT time_round = D2D1::RoundedRect(time_rect, 20.0f, 20.0f);
    render_target_->FillRoundedRectangle(time_round, brush_hover_);
    render_target_->DrawRoundedRectangle(time_round, brush_card_border_, 1.0f);

    const wchar_t* time_options[] = { L"Today", L"Last 7 days", L"Monthly", L"Yearly" };
    float t_w = time_w / 4.0f;
    for (int i = 0; i < 4; ++i) {
        D2D1_RECT_F p_rect = D2D1::RectF(history_x + (i * t_w) + 4.0f, time_y + 4.0f, history_x + ((i + 1) * t_w) - 4.0f, time_y + 36.0f);
        const bool hovered = mouse_x_ >= p_rect.left && mouse_x_ <= p_rect.right &&
                             mouse_y_ >= p_rect.top && mouse_y_ <= p_rect.bottom;
        if (i == data_range_idx_) {
            D2D1_ROUNDED_RECT act_round = D2D1::RoundedRect(p_rect, 15.0f, 15.0f);
            render_target_->FillRoundedRectangle(act_round, brush_text_primary_);
            render_target_->DrawText(time_options[i], static_cast<UINT32>(wcslen(time_options[i])), format_data_filter_, p_rect, brush_active_text_);
        } else {
            if (hovered) {
                const D2D1_ROUNDED_RECT hover_round = D2D1::RoundedRect(p_rect, 15.0f, 15.0f);
                render_target_->FillRoundedRectangle(hover_round, brush_hover_);
            }
            render_target_->DrawText(time_options[i], static_cast<UINT32>(wcslen(time_options[i])), format_data_filter_, p_rect, brush_text_primary_);
        }
    }

    // The date picker is an explicit trigger for monthly and yearly views only.
    if (data_range_idx_ >= 2) {
        const auto range_rect = GetDataPeriodButton(layout, data_range_idx_ == 2);
        const bool trigger_hovered = IsPointInside(range_rect, mouse_x_, mouse_y_);
        const auto range_round = D2D1::RoundedRect(range_rect, 19.0f, 19.0f);
        render_target_->FillRoundedRectangle(range_round,
            trigger_hovered || data_picker_open_ ? brush_hover_ : brush_sidebar_bg_);
        render_target_->DrawRoundedRectangle(range_round, brush_card_border_, 1.0f);

        const std::wstring range_label = data_range_idx_ == 2
            ? std::wstring(kLongMonthNames[data_history_month_ - 1]) + L" " + std::to_wstring(data_history_year_)
            : std::to_wstring(data_history_year_);
        DrawVectorIcon(
            render_target_,
            VectorIcon::Calendar,
            D2D1::RectF(range_rect.left + 12, range_rect.top + 10, range_rect.left + 30, range_rect.bottom - 10),
            brush_text_primary_,
            1.1f
        );
        DrawVectorIcon(render_target_, VectorIcon::ChevronDown,
            D2D1::RectF(range_rect.right - 28, range_rect.top + 11, range_rect.right - 12, range_rect.bottom - 11),
            brush_text_secondary_, 1.2f);
        render_target_->DrawText(
            range_label.c_str(),
            static_cast<UINT32>(range_label.length()),
            format_data_range_,
            D2D1::RectF(range_rect.left + 32, range_rect.top, range_rect.right - 32, range_rect.bottom),
            brush_text_primary_
        );
    } else {
        std::wstring date_label;
        if (data_range_idx_ == 0) {
            date_label = std::wstring(L"Today, ") + kShortMonthNames[current_month - 1] + L" " +
                std::to_wstring(now_tm.tm_mday) + L", " + std::to_wstring(current_year);
        } else {
            int start_year = 0;
            int start_month = 0;
            int start_day = 0;
            int end_year = 0;
            int end_month = 0;
            int end_day = 0;
            ParseIsoDate(buckets.back().key, &start_year, &start_month, &start_day);
            ParseIsoDate(buckets.front().key, &end_year, &end_month, &end_day);
            if (start_year == end_year) {
                date_label = std::wstring(kShortMonthNames[start_month - 1]) + L" " + std::to_wstring(start_day) +
                    L" - " + kShortMonthNames[end_month - 1] + L" " + std::to_wstring(end_day) +
                    L", " + std::to_wstring(end_year);
            } else {
                date_label = std::wstring(kShortMonthNames[start_month - 1]) + L" " + std::to_wstring(start_day) +
                    L", " + std::to_wstring(start_year) + L" - " + kShortMonthNames[end_month - 1] + L" " +
                    std::to_wstring(end_day) + L", " + std::to_wstring(end_year);
            }
        }
        render_target_->DrawText(
            date_label.c_str(),
            static_cast<UINT32>(date_label.length()),
            format_data_range_,
            D2D1::RectF(history_x, layout.range_y, history_x + history_w, layout.range_y + 44.0f),
            brush_text_secondary_
        );
    }

    // 5. Stacked Bar Chart for historical logs
    float chart_y = layout.chart_y;
    float chart_h = layout.chart_h;
    D2D1_RECT_F chart_card = D2D1::RectF(history_x, chart_y, history_x + history_w, chart_y + chart_h);
    draw_data_surface(chart_card, 16.0f);

    uint64_t max_bucket_total = 0;
    for (const auto& bucket : buckets) {
        max_bucket_total = std::max(max_bucket_total, bucket.download + bucket.upload);
    }
    if (max_bucket_total == 0) {
        max_bucket_total = 1;
    }

    // Keep a visible legend with exactly the colors used by bars/tooltips.
    const auto draw_legend = [&](float left, const wchar_t* label, ID2D1Brush* brush) {
        render_target_->FillRoundedRectangle(D2D1::RoundedRect(
            D2D1::RectF(left, chart_y + 14.0f, left + 9.0f, chart_y + 23.0f), 2.0f, 2.0f), brush);
        render_target_->DrawText(label, static_cast<UINT32>(wcslen(label)), format_dashboard_note_,
            D2D1::RectF(left + 15.0f, chart_y + 10.0f, left + 100.0f, chart_y + 28.0f), brush_text_secondary_);
    };
    draw_legend(history_x + 70.0f, L"Download", brush_chart_download_);
    draw_legend(history_x + 177.0f, L"Upload", brush_chart_upload_);

    const float plot_left = history_x + 70.0f;
    const float plot_right = history_x + history_w - 20.0f;
    const float plot_top = chart_y + 42.0f;
    const float base_y = chart_y + chart_h - 28.0f;
    const float plot_height = base_y - plot_top;
    float grid_step = plot_height / 5.0f;
    for (int i = 0; i < 5; ++i) {
        float gy = plot_top + (i * grid_step);
        render_target_->DrawLine(
            D2D1::Point2F(plot_left, gy),
            D2D1::Point2F(plot_right, gy),
            brush_chart_grid_,
            1.0f
        );
        // Draw grid scale labels
        uint64_t grid_value = static_cast<uint64_t>(static_cast<double>(max_bucket_total) * (5 - i) / 5.0);
        std::wstring grid_label = FormatBytes(grid_value);
        render_target_->DrawText(grid_label.c_str(), static_cast<UINT32>(grid_label.length()), format_mono_, D2D1::RectF(history_x + 15.0f, gy - 7.0f, plot_left - 5.0f, gy + 10.0f), brush_chart_tick_);
    }
    
    // Draw baseline
    render_target_->DrawLine(
        D2D1::Point2F(plot_left, base_y),
        D2D1::Point2F(plot_right, base_y),
        brush_chart_grid_,
        1.0f
    );

    float chart_area_w = plot_right - plot_left;
    size_t bar_count = std::max<size_t>(buckets.size(), 1);
    float bar_step = chart_area_w / static_cast<float>(bar_count);
    float bar_w = std::max(2.0f, bar_step * 0.68f);
    const float chart_ease = data_chart_progress_;
    data_chart_hitboxes_.clear();

    for (size_t i = 0; i < buckets.size(); ++i) {
        float bx = plot_left + (static_cast<float>(i) * bar_step) + (bar_step - bar_w) / 2.0f;
        float max_bar_h = plot_height;

        float download_h = static_cast<float>(static_cast<double>(buckets[i].download) / static_cast<double>(max_bucket_total) * max_bar_h) * chart_ease;
        float upload_h = static_cast<float>(static_cast<double>(buckets[i].upload) / static_cast<double>(max_bucket_total) * max_bar_h) * chart_ease;

        // Upload is the lighter-blue base; download is the deeper-blue top
        // in BOTH themes. Series order and byte totals never change by theme.
        D2D1_RECT_F upload_rect = D2D1::RectF(bx, base_y - upload_h, bx + bar_w, base_y);
        render_target_->FillRectangle(upload_rect, brush_chart_upload_);

        D2D1_RECT_F download_rect = D2D1::RectF(bx, base_y - upload_h - download_h, bx + bar_w, base_y - upload_h);
        render_target_->FillRectangle(download_rect, brush_chart_download_);

        const D2D1_RECT_F hitbox = D2D1::RectF(
            bx - 3.0f,
            std::min(base_y - upload_h - download_h, base_y - 8.0f),
            bx + bar_w + 3.0f,
            base_y + 2.0f
        );
        data_chart_hitboxes_.push_back({ hitbox, buckets[i].key, buckets[i].download, buckets[i].upload });

        const bool draw_label = buckets.size() <= 12 ||
                                i == 0 ||
                                i + 1 == buckets.size() ||
                                (buckets.size() <= 31 && i % 5 == 0);
        if (draw_label) {
            D2D1_RECT_F b_lbl = D2D1::RectF(bx, base_y + 4.0f, bx + bar_w, base_y + 20.0f);
            render_target_->DrawText(buckets[i].label.c_str(), static_cast<UINT32>(buckets[i].label.length()), format_chart_tick_, b_lbl, brush_chart_tick_);
        }
    }

    UpdateDataChartHover();
    if (hovered_data_chart_hitbox_ >= 0 &&
        hovered_data_chart_hitbox_ < static_cast<int>(data_chart_hitboxes_.size())) {
        const DataChartHitbox& hovered = data_chart_hitboxes_[static_cast<size_t>(hovered_data_chart_hitbox_)];
        const float tooltip_width = std::min(188.0f, history_w - 24.0f);
        const float tooltip_height = 100.0f;
        const float bar_center_x = (hovered.rect.left + hovered.rect.right) * 0.5f;
        const float tooltip_target_x = std::clamp(
            bar_center_x - tooltip_width * 0.5f,
            history_x + 8.0f,
            history_x + history_w - tooltip_width - 8.0f
        );
        const float tooltip_target_y = std::clamp(
            hovered.rect.top - tooltip_height - 10.0f,
            chart_y + 8.0f,
            chart_y + chart_h - tooltip_height - 8.0f
        );

        const ULONGLONG tooltip_now = GetTickCount64();
        if (!data_tooltip_position_ready_) {
            data_tooltip_x_ = tooltip_target_x;
            data_tooltip_y_ = tooltip_target_y;
            data_tooltip_position_ready_ = true;
        } else {
            const float elapsed_ms = data_tooltip_last_update_ms_ == 0
                ? 16.0f
                : std::clamp(
                    static_cast<float>(tooltip_now - data_tooltip_last_update_ms_),
                    0.0f,
                    80.0f
                );
            const float blend = 1.0f - std::exp(-elapsed_ms / 70.0f);
            data_tooltip_x_ += (tooltip_target_x - data_tooltip_x_) * blend;
            data_tooltip_y_ += (tooltip_target_y - data_tooltip_y_) * blend;
        }
        data_tooltip_last_update_ms_ = tooltip_now;
        data_tooltip_last_hover_ms_ = tooltip_now;
        displayed_data_chart_hitbox_ = hovered_data_chart_hitbox_;

        int tooltip_year = 0;
        int tooltip_month = 0;
        int tooltip_day = 0;
        std::wstring tooltip_title = hovered.key;
        if (ParseIsoDate(hovered.key, &tooltip_year, &tooltip_month, &tooltip_day)) {
            tooltip_title = std::wstring(kShortMonthNames[tooltip_month - 1]) + L" " + std::to_wstring(tooltip_day);
        } else if (ParseIsoDate(hovered.key, &tooltip_year, &tooltip_month)) {
            tooltip_title = std::wstring(kShortMonthNames[tooltip_month - 1]) + L" " + std::to_wstring(tooltip_year);
        }

        const D2D1_RECT_F tooltip = D2D1::RectF(
            data_tooltip_x_,
            data_tooltip_y_,
            data_tooltip_x_ + tooltip_width,
            data_tooltip_y_ + tooltip_height
        );
        const D2D1_ROUNDED_RECT tooltip_round = D2D1::RoundedRect(tooltip, 6.0f, 6.0f);
        render_target_->FillRoundedRectangle(tooltip_round, brush_tooltip_bg_);
        render_target_->DrawRoundedRectangle(tooltip_round, brush_tooltip_border_, 1.0f);
        render_target_->DrawText(
            tooltip_title.c_str(),
            static_cast<UINT32>(tooltip_title.length()),
            format_tooltip_title_,
            D2D1::RectF(tooltip.left + 10.0f, tooltip.top + 8.0f, tooltip.right - 10.0f, tooltip.top + 27.0f),
            brush_tooltip_text_
        );
        const auto draw_tooltip_row = [&](float top, ID2D1Brush* marker, const std::wstring& text) {
            render_target_->FillRectangle(
                D2D1::RectF(tooltip.left + 10.0f, top + 4.0f, tooltip.left + 19.0f, top + 13.0f),
                marker
            );
            render_target_->DrawText(
                text.c_str(),
                static_cast<UINT32>(text.length()),
                format_tooltip_body_,
                D2D1::RectF(tooltip.left + 24.0f, top, tooltip.right - 10.0f, top + 18.0f),
                brush_tooltip_text_
            );
        };
        draw_tooltip_row(tooltip.top + 33.0f, brush_chart_download_, std::wstring(L"Download: ") + FormatBytes(hovered.download));
        draw_tooltip_row(tooltip.top + 53.0f, brush_chart_upload_, std::wstring(L"Upload: ") + FormatBytes(hovered.upload));
        draw_tooltip_row(tooltip.top + 73.0f, brush_tooltip_text_, std::wstring(L"Total: ") + FormatBytes(hovered.download + hovered.upload));
    } else {
        // Preserve the previous anchor while the pointer crosses a natural
        // inter-bar gap, so the next tooltip continues its glide.
        const ULONGLONG tooltip_now = GetTickCount64();
        if (!data_tooltip_position_ready_ ||
            tooltip_now - data_tooltip_last_hover_ms_ > 160ULL) {
            displayed_data_chart_hitbox_ = -1;
            data_tooltip_position_ready_ = false;
            data_tooltip_last_update_ms_ = 0;
            data_tooltip_last_hover_ms_ = 0;
        }
    }
    if (selected_dl == 0 && selected_ul == 0) {
        std::wstring empty = L"No saved traffic for this range yet";
        const float empty_y = chart_y + chart_h * 0.5f - 10.0f;
        D2D1_RECT_F empty_rect = D2D1::RectF(history_x + 90.0f, empty_y, history_x + history_w - 24.0f, empty_y + 22.0f);
        render_target_->DrawText(empty.c_str(), static_cast<UINT32>(empty.length()), format_body_bold_, empty_rect, brush_text_secondary_);
    }

    const float comparison_y = layout.comparison_y;
    const D2D1_RECT_F comparison_card = D2D1::RectF(
        start_x,
        comparison_y,
        start_x + content_w,
        comparison_y + layout.comparison_h
    );
    draw_data_surface(comparison_card, 16.0f);
    render_target_->DrawText(
        L"Vs previous period",
        18,
        format_comparison_label_,
        D2D1::RectF(start_x + 16.0f, comparison_y + 12.0f, start_x + content_w - 16.0f, comparison_y + 26.0f),
        brush_data_muted_
    );

    double comparison_change = 0.0;
    if (previous_total > 0) {
        comparison_change = std::round(
            (static_cast<double>(usage_total) - static_cast<double>(previous_total)) /
            static_cast<double>(previous_total) * 1000.0
        ) / 10.0;
    }

    if (comparison_change != 0.0) {
        const bool trend_up = comparison_change > 0.0;
        const std::wstring comparison_value = std::wstring(trend_up ? L"\x2191 " : L"\x2193 ") +
            FormatSourcePercentage(std::abs(comparison_change));
        render_target_->DrawText(
            comparison_value.c_str(),
            static_cast<UINT32>(comparison_value.length()),
            format_title_,
            D2D1::RectF(start_x + 16.0f, comparison_y + 30.0f, start_x + content_w - 16.0f, comparison_y + 52.0f),
            trend_up ? brush_limit_danger_ : brush_success_
        );
        const std::wstring comparison_detail = std::wstring(L"Current: ") + FormatBytes(usage_total) +
            L" / Previous: " + FormatBytes(previous_total);
        render_target_->DrawText(
            comparison_detail.c_str(),
            static_cast<UINT32>(comparison_detail.length()),
            format_comparison_detail_,
            D2D1::RectF(start_x + 16.0f, comparison_y + 56.0f, start_x + content_w - 16.0f, comparison_y + 70.0f),
            brush_data_muted_
        );
    } else {
        render_target_->DrawText(
            L"No comparison available",
            23,
            format_title_,
            D2D1::RectF(start_x + 16.0f, comparison_y + 32.0f, start_x + content_w - 16.0f, comparison_y + 54.0f),
            brush_text_primary_
        );
    }

    // Match Watchman-main's monthly threshold model. The outer data-period
    // selector does not change this card: the limit always tracks this month.
    const float limit_y = layout.limit_y;
    const D2D1_RECT_F limit_card = D2D1::RectF(start_x, limit_y, start_x + content_w, limit_y + layout.limit_h);
    draw_data_surface(limit_card, 24.0f);
    render_target_->DrawText(
        L"Data limit",
        10,
        format_picker_title_,
        D2D1::RectF(start_x + 16.0f, limit_y + 16.0f, start_x + 180.0f, limit_y + 31.0f),
        brush_text_primary_
    );

    double limit_percentage = 0.0;
    uint64_t limit_remaining = 0;
    if (data_limit_bytes_ > 0) {
        limit_percentage = std::round(
            static_cast<double>(current_month_total) / static_cast<double>(data_limit_bytes_) * 1000.0
        ) / 10.0;
        limit_remaining = data_limit_bytes_ > current_month_total
            ? data_limit_bytes_ - current_month_total
            : 0;
    }
    const float limit_target_progress = static_cast<float>(std::clamp(limit_percentage / 100.0, 0.0, 1.0));
    data_limit_progress_ += (limit_target_progress - data_limit_progress_) * animation_alpha_;
    if (std::abs(limit_target_progress - data_limit_progress_) < 0.001f) {
        data_limit_progress_ = limit_target_progress;
    }

    data_limit_animating_ = std::abs(limit_target_progress - data_limit_progress_) >= 0.001f;
    // Never route typing or Enter to a hidden data-limit field.
    if (limit_editor_.active && layout.LimitField().top - ContentDrawOffset() >= ContentViewportBottom())
        limit_editor_ = {};
    const auto& edit = limit_editor_;
    const std::wstring limit_status = edit.error ? std::wstring(edit.error) : data_limit_bytes_ > 0
        ? FormatBytes(limit_remaining) + L" remaining"
        : L"No limit set";
    render_target_->DrawText(
        limit_status.c_str(),
        static_cast<UINT32>(limit_status.length()),
        format_limit_status_,
        D2D1::RectF(start_x + content_w - 190.0f, limit_y + 14.0f, start_x + content_w - 16.0f, limit_y + 32.0f),
        edit.error ? brush_limit_danger_ : brush_data_muted_
    );

    const float progress_x = start_x + 16.0f;
    const float percentage_width = 36.0f;
    const float progress_gap = 10.0f;
    const float progress_w = content_w - 32.0f - progress_gap - percentage_width;
    const float progress_y = limit_y + 43.0f;
    const D2D1_ROUNDED_RECT progress_track = D2D1::RoundedRect(
        D2D1::RectF(progress_x, progress_y, progress_x + progress_w, progress_y + 8.0f),
        4.0f,
        4.0f
    );
    render_target_->FillRoundedRectangle(progress_track, brush_limit_track_);
    if (data_limit_progress_ > 0.0f) {
        ID2D1SolidColorBrush* fill_brush = brush_limit_normal_;
        if (limit_percentage >= 95.0) {
            fill_brush = brush_limit_danger_;
        } else if (limit_percentage >= 80.0) {
            fill_brush = brush_limit_warning_;
        }
        const D2D1_ROUNDED_RECT progress_fill = D2D1::RoundedRect(
            D2D1::RectF(progress_x, progress_y, progress_x + progress_w * data_limit_progress_, progress_y + 8.0f),
            4.0f,
            4.0f
        );
        render_target_->FillRoundedRectangle(progress_fill, fill_brush);
    }
    const std::wstring percentage_text = FormatSourcePercentage(limit_percentage);
    render_target_->DrawText(
        percentage_text.c_str(),
        static_cast<UINT32>(percentage_text.length()),
        format_limit_pct_,
        D2D1::RectF(progress_x + progress_w + progress_gap, progress_y - 4.0f, start_x + content_w - 16.0f, progress_y + 14.0f),
        brush_text_primary_
    );

    const auto input = layout.LimitField();
    const auto button = layout.LimitButton();
    const auto box = D2D1::RoundedRect(input, 10.f, 10.f);
    render_target_->DrawRoundedRectangle(box, edit.error ? brush_limit_danger_ :
        edit.active ? brush_limit_normal_ : brush_card_border_, edit.active ? 1.6f : 1.f);
    const float tx = input.left + 12.f;
    const auto value = edit.active ? edit.text : data_limit_bytes_ ? LimitInGiB(data_limit_bytes_) : L"";
    const bool placeholder = value.empty();
    const auto text = placeholder ? std::wstring(edit.active ? L"0 removes the limit" : L"Monthly limit") : value;
    if (edit.active && edit.selected && !placeholder) {
        const auto selection = D2D1::RectF(tx - 2, input.top + 6, tx + 7.2f * value.size() + 2, input.bottom - 6);
        render_target_->FillRoundedRectangle(D2D1::RoundedRect(selection,3.f,3.f), brush_action_bg_);
    }
    render_target_->DrawText(text.data(), static_cast<UINT32>(text.size()), format_limit_input_,
        D2D1::RectF(tx, input.top, input.right - 42.f, input.bottom),
        placeholder ? brush_text_secondary_ : edit.active && edit.selected ? brush_tooltip_text_ : brush_text_primary_);
    if (edit.active && (!edit.selected || placeholder)) {
        const float caret = std::floor(tx + 7.2f * edit.caret) - .5f;
        render_target_->DrawLine(D2D1::Point2F(caret,input.top+9.f),D2D1::Point2F(caret,input.bottom-9.f),brush_text_primary_);
    }
    render_target_->DrawText(L"GiB", 3, format_limit_status_,
        D2D1::RectF(input.right - 42.f,input.top,input.right-12.f,input.bottom),brush_data_muted_);
    const auto round_button = D2D1::RoundedRect(button,17.f,17.f);
    render_target_->FillRoundedRectangle(round_button, brush_action_bg_);
    if (IsPointInside(button,mouse_x_,mouse_y_)) render_target_->FillRoundedRectangle(round_button,brush_hover_);
    const wchar_t* label = edit.active ? L"Save limit" : data_limit_bytes_ ? L"Edit limit" : L"Set limit";
    render_target_->DrawText(label,static_cast<UINT32>(wcslen(label)),format_welcome_button_,button,brush_tooltip_text_);
    const bool draw_data_picker =
        (data_picker_open_ || data_picker_visibility_ > 0.001f) &&
        (data_range_idx_ == 2 || data_range_idx_ == 3);
    if (draw_data_picker) {
        const bool monthly_picker = data_range_idx_ == 2;
        const float offset = ContentDrawOffset();
        const auto picker = GetDataPickerRect(layout, monthly_picker, data_picker_years_.size(),
            ContentViewportTop() + offset, ContentViewportBottom() + offset);
        const auto navigation = GetDataPickerNavigation(picker);
        const float picker_visibility = std::clamp(data_picker_visibility_, 0.0f, 1.0f);
        const bool animate_picker = picker_visibility < 0.999f;
        D2D1_MATRIX_3X2_F picker_base_transform{};
        render_target_->GetTransform(&picker_base_transform);
        ID2D1Layer* picker_layer = nullptr;
        if (animate_picker &&
            SUCCEEDED(render_target_->CreateLayer(nullptr, &picker_layer))) {
            const D2D1_LAYER_PARAMETERS picker_layer_parameters = D2D1::LayerParameters(
                D2D1::InfiniteRect(),
                nullptr,
                D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                D2D1::Matrix3x2F::Identity(),
                picker_visibility,
                nullptr,
                D2D1_LAYER_OPTIONS_NONE
            );
            render_target_->PushLayer(picker_layer_parameters, picker_layer);
            const float picker_scale = 0.96f + picker_visibility * 0.04f;
            const D2D1_POINT_2F picker_origin = D2D1::Point2F(
                (picker.left + picker.right) * 0.5f,
                picker.top + 18.0f
            );
            D2D1::Matrix3x2F picker_transform = D2D1::Matrix3x2F::Scale(
                picker_scale,
                picker_scale,
                picker_origin
            );
            picker_transform._31 += picker_base_transform._31;
            picker_transform._32 += picker_base_transform._32 -
                (1.0f - picker_visibility) * 12.0f;
            render_target_->SetTransform(picker_transform);
        }
        const float header_copy_left = picker.left + 14.0f;
        const float header_copy_right = picker.right - 14.0f;

        const D2D1_ROUNDED_RECT picker_shadow = D2D1::RoundedRect(
            D2D1::RectF(picker.left + 1.0f, picker.top + 4.0f, picker.right + 1.0f, picker.bottom + 5.0f),
            24.0f,
            24.0f
        );
        const D2D1_ROUNDED_RECT picker_round = D2D1::RoundedRect(picker, 24.0f, 24.0f);
        render_target_->FillRoundedRectangle(picker_shadow, brush_popup_shadow_);
        render_target_->FillRoundedRectangle(picker_round, brush_popup_bg_);
        render_target_->DrawRoundedRectangle(picker_round, brush_card_border_, 1.0f);

        const std::wstring picker_title = monthly_picker ? L"Choose month" : L"Choose year";
        const std::wstring picker_subtitle = monthly_picker ? L"Daily totals by month" : L"Monthly totals by year";
        render_target_->DrawText(
            picker_title.c_str(),
            static_cast<UINT32>(picker_title.length()),
            format_picker_title_,
            D2D1::RectF(header_copy_left, picker.top + 15.0f, header_copy_right, picker.top + 37.0f),
            brush_text_primary_
        );
        render_target_->DrawText(
            picker_subtitle.c_str(),
            static_cast<UINT32>(picker_subtitle.length()),
            format_picker_subtitle_,
            D2D1::RectF(header_copy_left, picker.top + 40.0f, header_copy_right, picker.top + 62.0f),
            brush_text_secondary_
        );

        if (hist_snap.available_years.empty()) {
            const std::wstring empty_picker_text = L"No saved traffic history is available yet.";
            render_target_->DrawText(
                empty_picker_text.c_str(),
                static_cast<UINT32>(empty_picker_text.length()),
                format_picker_subtitle_,
                D2D1::RectF(header_copy_left, picker.top + 74.0f, header_copy_right, picker.bottom - 14.0f),
                brush_text_secondary_
            );
        } else {
            const auto draw_picker_button = [&](const D2D1_RECT_F& rect,
                                                const wchar_t* label,
                                                UINT32 length,
                                                IDWriteTextFormat* text_format,
                                                float radius,
                                                bool selected,
                                                bool enabled,
                                                bool month_style) {
                const D2D1_ROUNDED_RECT button = D2D1::RoundedRect(rect, radius, radius);
                const bool hot = data_picker_open_ && enabled && IsPointInside(rect, mouse_x_, mouse_y_);
                if (selected) {
                    render_target_->FillRoundedRectangle(button, brush_text_primary_);
                } else if (month_style) {
                    render_target_->FillRoundedRectangle(button, hot ? brush_hover_ : brush_picker_month_bg_);
                    render_target_->DrawRoundedRectangle(button, brush_picker_month_border_, 1.0f);
                } else if (enabled) {
                    render_target_->FillRoundedRectangle(button, hot ? brush_hover_ : brush_sidebar_bg_);
                    render_target_->DrawRoundedRectangle(button, brush_card_border_, 1.0f);
                } else {
                    render_target_->FillRoundedRectangle(button, brush_popup_bg_);
                    render_target_->DrawRoundedRectangle(button, brush_chart_grid_, 1.0f);
                }

                ID2D1SolidColorBrush* text_brush = selected
                    ? brush_active_text_
                    : (enabled ? brush_text_primary_ : brush_chart_tick_);
                render_target_->DrawText(label, length, text_format, rect, text_brush);
            };

            if (monthly_picker) {
                render_target_->DrawText(
                    L"Months",
                    6,
                    format_picker_section_,
                    D2D1::RectF(picker.left + 14.0f, picker.top + 106.0f, picker.right - 14.0f, picker.top + 120.0f),
                    brush_text_secondary_
                );

                const int year_index = std::clamp(
                    data_picker_page_,
                    0,
                    static_cast<int>(hist_snap.available_years.size()) - 1
                );
                const int picker_year = hist_snap.available_years[year_index];
                draw_picker_button(navigation.previous, L"\x2039", 1, format_picker_nav_, 14.0f, false,
                    year_index + 1 < static_cast<int>(hist_snap.available_years.size()), false);
                draw_picker_button(navigation.next, L"\x203A", 1, format_picker_nav_, 14.0f, false, year_index > 0, false);

                const std::wstring year_label = std::to_wstring(picker_year);
                render_target_->DrawText(
                    year_label.c_str(),
                    static_cast<UINT32>(year_label.length()),
                    format_picker_range_,
                    navigation.label,
                    brush_text_primary_
                );

                const float grid_x = picker.left + 14.0f;
                const float grid_y = picker.top + 126.0f;
                const float grid_w = picker.right - picker.left - 28.0f;
                const float cell_gap = 6.0f;
                const float cell_w = (grid_w - cell_gap * 3.0f) / 4.0f;
                const float cell_h = 34.0f;
                for (int month = 1; month <= 12; ++month) {
                    const int column = (month - 1) % 4;
                    const int row = (month - 1) / 4;
                    const D2D1_RECT_F cell = D2D1::RectF(
                        grid_x + column * (cell_w + cell_gap),
                        grid_y + row * (cell_h + cell_gap),
                        grid_x + column * (cell_w + cell_gap) + cell_w,
                        grid_y + row * (cell_h + cell_gap) + cell_h
                    );
                    draw_picker_button(
                        cell,
                        kShortMonthNames[month - 1],
                        3,
                        format_picker_month_,
                        17.0f,
                        picker_year == data_history_year_ && month == data_history_month_,
                        true,
                        true
                    );
                }
            } else {
                constexpr int kYearsPerPage = 12;
                const int page_count = std::max(
                    1,
                    static_cast<int>((hist_snap.available_years.size() + kYearsPerPage - 1) / kYearsPerPage)
                );
                const int page = std::clamp(data_picker_page_, 0, page_count - 1);
                const int first_index = page * kYearsPerPage;
                const int last_index = std::min(
                    static_cast<int>(hist_snap.available_years.size()),
                    first_index + kYearsPerPage
                );
                draw_picker_button(navigation.previous, L"\x2039", 1, format_picker_nav_, 14.0f, false, page + 1 < page_count, false);
                draw_picker_button(navigation.next, L"\x203A", 1, format_picker_nav_, 14.0f, false, page > 0, false);

                std::wstring page_label = std::to_wstring(hist_snap.available_years[last_index - 1]);
                if (first_index + 1 < last_index) {
                    page_label += L" - ";
                    page_label += std::to_wstring(hist_snap.available_years[first_index]);
                }
                render_target_->DrawText(
                    page_label.c_str(),
                    static_cast<UINT32>(page_label.length()),
                    format_picker_range_,
                    navigation.label,
                    brush_text_primary_
                );

                const float grid_x = picker.left + 14.0f;
                const float grid_y = picker.top + 106.0f;
                const float grid_w = picker.right - picker.left - 28.0f;
                const float cell_gap = 8.0f;
                const float cell_w = (grid_w - cell_gap * 2.0f) / 3.0f;
                const float cell_h = 42.0f;
                for (int index = first_index; index < last_index; ++index) {
                    const int visible_index = index - first_index;
                    const int column = visible_index % 3;
                    const int row = visible_index / 3;
                    const D2D1_RECT_F cell = D2D1::RectF(
                        grid_x + column * (cell_w + cell_gap),
                        grid_y + row * (cell_h + cell_gap),
                        grid_x + column * (cell_w + cell_gap) + cell_w,
                        grid_y + row * (cell_h + cell_gap) + cell_h
                    );
                    const std::wstring year_label = std::to_wstring(hist_snap.available_years[index]);
                    draw_picker_button(
                        cell,
                        year_label.c_str(),
                        static_cast<UINT32>(year_label.length()),
                        format_picker_year_,
                        16.0f,
                        hist_snap.available_years[index] == data_history_year_,
                        true,
                        false
                    );
                }

                const int visible_year_count = last_index - first_index;
                const int visible_year_rows = std::max(1, (visible_year_count + 2) / 3);
                const float months_label_y = grid_y + visible_year_rows * cell_h +
                    (visible_year_rows - 1) * cell_gap + 14.0f;
                render_target_->DrawText(
                    L"Months",
                    6,
                    format_picker_section_,
                    D2D1::RectF(picker.left + 14.0f, months_label_y, picker.right - 14.0f, months_label_y + 14.0f),
                    brush_text_secondary_
                );

                const float months_grid_y = months_label_y + 20.0f;
                const float month_gap = 6.0f;
                const float month_w = (grid_w - month_gap * 3.0f) / 4.0f;
                const float month_h = 34.0f;
                for (int month = 1; month <= 12; ++month) {
                    const int column = (month - 1) % 4;
                    const int row = (month - 1) / 4;
                    const D2D1_RECT_F cell = D2D1::RectF(
                        grid_x + column * (month_w + month_gap),
                        months_grid_y + row * (month_h + month_gap),
                        grid_x + column * (month_w + month_gap) + month_w,
                        months_grid_y + row * (month_h + month_gap) + month_h
                    );
                    draw_picker_button(
                        cell,
                        kShortMonthNames[month - 1],
                        3,
                        format_picker_month_,
                        17.0f,
                        false,
                        true,
                        true
                    );
                }
            }
        }
        if (picker_layer) {
            render_target_->SetTransform(picker_base_transform);
            render_target_->PopLayer();
            picker_layer->Release();
        }
    }
    ReportContentBottom(layout.limit_y + layout.limit_h + 12.0f);
}

const AppActivityItem* AppRenderer::AppAt(int x, int y) const {
    if (active_tab_ != ActiveTab::Apps || settings_open_ || welcome_tour_.IsOpen() ||
        update_prompt_open_ || popup_.Open() || MainGraphicsUnavailable() ||
        y < ContentViewportTop() || y >= ContentViewportBottom()) return nullptr;
    for (const auto& row : visible_app_rows_)
        if (IsPointInside(row.bounds,x,y)) return &row.app;
    return nullptr;
}

void AppRenderer::DrawAppMonitor(D2D1_SIZE_F rt_size, const AppActivitySnapshot& app_snap) {
    visible_app_rows_.clear();
    const float side = std::clamp(rt_size.width * 0.032f, 16.0f, 30.0f);
    const float start_x = side;
    const float content_w = rt_size.width - side * 2.0f;
    const float start_y = UIStyle::TITLEBAR_HEIGHT + UIStyle::TABBAR_HEIGHT + 16.0f;

    const bool show_restart_button = !app_snap.is_admin;
    constexpr float restart_button_width = MainContentLayout::app_admin_button_width;
    constexpr float restart_button_height = 24.0f;
    const float restart_button_x = start_x + content_w - restart_button_width;
    const float title_right = restart_button_x - 10.0f;
    render_target_->DrawText(
        L"App network activity",
        20,
        format_app_header_,
        D2D1::RectF(start_x + 4.0f, start_y, title_right, start_y + 20.0f),
        brush_text_primary_
    );

    if (show_restart_button) {
        const D2D1_RECT_F restart_rect = D2D1::RectF(
            restart_button_x,
            start_y - 2.0f,
            restart_button_x + restart_button_width,
            start_y - 2.0f + restart_button_height
        );
        const D2D1_ROUNDED_RECT restart_round = D2D1::RoundedRect(restart_rect, 12.0f, 12.0f);
        render_target_->FillRoundedRectangle(restart_round, brush_card_bg_);
        render_target_->DrawRoundedRectangle(restart_round, brush_accent_dl_, 1.0f);
        render_target_->DrawText(
            L"Run as administrator",
            20,
            format_app_body_bold_,
            D2D1::RectF(restart_rect.left + 14.0f, restart_rect.top + 5.0f, restart_rect.right - 8.0f, restart_rect.bottom - 3.0f),
            brush_accent_dl_
        );
    }

    if (app_snap.is_admin) {
        render_target_->DrawText(L"Administrator", 13, format_app_body_bold_,
            D2D1::RectF(restart_button_x + 24.0f, start_y + 2.0f, start_x + content_w, start_y + 22.0f), brush_accent_sys_);
    }

    std::wstring subtitle;
    if (app_snap.requires_admin) {
        subtitle = L"Standard access: app connections only. Run as administrator\nto capture live per-app rates and session usage.";
    } else if (!app_snap.bandwidth_available && !app_snap.status_message.empty()) {
        subtitle = app_snap.status_message;
    } else {
        subtitle = L"Live rates and session totals across captured adapters.\nRight-click an app for its file and process details.";
    }
    render_target_->DrawText(
        subtitle.c_str(),
        static_cast<UINT32>(subtitle.length()),
        format_app_subtitle_,
        D2D1::RectF(start_x + 4.0f, start_y + 26.0f, start_x + content_w - 4.0f, start_y + 72.0f),
        brush_text_secondary_
    );

    // The engine already removes empty rows and sorts by session usage.
    // Retain a fallback for unsorted test/input snapshots without copying
    // process lists and paths on every render.
    const auto& source = app_snap.active_apps;
    std::vector<AppActivityItem> sorted;
    if (!std::is_sorted(source.begin(), source.end(), AppTrafficPresentation::MostUsageFirst)) {
        sorted = source;
        std::sort(sorted.begin(),sorted.end(),AppTrafficPresentation::MostUsageFirst);
    }
    const auto& apps = sorted.empty() ? source : sorted;
    const uint64_t largest_session_bytes = apps.empty() ? 0 : AppTrafficPresentation::SessionBytes(apps.front());

    // At Watchman's compact width the source flex row stacks below the subtitle:
    // the data-usage action fills the row and the count remains a separate pill.
    const float usage_y = start_y + 80.0f;
    const float badge_width = 26.0f;
    const float usage_right = start_x + content_w - badge_width - 8.0f;
    const D2D1_RECT_F usage_rect = D2D1::RectF(start_x, usage_y, usage_right, usage_y + 28.0f);
    const D2D1_ROUNDED_RECT usage_round = D2D1::RoundedRect(usage_rect, 14.0f, 14.0f);
    render_target_->DrawRoundedRectangle(usage_round, brush_card_border_, 1.0f);

    constexpr float usage_group_width = 176.0f;
    const float usage_group_left = usage_rect.left + (usage_rect.right - usage_rect.left - usage_group_width) * 0.5f;
    DrawVectorIcon(
        render_target_,
        VectorIcon::Bars,
        D2D1::RectF(usage_group_left, usage_y + 6.0f, usage_group_left + 16.0f, usage_y + 23.0f),
        brush_text_secondary_,
        1.1f
    );
    render_target_->DrawText(
        L"Windows data usage",
        18,
        format_app_body_bold_,
        D2D1::RectF(usage_group_left + 23.0f, usage_y + 6.0f, usage_group_left + usage_group_width, usage_y + 23.0f),
        brush_text_primary_
    );

    const float count_x = start_x + content_w - badge_width;
    const D2D1_RECT_F count_rect = D2D1::RectF(count_x, usage_y + 4.0f, count_x + badge_width, usage_y + 24.0f);
    render_target_->FillRoundedRectangle(D2D1::RoundedRect(count_rect, 10.0f, 10.0f), brush_text_primary_);
    ID2D1SolidColorBrush* count_text = nullptr;
    const D2D1_COLOR_F count_text_color = effective_theme_ == ThemeMode::Light
        ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f)
        : D2D1::ColorF(0.03f, 0.03f, 0.03f, 1.0f);
    render_target_->CreateSolidColorBrush(count_text_color, &count_text);
    const std::wstring count_label = std::to_wstring(apps.size());
    render_target_->DrawText(
        count_label.c_str(),
        static_cast<UINT32>(count_label.length()),
        format_app_badge_,
        count_rect,
        count_text
    );
    if (count_text) {
        count_text->Release();
    }

    constexpr float header_height = 34.0f;
    constexpr float row_height = 70.0f;
    const float table_y = usage_y + 46.0f;
    const float table_height = std::max(
        118.0f,
        header_height + static_cast<float>(std::max<size_t>(apps.size(), 1)) * row_height
    );
    const D2D1_RECT_F table_rect = D2D1::RectF(start_x, table_y, start_x + content_w, table_y + table_height);
    DrawCard(table_rect);

    const auto columns = MainContentLayout::GetAppColumns(table_rect.left, content_w);
    const float col_name_right = columns.name_right;
    const float col_down_right = columns.download_right;
    const float col_up_right = columns.upload_right;
    const float table_right = columns.right;
    const float cell_padding = 10.0f;

    render_target_->DrawText(L"Application", 11, format_app_label_,
        D2D1::RectF(table_rect.left + cell_padding, table_y + 9.0f, col_name_right - 4.0f, table_y + header_height),
        brush_text_secondary_);
    render_target_->DrawText(L"Live down", 9, format_app_label_,
        D2D1::RectF(col_name_right + cell_padding, table_y + 9.0f, col_down_right - 4.0f, table_y + header_height),
        brush_text_secondary_);
    render_target_->DrawText(L"Live up", 7, format_app_label_,
        D2D1::RectF(col_down_right + cell_padding, table_y + 9.0f, col_up_right - 4.0f, table_y + header_height),
        brush_text_secondary_);
    render_target_->DrawText(L"Conns", 5, format_app_label_,
        D2D1::RectF(col_up_right + 2.0f, table_y + 9.0f, table_right - 2.0f, table_y + header_height),
        brush_text_secondary_);
    render_target_->DrawLine(
        D2D1::Point2F(table_rect.left, table_y + header_height),
        D2D1::Point2F(table_rect.right, table_y + header_height),
        brush_card_border_,
        1.0f
    );

    if (apps.empty()) {
        const std::wstring empty_message = app_snap.requires_admin
            ? L"Per-app bandwidth needs administrator rights on Windows. The list can still show apps and connections, but live download/upload by app is unavailable until the app is run as administrator."
            : L"No app network activity yet. Apps that touch the network will stay listed here for this session.";
        render_target_->DrawText(
            empty_message.c_str(),
            static_cast<UINT32>(empty_message.length()),
            format_app_subtitle_,
            D2D1::RectF(table_rect.left + 24.0f, table_y + header_height + 22.0f, table_rect.right - 24.0f, table_rect.bottom - 16.0f),
            brush_text_secondary_
        );
        ReportContentBottom(table_rect.bottom + 20.0f);
        return;
    }

    // Reuse the same pen for all visible rows. Apply the usage tint to
    // the small monogram instead of painting red blocks behind normal traffic.
    auto* pen = brush_active_;
    const auto original_color = pen->GetColor();
    const bool dark = effective_theme_ == ThemeMode::Dark;
    const auto status_label = [](const std::wstring& status) {
        if (status == L"live") return std::wstring(L"Live");
        if (status == L"background") return std::wstring(L"Background");
        return std::wstring(L"Recent");
    };
    const auto last_active_label = [](uint64_t seconds) {
        if (seconds <= 3) return std::wstring(L"Last active now");
        if (seconds < 60) return L"Last active " + std::to_wstring(seconds) + L"s ago";
        if (seconds < 3600) return L"Last active " + std::to_wstring(seconds / 60) + L"m ago";
        return L"Last active " + std::to_wstring(seconds / 3600) + L"h ago";
    };
    const auto ellipsize = [](const std::wstring& value, float available_width) {
        const size_t max_chars = std::max<size_t>(3, static_cast<size_t>(available_width / 7.0f));
        if (value.length() <= max_chars) {
            return value;
        }
        return value.substr(0, max_chars - 3) + L"...";
    };

    const AppActivityItem* hovered_app = nullptr;
    const float viewport_top = ContentViewportTop() + ContentDrawOffset();
    const float viewport_bottom = ContentViewportBottom() + ContentDrawOffset();
    float row_y = table_y + header_height;
    for (size_t index = 0; index < apps.size(); ++index) {
        const AppActivityItem& app = apps[index];
        const D2D1_RECT_F row_rect = D2D1::RectF(table_rect.left + 1.0f, row_y, table_rect.right - 1.0f, row_y + row_height);
        if (row_rect.bottom < viewport_top || row_rect.top > viewport_bottom) {
            row_y += row_height;
            continue;
        }
        // Keep the identity of the displayed row, including while a new ETW
        // sample is waiting to be painted or another app overtakes this one.
        const float offset = ContentDrawOffset();
        visible_app_rows_.push_back({D2D1::RectF(row_rect.left, row_rect.top-offset,
            row_rect.right, row_rect.bottom-offset), app});
        const bool high_usage = app_snap.bandwidth_available &&
            AppTrafficPresentation::SessionBytes(app) > 10ULL * 1024ULL * 1024ULL;
        if (IsPointInside(row_rect, mouse_x_, mouse_y_)) {
            render_target_->FillRoundedRectangle(D2D1::RoundedRect(row_rect, 13, 13), brush_hover_);
        }
        if (index + 1 < apps.size()) {
            render_target_->DrawLine(
                D2D1::Point2F(table_rect.left + 8.0f, row_y + row_height),
                D2D1::Point2F(table_rect.right - 8.0f, row_y + row_height),
                brush_card_border_,
                1.0f
            );
        }

        const std::wstring label = status_label(app.status);
        const float label_width = label == L"Background" ? 86.0f : (label == L"Recent" ? 56.0f : 39.0f);
        const float icon_left = table_rect.left + cell_padding;
        const D2D1_RECT_F icon_rect = D2D1::RectF(icon_left, row_y + 12.0f, icon_left + 24.0f, row_y + 36.0f);
        auto tile = high_usage ? palette_.AccentDownload : palette_.TextSecondary;
        tile.a = dark ? .19f : .10f;
        pen->SetColor(tile);
        render_target_->FillRoundedRectangle(D2D1::RoundedRect(icon_rect, 8, 8), pen);
        wchar_t letter = app.name.empty() ? L"?"[0] : static_cast<wchar_t>(towupper(app.name[0]));
        const std::wstring icon_letter(1, letter);
        render_target_->DrawText(icon_letter.c_str(), 1, format_app_icon_, icon_rect, brush_text_primary_);

        const float name_left = icon_rect.right + 8.0f;
        const float badge_left = name_left;
        const float name_width = std::max(12.0f, col_name_right - cell_padding - name_left);
        const std::wstring display_name = ellipsize(app.name.empty() ? L"Process" : app.name, name_width);
        render_target_->DrawText(
            display_name.c_str(),
            static_cast<UINT32>(display_name.length()),
            format_app_body_bold_,
            D2D1::RectF(name_left, row_y + 6.0f, col_name_right - cell_padding, row_y + 25.0f),
            brush_text_primary_
        );

        D2D1_COLOR_F status_background = effective_theme_ == ThemeMode::Light
            ? D2D1::ColorF(0.10f, 0.10f, 0.12f, 0.08f) : palette_.ControlHover;
        D2D1_COLOR_F status_foreground = palette_.TextSecondary;
        if (app.status == L"live") {
            status_background = D2D1::ColorF(0.23f, 0.51f, 0.96f, 0.12f);
            status_foreground = effective_theme_ == ThemeMode::Light
                ? D2D1::ColorF(0.11f, 0.31f, 0.85f, 1.0f) : palette_.AccentDownload;
        } else if (app.status == L"background") {
            status_background = D2D1::ColorF(0.06f, 0.73f, 0.51f, 0.12f);
            status_foreground = effective_theme_ == ThemeMode::Light
                ? D2D1::ColorF(0.02f, 0.47f, 0.34f, 1.0f) : palette_.AccentSystem;
        }
        const auto status_rect = D2D1::RectF(badge_left, row_y + 44, badge_left + label_width, row_y + 62);
        pen->SetColor(status_background);
        render_target_->FillRoundedRectangle(D2D1::RoundedRect(status_rect, 9, 9), pen);
        pen->SetColor(status_foreground);
        render_target_->DrawText(label.c_str(), static_cast<UINT32>(label.size()), format_app_badge_, status_rect, pen);

        const std::wstring last_active = AppTrafficPresentation::SessionBytes(app)
            ? last_active_label(app.last_active_seconds) : L"Connections only";
        render_target_->DrawText(
            last_active.c_str(),
            static_cast<UINT32>(last_active.length()),
            format_app_body_,
            D2D1::RectF(name_left, row_y + 24.0f, col_name_right - cell_padding, row_y + 41.0f),
            brush_text_secondary_
        );

        const D2D1_RECT_F down_rect = D2D1::RectF(col_name_right + cell_padding, row_y + 6.0f, col_down_right - 4.0f, row_y + 43.0f);
        const D2D1_RECT_F up_rect = D2D1::RectF(col_down_right + cell_padding, row_y + 6.0f, col_up_right - 4.0f, row_y + 43.0f);
        if (app_snap.bandwidth_available) {
            const auto draw_live_rate = [&](uint64_t bits_per_second, const D2D1_RECT_F& area, ID2D1Brush* accent) {
                std::wstring value, unit;
                FormatSpeedWithUnit(bits_per_second / 8.0, value, unit);
                render_target_->DrawText(value.c_str(), static_cast<UINT32>(value.size()), format_app_body_bold_,
                    D2D1::RectF(area.left, row_y + 10.0f, area.right, row_y + 28.0f),
                    bits_per_second > 0 ? accent : brush_text_secondary_);
                render_target_->DrawText(unit.c_str(), static_cast<UINT32>(unit.size()), format_app_mono_,
                    D2D1::RectF(area.left, row_y + 30.0f, area.right, row_y + 46.0f), brush_text_secondary_);
            };
            pen->SetColor(dark ? palette_.AccentDownload : D2D1::ColorF(0x1852C7));
            draw_live_rate(app.current_download_bps, down_rect, pen);
            pen->SetColor(dark ? palette_.AccentUpload : D2D1::ColorF(0xAB440B));
            draw_live_rate(app.current_upload_bps, up_rect, pen);

            const auto bar = AppTrafficPresentation::UsageBar(app, largest_session_bytes);
            const auto usage = MainContentLayout::GetAppUsageRow(down_rect.left, up_rect.right);
            const D2D1_RECT_F track = D2D1::RectF(usage.bar_left, row_y + 54.0f, usage.bar_right, row_y + 59.0f);
            render_target_->FillRoundedRectangle(D2D1::RoundedRect(track, 2.5f, 2.5f), brush_hover_);
            const float bar_width = track.right - track.left;
            const float split = track.left + static_cast<float>(bar.download) * bar_width;
            render_target_->FillRectangle(D2D1::RectF(track.left, track.top, split, track.bottom), brush_accent_dl_);
            render_target_->FillRectangle(D2D1::RectF(split, track.top,
                split + static_cast<float>(bar.upload) * bar_width, track.bottom), brush_accent_ul_);
            const std::wstring total = FormatAppTotalBytes(AppTrafficPresentation::SessionBytes(app));
            format_app_mono_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
            render_target_->DrawText(total.c_str(), static_cast<UINT32>(total.size()), format_app_mono_,
                D2D1::RectF(usage.total_left, row_y + 48.0f, usage.total_right, row_y + 65.0f), brush_text_secondary_);
            format_app_mono_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            if (mouse_x_ >= usage.bar_left && mouse_x_ <= usage.total_right && mouse_y_ >= row_y && mouse_y_ < row_y + row_height) {
                hovered_app = &app;
            }
        } else {
            render_target_->DrawText(L"\u2014", 1, format_app_body_bold_, down_rect, brush_text_secondary_);
            render_target_->DrawText(L"\u2014", 1, format_app_body_bold_, up_rect, brush_text_secondary_);
            const wchar_t* reason = app_snap.requires_admin ? L"Requires admin" : L"Capture unavailable";
            render_target_->DrawText(reason, static_cast<UINT32>(wcslen(reason)), format_app_mono_,
                D2D1::RectF(down_rect.left, row_y + 40.0f, up_rect.right, row_y + 59.0f), brush_text_secondary_);
        }

        const std::wstring connections = std::to_wstring(app.active_connections);
        render_target_->DrawText(
            connections.c_str(),
            static_cast<UINT32>(connections.length()),
            format_app_conns_,
            D2D1::RectF(col_up_right + 2.0f, row_y, table_right - 2.0f, row_y + row_height),
            brush_text_primary_
        );
        row_y += row_height;
    }

    if (hovered_app) {
        constexpr float tooltip_width = 268.0f, tooltip_height = 142.0f;
        const float left = std::clamp(static_cast<float>(mouse_x_) - tooltip_width * 0.5f,
            start_x, start_x + content_w - tooltip_width);
        const float top = std::clamp(static_cast<float>(mouse_y_) - tooltip_height - 12.0f,
            viewport_top + 4.0f, std::max(viewport_top + 4.0f, viewport_bottom - tooltip_height - 4.0f));
        const auto tooltip = D2D1::RoundedRect(D2D1::RectF(left, top, left + tooltip_width, top + tooltip_height), 6.0f, 6.0f);
        render_target_->FillRoundedRectangle(tooltip, brush_tooltip_bg_);
        render_target_->DrawRoundedRectangle(tooltip, brush_tooltip_border_, 1.0f);
        IDWriteTextLayout* title_layout = nullptr;
        if (SUCCEEDED(dwrite_factory_->CreateTextLayout(hovered_app->name.c_str(), static_cast<UINT32>(hovered_app->name.size()),
            format_tooltip_title_, tooltip_width - 24.0f, 19.0f, &title_layout))) {
            IDWriteInlineObject* ellipsis = nullptr;
            if (SUCCEEDED(dwrite_factory_->CreateEllipsisTrimmingSign(format_tooltip_title_, &ellipsis))) {
                const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                title_layout->SetTrimming(&trimming, ellipsis);
                ellipsis->Release();
            }
            render_target_->DrawTextLayout(D2D1::Point2F(left + 12.0f, top + 9.0f), title_layout,
                brush_tooltip_text_, D2D1_DRAW_TEXT_OPTIONS_CLIP);
            title_layout->Release();
        }
        const std::wstring rows[] = {
            L"Captured since Watchman started",
            L"Download: " + FormatAppTotalBytes(hovered_app->total_download_bytes),
            L"Upload: " + FormatAppTotalBytes(hovered_app->total_upload_bytes),
            L"Total: " + FormatAppTotalBytes(AppTrafficPresentation::SessionBytes(*hovered_app)),
            L"Session only; all captured adapters"
        };
        for (int row = 0; row < 5; ++row) {
            const float y = top + 33.0f + row * 20.0f;
            render_target_->DrawText(rows[row].c_str(), static_cast<UINT32>(rows[row].size()), format_tooltip_body_,
                D2D1::RectF(left + 12.0f, y, left + tooltip_width - 12.0f, y + 18.0f), brush_tooltip_text_);
        }
    }

    pen->SetColor(original_color);
    ReportContentBottom(table_rect.bottom + 20.0f);
}

void AppRenderer::DrawNetworkHealth(D2D1_SIZE_F rt_size, const NetworkSnapshot& net_snap, const DashboardSnapshot& dash_snap, const SpeedTestSnapshot& speed) {
    const auto& speed_res = speed.result;
    const bool speed_running = speed.Running();
    const NetworkTabLayout layout = GetNetworkTabLayout(rt_size.width);
    const float start_x = layout.side;
    const float start_y = layout.start_y;
    const float content_w = layout.content_w;
    const auto draw_surface = [this](const D2D1_RECT_F& rect, float radius) {
        const D2D1_ROUNDED_RECT rounded = D2D1::RoundedRect(rect, radius, radius);
        brush_card_bg_->SetOpacity(effective_theme_ == ThemeMode::Light ? .82f : 1.f);
        render_target_->FillRoundedRectangle(rounded, brush_card_bg_);
        brush_card_bg_->SetOpacity(1);
        render_target_->DrawRoundedRectangle(rounded, brush_card_border_, 1.0f);
    };

    // Top quality status card
    const D2D1_RECT_F score_card = D2D1::RectF(
        start_x, start_y, start_x + content_w, start_y + layout.quality_h
    );
    draw_surface(score_card, 18);

    // A pulse glyph and a text label convey connection health together.
    const bool has_replies = net_snap.ping_samples_received > 0;
    const bool offline = !net_snap.is_connected || !has_replies;
    std::wstring health_label;
    D2D1_COLOR_F status_color = palette_.AccentSystem;
    if (offline) {
        health_label = !WatchmanLiveReadings::NetworkReady(dash_snap) ? L"Starting..." : !net_snap.is_connected ? L"Disconnected"
            : (net_snap.ping_samples_sent == 0 ? L"Not measured" : L"No ICMP reply");
        status_color = D2D1::ColorF(0.96f, 0.62f, 0.04f);
    } else if (net_snap.packet_loss_percent >= 20.0f ||
               net_snap.latency_ms >= 180.0 ||
               net_snap.jitter_ms >= 50.0) {
        health_label = L"Unstable";
        status_color = D2D1::ColorF(0.93f, 0.25f, 0.23f);
    } else if (net_snap.packet_loss_percent > 0.0f ||
               net_snap.latency_ms >= 90.0 ||
               net_snap.jitter_ms >= 20.0) {
        health_label = L"Fair";
        status_color = D2D1::ColorF(0.96f, 0.62f, 0.04f);
    } else {
        health_label = L"Stable";
    }

    const auto mark = D2D1::Point2F(start_x + 36, start_y + 42);
    auto* status_brush = brush_active_;
    const auto original = status_brush->GetColor();
    status_brush->SetColor(status_color);
    status_brush->SetOpacity(.14f);
    render_target_->FillEllipse(D2D1::Ellipse(mark, 18, 18), status_brush);
    status_brush->SetOpacity(1);
    const D2D1_POINT_2F pulse[] = {
        {mark.x - 11,mark.y}, {mark.x - 6,mark.y}, {mark.x - 3,mark.y - 7},
        {mark.x + 2,mark.y + 7}, {mark.x + 5,mark.y}, {mark.x + 11,mark.y}
    };
    for (size_t i=1; i<std::size(pulse); ++i) {
        render_target_->DrawLine(pulse[i-1], pulse[i], status_brush, 1.8f);
        render_target_->FillEllipse(D2D1::Ellipse(pulse[i], .9f,.9f), status_brush);
    }
    status_brush->SetColor(original);

    // Quality labels
    render_target_->DrawText(
        L"ICMP health / Windows route", 27, format_dashboard_label_,
        D2D1::RectF(start_x + 68.0f, start_y + 15.0f, start_x + content_w - 16.0f, start_y + 30.0f),
        brush_text_secondary_
    );
    render_target_->DrawText(
        health_label.c_str(), static_cast<UINT32>(health_label.size()), format_network_quality_,
        D2D1::RectF(start_x + 68.0f, start_y + 30.0f, start_x + content_w - 16.0f, start_y + 52.0f),
        brush_text_primary_
    );

    std::wstring health_subtitle;
    if (offline) {
        health_subtitle = L"Waiting for replies from 8.8.8.8";
    } else {
        std::wstringstream subtitle;
        subtitle << std::fixed << std::setprecision(0)
                 << net_snap.latency_ms << L"ms avg \x00B7 "
                 << net_snap.jitter_ms << L"ms jitter \x00B7 "
                 << net_snap.packet_loss_percent << L"% loss";
        if (net_snap.active_adapter_type == L"Wi-Fi" && net_snap.wifi_signal_percent > 0) {
            subtitle << L" \x00B7 " << net_snap.wifi_signal_percent << L"% signal";
        } else if (net_snap.active_adapter_type == L"Ethernet") {
            subtitle << L" \x00B7 wired";
        }
        health_subtitle = subtitle.str();
    }
    render_target_->DrawText(
        health_subtitle.c_str(), static_cast<UINT32>(health_subtitle.size()), format_network_quality_sub_,
        D2D1::RectF(start_x + 68.0f, start_y + 52.0f, start_x + content_w - 16.0f, start_y + 71.0f),
        brush_text_secondary_
    );



    // 3 Diagnostic split cards: Latency | Jitter | Packet Loss
    const float row_y = layout.metrics_y;
    const float metric_gap = 10.0f;
    const float card_w = (content_w - metric_gap * 2.0f) / 3.0f;
    const float detail_h = layout.metrics_h;
    const auto draw_metric = [this, &draw_surface, row_y, detail_h](
        const D2D1_RECT_F& rect,
        const wchar_t* label,
        const std::wstring& value,
        const std::wstring& detail
    ) {
        draw_surface(rect, 18);
        render_target_->DrawText(
            label, static_cast<UINT32>(wcslen(label)), format_network_metric_label_,
            D2D1::RectF(rect.left + 8.0f, row_y + 15.0f, rect.right - 8.0f, row_y + 30.0f),
            brush_text_secondary_
        );
        render_target_->DrawText(
            value.c_str(), static_cast<UINT32>(value.size()), format_network_metric_value_,
            D2D1::RectF(rect.left + 6.0f, row_y + 31.0f, rect.right - 6.0f, row_y + 67.0f),
            brush_text_primary_
        );
        render_target_->DrawText(
            detail.c_str(), static_cast<UINT32>(detail.size()), format_network_metric_detail_,
            D2D1::RectF(rect.left + 6.0f, row_y + 75.0f, rect.right - 6.0f, row_y + detail_h - 8.0f),
            brush_text_secondary_
        );
    };

    std::wstring latency_value = L"--";
    std::wstring jitter_value = L"--";
    std::wstring loss_value = L"--";
    std::wstring latency_detail = L"Waiting for replies";
    std::wstring jitter_detail = L"Need more than one reply";
    std::wstring loss_detail = L"Waiting for replies";
    if (net_snap.ping_samples_sent > 0) {
        std::wstringstream latency_text;
        latency_text << std::fixed << std::setprecision(0) << net_snap.latency_ms << L"ms";
        // A firewall can block ICMP while DNS/HTTPS still work. Without a
        // reply latency is unknown, not evidence of an offline connection.
        latency_value = has_replies ? latency_text.str() : L"--";

        std::wstringstream replies;
        replies << net_snap.ping_samples_received << L"/" << net_snap.ping_samples_sent
                << L" replies from 8.8.8.8";
        latency_detail = replies.str();

        std::wstringstream loss_text;
        loss_text << std::fixed << std::setprecision(0) << net_snap.packet_loss_percent << L"%";
        loss_value = loss_text.str();

        std::wstringstream lost;
        lost << (net_snap.ping_samples_sent - net_snap.ping_samples_received)
             << L" of " << net_snap.ping_samples_sent << L" lost";
        loss_detail = lost.str();
    }
    if (net_snap.ping_samples_received > 1) {
        std::wstringstream jitter_text;
        jitter_text << std::fixed << std::setprecision(0) << net_snap.jitter_ms << L"ms";
        jitter_value = jitter_text.str();

        std::wstringstream range;
        range << L"Min " << std::fixed << std::setprecision(0) << net_snap.min_latency_ms
              << L"ms / Max " << net_snap.max_latency_ms << L"ms";
        jitter_detail = range.str();
    }

    const D2D1_RECT_F lat_rect = D2D1::RectF(start_x, row_y, start_x + card_w, row_y + detail_h);
    const D2D1_RECT_F jit_rect = D2D1::RectF(
        lat_rect.right + metric_gap, row_y, lat_rect.right + metric_gap + card_w, row_y + detail_h
    );
    const D2D1_RECT_F loss_rect = D2D1::RectF(
        jit_rect.right + metric_gap, row_y, jit_rect.right + metric_gap + card_w, row_y + detail_h
    );
    draw_metric(lat_rect, L"Latency", latency_value, latency_detail);
    draw_metric(jit_rect, L"Jitter", jitter_value, jitter_detail);
    draw_metric(loss_rect, L"Packet loss", loss_value, loss_detail);


    // Connection Grid details card
    const float grid_y = layout.connection_y;
    const float grid_h = layout.connection_h;
    const D2D1_RECT_F grid_card = D2D1::RectF(
        start_x, grid_y, start_x + content_w, grid_y + grid_h
    );
    draw_surface(grid_card, 18);

    render_target_->DrawText(
        L"Connection", 10, format_body_bold_,
        D2D1::RectF(start_x + 16.0f, grid_y + 14.0f, start_x + 220.0f, grid_y + 34.0f),
        brush_text_primary_
    );

    const wchar_t* keys[] = { L"Type", L"SSID / adapter", L"Link speed", L"Local IP" };
    std::wstring ssid_str = net_snap.wifi_ssid;
    if (ssid_str.empty()) {
        ssid_str = net_snap.active_adapter_name;
    }
    if (ssid_str.empty()) {
        ssid_str = L"Unavailable";
    } else if (ssid_str.length() > 24) {
        ssid_str = ssid_str.substr(0, 21) + L"...";
    }

    const std::wstring connection_type = net_snap.is_connected
        ? net_snap.active_adapter_type
        : L"Offline";
    const std::wstring values[] = {
        connection_type,
        ssid_str,
        FormatNetworkLinkSpeed(net_snap.receive_link_speed_bps, net_snap.link_speed_bps),
        net_snap.local_ip.empty() ? L"Unavailable" : net_snap.local_ip
    };

    const float icon_card_right = start_x + content_w - 16.0f;
    const float icon_card_x = icon_card_right - layout.signal_w;
    const float values_right = icon_card_x - 14.0f;
    const float values_left = start_x + content_w * 0.42f;
    for (int i = 0; i < 4; ++i) {
        const float text_y = grid_y + 43.0f + static_cast<float>(i) * 28.0f;
        render_target_->DrawText(
            keys[i], static_cast<UINT32>(wcslen(keys[i])), format_network_row_label_,
            D2D1::RectF(start_x + 16.0f, text_y, values_left - 12.0f, text_y + 17.0f),
            brush_text_secondary_
        );
        render_target_->DrawText(
            values[i].c_str(), static_cast<UINT32>(values[i].size()), format_network_row_value_,
            D2D1::RectF(values_left, text_y - 1.0f, values_right, text_y + 19.0f),
            brush_text_primary_
        );
        if (i < 3) {
            render_target_->DrawLine(
                D2D1::Point2F(start_x + 16.0f, text_y + 24.0f),
                D2D1::Point2F(values_right, text_y + 24.0f),
                brush_chart_grid_,
                1.0f
            );
        }
    }

    // Right signal card icon
    const float icon_card_top = grid_y + 52.0f;
    const D2D1_RECT_F icon_card = D2D1::RectF(
        icon_card_x, icon_card_top, icon_card_right, icon_card_top + layout.signal_h
    );
    const auto badge = GetConnectionBadge(net_snap);
    const auto icon_round = D2D1::RoundedRect(icon_card, 16, 16);
    auto* signal = net_snap.is_connected ? brush_accent_sys_ : brush_text_secondary_;
    signal->SetOpacity(effective_theme_ == ThemeMode::Dark ? .11f : .07f);
    render_target_->FillRoundedRectangle(icon_round, signal);
    signal->SetOpacity(1);
    const float cx = (icon_card.left + icon_card.right) / 2;
    const float center_y = icon_card.top + (badge.detail.empty() ? 32.f : 25.f);
    DrawVectorIcon(render_target_, badge.icon, D2D1::RectF(cx-16, center_y-16, cx+16, center_y+16),
        signal, 2.25f);
    const float title_y = center_y + 20;
    render_target_->DrawText(badge.title.c_str(), static_cast<UINT32>(badge.title.size()), format_data_period_,
        D2D1::RectF(icon_card.left+4, title_y, icon_card.right-4, title_y+18), brush_text_primary_);
    if (!badge.detail.empty()) {
        render_target_->DrawText(badge.detail.c_str(), static_cast<UINT32>(badge.detail.size()), format_network_signal_label_,
            D2D1::RectF(icon_card.left+4, title_y+17, icon_card.right-4, title_y+35), brush_text_secondary_);
    }

    // This choice controls monitoring across Watchman, including the dashboard
    // and taskbar widget. It intentionally lives with connection details, not
    // inside Speed Test, which always follows Windows' active route.
    const D2D1_RECT_F adapter_row = GetNetworkAdapterRowRect(layout);
    const D2D1_ROUNDED_RECT adapter_round = D2D1::RoundedRect(
        adapter_row,
        UIStyle::CORNER_RADIUS_SMALL,
        UIStyle::CORNER_RADIUS_SMALL
    );
    render_target_->FillRoundedRectangle(adapter_round, brush_card_bg_);
    render_target_->DrawRoundedRectangle(adapter_round, brush_card_border_, 1.0f);
    render_target_->DrawText(
        L"Monitoring adapter",
        18,
        format_network_row_label_,
        D2D1::RectF(adapter_row.left + 12.0f, adapter_row.top + 7.0f, adapter_row.left + 156.0f, adapter_row.bottom - 7.0f),
        brush_text_secondary_
    );
    std::wstring adapter_label = GetNetworkAdapterSelectionLabel();
    if (adapter_label.size() > 28) {
        adapter_label = adapter_label.substr(0, 25) + L"...";
    }
    render_target_->DrawText(
        adapter_label.c_str(),
        static_cast<UINT32>(adapter_label.size()),
        format_network_row_value_,
        D2D1::RectF(adapter_row.left + 160.0f, adapter_row.top + 6.0f, adapter_row.right - 30.0f, adapter_row.bottom - 6.0f),
        brush_text_primary_
    );
    const float cy = (adapter_row.top + adapter_row.bottom) * .5f;
    DrawVectorIcon(render_target_, VectorIcon::ChevronDown,
        D2D1::RectF(adapter_row.right - 24, cy - 7, adapter_row.right - 10, cy + 7), brush_text_secondary_);

    // Speed test card at the bottom
    const float test_y_pos = layout.speed_test_y;
    const auto result_status = SpeedTestPresentation::GetStatus(speed_res.download_state, speed_res.upload_state,
        speed_res.upload_server_confirmed, !speed_res.error_message.empty(), !speed_res.warning_message.empty());
    const bool show_notice = !speed_running && result_status.notice;
    const float test_h = show_notice ? 396.0f : layout.speed_test_h;
#ifdef WATCHMAN_RENDER_TESTING
    test_speed_card_visible_ = test_y_pos - CurrentContentScroll() >= ContentViewportTop() &&
        test_y_pos + test_h - CurrentContentScroll() <= ContentViewportBottom();
#endif
    const D2D1_RECT_F test_rect = D2D1::RectF(
        start_x, test_y_pos, start_x + content_w, test_y_pos + test_h
    );
    draw_surface(test_rect, 18);

    const auto btn_rect = SpeedActionBounds(layout);
    render_target_->DrawText(L"Speed test", 10, format_body_bold_,
        D2D1::RectF(start_x + 16.f, btn_rect.top + 8.f, btn_rect.left - 8.f, btn_rect.bottom),
        brush_text_primary_);
    const std::wstring disclosure = L"Uses substantial data. M-Lab publicly publishes IP, time and results. "
        L"Privacy details and consent are shown before each test.";
    render_target_->DrawText(disclosure.c_str(), static_cast<UINT32>(disclosure.size()), format_app_subtitle_,
        D2D1::RectF(start_x + 16.0f, test_y_pos + 54.0f, start_x + content_w - 16.0f, test_y_pos + 108.0f),
        brush_text_secondary_);

    const bool is_test_running = speed_running;
    const bool cancelling = speed.phase == SpeedTestPhase::Cancelling;
    const bool hover_run = speed.available && !cancelling && IsPointInside(btn_rect, mouse_x_, mouse_y_);
    const auto btn_round = D2D1::RoundedRect(btn_rect, 16.f, 16.f);
    const auto previous_action = brush_action_bg_->GetColor();
    auto action = is_test_running ? D2D1::ColorF(0xBB283D) : palette_.ActionBackground;
    if (hover_run) { action.r *= .84f; action.g *= .84f; action.b *= .84f; }
    brush_action_bg_->SetColor(action);
    render_target_->FillRoundedRectangle(btn_round, brush_action_bg_);
    brush_action_bg_->SetColor(previous_action);
    const std::wstring btn_label = !speed.available ? L"Starting" :
        cancelling ? L"Stopping" : is_test_running ? L"Cancel" : L"Run test";
    auto text_bounds = btn_rect;
    if (speed.available && !is_test_running) {
        const float x = btn_rect.left + 18.f, y = btn_rect.top + 16.f;
        const D2D1_POINT_2F points[] = {{x,y-5},{x+8,y},{x,y+5},{x,y-5}};
        for (int i=0; i<3; ++i) render_target_->DrawLine(points[i], points[i+1], brush_tooltip_text_, 1.5f);
        text_bounds.left += 16.f;
    }
    render_target_->DrawText(btn_label.c_str(), static_cast<UINT32>(btn_label.length()),
        format_welcome_button_, text_bounds, brush_tooltip_text_);

    // Table of speed results
    float res_y = test_y_pos + 112.0f;
    const wchar_t* res_keys[] = {
        speed_running || std::wcscmp(result_status.download_label, L"DOWNLOAD") == 0 ? L"Download" : result_status.download_label,
        speed_running || std::wcscmp(result_status.upload_label, L"UPLOAD") == 0 ? L"Upload" : result_status.upload_label,
        L"Latency", L"Server", speed_running ? L"Progress" : L"Last tested" };
    
    const auto& result = speed_res;
    const std::wstring dl_val = SpeedTestView::Rate(speed, true);
    const std::wstring ul_val = SpeedTestView::Rate(speed, false);
    std::wstring lat_val = L"--", srv_val = L"--";
    std::wstring stat_val = FormatSpeedTestTimestamp(result.completed_at_unix_seconds);
    const auto format_server = [](const SpeedTestResult& value) {
        if (value.server_name.empty()) return std::wstring{};
        if (value.server_city.empty()) return value.server_name;
        return value.server_name + L" \x00B7 " + value.server_city;
    };
    if (result.latency_ms > 0.0) {
        std::wostringstream text;
        text << std::fixed << std::setprecision(1) << result.latency_ms << L" ms";
        lat_val = text.str();
    } else if (speed_running) lat_val = L"Measuring...";
    if (speed_running) {
        if (result.server_name.empty()) srv_val = L"Locating...";
        stat_val = SpeedTestView::Progress(speed);
    } else if (!speed.available) stat_val = L"Monitoring is starting...";
    else if (speed.phase == SpeedTestPhase::Cancelled) stat_val = L"Cancelled";

    if (!result.server_name.empty()) {
        srv_val = format_server(result);
    }
    if (!is_test_running && !result.error_message.empty()) {
        if (srv_val == L"--") srv_val = L"M-Lab unavailable";
        // Keep the actual completion time; the status callout explains failure.
    }

    std::wstring res_vals[] = { dl_val, ul_val, lat_val, srv_val, stat_val };

    for (int i = 0; i < 5; ++i) {
        render_target_->DrawText(res_keys[i], static_cast<UINT32>(wcslen(res_keys[i])), format_network_speed_label_, D2D1::RectF(start_x + 16.0f, res_y, start_x + 116.0f, res_y + 22.0f), brush_text_secondary_);
        render_target_->DrawText(res_vals[i].c_str(), static_cast<UINT32>(res_vals[i].length()), format_network_speed_value_, D2D1::RectF(start_x + 124.0f, res_y, start_x + content_w - 16.0f, res_y + 22.0f), brush_text_primary_);

        res_y += 32.0f;
    }
    if (show_notice) {
        const auto notice = D2D1::RectF(start_x + 16.0f, test_y_pos + 280.0f, start_x + content_w - 16.0f, test_y_pos + 380.0f);
        render_target_->FillRoundedRectangle(D2D1::RoundedRect(notice, 10.0f, 10.0f), brush_popup_bg_);
        render_target_->DrawRoundedRectangle(D2D1::RoundedRect(notice, 10.0f, 10.0f), brush_card_border_, 1.0f);
        render_target_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(notice.left, notice.top + 12.0f,
            notice.left + 3.0f, notice.bottom - 12.0f), 1.5f, 1.5f), brush_limit_warning_);
        const auto details = SpeedTestPresentation::DetailsButton(start_x, start_x + content_w, test_y_pos);
        render_target_->DrawText(result_status.title, static_cast<UINT32>(wcslen(result_status.title)), format_body_bold_,
            D2D1::RectF(notice.left + 12.0f, notice.top + 14.0f, details.left - 10.0f, notice.top + 36.0f), brush_text_primary_);
        render_target_->DrawText(result_status.detail, static_cast<UINT32>(wcslen(result_status.detail)), format_app_subtitle_,
            D2D1::RectF(notice.left + 12.0f, notice.top + 44.0f, notice.right - 12.0f, notice.bottom - 10.0f), brush_text_secondary_);
        render_target_->FillRoundedRectangle(D2D1::RoundedRect(details, 7.0f, 7.0f),
            IsPointInside(details, mouse_x_, mouse_y_) ? brush_hover_ : brush_card_bg_);
        render_target_->DrawText(L"Details", 7, format_limit_button_, details, brush_text_primary_);
    }
    ReportContentBottom(test_y_pos + test_h + 20.0f);
}

void AppRenderer::DrawTools(
    D2D1_SIZE_F rt_size,
    const TrafficHistorySnapshot& hist_snap,
    const DiagnosticsSnapshot& diagnostics_snap
) {
    const std::vector<std::wstring> saved_months = GetToolsSavedMonths(hist_snap);
    const std::vector<int> saved_years = GetToolsSavedYears(hist_snap);
    const bool uses_month = ToolsExportUsesMonth(tools_export_period_index_);

    if (!uses_month &&
        std::find(saved_years.begin(), saved_years.end(), tools_export_year_) == saved_years.end()) {
        tools_export_year_ = saved_years.empty() ? 0 : saved_years.front();
    }
    if (uses_month &&
        std::find(saved_months.begin(), saved_months.end(), tools_export_month_) == saved_months.end()) {
        tools_export_month_ = saved_months.empty() ? L"" : saved_months.front();
    }

    const ToolsTabLayout layout = GetToolsTabLayout(
        rt_size.width,
        diagnostics_snap,
        !tools_export_status_.empty()
    );
    const float start_x = layout.side;
    const float content_w = layout.content_w;
    const auto contains = [this](const D2D1_RECT_F& rect) {
        return mouse_x_ >= rect.left && mouse_x_ <= rect.right &&
            mouse_y_ >= rect.top && mouse_y_ <= rect.bottom;
    };
    const auto draw_button = [&](const D2D1_RECT_F& rect, const wchar_t* text, bool accent, bool enabled) {
        const float radius = (rect.bottom - rect.top) * .5f;
        const auto round = D2D1::RoundedRect(rect, radius, radius);
        auto* fill = enabled ? (accent ? brush_action_bg_ : brush_text_primary_) : brush_hover_;
        render_target_->FillRoundedRectangle(round, fill);
        if (enabled && contains(rect)) render_target_->FillRoundedRectangle(round, brush_hover_);
        render_target_->DrawText(text, static_cast<UINT32>(wcslen(text)), format_limit_button_, rect,
            enabled ? (accent ? brush_tooltip_text_ : brush_active_text_) : brush_text_secondary_);
    };

    // Network diagnostics mirrors the Tauri flow: an idle hint, a running
    // state, then concrete results and fixes from the background service.
    const D2D1_RECT_F diagnostics_card = D2D1::RectF(
        start_x, layout.diagnostics_y, start_x + content_w, layout.diagnostics_y + layout.diagnostics_h
    );
    DrawCard(diagnostics_card);
    const auto heading = [&](float top, VectorIcon icon, const wchar_t* text) {
        const auto center = D2D1::Point2F(start_x + 32, top + 30);
        render_target_->FillEllipse(D2D1::Ellipse(center, 15, 15), brush_hover_);
        DrawVectorIcon(render_target_, icon, D2D1::RectF(center.x - 9, center.y - 9, center.x + 9, center.y + 9),
            brush_text_primary_, 1.5f);
        render_target_->DrawText(text, static_cast<UINT32>(wcslen(text)), format_body_bold_,
            D2D1::RectF(start_x + 56, top + 22, start_x + content_w - 157, top + 42), brush_text_primary_);
    };
    heading(layout.diagnostics_y, VectorIcon::Wifi, L"Network troubleshooter");
    const D2D1_RECT_F diagnostics_button = GetToolsHeaderButtonRect(layout, layout.diagnostics_y);
#ifdef WATCHMAN_LICENSE_ACTIVATION
    const bool diagnostics_paused = LicensePaused();
#else
    constexpr bool diagnostics_paused = false;
#endif
    draw_button(
        diagnostics_button,
        diagnostics_paused ? L"Paused" : diagnostics_snap.is_running ? L"Running..." : L"Run diagnostics",
        true,
        !diagnostics_snap.is_running && !diagnostics_paused
    );

    if (diagnostics_snap.is_running) {
        render_target_->DrawText(
            L"Running diagnostic tests...", 27, format_body_,
            D2D1::RectF(start_x + 20.0f, layout.diagnostics_y + 62.0f, start_x + content_w - 20.0f, layout.diagnostics_y + 84.0f),
            brush_text_secondary_
        );
    } else if (!diagnostics_snap.has_run) {
        constexpr wchar_t diagnostics_hint[] = L"Check connectivity and find network problems.";
        render_target_->DrawText(
            diagnostics_hint, static_cast<UINT32>(std::size(diagnostics_hint) - 1), format_body_,
            D2D1::RectF(start_x + 20.0f, layout.diagnostics_y + 62.0f, start_x + content_w - 26.0f, layout.diagnostics_y + 84.0f),
            brush_text_secondary_
        );
    } else {
        float row_y = layout.diagnostics_y + 54.0f;
        for (const DiagnosticTestResult& test : diagnostics_snap.tests) {
            D2D1_COLOR_F dot_color = D2D1::ColorF(0.98f, 0.62f, 0.05f);
            if (test.status == DiagnosticStatus::Passed) {
                dot_color = D2D1::ColorF(0.05f, 0.70f, 0.48f);
            } else if (test.status == DiagnosticStatus::Failed) {
                dot_color = D2D1::ColorF(0.94f, 0.24f, 0.25f);
            }
            ID2D1SolidColorBrush* dot_brush = nullptr;
            render_target_->CreateSolidColorBrush(dot_color, &dot_brush);
            render_target_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(start_x + 28.0f, row_y + 11.0f), 5.5f, 5.5f), dot_brush);
            dot_brush->Release();
            render_target_->DrawText(
                test.name.c_str(), static_cast<UINT32>(test.name.size()), format_body_bold_,
                D2D1::RectF(start_x + 44.0f, row_y, start_x + content_w - 18.0f, row_y + 18.0f), brush_text_primary_
            );
            render_target_->DrawText(
                test.message.c_str(), static_cast<UINT32>(test.message.size()), format_dashboard_note_,
                D2D1::RectF(start_x + 44.0f, row_y + 18.0f, start_x + content_w - 18.0f, row_y + 34.0f), brush_text_secondary_
            );
            row_y += 43.0f;
            if (test.status == DiagnosticStatus::Failed && !test.suggestion.empty()) {
                render_target_->DrawText(
                    test.suggestion.c_str(), static_cast<UINT32>(test.suggestion.size()), format_dashboard_note_,
                    D2D1::RectF(start_x + 44.0f, row_y, start_x + content_w - 18.0f, row_y + 30.0f), brush_text_secondary_
                );
                row_y += 38.0f;
            }
        }
    }

    // Real background check state; never label an offline/failed check current.
    const D2D1_RECT_F updates_card = D2D1::RectF(
        start_x, layout.updates_y, start_x + content_w, layout.updates_y + layout.updates_h
    );
    DrawCard(updates_card);
    heading(layout.updates_y, VectorIcon::Undo, L"Updates");
    const D2D1_RECT_F updates_button = GetToolsHeaderButtonRect(layout, layout.updates_y);
    const bool checking_update = update_notice_.Last().status == WatchmanUpdates::Status::Checking;
    draw_button(updates_button, checking_update ? L"Checking..." : L"Check for updates", true, !checking_update);
    const D2D1_RECT_F updates_status = D2D1::RectF(
        start_x + 20.0f, layout.updates_y + 56.0f, start_x + content_w - 20.0f, layout.updates_y + 116.0f
    );
    const D2D1_ROUNDED_RECT updates_status_round = D2D1::RoundedRect(updates_status, 18.0f, 18.0f);
    render_target_->FillRoundedRectangle(updates_status_round, brush_hover_);
    render_target_->DrawText(
        WatchmanUpdates::StatusText(update_notice_.Last()).c_str(),
        static_cast<UINT32>(WatchmanUpdates::StatusText(update_notice_.Last()).size()), format_body_bold_,
        D2D1::RectF(start_x + 35.0f, layout.updates_y + 70.0f, start_x + content_w - 35.0f, layout.updates_y + 89.0f),
        brush_text_primary_
    );
    render_target_->DrawText(
        (update_action_status_.empty() ? L"Official stable releases - no automatic installation" : update_action_status_.c_str()),
        static_cast<UINT32>(update_action_status_.empty() ? wcslen(L"Official stable releases - no automatic installation") : update_action_status_.size()), format_dashboard_note_,
        D2D1::RectF(start_x + 35.0f, layout.updates_y + 91.0f, start_x + content_w - 35.0f, layout.updates_y + 107.0f),
        brush_text_secondary_
    );

    // Export uses the same saved-history scopes as the Rust app. Format is
    // intentionally CSV-only, while period and scope are native menu pickers.
    const D2D1_RECT_F export_card = D2D1::RectF(
        start_x, layout.export_y, start_x + content_w, layout.export_y + layout.export_h
    );
    DrawCard(export_card);
    heading(layout.export_y, VectorIcon::Download, L"Export CSV");

    const float value_w = std::min(180.0f, std::max(134.0f, content_w * 0.37f));
    const float value_x = start_x + content_w - 20.0f - value_w;
    const auto draw_label = [&](const wchar_t* label, float top) {
        render_target_->DrawText(
            label, static_cast<UINT32>(wcslen(label)), format_body_bold_,
            D2D1::RectF(start_x + 20.0f, top + 5.0f, value_x - 14.0f, top + 25.0f), brush_text_primary_
        );
    };
    const auto draw_picker = [&](const D2D1_RECT_F& rect, const std::wstring& value, bool static_pill) {
        const D2D1_ROUNDED_RECT round = D2D1::RoundedRect(rect, 13.0f, 13.0f);
        if (!static_pill) {
            render_target_->FillRoundedRectangle(round, contains(rect) ? brush_hover_ : brush_card_bg_);
            render_target_->DrawRoundedRectangle(round, brush_card_border_, 1.0f);
            // Native selects use a compact chevron, not a letter-shaped "v".
            const float chevron_x = rect.right - 14.0f;
            const float chevron_y = (rect.top + rect.bottom) * 0.5f - 0.5f;
            render_target_->DrawLine(
                D2D1::Point2F(chevron_x - 3.5f, chevron_y - 1.5f),
                D2D1::Point2F(chevron_x, chevron_y + 2.0f),
                brush_text_primary_,
                1.25f
            );
            render_target_->DrawLine(
                D2D1::Point2F(chevron_x, chevron_y + 2.0f),
                D2D1::Point2F(chevron_x + 3.5f, chevron_y - 1.5f),
                brush_text_primary_,
                1.25f
            );
        }
        render_target_->DrawText(
            value.c_str(), static_cast<UINT32>(value.size()), format_theme_choice_,
            D2D1::RectF(rect.left + 10, rect.top, rect.right - (static_pill ? 10 : 30), rect.bottom),
            static_pill ? brush_text_secondary_ : brush_text_primary_);
    };

    const float first_row_y = layout.export_y + 53.0f;
    const D2D1_RECT_F format_rect = D2D1::RectF(value_x, first_row_y, value_x + value_w, first_row_y + 28.0f);
    const D2D1_RECT_F period_rect = D2D1::RectF(value_x, first_row_y + 36.0f, value_x + value_w, first_row_y + 64.0f);
    const D2D1_RECT_F scope_rect = D2D1::RectF(value_x, first_row_y + 72.0f, value_x + value_w, first_row_y + 100.0f);
    draw_label(L"Format", first_row_y);
    draw_picker(format_rect, L"CSV only", true);
    draw_label(L"Period", first_row_y + 36.0f);
    draw_picker(period_rect, ToolsExportPeriodLabel(tools_export_period_index_), false);
    draw_label(uses_month ? L"Month" : L"Year", first_row_y + 72.0f);
    const std::wstring scope_value = uses_month
        ? (tools_export_month_.empty() ? L"No data yet" : FormatToolsMonthLabel(tools_export_month_))
        : (tools_export_year_ == 0 ? L"No data yet" : std::to_wstring(tools_export_year_));
    draw_picker(scope_rect, scope_value, false);

    const wchar_t* helper = uses_month
        ? (tools_export_period_index_ == 0
            ? L"Export every saved day from the selected month."
            : L"Export only saved weeks from the selected month.")
        : (tools_export_period_index_ == 2
            ? L"Export every saved month from the selected year."
            : L"Export the saved total for the selected year only.");
    render_target_->DrawText(
        helper, static_cast<UINT32>(wcslen(helper)), format_dashboard_note_,
        D2D1::RectF(start_x + 20.0f, layout.export_y + 160.0f, start_x + content_w - 20.0f, layout.export_y + 178.0f),
        brush_text_secondary_
    );

    const bool can_export = uses_month ? !tools_export_month_.empty() : tools_export_year_ != 0;
    const D2D1_RECT_F export_button = GetToolsDownloadButtonRect(layout);
    draw_button(export_button, L"Download CSV", false, can_export);

    if (!tools_export_status_.empty()) {
        ID2D1SolidColorBrush* status_brush = nullptr;
        render_target_->CreateSolidColorBrush(
            tools_export_status_success_
                ? D2D1::ColorF(0.04f, 0.63f, 0.43f)
                : D2D1::ColorF(0.88f, 0.20f, 0.20f),
            &status_brush
        );
        render_target_->DrawText(
            tools_export_status_.c_str(), static_cast<UINT32>(tools_export_status_.size()), format_dashboard_note_,
            D2D1::RectF(start_x + 20.0f, layout.export_y + 230.0f, start_x + content_w - 20.0f, layout.export_y + 252.0f),
            status_brush
        );
        status_brush->Release();
    }

    ReportContentBottom(layout.bottom);
}

std::wstring AppRenderer::GetNetworkAdapterSelectionLabel() const {
    const std::wstring& selected_id = settings_open_
        ? preferences_draft_.network_adapter_id
        : network_adapter_id_;
    if (selected_id.empty()) {
        return L"Auto - follow Windows";
    }

    for (const InterfaceInfo& adapter : settings_network_adapters_) {
        if (_wcsicmp(adapter.id.c_str(), selected_id.c_str()) == 0) {
            return !adapter.description.empty()
                ? adapter.description
                : (adapter.name.empty() ? adapter.type : adapter.name);
        }
    }

    return L"Selected adapter unavailable";
}

AppRenderer::PreferencesDraft AppRenderer::CapturePreferences() const {
    PreferencesDraft draft{};
    draft.autostart_enabled = autostart_enabled_;
    draft.use_bits_per_second = use_bits_per_second_;
    draft.hide_hardware_gauges = hide_hardware_gauges_;
    draft.theme = current_theme_;
    draft.monthly_data_limit_bytes = data_limit_bytes_;
    draft.alerts_enabled = alerts_enabled_;
    draft.traffic_warning_enabled = traffic_warning_enabled_;
    draft.traffic_warning_threshold = traffic_warning_threshold_;
    draft.traffic_warning_gigabytes = traffic_warning_gigabytes_;
    draft.memory_warning_enabled = memory_warning_enabled_;
    draft.memory_warning_threshold = memory_warning_threshold_;
    draft.cpu_temp_warning_enabled = cpu_temp_warning_enabled_;
    draft.cpu_temp_warning_threshold = cpu_temp_warning_threshold_;
    draft.gpu_temp_warning_enabled = gpu_temp_warning_enabled_;
    draft.gpu_temp_warning_threshold = gpu_temp_warning_threshold_;
    draft.disk_temp_warning_enabled = disk_temp_warning_enabled_;
    draft.disk_temp_warning_threshold = disk_temp_warning_threshold_;
    draft.mainboard_temp_warning_enabled = mainboard_temp_warning_enabled_;
    draft.mainboard_temp_warning_threshold = mainboard_temp_warning_threshold_;
    draft.widget_enabled = widget_enabled_;
    draft.widget_mode = widget_mode_;
    draft.taskbar_appearance = taskbar_appearance_;
    draft.network_adapter_id = network_adapter_id_;
    draft.gpu_id = monitored_gpu_id_;
    draft.floating_monitor_enabled = floating_monitor_enabled_;
    draft.floating_monitor_show_cpu = floating_monitor_show_cpu_;
    draft.floating_monitor_show_memory = floating_monitor_show_memory_;
    draft.floating_monitor_always_on_top = floating_monitor_always_on_top_;
    draft.floating_monitor_lock_position = floating_monitor_lock_position_;
    draft.floating_monitor_click_through = floating_monitor_click_through_;
    draft.floating_monitor_transparent_background = floating_monitor_transparent_background_;
    draft.floating_monitor_opacity = floating_monitor_opacity_;
    draft.floating_monitor_display_device = floating_monitor_display_device_;

    draft.floating_monitor_text_color = floating_monitor_text_color_;
    draft.floating_monitor_upload_color = floating_monitor_upload_color_;
    draft.floating_monitor_download_color = floating_monitor_download_color_;
    draft.floating_monitor_cpu_color = floating_monitor_cpu_color_;
    draft.floating_monitor_memory_color = floating_monitor_memory_color_;

    draft.floating_monitor_font_size = floating_monitor_font_size_;
    draft.floating_monitor_text_weight = floating_monitor_text_weight_;
    return draft;
}

void AppRenderer::SetFloatingMonitorEnabled(bool enabled) {
    floating_monitor_enabled_ = enabled;
    if (settings_open_) preferences_draft_.floating_monitor_enabled = enabled;
}

void AppRenderer::SetFloatingMonitorCpuShown(bool show) {
    floating_monitor_show_cpu_ = show;
    if (settings_open_) preferences_draft_.floating_monitor_show_cpu = show;
}

void AppRenderer::SetFloatingMonitorMemoryShown(bool show) {
    floating_monitor_show_memory_ = show;
    if (settings_open_) preferences_draft_.floating_monitor_show_memory = show;
}

void AppRenderer::SetFloatingMonitorPositionLocked(bool locked) {
    floating_monitor_lock_position_ = locked;
    if (settings_open_) preferences_draft_.floating_monitor_lock_position = locked;
}

void AppRenderer::SetFloatingMonitorAlwaysOnTop(bool enabled) {
    floating_monitor_always_on_top_ = enabled;
    if (settings_open_) preferences_draft_.floating_monitor_always_on_top = enabled;
}

void AppRenderer::SetFloatingMonitorClickThrough(bool enabled) {
    floating_monitor_click_through_ = enabled;
    if (settings_open_) preferences_draft_.floating_monitor_click_through = enabled;
}

void AppRenderer::SetFloatingMonitorBackgroundTransparent(bool transparent) {
    floating_monitor_transparent_background_ = transparent;
    if (settings_open_) preferences_draft_.floating_monitor_transparent_background = transparent;
}

void AppRenderer::SetFloatingMonitorOpacity(int opacity) {
    floating_monitor_opacity_ = FloatingMonitorLayout::ClampOpacity(opacity);
    if (settings_open_) preferences_draft_.floating_monitor_opacity = floating_monitor_opacity_;
}

void AppRenderer::SetFloatingMonitorFontSize(int size) {
    floating_monitor_font_size_ = FloatingMonitorLayout::ClampFontSize(size);
    if (settings_open_) preferences_draft_.floating_monitor_font_size = floating_monitor_font_size_;
}

void AppRenderer::SetFloatingMonitorTextWeight(FloatingMonitorText::Weight weight) {
    floating_monitor_text_weight_ = FloatingMonitorText::FromSaved(static_cast<int>(weight));
    if (settings_open_) preferences_draft_.floating_monitor_text_weight = floating_monitor_text_weight_;
}

void AppRenderer::OpenFloatingMonitorSettings() {
    if (!settings_open_) BeginSettingsSession();
    else {
        CommitVisibleSettingsEditors();
        wheel_scroll_.Stop();
        if (settings_section_ != SettingsLayout::floating) StartPageTransition();
    }
    settings_open_ = true;
    settings_section_ = SettingsLayout::floating;
    settings_scroll_offset_ = settings_scroll_max_ = 0;
}

void AppRenderer::RefreshTaskbarPreviewTheme() {
    settings_light_taskbar_ = ReadWindowsLightTaskbarTheme();
}

void AppRenderer::BeginSettingsSession() {
    StartPageTransition();
    RefreshTaskbarPreviewTheme();
    HideSettingsEditors();
    EndSettingsScroll();
    settings_scroll_offset_ = settings_scroll_max_ = 0;
    preferences_draft_ = CapturePreferences();
    preferences_dirty_ = false;
    preferences_apply_requested_ = false;
    settings_save_status_ = SettingsSaveStatus::None;
    settings_sliding_toggle_ = nullptr;
    settings_saved_at_ms_ = 0;
    settings_cpu_unavailable_ = settings_cpu_setup_open_ = false;
    floating_monitor_reset_position_requested_ = false;
    floating_monitor_display_picker_requested_ = false;
}

void AppRenderer::MarkPreferencesDirty() {
    preferences_dirty_ = floating_monitor_reset_position_requested_ || !(preferences_draft_ == CapturePreferences());
    if (settings_save_status_ == SettingsSaveStatus::Saved) {
        settings_save_status_ = SettingsSaveStatus::None;
        settings_saved_at_ms_ = 0;
    }
}

void AppRenderer::RestorePreferencesDraft() {
    settings_sliding_toggle_ = nullptr;
    HideSettingsEditors();
    preferences_draft_ = CapturePreferences();
    preferences_dirty_ = false;
    floating_monitor_reset_position_requested_ = false;
    floating_monitor_display_picker_requested_ = false;
}

void AppRenderer::UseRecommendedPreferences() {
    settings_sliding_toggle_ = nullptr;
    HideSettingsEditors();
    PreferencesDraft defaults{};
    auto& d = preferences_draft_;
    if (settings_section_ == SettingsLayout::general) {
        d.autostart_enabled = defaults.autostart_enabled;
        d.use_bits_per_second = defaults.use_bits_per_second;
        d.hide_hardware_gauges = defaults.hide_hardware_gauges;
        d.theme = defaults.theme;
        d.monthly_data_limit_bytes = defaults.monthly_data_limit_bytes;
        d.network_adapter_id.clear();
        d.gpu_id.clear();
    } else if (settings_section_ == SettingsLayout::alerts) {
        d.alerts_enabled = defaults.alerts_enabled;
        d.traffic_warning_gigabytes = defaults.traffic_warning_gigabytes;
        const auto rules = d.Rules();
        const auto recommended = defaults.Rules();
        for (size_t i = 0; i < rules.size(); ++i) {
            rules[i].enabled = recommended[i].enabled;
            rules[i].threshold = recommended[i].threshold;
        }
    } else if (settings_section_ == SettingsLayout::taskbar) {
        d.taskbar_appearance = defaults.taskbar_appearance;
        d.widget_mode = defaults.widget_mode;
    } else {
        for (auto* color : d.FloatingColors()) *color = CLR_INVALID;
        d.floating_monitor_show_cpu = defaults.floating_monitor_show_cpu;
        d.floating_monitor_show_memory = defaults.floating_monitor_show_memory;
        d.floating_monitor_font_size = defaults.floating_monitor_font_size;
        d.floating_monitor_text_weight = defaults.floating_monitor_text_weight;
        d.floating_monitor_always_on_top = defaults.floating_monitor_always_on_top;
        d.floating_monitor_lock_position = defaults.floating_monitor_lock_position;
        d.floating_monitor_click_through = defaults.floating_monitor_click_through;
        d.floating_monitor_transparent_background = defaults.floating_monitor_transparent_background;
        d.floating_monitor_opacity = defaults.floating_monitor_opacity;
        d.floating_monitor_display_device.clear();
        floating_monitor_reset_position_requested_ = false;
    }
    MarkPreferencesDirty();
}

void AppRenderer::CommitPreferencesDraft() {
    CommitVisibleSettingsEditors();

    autostart_enabled_ = preferences_draft_.autostart_enabled;
    use_bits_per_second_ = preferences_draft_.use_bits_per_second;
    hide_hardware_gauges_ = preferences_draft_.hide_hardware_gauges;
    data_limit_bytes_ = preferences_draft_.monthly_data_limit_bytes;
    alerts_enabled_ = preferences_draft_.alerts_enabled;
    traffic_warning_enabled_ = preferences_draft_.traffic_warning_enabled;
    traffic_warning_threshold_ = preferences_draft_.traffic_warning_threshold;
    traffic_warning_gigabytes_ = preferences_draft_.traffic_warning_gigabytes;
    memory_warning_enabled_ = preferences_draft_.memory_warning_enabled;
    memory_warning_threshold_ = preferences_draft_.memory_warning_threshold;
    cpu_temp_warning_enabled_ = preferences_draft_.cpu_temp_warning_enabled;
    cpu_temp_warning_threshold_ = preferences_draft_.cpu_temp_warning_threshold;
    gpu_temp_warning_enabled_ = preferences_draft_.gpu_temp_warning_enabled;
    gpu_temp_warning_threshold_ = preferences_draft_.gpu_temp_warning_threshold;
    disk_temp_warning_enabled_ = preferences_draft_.disk_temp_warning_enabled;
    disk_temp_warning_threshold_ = preferences_draft_.disk_temp_warning_threshold;
    mainboard_temp_warning_enabled_ = preferences_draft_.mainboard_temp_warning_enabled;
    mainboard_temp_warning_threshold_ = preferences_draft_.mainboard_temp_warning_threshold;
    widget_enabled_ = preferences_draft_.widget_enabled;
    widget_mode_ = preferences_draft_.widget_mode;
    taskbar_appearance_ = TaskbarAppearance::Normalize(preferences_draft_.taskbar_appearance);
    InvalidateWidgetFrame();
    network_adapter_id_ = preferences_draft_.network_adapter_id;
    monitored_gpu_id_ = preferences_draft_.gpu_id;
    floating_monitor_enabled_ = preferences_draft_.floating_monitor_enabled;
    floating_monitor_show_cpu_ = preferences_draft_.floating_monitor_show_cpu;
    floating_monitor_show_memory_ = preferences_draft_.floating_monitor_show_memory;
    floating_monitor_always_on_top_ = preferences_draft_.floating_monitor_always_on_top;
    floating_monitor_lock_position_ = preferences_draft_.floating_monitor_lock_position;
    floating_monitor_click_through_ = preferences_draft_.floating_monitor_click_through;
    floating_monitor_transparent_background_ = preferences_draft_.floating_monitor_transparent_background;
    floating_monitor_opacity_ = FloatingMonitorLayout::ClampOpacity(preferences_draft_.floating_monitor_opacity);
    if (floating_monitor_display_device_ != preferences_draft_.floating_monitor_display_device) {
        floating_monitor_reset_position_requested_ = true;
    }
    floating_monitor_display_device_ = preferences_draft_.floating_monitor_display_device;

    floating_monitor_text_color_ = preferences_draft_.floating_monitor_text_color;
    floating_monitor_upload_color_ = preferences_draft_.floating_monitor_upload_color;
    floating_monitor_download_color_ = preferences_draft_.floating_monitor_download_color;
    floating_monitor_cpu_color_ = preferences_draft_.floating_monitor_cpu_color;
    floating_monitor_memory_color_ = preferences_draft_.floating_monitor_memory_color;
    floating_monitor_font_size_ = FloatingMonitorLayout::ClampFontSize(preferences_draft_.floating_monitor_font_size);
    floating_monitor_text_weight_ = FloatingMonitorText::FromSaved(static_cast<int>(preferences_draft_.floating_monitor_text_weight));
    SetTheme(preferences_draft_.theme);
    preferences_dirty_ = false;
    settings_save_status_ = SaveSettings() ? SettingsSaveStatus::Saved : SettingsSaveStatus::Failed;
    settings_saved_at_ms_ = animate_navigation_ && settings_save_status_ == SettingsSaveStatus::Saved
        ? MainGraphicsTime() : 0;
    preferences_apply_requested_ = true;
}

const wchar_t* AppRenderer::SettingsSaveMessage() const {
    switch (settings_save_status_) {
    case SettingsSaveStatus::Saved:
        return settings_numeric_field_ == SettingsNumericField::None ? L"Settings saved" : nullptr;
    case SettingsSaveStatus::Failed: return L"Couldn't save";
    default: return nullptr;
    }
}

void AppRenderer::HideSettingsEditors() {
    CancelSettingsNumericInput();
}

void AppRenderer::CommitVisibleSettingsEditors() {
    CommitSettingsNumericInput();
}

void AppRenderer::BeginSettingsNumericInput(SettingsNumericField field, int value) {
    CommitSettingsNumericInput();
    settings_numeric_field_ = field;
    settings_numeric_text_ = std::to_wstring(std::max(0, value));
    settings_numeric_select_all_ = true;
}

void AppRenderer::CommitSettingsNumericInput() {
    const SettingsNumericField field = settings_numeric_field_;
    if (field == SettingsNumericField::None) {
        return;
    }

    if (settings_numeric_select_all_) {
        CancelSettingsNumericInput();
        return;
    }
    const std::wstring text = settings_numeric_text_;
    settings_numeric_field_ = SettingsNumericField::None;
    settings_numeric_text_.clear();
    settings_numeric_select_all_ = false;

    if (field == SettingsNumericField::MonthlyDataLimit) {
        double gibibytes = 0.0;
        if (!text.empty()) {
            wchar_t* end = nullptr;
            gibibytes = std::wcstod(text.c_str(), &end);
            if (end == text.c_str() || !end || *end != L'\0' || !std::isfinite(gibibytes) || gibibytes < 0.0) {
                return;
            }
        }
        constexpr long double kGibibyte = 1024.0L * 1024.0L * 1024.0L;
        const uint64_t updated_limit = static_cast<uint64_t>(std::min(
            static_cast<long double>(gibibytes) * kGibibyte,
            static_cast<long double>(std::numeric_limits<uint64_t>::max())
        ));
        if (preferences_draft_.monthly_data_limit_bytes != updated_limit) {
            preferences_draft_.monthly_data_limit_bytes = updated_limit;
            MarkPreferencesDirty();
        }
        return;
    }

    long parsed = 0;
    if (!text.empty()) {
        wchar_t* end = nullptr;
        parsed = std::wcstol(text.c_str(), &end, 10);
        if (end == text.c_str() || !end || *end != L'\0') {
            return;
        }
    }

    const bool temperature_field = field == SettingsNumericField::CpuTemperatureWarning ||
        field == SettingsNumericField::GpuTemperatureWarning || field == SettingsNumericField::DiskTemperatureWarning ||
        field == SettingsNumericField::MainboardTemperatureWarning;
    const int maximum = temperature_field ? 150 : (field == SettingsNumericField::MemoryWarning ? 100 : 1000000);
    const int minimum = (temperature_field || field == SettingsNumericField::TrafficWarning || field == SettingsNumericField::MemoryWarning) ? 1 : 0;
    const int value = static_cast<int>(std::clamp<long>(parsed, minimum, maximum));
    int* destination = nullptr;
    switch (field) {
    case SettingsNumericField::TrafficWarning:
        destination = &preferences_draft_.traffic_warning_threshold;
        break;
    case SettingsNumericField::MemoryWarning:
        destination = &preferences_draft_.memory_warning_threshold;
        break;
    case SettingsNumericField::CpuTemperatureWarning:
        destination = &preferences_draft_.cpu_temp_warning_threshold;
        break;
    case SettingsNumericField::GpuTemperatureWarning:
        destination = &preferences_draft_.gpu_temp_warning_threshold;
        break;
    case SettingsNumericField::DiskTemperatureWarning:
        destination = &preferences_draft_.disk_temp_warning_threshold;
        break;
    case SettingsNumericField::MainboardTemperatureWarning:
        destination = &preferences_draft_.mainboard_temp_warning_threshold;
        break;
    default:
        break;
    }
    if (destination && *destination != value) {
        *destination = value;
        MarkPreferencesDirty();
    }
}

void AppRenderer::CancelSettingsNumericInput() {
    settings_numeric_field_ = SettingsNumericField::None;
    settings_numeric_text_.clear();
    settings_numeric_select_all_ = false;
}

bool AppRenderer::IsSettingsNumericInputActive(SettingsNumericField field) const {
    return settings_numeric_field_ == field;
}

void AppRenderer::SetNetworkAdapterId(const std::wstring& adapter_id) {
    if (settings_open_) {
        preferences_draft_.network_adapter_id = adapter_id;
        MarkPreferencesDirty();
        return;
    }
    network_adapter_id_ = adapter_id;
}

void AppRenderer::SetFloatingMonitorDisplayDevice(const std::wstring& display_device) {
    if (settings_open_) {
        preferences_draft_.floating_monitor_display_device = display_device;
        MarkPreferencesDirty();
        return;
    }
    floating_monitor_display_device_ = display_device;
}

WarningsSettingsLayout AppRenderer::GetMeasuredWarningsLayout(float left, float right, float top, float scroll) {
    const float width = std::max(1.0f, right - left - 28.0f);
    if (settings_warning_text_width_ != width || !settings_sensor_setup_text_.layout || !settings_warning_details_text_.layout) {
        SettingsText::CreateParagraph(dwrite_factory_, format_dashboard_note_, WarningsSettingsText::sensor_setup,
            width, settings_sensor_setup_text_);
        SettingsText::CreateParagraph(dwrite_factory_, format_dashboard_note_, WarningsSettingsText::alert_details,
            width, settings_warning_details_text_);
        settings_warning_text_width_ = width;
    }
    float cpu_help_height = 0;
    if (settings_cpu_setup_open_) {
        const float help_width = std::max(1.0f, width - 24.0f);
        if (!settings_cpu_help_text_.layout || settings_cpu_help_width_ != help_width ||
                settings_cpu_help_connected_ != settings_cpu_provider_connected_) {
            settings_cpu_help_width_ = help_width;
            settings_cpu_help_connected_ = settings_cpu_provider_connected_;
            SettingsText::CreateParagraph(dwrite_factory_, format_dashboard_note_,
                settings_cpu_help_connected_ ? WarningsSettingsText::cpu_sensor_missing : WarningsSettingsText::cpu_setup,
                help_width, settings_cpu_help_text_);
        }
        cpu_help_height = settings_cpu_help_text_.height;
    }
    return GetWarningsSettingsLayout(left, right, top, scroll,
        settings_sensor_setup_text_.height, settings_warning_details_text_.height, cpu_help_height);
}

namespace {
// One mutable brush for the modal. Temporary text alignment stays local to
// each call so that the dashboard can continue to share its font resources.
struct SettingsPainter {
    using Rect = D2D1_RECT_F;
    ID2D1RenderTarget* target;
    ID2D1SolidColorBrush* pen;
    IDWriteTextFormat *body, *bold, *note_format, *choice;
    bool dark;
    int mouse_x, mouse_y;
    const UIStyle::ColorPalette& palette;
    const bool* moving_toggle;
    float thumb_position;
    const D2D1_COLOR_F ink = palette.TextPrimary;
    const D2D1_COLOR_F muted = palette.TextSecondary;
    const D2D1_COLOR_F border = palette.CardBorder;
    const D2D1_COLOR_F line = D2D1::ColorF(ink.r, ink.g, ink.b, dark ? 0.16f : 0.15f);
    const D2D1_COLOR_F field = dark ? D2D1::ColorF(0x222225) : D2D1::ColorF(0xFFFFFF, 0.62f);
    const D2D1_COLOR_F field_edge = dark ? D2D1::ColorF(0x45454B) : D2D1::ColorF(0x332132,.23f);
    const D2D1_COLOR_F accent = palette.AccentDownload;
    const D2D1_COLOR_F hover = palette.ControlHover;
    const D2D1_COLOR_F inverse = palette.Background;
    const D2D1_COLOR_F inactive = D2D1::ColorF(dark ? 0x787878 : 0x656565);

    ID2D1SolidColorBrush* Color(D2D1_COLOR_F color) const {
        pen->SetColor(color);
        return pen;
    }
    bool Hot(Rect r) const { return IsPointInside(r, mouse_x, mouse_y); }
    void Fill(Rect r, D2D1_COLOR_F color, float radius = 8) const {
        target->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), Color(color));
    }
    void Stroke(Rect r, D2D1_COLOR_F color, float radius = 8, float width = 1) const {
        target->DrawRoundedRectangle(D2D1::RoundedRect(r, radius, radius), Color(color), width);
    }
    void Line(float x1, float y1, float x2, float y2, D2D1_COLOR_F color, float width = 1) const {
        target->DrawLine(D2D1::Point2F(x1, y1), D2D1::Point2F(x2, y2), Color(color), width);
    }
    void Divider(Rect r) const { Line(r.left, r.bottom + .5f, r.right, r.bottom + .5f, line); }
    void Text(Rect r, const std::wstring& value, IDWriteTextFormat* fmt, D2D1_COLOR_F color,
              DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING,
              DWRITE_WORD_WRAPPING wrapping = DWRITE_WORD_WRAPPING_NO_WRAP) const {
        if (r.right <= r.left || r.bottom <= r.top || value.empty()) return;
        const auto a = fmt->GetTextAlignment();
        const auto p = fmt->GetParagraphAlignment();
        const auto w = fmt->GetWordWrapping();
        fmt->SetTextAlignment(align);
        fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        fmt->SetWordWrapping(wrapping);
        target->DrawText(value.c_str(), static_cast<UINT32>(value.size()), fmt, r, Color(color), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        fmt->SetTextAlignment(a);
        fmt->SetParagraphAlignment(p);
        fmt->SetWordWrapping(w);
    }
    void Card(Rect r, const wchar_t* label = nullptr) const {
        Fill(r, palette.CardBackground, UIStyle::CORNER_RADIUS_LARGE);
        Stroke(r, border, UIStyle::CORNER_RADIUS_LARGE);
        if (label) Text(SettingsLayout::Row(r, 9, 26), label, bold, ink);
    }
    void Button(Rect r, const wchar_t* label, bool selected = false, bool enabled = true) const {
        const float radius = (r.bottom - r.top) / 2;
        Fill(r, selected ? ink : (enabled && Hot(r) ? hover : field), radius);
        if (!selected) Stroke(r, enabled ? (Hot(r) ? muted : field_edge) : line, radius);
        Text(r, label, choice, selected ? inverse : (enabled ? ink : inactive), DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    void Picker(Rect r, const std::wstring& label) const {
        Fill(r, Hot(r) ? hover : field);
        Stroke(r, Hot(r) ? muted : field_edge);
        const float x = r.right - 18, y = (r.top + r.bottom) / 2;
        Text(D2D1::RectF(r.left + 12, r.top, x - 12, r.bottom), label, choice, ink);
        Line(x - 4,y - 2,x,y + 2,muted,1.6f);
        Line(x,y + 2,x + 4,y - 2,muted,1.6f);
    }
    void Switch(float right, float center, const bool& value, bool inverted = false) const {
        const bool on = value != inverted;
        Fill(D2D1::RectF(right - 40, center - 11, right, center + 11), on ? ink : inactive, 11);
        const float position = moving_toggle == &value
            ? (inverted ? 1.0f - thumb_position : thumb_position)
            : (on ? 1.0f : 0.0f);
        target->FillEllipse(D2D1::Ellipse(D2D1::Point2F(right - 29 + 18 * position, center), 8, 8),
            Color(on ? inverse : D2D1::ColorF(0xFFFFFF)));
    }
    void Toggle(Rect r, const wchar_t* label, const bool& on, const wchar_t* note = nullptr, bool inverted = false) const {
        using D2D1::RectF;
        const float mid = (r.top + r.bottom) / 2;
        if (Hot(r)) Fill(RectF(r.left - 8, r.top + 2, r.right + 8, r.bottom - 2), hover);
        Text(RectF(r.left, r.top, r.right - 48, note ? mid + 2 : r.bottom), label, body, ink);
        if (note) Text(RectF(r.left, mid, r.right - 48, r.bottom - 4), note, note_format, muted);
        Switch(r.right, mid, on, inverted);
    }
    static unsigned RGBColor(COLORREF c) {
        return (GetRValue(c) << 16) | (GetGValue(c) << 8) | GetBValue(c);
    }
    static float Luminance(unsigned rgb) {
        const auto channel = [](unsigned v) {
            const float c = (v & 255) / 255.f;
            return c <= .04045f ? c / 12.92f : std::pow((c + .055f) / 1.055f, 2.4f);
        };
        return .2126f * channel(rgb >> 16) + .7152f * channel(rgb >> 8) + .0722f * channel(rgb);
    }
    using Palette = std::array<COLORREF, TaskbarAppearance::color_count>;
    Palette Colors(Rect card, const Palette& stored, Palette resolved, unsigned preview_background) const {
        using namespace SettingsLayout;
        Card(card, L"Colors");
        const wchar_t* names[] = {L"Values", L"Upload", L"Download", L"CPU", L"Memory"};
        const bool compact = card.right - card.left < 380;
        const float base = Luminance(preview_background) + .05f;
        const auto caution = D2D1::ColorF(dark ? 0xFFCE84 : 0x925000);
        bool warn = false;
        for (int i = 0; i < static_cast<int>(stored.size()); ++i) {
            const Rect row = ColorRow(card, i), picker = ColorPicker(row), reset = ResetColor(row);
            const bool custom = stored[i] != CLR_INVALID;
            if (custom) resolved[i] = stored[i];
            const unsigned rgb = RGBColor(resolved[i]);
            Text(RectF(row.left, row.top, reset.left - 2, row.bottom), names[i], compact ? choice : body, ink);
            if (custom) {
                const float value = Luminance(rgb) + .05f;
                if (std::max(base, value) < 3.f * std::min(base, value)) {
                    warn = true;
                    if (!compact) Text(RectF(row.left + 76, row.top, reset.left - 8, row.bottom),
                        L"Low contrast", note_format, caution);
                }
                Button(reset, L"Reset");
            } else Text(reset, L"Auto", note_format, muted, DWRITE_TEXT_ALIGNMENT_CENTER);
            Fill(picker, Hot(picker) ? hover : field);
            Stroke(picker, Hot(picker) ? accent : border);
            const auto sample = RectF(picker.left + 9, picker.top + 7, picker.left + 29, picker.bottom - 7);
            Fill(sample, D2D1::ColorF(rgb), 5);
            // Bound the swatch independently of the chosen color and of the app theme.
            Stroke(sample, D2D1::ColorF(dark ? 0xA0A0A0 : 0x6B6B6B), 5, 1.4f);
            wchar_t hex[8]{};
            swprintf_s(hex, L"#%06X", rgb);
            Text(RectF(sample.right + 4, picker.top, picker.right - 4, picker.bottom), hex, choice, ink, DWRITE_TEXT_ALIGNMENT_CENTER);
            if (i < 4) Divider(row);
        }
        Text(Row(card, 9, 26), warn && compact ? L"Low contrast in preview" :
            (compact ? L"Select a color" : L"Select a swatch to edit"), note_format, warn && compact ? caution : muted,
            DWRITE_TEXT_ALIGNMENT_TRAILING);
        return resolved;
    }
};

// These examples share the app's palette, bitmap and text formats. The whole
// scene is drawn in a 356 x 222 viewport, with no child windows or live actions.
struct WelcomeIllustration {
    const SettingsPainter& ui;
    ID2D1Bitmap* logo;
    IDWriteTextFormat* value;
    float ms;

    void Panel(D2D1_RECT_F r, float radius = 16, bool menu = false) const {
        if (menu) {
            auto shadow = r;
            shadow.top += 3;
            shadow.bottom += 3;
            ui.Fill(shadow, D2D1::ColorF(0, .10f), radius);
        }
        ui.Fill(r, menu ? D2D1::ColorF(ui.dark ? 0x232323 : 0xFFFFFF) : ui.palette.CardBackground, radius);
        ui.Stroke(r, ui.border, radius);
    }

    // Draw the example pointer inside the illustration only. The system
    // cursor stays under the user's control, including while dragging.
    void Pointer(float x, float y, float click = 0) const {
        using namespace Microsoft::WRL;
        using D2D1::Point2F;
        if (click > 0 && click < 1) {
            auto ring = ui.accent;
            ring.a = 1 - click;
            const float r = 5 + 16 * click;
            ui.target->DrawEllipse(D2D1::Ellipse(Point2F(x, y), r, r), ui.Color(ring), 2);
        }
        ComPtr<ID2D1Factory> factory;
        ComPtr<ID2D1PathGeometry> shape;
        ComPtr<ID2D1GeometrySink> path;
        ui.target->GetFactory(&factory);
        if (!factory || FAILED(factory->CreatePathGeometry(&shape)) || FAILED(shape->Open(&path))) return;
        const D2D1_POINT_2F points[] = {Point2F(x + 3, y + 15), Point2F(x + 6, y + 11),
            Point2F(x + 9, y + 16), Point2F(x + 12, y + 14), Point2F(x + 9, y + 9), Point2F(x + 14, y + 8)};
        path->BeginFigure(Point2F(x, y), D2D1_FIGURE_BEGIN_FILLED);
        path->AddLines(points, static_cast<UINT32>(std::size(points)));
        path->EndFigure(D2D1_FIGURE_END_CLOSED);
        if (SUCCEEDED(path->Close())) {
            ui.target->FillGeometry(shape.Get(), ui.Color(D2D1::ColorF(0xFFFFFF)));
            ui.target->DrawGeometry(shape.Get(), ui.Color(D2D1::ColorF(0x101010)), 1.2f);
        }
    }

    // Illustrative readings for the tour only. Both the opening scene and
    // the close-to-tray animation use the same compact dashboard.
    void SpeedCards(float elapsed) const {
        using namespace D2D1;
        using WatchmanWelcome::Progress;
        for (int i = 0; i < 2; ++i) {
            const float x = 1 + 182.f * i;
            const float y = 1 + 8 * (1 - Progress(elapsed, i * 95.f, 300));
            Panel(RectF(x, y, x + 172, y + 80), 16);
            const auto color = i ? ui.palette.AccentUpload : ui.accent;
            auto tint = color;
            tint.a = .14f;
            ui.target->FillEllipse(Ellipse(Point2F(x + 24, y + 24), 11, 11), ui.Color(tint));
            const float tip = y + (i ? 19 : 29);
            ui.Line(x + 24, y + (i ? 29 : 19), x + 24, tip, color, 1.8f);
            for (float side : {-1.f, 1.f}) ui.Line(x + 24, tip, x + 24 + side * 4.5f, y + 24, color, 1.8f);
            ui.Text(RectF(x + 43, y + 10, x + 161, y + 38), i ? L"Upload" : L"Download", ui.choice, ui.ink);
            ui.Text(RectF(x + 14, y + 39, x + 56, y + 69), i ? L"1.2" : L"8.6", value, ui.ink);
            ui.Text(RectF(x + 56, y + 46, x + 140, y + 68), L"MB/s", ui.choice, ui.muted);
        }
    }

    void Dashboard() const {
        using D2D1::RectF;
        using WatchmanWelcome::Progress;
        SpeedCards(ms);
        const auto history = UIStyle::GetHistoryPalette(ui.dark ? ThemeMode::Dark : ThemeMode::Light);
        Panel(RectF(1, 93, 355, 221));
        ui.Text(RectF(16, 99, 160, 125), L"Last 7 days", ui.bold, ui.ink);
        ui.Text(RectF(164, 99, 340, 125), L"Sample data (GB)", ui.choice, ui.muted, DWRITE_TEXT_ALIGNMENT_TRAILING);
        // Like Data, newest first. Both portions of each sample use the same
        // scale, and the value above a bar is its download and upload sum.
        constexpr int down[] = {62, 28, 45, 59, 19, 41, 34};
        constexpr int up[] = {12, 10, 6, 26, 9, 20, 7};
        constexpr const wchar_t* days[] = {L"Sun", L"Mon", L"Tue", L"Wed", L"Thu", L"Fri", L"Sat"};
        SYSTEMTIME local{};
        GetLocalTime(&local);
        const float scale = 52.f / 85;
        for (int i = 0; i < 7; ++i) {
            const float cx = 37 + i * 47.f;
            const int total = down[i] + up[i];
            const float step = scale * Progress(ms, 220 + i * 45.f, 350);
            const float top = 195 - total * step;
            if (step > 0) {
                ui.Fill(RectF(cx - 14, top, cx + 14, 195), history.Upload, 3);
                ui.Fill(RectF(cx - 14, 195 - down[i] * step, cx + 14, 195), history.Download, 0);
                wchar_t number[8]{};
                swprintf_s(number, L"%d.%d", total / 10, total % 10);
                ui.Text(RectF(cx-21, top-19, cx+21, top-1), number, ui.choice, ui.ink, DWRITE_TEXT_ALIGNMENT_CENTER);
            }
            ui.Text(RectF(cx-21, 196, cx+21, 216), days[(local.wDayOfWeek + 7 - i) % 7],
                ui.choice, ui.muted, DWRITE_TEXT_ALIGNMENT_CENTER);
        }
    }

    void Apps() const {
        using D2D1::RectF;
        using WatchmanWelcome::Progress;
        Panel(RectF(1, 16, 355, 196));
        ui.Text(RectF(17, 23, 184, 50), L"App activity", ui.bold, ui.ink);
        ui.Text(RectF(196, 23, 339, 50), L"Sample data", ui.note_format, ui.muted, DWRITE_TEXT_ALIGNMENT_TRAILING);
        constexpr const wchar_t* names[] = {L"Browser", L"Cloud sync", L"Chat"};
        constexpr const wchar_t* rates[] = {L"6.4 MB/s", L"1.8 MB/s", L"0.4 MB/s"};
        constexpr float widths[] = {250, 96, 39};
        for (int i = 0; i < 3; ++i) {
            const float y = 57 + i * 44.f;
            if (i == 0) DrawVectorIcon(ui.target, VectorIcon::Globe, RectF(16, y + 3, 33, y + 20), ui.Color(ui.ink));
            if (i == 1) {
                ui.Stroke(RectF(17, y + 9, 32, y + 17), ui.ink, 4);
                ui.target->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(23, y + 10), 5, 5), ui.Color(ui.ink));
                ui.Fill(RectF(19, y + 9, 28, y + 16), D2D1::ColorF(ui.dark ? 0x101010 : 0xFFFFFF), 3);
            }
            if (i == 2) {
                ui.Stroke(RectF(17, y + 5, 31, y + 16), ui.ink, 5);
                ui.Line(21, y + 16, 18, y + 19, ui.ink);
            }
            ui.Text(RectF(42, y, 184, y + 23), names[i], ui.choice, ui.ink);
            ui.Text(RectF(187, y, 339, y + 23), rates[i], ui.choice, ui.ink, DWRITE_TEXT_ALIGNMENT_TRAILING);
            ui.Fill(RectF(42, y + 26, 339, y + 30), ui.line, 2);
            const float w = widths[i] * Progress(ms, i * 80.f, 440);
            if (w > 0) ui.Fill(RectF(42, y + 26, 42 + w, y + 30), ui.accent, 2);
        }
        if (ms >= 300) {
            const float move = Progress(ms, 300, 360);
            Pointer(131 + 45 * move, 145 - 68 * move, Progress(ms, 660, 260));
        }
        if (ms < 720) return;
        const float top = 96 + 11 * (1 - Progress(ms, 720, 280));
        Panel(RectF(189, top, 347, top + 103), 13, true);
        constexpr const wchar_t* actions[] = {L"Open file location", L"Copy name", L"Search online"};
        for (int i = 0; i < 3; ++i) {
            const float y = top + 21 + i * 30.f;
            ui.Text(RectF(224, y - 13, 343, y + 13), actions[i], ui.choice, ui.ink);
            if (i == 0) {
                ui.Stroke(RectF(201, y - 4, 214, y + 5), ui.muted, 2);
                ui.Line(202, y - 6, 207, y - 6, ui.muted);
            } else if (i == 1) {
                ui.Stroke(RectF(204, y - 3, 213, y + 6), ui.muted, 2);
                ui.Line(201, y + 3, 201, y - 6, ui.muted);
                ui.Line(201, y - 6, 210, y - 6, ui.muted);
            } else {
                ui.target->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(206, y - 1), 5, 5), ui.Color(ui.muted));
                ui.Line(210, y + 3, 214, y + 7, ui.muted, 1.3f);
            }
        }
    }

    void Clock(float right, float y, bool tray = false) const {
        const float x = right - (tray ? 164 : 86);
        ui.Line(x - 4, y + 2, x, y - 2, ui.ink, 1.3f);
        ui.Line(x, y - 2, x + 4, y + 2, ui.ink, 1.3f);
        const float wifi = right - (tray ? 87 : 65);
        DrawVectorIcon(ui.target, VectorIcon::Wifi, D2D1::RectF(wifi - 8, y - 8, wifi + 8, y + 8), ui.Color(ui.ink));
        if (tray) {
            const float speaker = right - 62;
            ui.Fill(D2D1::RectF(speaker - 7, y - 2, speaker - 2, y + 2), ui.ink, 0);
            ui.Line(speaker - 4, y - 2, speaker - 1, y - 5, ui.ink);
            ui.Line(speaker - 4, y + 2, speaker - 1, y + 5, ui.ink);
            ui.Line(speaker - 1, y - 5, speaker - 1, y + 5, ui.ink);
            for (float d : {2.f, 5.f}) {
                ui.Line(speaker + d, y - d, speaker + d + 2, y, ui.ink);
                ui.Line(speaker + d + 2, y, speaker + d, y + d, ui.ink);
            }
        }
        ui.Text(D2D1::RectF(x + 33, y - 13, right - 10, y + 13), L"9:41", ui.choice, ui.ink,
            DWRITE_TEXT_ALIGNMENT_TRAILING);
    }

    void Tray() const {
        using D2D1::RectF;
        using WatchmanWelcome::Progress;
        Panel(RectF(52, 180, 304, 221), 10);
        Clock(304, 200, true);
        const float closed = Progress(ms, 285, 445);
        if (closed < 1) {
            D2D1_MATRIX_3X2_F previous;
            ui.target->GetTransform(&previous);
            const float k = 1 - closed * .95f;
            ui.target->SetTransform(D2D1::Matrix3x2F::Scale(k, k) *
                D2D1::Matrix3x2F::Translation(56 + closed * 116, 22 + closed * 170) * previous);
            Panel(RectF(0, 0, 244, 136), 12, true);
            if (logo) ui.target->DrawBitmap(logo, RectF(11, 9, 29, 27));
            ui.Text(RectF(36, 0, 170, 36), L"Watchman", ui.choice, ui.ink);
            if (ms > 170) ui.Fill(RectF(209, 5, 237, 31), ui.line, 7);
            DrawVectorIcon(ui.target, VectorIcon::Close, RectF(215, 10, 231, 26), ui.Color(ui.ink));
            ui.Line(0, 36, 244, 36, ui.line);
            D2D1_MATRIX_3X2_F mini{};
            ui.target->GetTransform(&mini);
            ui.target->SetTransform(D2D1::Matrix3x2F::Scale(.62f, .62f) *
                D2D1::Matrix3x2F::Translation(12, 61) * mini);
            SpeedCards(1000.f);
            ui.target->SetTransform(previous);
        }
        if (ms > 780) ui.Fill(RectF(162, 185, 194, 216), ui.line, 7);
        if (logo) ui.target->DrawBitmap(logo, RectF(167, 189, 189, 211));
        if (ms >= 120) {
            const float move = Progress(ms, 320, 590);
            Pointer(278 - 95 * move, 40 + 164 * move, Progress(ms, 930, 330));
        }
        if (ms < 1050) return;
        // Match the tray menu in its default state (taskbar on, floating off).
        constexpr const wchar_t* items[] = {L"Open Watchman", L"Hide Taskbar Widget",
            L"Show Floating Monitor", L"Floating monitor options...", L"Monitoring status...",
            L"Run as administrator", L"Restart Watchman", L"Exit"};
        const float top = 1 + 7 * (1 - Progress(ms, 1050, 350));
        Panel(RectF(70, top, 287, top + 171), 6, true);
        for (int i = 0; i < 8; ++i) {
            const float y = top + 6 + i * 19.f + (i >= 5 ? 7 : 0);
            ui.Text(RectF(102, y, 281, y + 19), items[i], ui.choice, ui.ink);
            if (i == 1) {
                ui.Line(81, y + 10, 84, y + 13, ui.ink, 1.4f);
                ui.Line(84, y + 13, 90, y + 6, ui.ink, 1.4f);
            }
            if (i == 4) ui.Line(80, y + 22, 277, y + 22, ui.line);
        }
    }
};
} // namespace

bool AppRenderer::DrawWelcomeTour(D2D1_SIZE_F rt_size, uint64_t now) {
    using namespace WatchmanWelcome;
    using D2D1::RectF;
    const int index = welcome_tour_.PageIndex();
    const auto& page = pages[index];
    if (!welcome_started_ms_) welcome_started_ms_ = now;
    const float elapsed = animate_navigation_ && now >= welcome_started_ms_
        ? static_cast<float>(now - welcome_started_ms_) : static_cast<float>(page.animation_ms);
    const float offset = 8 * (1 - Progress(elapsed, 0, 220));
    const auto layout = GetLayout(rt_size.width, rt_size.height, index);
    const auto rect = [](Rect r) { return RectF(r.left, r.top, r.right, r.bottom); };

    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> pen;
    if (FAILED(render_target_->CreateSolidColorBrush(palette_.TextPrimary, &pen))) return false;
    SettingsPainter ui{render_target_, pen.Get(), format_body_, format_body_bold_, format_dashboard_note_,
        format_theme_choice_, effective_theme_ == ThemeMode::Dark, mouse_x_, mouse_y_, palette_, nullptr, 0};
    render_target_->FillRectangle(RectF(0, 0, rt_size.width, rt_size.height), ui.Color(D2D1::ColorF(0, .66f)));
    D2D1_MATRIX_3X2_F previous{};
    render_target_->GetTransform(&previous);
    const auto& card = layout.card;
    render_target_->SetTransform(D2D1::Matrix3x2F::Translation(card.left, card.top) * previous);
    DrawAppBackground(D2D1::SizeF(Width(card), Height(card)), 20);
    render_target_->SetTransform(previous);
    ui.Stroke(rect(card), ui.border, 20);
    auto brand = rect(layout.brand);
    if (titlebar_logo_bitmap_) {
        render_target_->DrawBitmap(titlebar_logo_bitmap_, RectF(brand.left, brand.top, brand.left + 24, brand.bottom));
        brand.left += 34;
    }
    ui.Text(brand, L"WATCHMAN", format_titlebar_title_, ui.ink);
#if defined(WATCHMAN_LICENSE_PREVIEW) || defined(WATCHMAN_LICENSE_ACTIVATION)
    if (index == 0 && brand.right - brand.left > 190) {
        brand.left += 102;
        ui.Text(brand, license_.Status(), ui.choice, WatchmanLicense::Ink(license_.Color(),ui.dark));
    }
#endif

    const auto& art = layout.illustration;
    const float scale = (std::min)(Width(art) / 356, Height(art) / 222);
    if (scale > 0) {
        const float x = (art.left + art.right - 356 * scale) / 2;
        const float y = (art.top + art.bottom - 222 * scale) / 2 + offset;
        render_target_->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale) *
            D2D1::Matrix3x2F::Translation(x, y) * previous);
        const WelcomeIllustration scene{ui, titlebar_logo_bitmap_, format_welcome_title_, elapsed};
        switch (index) {
        case 0: scene.Dashboard(); break;
        case 1: scene.Apps(); break;
        case 2: {
            const auto monitors = GetMonitorPreviews({0, 0, 356, 222}, Progress(elapsed, 180, 870));
            scene.Panel(rect(monitors.strip), 12);
            scene.Clock(monitors.strip.right, 176);
            DrawWelcomeMonitorPreviews(monitors, pen.Get());
            ui.Stroke(rect(monitors.floating), ui.border, 6);
            scene.Pointer(monitors.floating.right - 12, monitors.floating.bottom - 7, Progress(elapsed, 80, 310));
            break;
        }
        case 3: scene.Tray(); break;
        }
        render_target_->SetTransform(previous);
    }

    const float text_width = Width(layout.body);
    if (welcome_text_page_ != index || welcome_text_width_ != text_width ||
        !welcome_text_[Title].layout || !welcome_text_[Description].layout) {
        SettingsText::CreateParagraph(dwrite_factory_, format_welcome_title_, page.text[Title],
            text_width, welcome_text_[Title]);
        SettingsText::CreateParagraph(dwrite_factory_, format_welcome_body_, page.text[Description], text_width,
            welcome_text_[Description], {page.emphasis[0], page.emphasis[1]}, description_line_height);
        welcome_text_page_ = index;
        welcome_text_width_ = text_width;
    }
    const auto content = GetContent(layout, {welcome_text_[Title].height, welcome_text_[Description].height}, welcome_scroll_);
    welcome_scroll_ = content.scroll;
    welcome_scroll_max_ = content.scroll_max;
    render_target_->PushAxisAlignedClip(rect(layout.body), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    for (size_t i = 0; i < welcome_text_.size(); ++i) {
        const auto& paragraph = welcome_text_[i];
        const auto& area = content.text[i];
        if (paragraph.layout) render_target_->DrawTextLayout(D2D1::Point2F(area.left, area.top + offset), paragraph.layout.Get(),
            brush_text_primary_, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
    render_target_->PopAxisAlignedClip();
    if (content.scroll_max > 0) {
        const float track = Height(layout.body);
        const float thumb = (std::max)(20.0f, track * track / (track + content.scroll_max));
        const float top = layout.body.top + (track - thumb) * content.scroll / content.scroll_max;
        ui.Fill(RectF(layout.body.right + 6, top, layout.body.right + 9, top + thumb), ui.muted, 1.5f);
    }

    ui.Line(card.left, card.bottom - 78.5f, card.right, card.bottom - 78.5f, ui.line);
    const float segment = (Width(layout.step) + 4) / page_count;
    const float top = layout.step.top + 6;
    for (int i = 0; i < page_count; ++i) {
        const float left = layout.step.left + segment * i;
        ui.Fill(RectF(left, top, left + segment - 4, top + 4), i <= index ? ui.ink : ui.line, 2);
    }
    const std::wstring counter = std::to_wstring(index + 1) + L" of " + std::to_wstring(page_count);
    ui.Text(RectF(layout.step.left, top + 6, layout.step.right, top + 28), counter, ui.note_format, ui.ink);
    const bool dashboard = !settings_open_ && active_tab_ == ActiveTab::Dashboard;
    const auto button = [&](Rect bounds, const wchar_t* label, Control control) {
        const auto area = rect(bounds);
        const bool primary = control == Control::Next;
        const bool hot = ui.Hot(area);
        if (primary) ui.Fill(area, hot ? ui.muted : ui.ink, 22);
        else if (hot) ui.Fill(area, ui.line, 22);
        if (control == Control::Back) ui.Stroke(area, ui.border, 22);
        auto text = area;
        if (primary) {
            text.right -= 20;
            const float x = area.right - (Width(bounds) < 150 ? 17 : 22);
            const float y = (area.top + area.bottom) / 2;
            ui.Line(x - 10, y, x, y, ui.inverse, 1.3f);
            ui.Line(x - 5, y - 5, x, y, ui.inverse, 1.3f);
            ui.Line(x - 5, y + 5, x, y, ui.inverse, 1.3f);
        }
        ui.Text(text, label, format_welcome_button_, primary ? ui.inverse : ui.ink, DWRITE_TEXT_ALIGNMENT_CENTER);
        if (welcome_keyboard_focus_ && welcome_tour_.Focused() == control)
            ui.Stroke(RectF(area.left - 3, area.top - 3, area.right + 3, area.bottom + 3), ui.ink, 25, 1.5f);
    };
    button(layout.skip, L"Skip tour", Control::Skip);
    if (welcome_tour_.CanGoBack()) button(layout.back, L"Back", Control::Back);
    button(layout.next, welcome_tour_.NextLabel(dashboard), Control::Next);
    return elapsed < page.animation_ms;
}

IDWriteTextFormat* AppRenderer::SettingsPreviewFont(bool floating) {
    if (!floating && preferences_draft_.taskbar_appearance.font == TaskbarAppearance::Font::JetBrainsMono)
        return format_widget_;
    const float size = floating ? float(preferences_draft_.floating_monitor_font_size) :
        TaskbarWidgetLayout::GetTypography(TaskbarAppearance::Font::Bahnschrift, 11, 96).pixels;
    const auto weight = floating ? static_cast<DWRITE_FONT_WEIGHT>(
        FloatingMonitorText::Value(preferences_draft_.floating_monitor_text_weight)) : DWRITE_FONT_WEIGHT_LIGHT;
    if (!settings_preview_font_ || settings_preview_floating_ != floating ||
        settings_preview_font_->GetFontSize() != size || settings_preview_font_->GetFontWeight() != weight) {
        settings_preview_floating_ = floating;
        const auto family = floating ? FloatingMonitorText::family : TaskbarWidgetLayout::bahnschrift_family;
        if (FAILED(dwrite_factory_->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", settings_preview_font_.ReleaseAndGetAddressOf()))) {
            return floating ? format_floating_preview_ : format_widget_;
        }
    }
    return settings_preview_font_.Get();
}

#ifdef WATCHMAN_LICENSE_PREVIEW
namespace {
constexpr wchar_t demo_path[] = L"Software\\Dhoni Labs\\Watchman\\LicensePreview";
}
void AppRenderer::LoadLicenseDemo() {
    const auto now = std::time(nullptr);
#ifndef WATCHMAN_RENDER_TESTING
    uint64_t packed = 0;
    DWORD size = sizeof(packed);
    if (RegGetValueW(HKEY_CURRENT_USER, demo_path, L"DemoV1", RRF_RT_REG_QWORD, nullptr, &packed, &size) == ERROR_SUCCESS) {
        const auto saved = WatchmanLicense::Record::Unpack(packed);
        if (saved.Valid(now)) {
            license_.record = saved;
            DWORD cents = 0;
            size = sizeof(cents);
            if (RegGetValueW(HKEY_CURRENT_USER, demo_path, L"DemoOrderCents", RRF_RT_REG_DWORD,
                nullptr, &cents, &size) == ERROR_SUCCESS && WatchmanLicense::Offer::ValidPrice(int(cents)))
                license_.checkout.cents = int(cents);
        }
    }
#endif
    const bool fresh = !license_.record.started;
    license_.Tick(now);
    if (fresh) SaveLicenseDemo();
}

void AppRenderer::SaveLicenseDemo() {
#ifndef WATCHMAN_RENDER_TESTING
    // Keep the sample receipt stable across restarts and later offer changes.
    const DWORD cents = license_.checkout.cents;
    const bool price_saved = RegSetKeyValueW(HKEY_CURRENT_USER, demo_path, L"DemoOrderCents", REG_DWORD,
        &cents, sizeof(cents)) == ERROR_SUCCESS;
    const uint64_t packed = license_.record.Pack();
    license_.storage_error = RegSetKeyValueW(HKEY_CURRENT_USER, demo_path, L"DemoV1", REG_QWORD,
        &packed, sizeof(packed)) != ERROR_SUCCESS || !price_saved;
#endif
}

#endif

#if defined(WATCHMAN_LICENSE_PREVIEW) || defined(WATCHMAN_LICENSE_ACTIVATION)
void AppRenderer::RefreshLicensePreview() {
    license_.Tick(std::time(nullptr));
}

void AppRenderer::OpenLicensePreview() {
    limit_editor_ = {};
    popup_.Close();
    if (!settings_open_) BeginSettingsSession();
    else CommitVisibleSettingsEditors();
    wheel_scroll_.Stop();
    license_.Leave();
    settings_section_ = SettingsLayout::license;
    settings_open_ = true;
    license_focus_ = -1;
    settings_scroll_offset_ = settings_scroll_max_ = 0;
}

void AppRenderer::ApplyLicenseAction(WatchmanLicense::Action action) {
    using namespace WatchmanLicense;
#if defined(WATCHMAN_PRODUCTION) || defined(WATCHMAN_CHECKOUT_REHEARSAL)
    if (action == Action::Buy) {
        const auto address = license_.CheckoutAddress();
        if (!address.empty()) {
            const auto result = ShellExecuteW(nullptr,L"open",address.c_str(),nullptr,nullptr,SW_SHOWNORMAL);
            license_.CheckoutOpened(reinterpret_cast<INT_PTR>(result)>32);
        }
        return;
    }
#endif
#ifdef WATCHMAN_LICENSE_PREVIEW
    const auto old = license_.record;
#endif
    if (!license_.Apply(action,std::time(nullptr))) return;
#ifdef WATCHMAN_LICENSE_PREVIEW
    if (old.state != license_.record.state || old.started != license_.record.started) SaveLicenseDemo();
#endif
    wheel_scroll_.Stop();
    settings_scroll_offset_ = settings_scroll_max_ = 0;
    license_focus_ = -1;
    if (action == Action::Dashboard || action == Action::History) {
        DismissSettings();
        SetActiveTab(action == Action::History ? ActiveTab::Data : ActiveTab::Dashboard);
    }
}

bool AppRenderer::HandleLicenseKey(HWND hwnd, WPARAM key) {
    if (!settings_open_ || settings_section_ != SettingsLayout::license) return false;
    using namespace WatchmanLicense;
    if (key == VK_ESCAPE) {
        if (license_.page == Page::Overview) DismissSettings();
        else ApplyLicenseAction(Action::Home);
        return true;
    }
#ifdef WATCHMAN_LICENSE_PREVIEW
    const bool show_options = !preferences_dirty_ && settings_numeric_field_ == SettingsNumericField::None &&
        settings_save_status_ != SettingsSaveStatus::Failed;
#else
    constexpr bool show_options = false;
#endif
    if (key == VK_TAB) {
        const auto view = license_.Content();
        const auto m = SettingsLayout::Get(render_size_);
        const auto layout = Arrange(m,license_,view,0);
        const int count = static_cast<int>(view.actions.size());
        const int first = license_.Entry() ? -1 : 0;
        license_focus_ += GetKeyState(VK_SHIFT) < 0 ? -1 : 1;
        const int last = show_options ? count : count - 1;
        if (license_focus_ < first) license_focus_ = last;
        if (license_focus_ > last) license_focus_ = first;
        license_.editing = license_focus_ == -1;
        if (license_focus_ != count) {
            const auto r = license_.editing ? layout.input : layout.buttons[license_focus_];
            wheel_scroll_.Stop();
            settings_scroll_offset_ = std::clamp(r.bottom - m.Bottom() + 5, 0.f, layout.maximum);
        }
        return true;
    }
    if (key == VK_RETURN) {
        const auto view = license_.Content();
        if (license_.editing) ApplyLicenseAction(Action::Verify);
#ifdef WATCHMAN_LICENSE_PREVIEW
        else if (show_options && license_focus_ == static_cast<int>(view.actions.size()))
            ApplyLicenseAction(license_.page == Page::Scenarios ? Action::Home : Action::Scenarios);
#endif
        else if (license_focus_ >= 0 && license_focus_ < static_cast<int>(view.actions.size()))
            ApplyLicenseAction(view.actions[license_focus_].action);
        return true;
    }
    if (!license_.editing) return false;
    if (key == VK_DELETE) { license_.selected = true; license_.Type(L'\b'); return true; }
    if (!(GetKeyState(VK_CONTROL) & 0x8000)) return false;
    if (key == 'A') { license_.selected = true; return true; }
    if (key != 'V') return false;
    if (OpenClipboard(hwnd)) {
        if (HANDLE data = GetClipboardData(CF_UNICODETEXT)) {
            if (const auto text = static_cast<const wchar_t*>(GlobalLock(data))) {
                auto limit = (std::min)(size_t{64}, GlobalSize(data)/sizeof(wchar_t));
#ifdef WATCHMAN_LICENSE_ACTIVATION
                // A complete pasted key replaces the previous attempt, even after a refocus.
                if (limit >= 40) {
                    const std::wstring_view pasted(text, wcsnlen_s(text,limit));
                    if (pasted.size() >= 40) license_.selected = true;
                }
#endif
                for (size_t i=0; i<limit && text[i]; ++i) license_.Type(text[i]);
                GlobalUnlock(data);
            }
        }
        CloseClipboard();
    }
    return true;
}

bool AppRenderer::HandleLicenseCharacter(wchar_t c) {
    if (!settings_open_ || settings_section_ != SettingsLayout::license || !license_.editing) return false;
    license_.Type(c);
    return true;
}

void AppRenderer::DrawLicenseBadge(float width) {
    const auto badge = WatchmanLicense::Badge(width);
    if (badge.right <= badge.left) return;
    const auto ink = WatchmanLicense::Ink(license_.Color(), effective_theme_ == ThemeMode::Dark);
    const auto old = brush_text_primary_->GetColor();
    const bool hot = IsPointInside(badge, mouse_x_, mouse_client_y_);
    const bool verified = license_.Activated() && !license_.Busy();
    const float phase = verified ? license_motion_.Progress() : 1.f;
    const float pulse = 4.f * phase * (1.f - phase);
    auto tint = ink;
    tint.a = (hot ? .20f : .10f) + .11f * pulse;
    const auto pill = D2D1::RoundedRect(badge,14,14);
    brush_text_primary_->SetColor(tint);
    render_target_->FillRoundedRectangle(pill, brush_text_primary_);
    tint.a = (hot ? .68f : .28f) + .28f * pulse;
    brush_text_primary_->SetColor(tint);
    render_target_->DrawRoundedRectangle(pill, brush_text_primary_);
    brush_text_primary_->SetColor(ink);
    auto text = badge;
    if (badge.right - badge.left >= 104) {
        const float x = badge.left + 16;
        render_target_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(x,24),6,6), brush_text_primary_,1.2f);
        if (verified) {
            WatchmanLicense::Checkmark(render_target_,brush_text_primary_,x,24,3,1.3f,(phase-.06f)*1.7f);
        } else {
            render_target_->DrawLine({x,20.5f},{x,24},brush_text_primary_,1.2f);
            render_target_->DrawLine({x,24},{x+2.6f,25.5f},brush_text_primary_,1.2f);
        }
        text.left += 17;
    }
    const auto label = license_.Status();
    render_target_->DrawText(label.c_str(), static_cast<UINT32>(label.size()), format_titlebar_button_,
        text, brush_text_primary_, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    brush_text_primary_->SetColor(old);
}

void AppRenderer::DrawLicensePause(D2D1_SIZE_F size) {
    using namespace D2D1;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> pen;
    if (FAILED(render_target_->CreateSolidColorBrush(palette_.TextPrimary,&pen))) return;
    const bool dark = effective_theme_ == ThemeMode::Dark;
    SettingsPainter ui{render_target_,pen.Get(),format_body_,format_body_bold_,format_dashboard_note_,
        format_theme_choice_,dark,mouse_x_,mouse_client_y_,palette_,nullptr,0};
    const float w = size.width;
    ui.Card(RectF(18,111,w-18,372));
    ui.Text(RectF(44,130,w-44,167),license_.Status(),format_dashboard_value_,WatchmanLicense::Ink(license_.Color(),dark));
#ifdef WATCHMAN_LICENSE_ACTIVATION
    ui.Text(RectF(44,172,w-44,198),L"Monitoring is paused. Your history is safe.",ui.bold,ui.ink);
    ui.Text(RectF(44,199,w-44,220),L"Check your access or enter a license key to resume.",ui.choice,ui.muted);
#else
    ui.Text(RectF(44,172,w-44,198),L"Live displays are paused. Your history is safe.",ui.bold,ui.ink);
    ui.Text(RectF(44,199,w-44,220),L"Background recording continues.",ui.choice,ui.muted);
#endif
    ui.Button(WatchmanLicense::PausedButton(w),L"Open license settings",true);
    ui.Button(WatchmanLicense::HistoryButton(w),L"View saved data");
}
#endif

void AppRenderer::DrawSettingsModal(D2D1_SIZE_F rt_size, const DashboardSnapshot& dash_snap, uint64_t now) {
    using namespace SettingsLayout;
    using D2D1::Point2F;
    const auto m = Get(rt_size);
    const float mx = m.x, my = m.y, mw = m.width;
    const float left = m.Left(), right = m.Right(), rail = mx + m.navigation_width;
    const bool narrow = right - left < 380;
    const bool dark = effective_theme_ == ThemeMode::Dark;
    auto& d = preferences_draft_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> pen;
    if (FAILED(render_target_->CreateSolidColorBrush(palette_.TextPrimary, &pen))) return;
    const float thumb_position = settings_sliding_toggle_ ? SettingsTogglePosition(*settings_sliding_toggle_, now) : 0.0f;
    SettingsPainter ui{render_target_, pen.Get(), format_body_, format_body_bold_, format_dashboard_note_,
        format_theme_choice_, dark, mouse_x_, mouse_y_, palette_, settings_sliding_toggle_, thumb_position};
    // The app background is already painted. Use the same title and footer
    // surfaces as the dashboard so the pastel layers show through in Light.
    ui.Fill(RectF(mx, my, mx + mw, my + 62), palette_.SidebarBackground, 0);
    ui.Fill(RectF(mx, m.Bottom() + 8, mx + mw, my + m.height), palette_.SidebarBackground, 0);
    ui.Line(mx, my + 62.5f, mx + mw, my + 62.5f, ui.border);
    ui.Line(rail + .5f, my + 62, rail + .5f, m.Bottom() + 8, ui.line);
    ui.Line(mx, m.Bottom() + 8.5f, mx + mw, m.Bottom() + 8.5f, ui.border);
    const auto replay = m.QuickTour();
    const auto header = SettingsHeaderLayout::Get(mx, my, replay.left,
        settings_title_text_width_, settings_version_text_width_);
    const auto rect = [](const auto& r) { return RectF(r.left, r.top, r.right, r.bottom); };
    ui.Text(rect(header.title), L"Settings", format_dashboard_value_, ui.ink);

    settings_version_layout_->SetMaxWidth(header.version_text.right - header.version_text.left);
    settings_version_layout_->SetMaxHeight(header.version_text.bottom - header.version_text.top);
#if defined(WATCHMAN_TASKBAR_PREVIEW) && !defined(WATCHMAN_INSTALLED_TEST)
    const auto version_label_length = static_cast<UINT32>(WatchmanVersion::Label().size() + 5);
#else
    const auto version_label_length = static_cast<UINT32>(WatchmanVersion::Label().size());
#endif
    settings_version_layout_->SetFontSize(SettingsHeaderLayout::version_font_size * header.version_font_scale,
        DWRITE_TEXT_RANGE{0, version_label_length});
    render_target_->DrawTextLayout(D2D1::Point2F(header.version_text.left, header.version_text.top),
        settings_version_layout_, brush_text_secondary_, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    ui.Button(replay, L"Quick tour");

    const auto back = m.Back();
    const float center_y = (back.top + back.bottom) / 2;
    const float tip_x = back.left + 11;
    ui.Fill(back, ui.Hot(back) ? ui.ink : ui.field, 16);
    ui.Stroke(back, ui.border, 16);
    const auto back_ink = ui.Hot(back) ? ui.inverse : ui.ink;
    ui.Line(tip_x, center_y, tip_x + 11, center_y, back_ink, 1.5f);
    ui.Line(tip_x, center_y, tip_x + 4, center_y - 4, back_ink, 1.5f);
    ui.Line(tip_x, center_y, tip_x + 4, center_y + 4, back_ink, 1.5f);
    ui.Text(RectF(back.left + 25, back.top, back.right - 6, back.bottom), L"Back",
        ui.choice, back_ink, DWRITE_TEXT_ALIGNMENT_CENTER);

    enum SettingsSymbol { SettingsGear, SettingsGrid, SettingsWarning, SettingsMonitor, SettingsKey };
    const auto draw_settings_symbol = [&](SettingsSymbol symbol, const D2D1_RECT_F& bounds, ID2D1Brush* brush) {
        const float w = bounds.right - bounds.left;
        const float h = bounds.bottom - bounds.top;
        const float cx = (bounds.left + bounds.right) * 0.5f;
        const float cy = (bounds.top + bounds.bottom) * 0.5f;
        const float unit = std::min(w, h);
        const auto p = [&](float x, float y) { return D2D1::Point2F(cx + x * unit, cy + y * unit); };
        const auto r = [&](float left, float top, float right, float bottom) {
            return D2D1::RectF(cx + left * unit, cy + top * unit, cx + right * unit, cy + bottom * unit);
        };
        const float stroke = unit >= 34.0f ? 1.6f : 1.25f;
        switch (symbol) {
        case SettingsGear:
            DrawVectorIcon(render_target_, VectorIcon::Gear, r(-.38f, -.38f, .38f, .38f), brush, stroke);
            break;
        case SettingsGrid:
            for (int row = 0; row < 2; ++row) {
                for (int col = 0; col < 2; ++col) {
                    const float left = -0.33f + static_cast<float>(col) * 0.38f;
                    const float top = -0.33f + static_cast<float>(row) * 0.38f;
                    render_target_->DrawRoundedRectangle(D2D1::RoundedRect(r(left, top, left + 0.24f, top + 0.24f), unit * 0.035f, unit * 0.035f), brush, stroke);
                }
            }
            break;
        case SettingsWarning:
            render_target_->DrawLine(p(0.0f, -0.37f), p(-0.36f, 0.31f), brush, stroke);
            render_target_->DrawLine(p(-0.36f, 0.31f), p(0.36f, 0.31f), brush, stroke);
            render_target_->DrawLine(p(0.36f, 0.31f), p(0.0f, -0.37f), brush, stroke);
            render_target_->DrawLine(p(0.0f, -0.13f), p(0.0f, 0.10f), brush, stroke);
            render_target_->FillEllipse(D2D1::Ellipse(p(0.0f, 0.20f), unit * 0.035f, unit * 0.035f), brush);
            break;

        case SettingsKey:
            render_target_->DrawEllipse(D2D1::Ellipse(p(.16f,-.16f),unit*.21f,unit*.21f),brush,stroke);
            render_target_->DrawLine(p(.01f,-.01f),p(-.36f,.36f),brush,stroke);
            render_target_->DrawLine(p(-.30f,.30f),p(-.21f,.39f),brush,stroke);
            render_target_->DrawLine(p(-.20f,.20f),p(-.13f,.27f),brush,stroke);
            break;
        case SettingsMonitor:
            render_target_->DrawRoundedRectangle(D2D1::RoundedRect(r(-0.36f, -0.31f, 0.36f, 0.18f), unit * 0.06f, unit * 0.06f), brush, stroke);
            render_target_->DrawLine(p(0.0f, 0.18f), p(0.0f, 0.33f), brush, stroke);
            render_target_->DrawLine(p(-0.18f, 0.33f), p(0.18f, 0.33f), brush, stroke);
            break;
        }
    };
    const wchar_t* labels[] = {L"General", L"Taskbar", L"Alerts", L"Floating", L"License"};
    const wchar_t* titles[] = {L"General", L"Taskbar widget", L"Alerts", L"Floating widget", L"License"};
    const wchar_t* notes[] = {
        L"Set your startup, data and theme preferences.",
        L"Choose what appears next to the system tray.",
        L"Set limits for daily traffic, memory and device temperatures.",
        L"Customize the monitor that sits on your desktop.",
#ifdef WATCHMAN_LICENSE_ACTIVATION
        license_.Activated() ? L"Your Watchman Premium access on this PC." : L"Check your free trial or activate Premium."
#else
        L"Preview only. No real payments or emails."
#endif
    };
    const wchar_t* short_notes[] = {L"Startup, data usage and theme.", L"Readings beside the system tray.",
        L"Usage and temperature warnings.", L"Your desktop monitor.",
#ifdef WATCHMAN_LICENSE_ACTIVATION
        license_.Activated() ? L"Premium access on this PC." : L"Trial and activation on this PC."
#else
        L"Demo only. No charges or emails."
#endif
    };
    const bool slim = m.navigation_width < 100;
    ui.Text(RectF(mx + (slim ? 9 : 22), my + 181, rail - 6, my + 211),
        L"Widgets", ui.note_format, ui.muted);
#if defined(WATCHMAN_LICENSE_PREVIEW) || defined(WATCHMAN_LICENSE_ACTIVATION)
    ui.Text(RectF(mx + (slim ? 9 : 22), my + 319, rail - 6, my + 349),
        L"Access", ui.note_format, ui.muted);
#endif
    for (int i : navigation) {
        const auto r = m.Navigation(i);
        const bool current = settings_section_ == i;
        if (current || ui.Hot(r)) ui.Fill(r, current ? ui.ink : ui.hover, 15);
        const auto color = current ? ui.inverse : ui.Hot(r) ? ui.ink : ui.muted;
        if (!slim) {
            draw_settings_symbol(static_cast<SettingsSymbol>(i), RectF(r.left + 10, r.top + 10, r.left + 32, r.top + 32), ui.Color(color));
        }
        ui.Text(RectF(r.left + (slim ? 0 : 39), r.top, r.right, r.bottom), labels[i],
            slim ? ui.note_format : ui.bold, color, slim ? DWRITE_TEXT_ALIGNMENT_CENTER : DWRITE_TEXT_ALIGNMENT_LEADING);
    }
    ui.Text(RectF(left, my + 75, right, my + 111), titles[settings_section_], format_dashboard_value_, ui.ink);
    ui.Text(RectF(left, my + 110, right, my + 134), (narrow ? short_notes : notes)[settings_section_], ui.choice, ui.muted);

    const auto numeric = [&](Rect r, const std::wstring& value, SettingsNumericField field) {
        const bool active = IsSettingsNumericInputActive(field);
        const bool selected = active && settings_numeric_select_all_;
        ui.Fill(r, selected ? ui.hover : ui.field);
        ui.Stroke(r, active || ui.Hot(r) ? ui.accent : ui.field_edge, 7, active ? 1.6f : 1);
        const auto shown = active ? settings_numeric_text_ + (selected ? L"" : L"|") : value;
        ui.Text(r, shown, ui.choice, ui.ink, DWRITE_TEXT_ALIGNMENT_CENTER);
    };
    const auto set_scroll = [&](float maximum) {
        settings_scroll_max_ = maximum;
        settings_scroll_offset_ = std::clamp(settings_scroll_offset_, 0.f, maximum);
    };
    render_target_->PushAxisAlignedClip(RectF(left - 3, m.Top(), right + 3, m.Bottom()), D2D1_ANTIALIAS_MODE_ALIASED);
    render_target_->SetTransform(D2D1::Matrix3x2F::Translation(0, static_cast<float>(page_translation_y_)));
    ui.mouse_y = mouse_client_y_ >= m.Top() && mouse_client_y_ < m.Bottom()
        ? mouse_client_y_ - page_translation_y_ : -10000;
#if defined(WATCHMAN_LICENSE_PREVIEW) || defined(WATCHMAN_LICENSE_ACTIVATION)
    if (settings_section_ == license) {
        const float progress = license_motion_.Progress();
        const auto view = license_.Content();
        const auto layout = WatchmanLicense::Arrange(m,license_,view,settings_scroll_offset_);
        set_scroll(layout.maximum);
        float checking = -1.f;
#ifdef WATCHMAN_LICENSE_ACTIVATION
        if (license_.Busy()) {
            checking = animate_navigation_ ? .5f - .5f * std::cos((now % 1600) * (6.2831853f / 1600.f)) : .5f;
        }
#endif
        WatchmanLicense::Draw(ui,license_,view,layout,format_dashboard_value_,titlebar_logo_bitmap_,license_focus_,progress,checking);
    } else
#endif
    if (settings_section_ == general) {
        // Keep the picker reachable when a previously pinned GPU is unplugged.
        show_gpu_picker_ = dash_snap.gpu.devices.size() > 1 || !d.gpu_id.empty() || !monitored_gpu_id_.empty();
        const auto g = GetGeneral(m, settings_scroll_offset_, show_gpu_picker_);
        set_scroll(g.scroll_max);
        ui.Card(g.behavior, L"Preferences");
        ui.Toggle(g.startup, L"Start with Windows", d.autostart_enabled);
        ui.Divider(g.startup);
        ui.Toggle(g.units, L"Show speeds in bits", d.use_bits_per_second, L"Use Mbps instead of MB/s");
        ui.Divider(g.units);
        ui.Toggle(g.gauges, L"Show hardware gauges", d.hide_hardware_gauges, nullptr, true);
        if (show_gpu_picker_) {
            ui.Divider(g.gauges);
            const auto* pinned = dash_snap.gpu.Find(d.gpu_id);
            ui.Text(Row(g.behavior, 198, 30), L"Monitored GPU", ui.body, ui.ink);
            ui.Picker(g.gpu, d.gpu_id.empty() ? L"Automatic - most active GPU" :
                (pinned ? pinned->DisplayName() : L"GPU unavailable - using Auto"));
        }
        ui.Card(g.network, L"Data usage");
        ui.Text(RectF(g.limit.left, g.limit.top, g.limit.right - 103, g.limit.top + 25),
            narrow ? L"Monthly limit (GiB)" : L"Monthly data limit (GiB)", ui.body, ui.ink);
        ui.Text(RectF(g.limit.left, g.limit.top + 22, g.limit.right - 103, g.limit.bottom), L"Enter 0 for no limit", ui.note_format, ui.muted);
        numeric(RectF(g.limit.right - 96, g.limit.top + 6, g.limit.right, g.limit.bottom - 6),
            LimitInGiB(d.monthly_data_limit_bytes), SettingsNumericField::MonthlyDataLimit);
        ui.Text(Row(g.network, 96, 30), L"Network adapter", ui.body, ui.ink);
        ui.Picker(g.adapter, GetNetworkAdapterSelectionLabel());
        ui.Card(g.appearance, L"App theme");
        for (int i = 0; i < ThemePickerLayout::option_count; ++i) {
            const auto choice = rect(g.theme.options[i].bounds);
            const bool selected = static_cast<int>(d.theme) == i;
            if (choice.right - choice.left < 88 || i == static_cast<int>(ThemeMode::System)) {
                ui.Button(choice, ThemePickerLayout::labels[i], selected);
                continue;
            }
            ui.Button(choice, L"", selected);
            const float cx = (choice.left + choice.right) * .5f, cy = (choice.top + choice.bottom) * .5f;
            const auto color = selected ? ui.inverse : ui.ink;
            DrawVectorIcon(render_target_, i == static_cast<int>(ThemeMode::Light) ? VectorIcon::Sun : VectorIcon::Moon,
                RectF(cx - 27, cy - 7, cx - 13, cy + 7), ui.Color(color), 1.25f);
            ui.Text(RectF(choice.left + 19, choice.top, choice.right, choice.bottom),
                ThemePickerLayout::labels[i], ui.choice, color, DWRITE_TEXT_ALIGNMENT_CENTER);
        }
        ui.Text(rect(g.theme.note), ThemePickerLayout::auto_note, ui.note_format, ui.muted);
    } else if (settings_section_ == alerts) {
        const auto& temperatures = dash_snap.temperatures;
        const auto& cpu = temperatures.readings[static_cast<size_t>(WatchmanSensors::Kind::Cpu)];
        const auto sampled_at = GetTickCount64();
        settings_cpu_unavailable_ = !WatchmanSensors::Fresh(cpu, sampled_at);
        settings_cpu_provider_connected_ = temperatures.provider_connected;
        if (!settings_cpu_unavailable_) settings_cpu_setup_open_ = false;
        const auto full = GetMeasuredWarningsLayout(left, right, my);
        set_scroll(std::max(0.f, full.info_bot + 4 - m.Bottom()));
        const auto w = GetMeasuredWarningsLayout(left, right, my, settings_scroll_offset_);
        const auto rules = d.Rules();
        const Rect master = RectF(left, w.alert_top, right, w.alert_bot);
        ui.Card(master);
        ui.Toggle(Row(master, 6, 60), L"Windows notifications", d.alerts_enabled,
            d.alerts_enabled ? L"Updates and warnings" : L"All notifications are off");
        ui.Text(RectF(left, w.section_label - 5, right, w.threshold_top - 5), L"Warning thresholds", ui.bold, ui.ink);
        ui.Card(RectF(left, w.threshold_top, right, w.threshold_bot));
        for (int i = 0; i < w.rule_count; ++i) {
            const auto& rule = rules[i];
            const float y = w.row[i], input = y + w.input_offset;
            const float end = w.compact ? w.input_left - 6 : w.toggle_left - 6;
            const float top = y + (w.compact ? 9 : 0);
            ui.Text(RectF(left + w.pad, top, end, top + 24), rule.label, ui.choice, ui.ink);
            std::wstring note = i == 0 ? L"Upload and download" : (i == 1 ? L"Installed RAM in use" :
                WatchmanSensors::Format(temperatures.readings[static_cast<size_t>(i - 2)], sampled_at));
            if (i == 3 && dash_snap.gpu.devices.size() > 1) note += L" (hottest GPU)";
            ui.Text(RectF(left + w.pad, top + 22, end, top + 42), note, ui.note_format, ui.muted);
            if (i == WarningsSettingsText::cpu_rule && settings_cpu_unavailable_) {
                const float link_top = w.CpuSetupLinkTop(), link_left = w.CpuSetupLinkLeft();
                const auto link = RectF(link_left, link_top, link_left + 62, link_top + 20);
                const auto color = dark ? ui.accent : D2D1::ColorF(0x2056A2);
                if (ui.Hot(link)) ui.Fill(link, ui.hover, 4);
                ui.Text(link, settings_cpu_setup_open_ ? L"Hide setup" : L"Setup", ui.note_format, color);
                ui.Line(link.left, link.bottom - 3, link.left + (settings_cpu_setup_open_ ? 57 : 29), link.bottom - 3, color);
            }
            numeric(RectF(w.input_left, input, w.input_right, input + w.control_h), std::to_wstring(rule.threshold), rule.field);
            const Rect unit = RectF(w.unit_left, input, w.unit_right, input + w.control_h);
            if (i == 0) ui.Button(unit, d.traffic_warning_gigabytes ? L"GiB" : L"MiB");
            else ui.Text(unit, i == 1 ? L"%" : L"\u00B0C", ui.choice, ui.muted, DWRITE_TEXT_ALIGNMENT_CENTER);
            ui.Switch(w.toggle_right, y + w.switch_offset + 11, rule.enabled);
            const bool help_follows = i == WarningsSettingsText::cpu_rule && w.cpu_help_bottom > w.cpu_help_top;
            if (i < w.rule_count - 1 && !help_follows) {
                ui.Divider(RectF(left + w.pad, y, right - w.pad, y + w.row_h));
            }
        }
        if (w.cpu_help_bottom > w.cpu_help_top && settings_cpu_help_text_.layout) {
            const auto panel = RectF(left + w.pad, w.cpu_help_top, right - w.pad, w.cpu_help_bottom);
            ui.Fill(panel, ui.field, 8);
            ui.Stroke(panel, ui.line, 8);
            ui.Text(Row(panel, 7, 20, 12), WarningsSettingsText::cpu_help_title, ui.note_format, ui.ink);
            render_target_->DrawTextLayout(Point2F(panel.left + 12, panel.top + 27),
                settings_cpu_help_text_.layout.Get(), ui.Color(ui.muted));
        }
        ui.Card(RectF(left, w.sensors_top, right, w.sensors_bot), L"Temperature sensors");
        ui.Card(RectF(left, w.info_top, right, w.info_bot));
        if (settings_sensor_setup_text_.layout) render_target_->DrawTextLayout(
            Point2F(left + w.pad, w.sensors_text_top), settings_sensor_setup_text_.layout.Get(), ui.Color(ui.muted));
        if (settings_warning_details_text_.layout) render_target_->DrawTextLayout(
            Point2F(left + w.pad, w.info_text_top), settings_warning_details_text_.layout.Get(), ui.Color(ui.muted));
    } else if (settings_section_ == taskbar) {
        const auto page = GetTaskbar(m, settings_scroll_offset_);
        set_scroll(page.scroll_max);
        ui.Card(page.display);
        ui.Toggle(page.enabled, L"Show taskbar widget", d.widget_enabled);
        ui.Divider(page.enabled);
        ui.Text(Row(page.display, 60, 28), L"Readings", ui.bold, ui.ink);
        const wchar_t* modes[] = {narrow ? L"Network" : L"Network speeds", narrow ? L"System" : L"CPU & memory", L"Both"};
        for (int i = 0; i < 3; ++i) ui.Button(Option(page.mode, i, 3), modes[i], d.widget_mode == settings_modes[i]);
        ui.Text(Row(page.display, 132, 28), L"Font", ui.bold, ui.ink);
        const auto font = d.taskbar_appearance.font;
        const bool light_font = font == TaskbarAppearance::Font::Bahnschrift;
        ui.Button(Option(page.font, 0, 2), L"JetBrains Mono", !light_font);
        ui.Button(Option(page.font, 1, 2), right - left < 274 ? L"Bahnschrift" : L"Bahnschrift Light", light_font);

        const bool light_bar = settings_light_taskbar_;
        SettingsPainter::Palette stored{};
        std::copy(d.taskbar_appearance.colors.begin(), d.taskbar_appearance.colors.end(), stored.begin());
        const unsigned preview_bg = light_bar ? 0xF0F2F6 : 0x1C2029;
        const auto colors = ui.Colors(page.colors, stored, GetTaskbarDefaultColors(light_bar), preview_bg);
        const auto size = TaskbarWidgetLayout::PreferredSize(d.widget_mode, false, 36, 96, font);
        const auto layout = TaskbarWidgetLayout::Get(size.width, size.height, d.widget_mode, false, 96, 0, font);
        ui.Fill(page.preview, D2D1::ColorF(preview_bg));
        ui.Stroke(page.preview, ui.line);
        const float x = std::floor((page.preview.left + page.preview.right - size.width) / 2);
        const float y = page.preview.top + 19;
        auto* preview_font = SettingsPreviewFont(false);
        const auto sample = [&](const wchar_t* value, TaskbarWidgetLayout::Rect r, int index) {
            ui.Text(RectF(x + r.left, y + r.top, x + r.right, y + r.bottom), value,
                preview_font, D2D1::ColorF(ui.RGBColor(colors[index])));
        };
        if (layout.show_network) {
            auto up = layout.upload_value, down = layout.download_value;
            up.right = layout.upload_unit.right;
            down.right = layout.download_unit.right;
            sample(L"\u2191", layout.upload_arrow, 1);
            sample(L"\u2193", layout.download_arrow, 2);
            sample(d.use_bits_per_second ? L"1.2 Mbps" : L"1.2 MB/s", up, 0);
            sample(d.use_bits_per_second ? L"8.6 Mbps" : L"8.6 MB/s", down, 0);
        }
        if (layout.show_system) {
            sample(L"CPU", layout.cpu_label, 3);
            sample(L"24%", layout.cpu_value, 3);
            sample(L"MEM", layout.memory_label, 4);
            sample(L"58%", layout.memory_value, 4);
        }
    } else {
        const auto p = GetFloatingMonitorSettingsLayout(left, right, my, m.height, settings_scroll_offset_);
        set_scroll(p.scroll_max);
        ui.Card(p.readings_card);
        ui.Toggle(p.enabled_row, L"Show floating widget", d.floating_monitor_enabled);
        ui.Divider(p.enabled_row);
        ui.Toggle(p.cpu_row, L"Show CPU usage", d.floating_monitor_show_cpu);
        ui.Divider(p.cpu_row);
        ui.Toggle(p.memory_row, L"Show memory usage", d.floating_monitor_show_memory);
        ui.Card(p.font_card, L"Text style");
        ui.Text(p.font_description, L"Segoe UI for the floating widget", ui.choice, ui.muted);
        ui.Text(p.weight_label, L"Weight", ui.body, ui.ink);
        for (size_t i = 0; i < p.weight_controls.size(); ++i) {
            const auto weight = FloatingMonitorText::weights[i];
            ui.Button(p.weight_controls[i], FloatingMonitorText::Label(weight), weight == d.floating_monitor_text_weight);
        }
        const auto stepper = [&](Rect minus, Rect value, Rect plus, const wchar_t* name,
                                 int current, const wchar_t* unit, int low, int high) {
            ui.Text(RectF(p.font_description.left, minus.top, minus.left - 5, minus.bottom), name, ui.body, ui.ink);
            ui.Button(minus, L"\u2212", false, current > low);
            ui.Text(value, std::to_wstring(current) + unit, ui.bold, ui.ink, DWRITE_TEXT_ALIGNMENT_CENTER);
            ui.Button(plus, L"+", false, current < high);
        };
        const int size = d.floating_monitor_font_size;
        stepper(p.font_minus, p.font_value, p.font_plus, narrow ? L"Size" : L"Text size", size, L" px",
            FloatingMonitorLayout::minimum_font_size, FloatingMonitorLayout::maximum_font_size);
        SettingsPainter::Palette stored{};
        const auto values = d.FloatingColors();
        for (size_t i = 0; i < values.size(); ++i) stored[i] = *values[i];
        // Match the black panel composited over the blue-gray preview desktop.
        const int visible = d.floating_monitor_transparent_background ? 100 : 100 - d.floating_monitor_opacity;
        const unsigned preview_bg = ui.RGBColor(RGB(69 * visible / 100, 90 * visible / 100, 121 * visible / 100));
        const auto colors = ui.Colors(p.colors_card, stored, GetFloatingMonitorDefaultColors(), preview_bg);
        if (p.preview.bottom >= m.Top() && p.preview.top < m.Bottom()) {
            const int w = FloatingMonitorLayout::Width(size);
            const int h = FloatingMonitorLayout::Height(size, d.floating_monitor_show_cpu, d.floating_monitor_show_memory);
            const auto f = FloatingMonitorLayout::Get(w, h, size, d.floating_monitor_show_cpu, d.floating_monitor_show_memory);
            const float x = std::floor((p.preview.left + p.preview.right - w) / 2);
            const float y = std::floor((p.preview.top + p.preview.bottom - h) / 2);
            ui.Fill(p.preview, D2D1::ColorF(0x455A79));
            if (!d.floating_monitor_transparent_background) {
                pen->SetColor(D2D1::ColorF(FloatingMonitorLayout::panel_background_color, d.floating_monitor_opacity / 100.f));
                render_target_->FillRoundedRectangle(D2D1::RoundedRect(RectF(x, y, x + w, y + h), 6, 6), pen.Get());
            }
            auto* preview_font = SettingsPreviewFont(true);
            const auto sample = [&](const wchar_t* value, FloatingMonitorLayout::Rect r, int index) {
                ui.Text(RectF(x + r.left, y + r.top, x + r.right, y + r.bottom), value,
                    preview_font, D2D1::ColorF(ui.RGBColor(colors[index])));
            };
            sample(L"UP", f.upload_label, 1);
            sample(L"DN", f.download_label, 2);
            sample(d.use_bits_per_second ? L"1.2 Mbps" : L"1.2 MB/s", f.upload_value, 0);
            sample(d.use_bits_per_second ? L"8.6 Mbps" : L"8.6 MB/s", f.download_value, 0);
            sample(L"CPU", f.cpu_label, 3);
            sample(L"24%", f.cpu_value, 0);
            sample(L"MEM", f.memory_label, 4);
            sample(L"58%", f.memory_value, 0);
        }
        ui.Text(p.preview_caption, L"Preview with sample readings", ui.note_format, ui.muted, DWRITE_TEXT_ALIGNMENT_CENTER);
        ui.Card(p.controls_card, L"Window behavior");
        ui.Toggle(p.topmost_row, L"Always on top", d.floating_monitor_always_on_top);
        ui.Divider(p.topmost_row);
        ui.Toggle(p.click_through_row, L"Click through", d.floating_monitor_click_through, L"Send clicks to the app behind");
        ui.Divider(p.click_through_row);
        ui.Toggle(p.lock_row, L"Lock position", d.floating_monitor_lock_position);
        ui.Divider(p.lock_row);
        ui.Toggle(p.transparent_row, L"Transparent background", d.floating_monitor_transparent_background);
        ui.Divider(p.transparent_row);
        if (d.floating_monitor_transparent_background) {
            ui.Text(RectF(p.display.left, p.opacity_minus.top, p.display.right, p.opacity_plus.bottom),
                L"Turn off transparency to adjust opacity.", ui.note_format, ui.muted);
        } else {
            stepper(p.opacity_minus, p.opacity_value, p.opacity_plus, narrow ? L"Opacity" : L"Background opacity",
                d.floating_monitor_opacity, L"%", FloatingMonitorLayout::minimum_opacity, FloatingMonitorLayout::maximum_opacity);
        }
        ui.Text(RectF(p.display.left, p.display.top - 29, p.display.right, p.display.top - 3), L"Display", ui.body, ui.ink);
        const auto& device = d.floating_monitor_display_device;
        ui.Picker(p.display, device.empty() ? L"Primary display" :
            (device.find(L"\\\\.\\DISPLAY") == 0 ? L"Display " + device.substr(11) : device));
        ui.Button(p.reset_position, floating_monitor_reset_position_requested_ ? L"Cancel position reset" : L"Reset position on save",
            floating_monitor_reset_position_requested_);
    }
    ui.mouse_y = mouse_client_y_;
    render_target_->SetTransform(D2D1::Matrix3x2F::Identity());
    render_target_->PopAxisAlignedClip();
    if (settings_scroll_max_ > 0) {
        const Rect thumb = ScrollThumb(m, settings_scroll_offset_, settings_scroll_max_);
        ui.Fill(thumb, ui.Hot(thumb) || settings_scroll_grab_ >= 0 ? ui.accent : ui.inactive, 2.5f);
    }

    const bool failed = settings_save_status_ == SettingsSaveStatus::Failed;
    const bool pending = preferences_dirty_ || settings_numeric_field_ != SettingsNumericField::None;
#ifdef WATCHMAN_LICENSE_PREVIEW
    if (settings_section_ == license && !pending && !failed) {
        const auto demo = WatchmanLicense::ScenarioButton(m);
        ui.Text(RectF(mx+18,demo.top,demo.left-5,demo.bottom),
            license_.storage_error ? L"Demo unavailable after restart" : L"Dhoni Labs   /   License preview",
            ui.choice,license_.storage_error ? WatchmanLicense::Ink(WatchmanLicense::Tone::Red,dark) : ui.muted);
        ui.Button(demo,license_.page==WatchmanLicense::Page::Scenarios ? L"Back to license" : L"Demo options",
            license_focus_ == static_cast<int>(license_.Content().actions.size()));
        return;
    }
#elif defined(WATCHMAN_LICENSE_ACTIVATION)
    if (settings_section_ == license && !pending && !failed) {
        ui.Text(RectF(mx + 18, m.Bottom() + 22, right, m.Bottom() + 58),
#ifdef WATCHMAN_PRODUCTION
            L"Dhoni Labs  /  Watchman Premium", ui.choice, ui.muted);
#elif defined(WATCHMAN_CHECKOUT_REHEARSAL)
            L"Dhoni Labs  /  Test checkout only", ui.choice, ui.muted);
#else
            L"Dhoni Labs  /  Sandbox activation", ui.choice, ui.muted);
#endif
        return;
    }
#endif
    const bool can_save = pending || failed;
    const auto save = m.Save();
    const auto message = SettingsSaveMessage();
    if (pending || message) {
        auto status = failed ? D2D1::ColorF(dark ? 0xFFABA5 : 0xB32E25)
            : pending ? ui.muted : D2D1::ColorF(dark ? 0x6DDEB0 : 0x127450);
        if (!pending && !failed) {
            const float progress = FeedbackProgress(settings_saved_at_ms_, now, kSettingsSavedFadeMs);
            // Keep the confirmation readable from its first frame.
            const float initial = dark ? .72f : .94f;
            status.a = initial + (1.f - initial) * progress;
        }
        const auto label = slim ? (failed ? L"Failed" : pending ? L"Edited" : L"Saved") : message ? message : L"Unsaved";
        ui.Text(RectF(mx + 4, save.top, rail - 2, save.bottom), label, ui.choice, status, DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    ui.Button(m.Defaults(), L"Defaults");
    ui.Button(m.Undo(), L"Undo", false, pending);
    ui.Button(save, failed ? L"Retry" : (save.right - save.left < 100 ? L"Save" : L"Save changes"),
        can_save, can_save);
}

namespace {
bool ReadWindowsLightTaskbarTheme() {
    HKEY key{};
    DWORD value = 0;
    DWORD size = sizeof(value);
    DWORD type = REG_DWORD;
    bool is_light = false;

    if (RegOpenKeyExW(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            0,
            KEY_READ,
            &key) == ERROR_SUCCESS) {
        if (RegQueryValueExW(key, L"SystemUsesLightTheme", nullptr, &type, reinterpret_cast<BYTE*>(&value), &size) == ERROR_SUCCESS) {
            is_light = value != 0;
        }
        RegCloseKey(key);
    }

    return is_light;
}

bool PointInsideRect(const POINT& pt, const RECT& rect) {
    return pt.x >= rect.left && pt.x < rect.right && pt.y >= rect.top && pt.y < rect.bottom;
}

COLORREF BlendColor(COLORREF base, COLORREF overlay, int alpha) {
    const int inv = 255 - alpha;
    const int r = (GetRValue(base) * inv + GetRValue(overlay) * alpha) / 255;
    const int g = (GetGValue(base) * inv + GetGValue(overlay) * alpha) / 255;
    const int b = (GetBValue(base) * inv + GetBValue(overlay) * alpha) / 255;
    return RGB(r, g, b);
}

COLORREF SampleTaskbarBackground(HWND hwnd, bool light_taskbar) {
    const COLORREF fallback = light_taskbar ? RGB(243, 243, 243) : RGB(32, 32, 32);

    HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    RECT taskbar_rect{};
    RECT widget_rect{};
    if (!taskbar || !GetWindowRect(taskbar, &taskbar_rect) || !GetWindowRect(hwnd, &widget_rect)) {
        return fallback;
    }

    const int taskbar_w = taskbar_rect.right - taskbar_rect.left;
    const int taskbar_h = taskbar_rect.bottom - taskbar_rect.top;
    const bool horizontal = taskbar_w >= taskbar_h;

    POINT candidates[4]{};
    if (horizontal) {
        const int y = taskbar_rect.top + std::max(0, taskbar_h / 2);
        candidates[0] = POINT{ widget_rect.left - 6, y };
        candidates[1] = POINT{ widget_rect.right + 6, y };
        candidates[2] = POINT{ taskbar_rect.left + 12, y };
        candidates[3] = POINT{ taskbar_rect.right - 12, y };
    } else {
        const int x = taskbar_rect.left + std::max(0, taskbar_w / 2);
        candidates[0] = POINT{ x, widget_rect.top - 6 };
        candidates[1] = POINT{ x, widget_rect.bottom + 6 };
        candidates[2] = POINT{ x, taskbar_rect.top + 12 };
        candidates[3] = POINT{ x, taskbar_rect.bottom - 12 };
    }

    HDC screen_dc = GetDC(nullptr);
    if (!screen_dc) {
        return fallback;
    }

    COLORREF sampled = CLR_INVALID;
    for (const POINT& pt : candidates) {
        if (!PointInsideRect(pt, taskbar_rect) || PointInsideRect(pt, widget_rect)) {
            continue;
        }

        sampled = GetPixel(screen_dc, pt.x, pt.y);
        if (sampled != CLR_INVALID) {
            break;
        }
    }

    ReleaseDC(nullptr, screen_dc);
    if (sampled == CLR_INVALID) {
        return fallback;
    }

    return light_taskbar
        ? BlendColor(sampled, RGB(255, 255, 255), 3)
        : BlendColor(sampled, RGB(0, 0, 0), 12);
}

void DrawWidgetText(HDC hdc, const std::wstring& text, RECT rect, UINT format, COLORREF color, COLORREF shadow) {
    RECT shadow_rect = rect;
    OffsetRect(&shadow_rect, 0, 1);
    SetTextColor(hdc, shadow);
    DrawTextW(hdc, text.c_str(), static_cast<int>(text.length()), &shadow_rect, format);

    SetTextColor(hdc, color);
    DrawTextW(hdc, text.c_str(), static_cast<int>(text.length()), &rect, format);
}

std::wstring FormatTaskbarSpeed(double bytes_per_sec, bool use_bits_per_second) {
    double value = std::max(0.0, bytes_per_sec);
    double multiplier = 1024.0;
    const wchar_t* unit = L"KB/s";
    if (use_bits_per_second) {
        value *= 8.0;
        multiplier = 1000.0;
        unit = L"Kbps";
    }
    double displayed = value / multiplier;

    if (value >= multiplier * multiplier * multiplier) {
        unit = use_bits_per_second ? L"Gbps" : L"GB/s";
        displayed = value / (multiplier * multiplier * multiplier);
    } else if (value >= multiplier * multiplier) {
        unit = use_bits_per_second ? L"Mbps" : L"MB/s";
        displayed = value / (multiplier * multiplier);
    }

    std::wstringstream text;
    text << std::fixed << std::setprecision(1) << displayed << L" " << unit;
    return text.str();
}

struct FloatingMonitorSurface {
    HDC dc = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ previous_bitmap = nullptr;
    DWORD* pixels = nullptr;

    FloatingMonitorSurface(HDC reference, int width, int height) {
        dc = CreateCompatibleDC(reference);
        if (!dc) return;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        bitmap = CreateDIBSection(reference, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bitmap) return;
        pixels = static_cast<DWORD*>(bits);
        previous_bitmap = SelectObject(dc, bitmap);
    }

    ~FloatingMonitorSurface() {
        if (previous_bitmap) SelectObject(dc, previous_bitmap);
        if (bitmap) DeleteObject(bitmap);
        if (dc) DeleteDC(dc);
    }

    FloatingMonitorSurface(const FloatingMonitorSurface&) = delete;
    FloatingMonitorSurface& operator=(const FloatingMonitorSurface&) = delete;
};

void BlendWidgetPixel(DWORD* destination, COLORREF color, BYTE source_alpha) {
    if (source_alpha == 0) return;

    const DWORD target = *destination;
    const UINT inverse_alpha = 255u - source_alpha;
    const UINT src_blue = (static_cast<UINT>(GetBValue(color)) * source_alpha + 127u) / 255u;
    const UINT src_green = (static_cast<UINT>(GetGValue(color)) * source_alpha + 127u) / 255u;
    const UINT src_red = (static_cast<UINT>(GetRValue(color)) * source_alpha + 127u) / 255u;
    const UINT dst_blue = target & 0xFFu;
    const UINT dst_green = (target >> 8u) & 0xFFu;
    const UINT dst_red = (target >> 16u) & 0xFFu;
    const UINT dst_alpha = (target >> 24u) & 0xFFu;

    const DWORD out_blue = src_blue + ((dst_blue * inverse_alpha + 127u) / 255u);
    const DWORD out_green = src_green + ((dst_green * inverse_alpha + 127u) / 255u);
    const DWORD out_red = src_red + ((dst_red * inverse_alpha + 127u) / 255u);
    const DWORD out_alpha = source_alpha + ((dst_alpha * inverse_alpha + 127u) / 255u);
    *destination = out_blue | (out_green << 8u) | (out_red << 16u) | (out_alpha << 24u);
}

void DrawLayeredWidgetText(
    HDC mask_dc,
    DWORD* mask_pixels,
    DWORD* destination_pixels,
    size_t pixel_count,
    const RECT& bounds,
    const std::wstring& text,
    RECT rect,
    UINT format,
    COLORREF color,
    BYTE opacity
) {
    FillRect(mask_dc, &bounds, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
    SetBkMode(mask_dc, TRANSPARENT);
    SetTextColor(mask_dc, RGB(255, 255, 255));
    DrawTextW(mask_dc, text.c_str(), static_cast<int>(text.length()), &rect, format);
    GdiFlush();

    for (size_t i = 0; i < pixel_count; ++i) {
        const DWORD pixel = mask_pixels[i];
        const BYTE coverage = static_cast<BYTE>(std::max({
            pixel & 0xFFu,
            (pixel >> 8u) & 0xFFu,
            (pixel >> 16u) & 0xFFu,
        }));
        const BYTE alpha = static_cast<BYTE>((static_cast<UINT>(coverage) * opacity + 127u) / 255u);
        BlendWidgetPixel(&destination_pixels[i], color, alpha);
    }
}

void DrawLayeredWidgetTextWithShadow(
    HDC mask_dc,
    DWORD* mask_pixels,
    DWORD* destination_pixels,
    size_t pixel_count,
    const RECT& bounds,
    const std::wstring& text,
    const RECT& rect,
    UINT format,
    COLORREF color,
    COLORREF shadow
) {
    RECT shadow_rect = rect;
    OffsetRect(&shadow_rect, 0, 1);
    DrawLayeredWidgetText(
        mask_dc, mask_pixels, destination_pixels, pixel_count, bounds, text, shadow_rect,
        format, shadow, 230
    );
    DrawLayeredWidgetText(
        mask_dc, mask_pixels, destination_pixels, pixel_count, bounds, text, rect,
        format, color, 255
    );
}
}

#if 0
void AppRenderer::RenderWidget(HWND hwnd, const DashboardSnapshot& dash_snap) {
    HDC target_hdc = GetDC(hwnd);
    if (!target_hdc) return;

    RECT rc{};
    GetClientRect(hwnd, &rc);
    const int width = rc.right - rc.left;
    const int height = rc.bottom - rc.top;
    if (width <= 0 || height <= 0) {
        ReleaseDC(hwnd, target_hdc);
        return;
    }

    HDC hdc = CreateCompatibleDC(target_hdc);
    HBITMAP bitmap = CreateCompatibleBitmap(target_hdc, width, height);
    if (!hdc || !bitmap) {
        if (bitmap) DeleteObject(bitmap);
        if (hdc) DeleteDC(hdc);
        ReleaseDC(hwnd, target_hdc);
        return;
    }

    HGDIOBJ old_bitmap = SelectObject(hdc, bitmap);
    SetBkMode(hdc, TRANSPARENT);

    const bool light_taskbar = ReadWindowsLightTaskbarTheme();
    HBRUSH bg = CreateSolidBrush(SampleTaskbarBackground(hwnd, light_taskbar));
    FillRect(hdc, &rc, bg);
    DeleteObject(bg);

    HFONT font = CreateFontW(
        -11,
        0,
        0,
        0,
        TaskbarWidgetLayout::default_font_weight,
        FALSE,
        FALSE,
        FALSE,
        DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_MODERN,
        L"Consolas"
    );
    HFONT old_font = static_cast<HFONT>(SelectObject(hdc, font));

    double dl_val = static_cast<double>(dash_snap.download_speed_bps) / 8.0;
    double ul_val = static_cast<double>(dash_snap.upload_speed_bps) / 8.0;

    std::wstring dl_str, dl_unit;
    FormatSpeedWithUnit(dl_val, dl_str, dl_unit);

    std::wstring ul_str, ul_unit;
    FormatSpeedWithUnit(ul_val, ul_str, ul_unit);

    auto shortUnit = [](const std::wstring& unit) {
        if (unit.empty()) return std::wstring();
        if (unit[0] == L'B') return std::wstring(L"B/s");
        return unit.substr(0, 1);
    };

    std::wstring up_text = ul_str + L" " + shortUnit(ul_unit);
    std::wstring down_text = dl_str + L" " + shortUnit(dl_unit);

    const int widget_height = static_cast<int>(rc.bottom - rc.top);
    const int row_h = std::max(1, widget_height / 2);
    RECT up_arrow{ 4, 0, 18, row_h };
    RECT up_value{ 18, 0, IsWidgetNetworkOnly() ? rc.right - 2 : 82, row_h };
    RECT down_arrow{ 4, row_h, 18, rc.bottom };
    RECT down_value{ 18, row_h, IsWidgetNetworkOnly() ? rc.right - 2 : 82, rc.bottom };

    const COLORREF shadow = light_taskbar ? RGB(255, 255, 255) : RGB(0, 0, 0);
    const COLORREF value_color = light_taskbar ? RGB(38, 49, 58) : RGB(255, 255, 255);
    const COLORREF up_color = light_taskbar ? RGB(209, 63, 131) : RGB(240, 125, 172);
    const COLORREF down_color = light_taskbar ? RGB(0, 120, 212) : RGB(99, 214, 255);
    const COLORREF cpu_color = light_taskbar ? RGB(164, 95, 0) : RGB(243, 182, 74);
    const COLORREF mem_color = light_taskbar ? RGB(22, 122, 56) : RGB(134, 217, 108);

    DrawWidgetText(hdc, L"\u2191", up_arrow, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX, up_color, shadow);
    DrawWidgetText(hdc, up_text, up_value, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX, value_color, shadow);

    DrawWidgetText(hdc, L"\u2193", down_arrow, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX, down_color, shadow);
    DrawWidgetText(hdc, down_text, down_value, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX, value_color, shadow);

#if 0

    SetTextColor(hdc, RGB(240, 125, 172));
    DrawTextW(hdc, L"↑", 1, &up_arrow, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SetTextColor(hdc, RGB(255, 255, 255));
    DrawTextW(hdc, up_text.c_str(), static_cast<int>(up_text.length()), &up_value, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    SetTextColor(hdc, RGB(99, 214, 255));
    DrawTextW(hdc, L"↓", 1, &down_arrow, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SetTextColor(hdc, RGB(255, 255, 255));
    DrawTextW(hdc, down_text.c_str(), static_cast<int>(down_text.length()), &down_value, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

#endif

    if (TaskbarWidgetModes::ShowsSystem(widget_mode_)) {
        std::wstringstream cpu_ss;
        cpu_ss << L"CPU " << FormatCpuUsage(dash_snap);
        std::wstring cpu_text = cpu_ss.str();
        RECT cpu_rect{ 88, 0, rc.right - 2, row_h };
        DrawWidgetText(hdc, cpu_text, cpu_rect, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX, cpu_color, shadow);

        std::wstringstream mem_ss;
        mem_ss << L"MEM " << std::fixed << std::setprecision(0) << dash_snap.ram_usage_percent << L"%";
        std::wstring mem_text = mem_ss.str();
        RECT mem_rect{ 88, row_h, rc.right - 2, rc.bottom };
        DrawWidgetText(hdc, mem_text, mem_rect, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX, mem_color, shadow);
    }

    BitBlt(target_hdc, 0, 0, width, height, hdc, 0, 0, SRCCOPY);

    SelectObject(hdc, old_font);
    DeleteObject(font);
    SelectObject(hdc, old_bitmap);
    DeleteObject(bitmap);
    DeleteDC(hdc);
    ReleaseDC(hwnd, target_hdc);
}
#endif

void AppRenderer::ResetWidgetHost() {
    if (widget_compositor_) widget_compositor_->Reset();
    widget_compositor_.reset();
    if (widget_render_target_) { widget_render_target_->Release(); widget_render_target_ = nullptr; }
    widget_composition_failed_ = false;
    widget_gpu_retry_.Reset();
    widget_first_frame_.Reset();
    widget_paint_result_ = {};
    tm_set_widget_manual_layered_paint(0);
    tm_set_widget_layered_style(0);
}

void AppRenderer::InvalidateWidgetFrame() {
    if (widget_compositor_) widget_compositor_->InvalidateFrame();
    widget_paint_result_ = {};
}

void AppRenderer::RenderWidget(HWND hwnd, const DashboardSnapshot& dash_snap) {
    uint64_t now = GetTickCount64();
#ifdef WATCHMAN_RENDER_TESTING
    if (test_widget_time_) now = test_widget_time_;
#endif
    widget_paint_result_.submitted = false;
    const auto previous = widget_paint_result_;
    const auto finish = [this, previous, now](WatchmanWidgetRuntime::PaintResult result) {
        widget_paint_result_ = result;
        if (result.backend == WatchmanWidgetRuntime::Backend::Gdi)
            widget_first_frame_.GdiResult(now, result.success);
        if (result.backend == WatchmanWidgetRuntime::Backend::Gdi) widget_gpu_retry_.GdiFrame(result.success);
#ifdef WATCHMAN_RENDER_TESTING
        if (result.success && result.submitted) ++test_widget_submissions_;
#endif
        if (previous.success != result.success || previous.backend != result.backend || previous.error != result.error) {
            const char* event = !result.success ? "presentation-failed"
                : result.backend == WatchmanWidgetRuntime::Backend::Gdi ? "gdi-presented" : "composition-presented";
            WatchmanStartupDiagnostics::Record("graphics", event, result.error);
        }
    };
    const auto fail = [&](DWORD error) {
        finish(WatchmanWidgetRuntime::LayeredResult(false, error ? error : ERROR_GEN_FAILURE));
    };
    if (!IsWindow(hwnd)) { fail(ERROR_INVALID_WINDOW_HANDLE); return; }

    TaskbarWidgetFrame frame{};
    const auto taskbar_edge = reinterpret_cast<INT_PTR>(GetPropW(hwnd, L"Watchman.TaskbarEdge"));
    const auto taskbar_dpi = reinterpret_cast<UINT_PTR>(GetPropW(hwnd, L"Watchman.TaskbarDpi"));
    frame.taskbar_edge = taskbar_edge != 0 ? static_cast<int>(taskbar_edge) - 1 : 0;
    frame.vertical = TaskbarWidgetLayout::IsVertical(frame.taskbar_edge);
    frame.dpi = taskbar_dpi != 0 ? static_cast<unsigned>(taskbar_dpi) : 96;
    frame.mode = widget_mode_;
    frame.light_taskbar = ReadWindowsLightTaskbarTheme();
    frame.upload_text = WatchmanLiveReadings::NetworkReady(dash_snap)
        ? FormatTaskbarSpeed(dash_snap.upload_speed_bps / 8.0, use_bits_per_second_) : L"--";
    frame.download_text = WatchmanLiveReadings::NetworkReady(dash_snap)
        ? FormatTaskbarSpeed(dash_snap.download_speed_bps / 8.0, use_bits_per_second_) : L"--";

    frame.cpu_text = FormatCpuUsage(dash_snap);

    std::wstringstream memory_text;
    memory_text << std::fixed << std::setprecision(0) << dash_snap.ram_usage_percent << L"%";
    frame.memory_text = WatchmanLiveReadings::MemoryReady(dash_snap, GetTickCount64()) ? memory_text.str() : L"--";
    const auto palette = GetTaskbarDefaultColors(frame.light_taskbar);
    COLORREF* colors[] = { &frame.text_color, &frame.upload_color, &frame.download_color, &frame.cpu_color, &frame.memory_color };
    for (unsigned i = 0; i < TaskbarAppearance::color_count; ++i) {
        const auto value = taskbar_appearance_.colors[i];
        *colors[i] = value == TaskbarAppearance::automatic_color ? palette[i] : value;
    }
    frame.font = taskbar_appearance_.font;
#if defined(WATCHMAN_LICENSE_PREVIEW) || defined(WATCHMAN_LICENSE_ACTIVATION)
    frame.preview_paused = LicensePaused();
    if (frame.preview_paused) {
        frame.upload_text.clear();
        frame.download_text.clear();
        frame.cpu_text.clear();
        frame.memory_text.clear();
    }
#endif

    if (widget_composition_failed_ && widget_gpu_retry_.Due(now, widget_gpu_retry_allowed_)) {
        WatchmanStartupDiagnostics::Record("graphics", "composition-retry");
        widget_compositor_.reset();
        tm_set_widget_manual_layered_paint(0);
        tm_set_widget_layered_style(0);
        if (tm_apply_widget_styles(hwnd)) widget_composition_failed_ = false;
        else widget_gpu_retry_.Failed(now);
    }
    const bool first_frame_gdi = widget_first_frame_.PreferGdi(now, widget_gpu_retry_allowed_);
    if (!first_frame_gdi && !widget_composition_failed_) {
        // A successful fast first frame used a layered window. Return to the
        // compositor style only when the deferred GPU trial is actually due.
        tm_set_widget_manual_layered_paint(0);
        tm_set_widget_layered_style(0);
        if (!tm_apply_widget_styles(hwnd)) { fail(tm_get_widget_result().error); return; }
        if (!widget_compositor_) {
            widget_compositor_ = std::make_unique<TaskbarWidgetCompositor>();
        }
        const uint64_t submissions = widget_compositor_->SubmissionCount();
#ifdef WATCHMAN_RENDER_TESTING
        ++test_composition_attempts_;
        const bool composition_ok = !test_fail_composition_ && widget_compositor_->Render(hwnd, frame);
#else
        const bool composition_ok = widget_compositor_->Render(hwnd, frame);
#endif
        if (composition_ok) {
            widget_gpu_retry_.Reset();
            finish({true, WatchmanWidgetRuntime::Backend::Composition, 0,
                    widget_compositor_->SubmissionCount() != submissions});
            return;
        }
        HRESULT composition_error = widget_compositor_->LastError();
#ifdef WATCHMAN_RENDER_TESTING
        if (test_fail_composition_) composition_error = E_ACCESSDENIED;
#endif
        WatchmanStartupDiagnostics::Record("graphics", "composition-failed", static_cast<uint32_t>(composition_error));

        // DirectComposition is unavailable only on a small set of graphics paths.
        // Keep the old layered renderer as a functional fallback for those systems.
        widget_composition_failed_ = true;
        widget_gpu_retry_.Failed(now);
    }

    // A latched fallback is retried without reinitializing D3D every second.
    // Healthy fallback frames permit only a quiet, cooldown-controlled trial.
    // Failure restores GDI in this same paint; there is no per-tick GPU loop.
    tm_set_widget_layered_style(1);
    tm_set_widget_manual_layered_paint(1);
    if (!tm_apply_widget_styles(hwnd)) { fail(tm_get_widget_result().error); return; }
    RECT rc{};
    if (!GetClientRect(hwnd, &rc)) { fail(GetLastError()); return; }
    const UINT width = static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left));
    const UINT height = static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top));
    {
        HDC screen_dc = GetDC(nullptr);
        if (!screen_dc) { fail(GetLastError()); return; }

        HDC mem_dc = CreateCompatibleDC(screen_dc);
        if (!mem_dc) {
            const DWORD error = GetLastError();
            ReleaseDC(nullptr, screen_dc);
            fail(error);
            return;
        }

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = static_cast<LONG>(width);
        bmi.bmiHeader.biHeight = -static_cast<LONG>(height);
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* bits = nullptr;
        HBITMAP dib = CreateDIBSection(screen_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dib || !bits) {
            const DWORD error = GetLastError();
            if (dib) DeleteObject(dib);
            DeleteDC(mem_dc);
            ReleaseDC(nullptr, screen_dc);
            fail(error);
            return;
        }

        const bool light_taskbar = ReadWindowsLightTaskbarTheme();
        const size_t pixel_count = static_cast<size_t>(width) * static_cast<size_t>(height);
        DWORD* pixels = static_cast<DWORD*>(bits);
        const BYTE overlay_alpha = light_taskbar ? 3 : 13;
        const BYTE overlay_channel = light_taskbar ? overlay_alpha : 0;
        const DWORD overlay_pixel =
            static_cast<DWORD>(overlay_channel) |
            (static_cast<DWORD>(overlay_channel) << 8u) |
            (static_cast<DWORD>(overlay_channel) << 16u) |
            (static_cast<DWORD>(overlay_alpha) << 24u);
        std::fill_n(pixels, pixel_count, overlay_pixel);

        HDC mask_dc = CreateCompatibleDC(screen_dc);
        void* mask_bits = nullptr;
        HBITMAP mask_dib = mask_dc
            ? CreateDIBSection(screen_dc, &bmi, DIB_RGB_COLORS, &mask_bits, nullptr, 0)
            : nullptr;
        if (!mask_dc || !mask_dib || !mask_bits) {
            const DWORD error = GetLastError();
            if (mask_dib) DeleteObject(mask_dib);
            if (mask_dc) DeleteDC(mask_dc);
            DeleteObject(dib);
            DeleteDC(mem_dc);
            ReleaseDC(nullptr, screen_dc);
            fail(error);
            return;
        }

        HGDIOBJ old_bitmap = nullptr, old_mask_bitmap = nullptr, old_font = nullptr;
        HFONT font = nullptr;
        const auto selected = [](HGDIOBJ object) { return object && object != HGDI_ERROR; };
        const auto cleanup = [&] {
            if (selected(old_font)) SelectObject(mask_dc, old_font);
            // Delete the DCs before their objects even if restoring a selection
            // fails. Never leak a still-selected bitmap/font on an error path.
            if (selected(old_mask_bitmap)) SelectObject(mask_dc, old_mask_bitmap);
            if (selected(old_bitmap)) SelectObject(mem_dc, old_bitmap);
            DeleteDC(mask_dc);
            DeleteDC(mem_dc);
            if (font) DeleteObject(font);
            DeleteObject(mask_dib);
            DeleteObject(dib);
            ReleaseDC(nullptr, screen_dc);
        };
        SetLastError(0);
#ifdef WATCHMAN_RENDER_TESTING
        old_bitmap = test_selection_error_ ? (SetLastError(test_selection_error_), nullptr) :
#else
        old_bitmap =
#endif
            SelectObject(mem_dc, dib);
        if (!selected(old_bitmap)) {
            const DWORD error = GetLastError();
            cleanup(); fail(error); return;
        }
        SetLastError(0);
        old_mask_bitmap = SelectObject(mask_dc, mask_dib);
        if (!selected(old_mask_bitmap)) {
            const DWORD error = GetLastError();
            cleanup(); fail(error); return;
        }

        auto layout = TaskbarWidgetLayout::Get(static_cast<int>(width), static_cast<int>(height), frame.mode,
            frame.vertical, frame.dpi, frame.taskbar_edge, frame.font);
        const auto typography = TaskbarWidgetLayout::GetTypography(frame.font, layout.font_size, frame.dpi);
        font = CreateFontW(
            -static_cast<int>(std::round(typography.pixels)), 0, 0, 0, typography.weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, typography.gdi_family
        );
        if (!font) {
            const DWORD error = GetLastError();
            cleanup(); fail(error); return;
        }
        SetLastError(0);
        old_font = SelectObject(mask_dc, font);
        if (!selected(old_font)) {
            const DWORD error = GetLastError();
            cleanup(); fail(error); return;
        }

        const auto& up_text = frame.upload_text;
        const auto& down_text = frame.download_text;
        const RECT bounds{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};

        const COLORREF shadow = light_taskbar ? RGB(255, 255, 255) : RGB(0, 0, 0);
        const COLORREF value_color = frame.text_color;
        const COLORREF up_color = frame.upload_color;
        const COLORREF down_color = frame.download_color;
        const COLORREF cpu_color = frame.cpu_color;
        const COLORREF mem_color = frame.memory_color;

        const auto draw = [&](const std::wstring& text, const TaskbarWidgetLayout::Rect& area, COLORREF color, bool centered = false) {
            if (area.right <= area.left || area.bottom <= area.top) return;
            const RECT rect{area.left, area.top, area.right, area.bottom};
            DrawLayeredWidgetTextWithShadow(mask_dc, static_cast<DWORD*>(mask_bits), pixels, pixel_count, bounds,
                text, rect, (centered ? DT_CENTER : DT_LEFT) | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX, color, shadow);
        };
        const auto measure = [&](const std::wstring& text) {
            SIZE extent{};
            return GetTextExtentPoint32W(mask_dc, text.c_str(), static_cast<int>(text.size()), &extent)
                ? static_cast<int>(extent.cx) : INT_MAX;
        };
        const auto draw_rate = [&](const std::wstring& text, const wchar_t* arrow_text,
                                   const TaskbarWidgetLayout::Rect& arrow, const TaskbarWidgetLayout::Rect& value,
                                   const TaskbarWidgetLayout::Rect& unit, COLORREF color) {
            auto combined = value;
            if (!layout.split) combined.right = unit.right;
            const auto fitted = TaskbarWidgetLayout::FitRate(text, layout.split, combined.right - combined.left, measure);
            draw(arrow_text, arrow, color, frame.vertical);
            const UINT alignment = TaskbarWidgetLayout::NetworkAlignment(frame.vertical, frame.taskbar_edge)
                == TaskbarWidgetLayout::TextAlignment::Right ? DT_RIGHT : DT_LEFT;
            const auto draw_aligned = [&](const std::wstring& rate, const TaskbarWidgetLayout::Rect& area) {
                const RECT rect{area.left, area.top, area.right, area.bottom};
                DrawLayeredWidgetTextWithShadow(mask_dc, static_cast<DWORD*>(mask_bits), pixels, pixel_count, bounds,
                    rate, rect, alignment | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX, value_color, shadow);
            };
            draw_aligned(fitted.value, fitted.unit.empty() ? combined : value);
            if (!fitted.unit.empty()) draw_aligned(fitted.unit, unit);
        };
        if (frame.preview_paused) {
            draw(measure(L"Paused") <= static_cast<int>(width) ? L"Paused" : L"Off",
                {0,0,static_cast<int>(width),static_cast<int>(height)}, value_color, true);
        } else if (layout.show_network) {
            draw_rate(up_text, L"\u2191", layout.upload_arrow, layout.upload_value, layout.upload_unit, up_color);
            draw_rate(down_text, L"\u2193", layout.download_arrow, layout.download_value, layout.download_unit, down_color);
        }
        if (!frame.preview_paused && layout.show_system) {
            const auto draw_system = [&](const wchar_t* label, const std::wstring& value,
                                         TaskbarWidgetLayout::Rect label_area, const TaskbarWidgetLayout::Rect& value_area, COLORREF color) {
                if (frame.vertical && !layout.split) {
                    const auto row = TaskbarWidgetLayout::CenterSystemRow(label_area, value_area,
                        measure(label), measure(value));
                    draw(label, row.label, color);
                    draw(value, row.value, color);
                } else {
                    draw(label, label_area, color, frame.vertical);
                    draw(value, value_area, color, frame.vertical);
                }
            };
            draw_system(L"CPU", frame.cpu_text, layout.cpu_label, layout.cpu_value, cpu_color);
            draw_system(L"MEM", frame.memory_text, layout.memory_label, layout.memory_value, mem_color);
        }

        SIZE size{static_cast<LONG>(width), static_cast<LONG>(height)};
        POINT src{0, 0};
        BLENDFUNCTION blend{};
        blend.BlendOp = AC_SRC_OVER;
        blend.SourceConstantAlpha = 255;
        blend.AlphaFormat = AC_SRC_ALPHA;
        // The taskbar owns this child window's position. Updating only the
        // surface avoids a second position change that can hide or shake it.
        SetLastError(0);
#ifdef WATCHMAN_RENDER_TESTING
        const BOOL accepted = test_layered_error_ ? (SetLastError(test_layered_error_), FALSE) :
#else
        const BOOL accepted =
#endif
            UpdateLayeredWindow(hwnd, screen_dc, nullptr, &size, mem_dc, &src, 0, &blend, ULW_ALPHA);
        const DWORD presentation_error = accepted ? ERROR_SUCCESS : GetLastError();

        cleanup();
        finish(WatchmanWidgetRuntime::LayeredResult(accepted != FALSE,
            presentation_error ? presentation_error : ERROR_GEN_FAILURE));
        return;
    }

}

void AppRenderer::RenderFloatingMonitor(HWND hwnd, HDC hdc, const DashboardSnapshot& dash_snap) {
    if (!hwnd || !hdc) return;
    RECT bounds{};
    GetClientRect(hwnd, &bounds);
    const int width = bounds.right - bounds.left;
    const int height = bounds.bottom - bounds.top;
    if (width <= 0 || height <= 0) return;

    // One reusable row at higher resolution keeps small glyphs smooth without
    // supersampling the desktop, the panel or a second row of empty space.
    constexpr int scale = 4;
    const int stride = width * scale;
    const int mask_height = FloatingMonitorLayout::RowHeight(floating_monitor_font_size_) * scale;
    FloatingMonitorSurface surface(hdc, width, height);
    FloatingMonitorSurface mask(hdc, stride, mask_height);
    if (!surface.pixels || !mask.pixels) return;
    const size_t pixel_count = static_cast<size_t>(width) * static_cast<size_t>(height);
    // Keep transparent gaps draggable. Panel opacity never applies to the ink.
    const unsigned alpha = floating_monitor_transparent_background_ ? 1u :
        (255u * FloatingMonitorLayout::ClampOpacity(floating_monitor_opacity_) + 50u) / 100u;
    const COLORREF background = FloatingMonitorLayout::panel_background_color;
    const auto panel = [&](unsigned opacity) {
        return FloatingMonitorLayout::PremultipliedPixel(
            GetRValue(background), GetGValue(background), GetBValue(background), opacity);
    };
    std::fill_n(surface.pixels, pixel_count, panel(alpha));
    if (!floating_monitor_transparent_background_) {
        // Only the four corner squares need fractional edge coverage.
        const int radius = std::min({8, width / 2, height / 2});
        for (int y = 0; y < radius; ++y) for (int x = 0; x < radius; ++x) {
            const float dx = radius - x - 0.5f, dy = radius - y - 0.5f;
            const float coverage = std::clamp(radius + 0.5f - std::sqrt(dx * dx + dy * dy), 0.f, 1.f);
            const DWORD pixel = panel(static_cast<unsigned>(alpha * coverage + 0.5f));
            for (int row : {y, height - 1 - y}) {
                surface.pixels[row * width + x] = pixel;
                surface.pixels[row * width + width - 1 - x] = pixel;
            }
        }
    }

    const auto defaults = GetFloatingMonitorDefaultColors();
    const COLORREF primary = floating_monitor_text_color_ == CLR_INVALID ? defaults[0] : floating_monitor_text_color_;
    const COLORREF upload = floating_monitor_upload_color_ == CLR_INVALID ? defaults[1] : floating_monitor_upload_color_;
    const COLORREF download = floating_monitor_download_color_ == CLR_INVALID ? defaults[2] : floating_monitor_download_color_;
    // Grayscale antialiasing into a coverage mask, then tint once. No ClearType
    // color fringes, artificial stroke, or color-dependent contrast halo.
    HFONT font = CreateFontW(-scale * FloatingMonitorLayout::ClampFontSize(floating_monitor_font_size_), 0, 0, 0,
        FloatingMonitorText::Value(floating_monitor_text_weight_), FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
        FloatingMonitorText::GdiFamily(floating_monitor_text_weight_));
    if (!font) return;
    HGDIOBJ old_font = SelectObject(mask.dc, font);
    const auto layout = FloatingMonitorLayout::Get(width, height, floating_monitor_font_size_,
        floating_monitor_show_cpu_, floating_monitor_show_memory_);
    SetBkMode(mask.dc, TRANSPARENT);
    SetTextColor(mask.dc, RGB(255, 255, 255));
    const auto draw_text = [&](const std::wstring& text, const FloatingMonitorLayout::Rect& area, COLORREF color) {
        const int available = area.right - area.left - 2;
        const int rows = std::min(area.bottom - area.top, mask_height / scale);
        if (available <= 0 || rows <= 0 || text.empty()) return;

        // A glyph can start before its nominal origin (especially Segoe UI
        // Light's 8). Measure the actual ink on a padded row before fitting.
        SIZE extent{};
        const int length = static_cast<int>(text.size());
        if (!GetTextExtentPoint32W(mask.dc, text.c_str(), length, &extent)) return;
        constexpr int pad = 3 * scale;
        const int scan = std::min(stride, static_cast<int>(extent.cx) + 2 * pad);
        const RECT clear{0, 0, scan, rows * scale};
        FillRect(mask.dc, &clear, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        if (!TextOutW(mask.dc, pad, (rows * scale - extent.cy) / 2, text.c_str(), length)) return;
        GdiFlush();
        int left = scan, right = 0;
        for (int y = 0; y < rows * scale; ++y) {
            const auto* row = mask.pixels + y * stride;
            for (int x = 0; x < scan; ++x) {
                if (row[x] & 0xffu) {
                    left = std::min(left, x);
                    right = std::max(right, x + 1);
                }
            }
        }
        if (right <= left) return;
        // Preserve decimal digits and units. Only the widest rates need a
        // slight horizontal fit. Average every input column, including both ends.
        const int span = std::max(right - left, scale);
        const int columns = std::min(available, (span + scale - 1) / scale);
        const int source = std::min(scan - left, std::max(span, columns * scale));
        for (int x = 0; x < columns; ++x) {
            const int begin = left + x * source / columns;
            const int end = left + (x + 1) * source / columns;
            const int count = (end - begin) * scale;
            for (int y = 0; y < rows; ++y) {
                unsigned sum = 0;
                for (int dy = 0; dy < scale; ++dy) {
                    const auto* row = mask.pixels + (y * scale + dy) * stride;
                    for (int sx = begin; sx < end; ++sx) sum += row[sx] & 0xffu;
                }
                auto* dst = surface.pixels + (area.top + y) * width + area.left + 1 + x;
                const unsigned coverage = (sum + count / 2) / count;
                // Compensate for sRGB blending at partially covered edges.
                const auto ink = coverage + (coverage * (255u - coverage) + 255u) / 510u;
                BlendWidgetPixel(dst, color, static_cast<BYTE>(ink));
            }
        }
    };
    const auto draw_speed = [&](double bytes_per_second, const FloatingMonitorLayout::Rect& area) {
        draw_text(WatchmanLiveReadings::NetworkReady(dash_snap)
            ? FormatTaskbarSpeed(bytes_per_second, use_bits_per_second_) : L"--", area, primary);
    };
#if defined(WATCHMAN_LICENSE_PREVIEW) || defined(WATCHMAN_LICENSE_ACTIVATION)
    if (LicensePaused()) {
        draw_text(L"Paused", {4,layout.upload_value.top,width - 4,layout.upload_value.bottom}, primary);
        draw_text(L"License", {4,layout.download_value.top,width - 4,layout.download_value.bottom}, primary);
    } else
#endif
    {
        draw_text(L"UP", layout.upload_label, upload);
        draw_speed(dash_snap.upload_speed_bps / 8.0, layout.upload_value);
        draw_text(L"DN", layout.download_label, download);
        draw_speed(dash_snap.download_speed_bps / 8.0, layout.download_value);
        if (floating_monitor_show_cpu_) {
            const COLORREF cpu = floating_monitor_cpu_color_ == CLR_INVALID ? defaults[3] : floating_monitor_cpu_color_;
            draw_text(L"CPU", layout.cpu_label, cpu);
            draw_text(FormatCpuUsage(dash_snap), layout.cpu_value, primary);
        }
        if (floating_monitor_show_memory_) {
            const COLORREF memory = floating_monitor_memory_color_ == CLR_INVALID ? defaults[4] : floating_monitor_memory_color_;
            draw_text(L"MEM", layout.memory_label, memory);
            std::wostringstream text;
            text << std::fixed << std::setprecision(0) << dash_snap.ram_usage_percent << L"%";
            draw_text(WatchmanLiveReadings::MemoryReady(dash_snap, GetTickCount64()) ? text.str() : L"--",
                layout.memory_value, primary);
        }
    }
    SelectObject(mask.dc, old_font);
    DeleteObject(font);
#ifdef WATCHMAN_RENDER_TESTING
    // Owned native fixture inspects the actual premultiplied production pixels.
    // This copy and its accessors do not exist in the shipped executable.
    test_floating_pixels_.assign(surface.pixels, surface.pixels + pixel_count);
#endif

    SIZE size{ width, height };
    POINT origin{ 0, 0 };
    BLENDFUNCTION blend{};
    blend.BlendOp = AC_SRC_OVER;
    // Panel opacity is baked into its pixels; never fade the text with it.
    blend.SourceConstantAlpha = 255;
    blend.AlphaFormat = AC_SRC_ALPHA;
    SetLastError(0);
    const BOOL accepted = UpdateLayeredWindow(hwnd, nullptr, nullptr, &size, surface.dc, &origin, 0, &blend, ULW_ALPHA);
    const DWORD error = accepted ? ERROR_SUCCESS : GetLastError();
#ifdef WATCHMAN_RENDER_TESTING
    if (accepted) ++test_floating_submissions_;
#endif
    static DWORD previous_error = ERROR_SUCCESS;
    const DWORD result = accepted ? ERROR_SUCCESS : (error ? error : ERROR_GEN_FAILURE);
    if (result != previous_error) {
        WatchmanStartupDiagnostics::Record("floating-graphics", accepted ? "gdi-presented" : "presentation-failed", result);
        previous_error = result;
    }
}

std::wstring AppRenderer::FormatBytes(uint64_t bytes) {
    double kb = bytes / 1024.0;
    double mb = kb / 1024.0;
    double gb = mb / 1024.0;

    std::wstringstream ss;
    ss << std::fixed;
    
    if (gb >= 1.0) {
        ss << std::setprecision(2) << gb << L" GB";
    } else if (mb >= 1.0) {
        ss << std::setprecision(2) << mb << L" MB";
    } else if (kb >= 1.0) {
        ss << std::setprecision(1) << kb << L" KB";
    } else {
        ss << bytes << L" B";
    }
    return ss.str();
}

std::wstring AppRenderer::FormatAppTotalBytes(uint64_t bytes) {
    return AppTrafficPresentation::FormatTotalBytes(bytes);
}

void AppRenderer::DrawCard(D2D1_RECT_F rect, bool hover_highlight, CardSurface surface) {
    if (!render_target_) return;
    (void)hover_highlight;
    const float radius = UIStyle::CORNER_RADIUS_LARGE;
    const auto rounded = D2D1::RoundedRect(rect, radius, radius);
    ID2D1LinearGradientBrush* warm = surface == CardSurface::Session ? brush_session_card_
        : (surface == CardSurface::Snapshot ? brush_snapshot_card_ : nullptr);
    if (effective_theme_ == ThemeMode::Light && warm) {
        // CSS 135deg: project onto the diagonal, including non-square cards.
        const float half_projection = ((rect.right - rect.left) + (rect.bottom - rect.top)) * 0.25f;
        const auto center = D2D1::Point2F((rect.left + rect.right) * 0.5f, (rect.top + rect.bottom) * 0.5f);
        warm->SetStartPoint(D2D1::Point2F(center.x - half_projection, center.y - half_projection));
        warm->SetEndPoint(D2D1::Point2F(center.x + half_projection, center.y + half_projection));
        render_target_->FillRoundedRectangle(rounded, warm);
    } else {
        render_target_->FillRoundedRectangle(rounded, brush_card_bg_);
    }
    render_target_->DrawRoundedRectangle(rounded, brush_card_border_, 1.0f);
}

void AppRenderer::SetWidgetMode(TaskbarWidgetMode mode) {
    widget_mode_ = TaskbarWidgetModes::Normalize(static_cast<int>(mode));
    if (settings_open_) {
        preferences_draft_.widget_mode = widget_mode_;
    }
}

void AppRenderer::LoadSettings() {
#ifdef WATCHMAN_LICENSE_ACTIVATION
    license_.Load();
    license_.Tick(std::time(nullptr));
#elif defined(WATCHMAN_LICENSE_PREVIEW)
    LoadLicenseDemo();
#endif
    {
        Watchman::ScopedHKey updates;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, WatchmanUpdates::preference_path, 0, KEY_QUERY_VALUE, updates.Put()) == ERROR_SUCCESS)
            update_notice_.Load(WatchmanUpdates::ReadMarker(updates.Get(), WatchmanUpdates::notified_value),
                WatchmanUpdates::ReadMarker(updates.Get(), WatchmanUpdates::dismissed_value));
    }
    HKEY hKey;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Watchman", 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        DWORD dwType = REG_DWORD;
        DWORD dwSize = sizeof(DWORD);
        DWORD val = 0;

        if (RegQueryValueExW(hKey, L"Autostart", nullptr, &dwType, reinterpret_cast<BYTE*>(&val), &dwSize) == ERROR_SUCCESS) {
            autostart_enabled_ = (val != 0);
        }
        if (RegQueryValueExW(hKey, L"Alerts", nullptr, &dwType, reinterpret_cast<BYTE*>(&val), &dwSize) == ERROR_SUCCESS) {
            alerts_enabled_ = (val != 0);
        }
        if (RegQueryValueExW(hKey, L"Widget", nullptr, &dwType, reinterpret_cast<BYTE*>(&val), &dwSize) == ERROR_SUCCESS) {
            widget_enabled_ = (val != 0);
        }

        const auto read_dword = [hKey](const wchar_t* name, DWORD& output) {
            DWORD type = REG_DWORD;
            DWORD value = 0;
            DWORD size = sizeof(value);
            if (RegQueryValueExW(hKey, name, nullptr, &type, reinterpret_cast<BYTE*>(&value), &size) != ERROR_SUCCESS ||
                type != REG_DWORD || size != sizeof(value)) return false;
            output = value;
            return true;
        };
        welcome_tour_.LoadSeenVersion(WatchmanWelcome::ReadSeenVersion(hKey));
        widget_mode_ = TaskbarWidgetMode::All;
        if (read_dword(L"WidgetMode", val)) {
            if (val <= static_cast<DWORD>(TaskbarWidgetMode::System)) {
                widget_mode_ = TaskbarWidgetModes::Normalize(static_cast<int>(val));
            }
        } else if (RegQueryValueExW(hKey, L"WidgetMode", nullptr, nullptr, nullptr, nullptr) == ERROR_FILE_NOT_FOUND &&
                   read_dword(L"WidgetNetworkOnly", val)) {
            widget_mode_ = TaskbarWidgetModes::FromLegacyNetworkOnly(val != 0);
        }
        if (read_dword(L"UnitModeBits", val)) use_bits_per_second_ = val != 0;
        if (read_dword(L"HideHardwareGauges", val)) hide_hardware_gauges_ = val != 0;
        if (read_dword(L"FloatingMonitor", val)) floating_monitor_enabled_ = val != 0;
        // Reuse the original independent visibility keys, preserving explicit
        // choices on upgrade. Missing keys use the new CPU+memory defaults.
        if (read_dword(L"FloatingMonitorCpu", val)) floating_monitor_show_cpu_ = val != 0;
        if (read_dword(L"FloatingMonitorMemory", val)) floating_monitor_show_memory_ = val != 0;
        if (read_dword(L"FloatingMonitorTopmost", val)) floating_monitor_always_on_top_ = val != 0;
        if (read_dword(L"FloatingMonitorLocked", val)) floating_monitor_lock_position_ = val != 0;
        if (read_dword(L"FloatingMonitorClickThrough", val)) floating_monitor_click_through_ = val != 0;
        if (read_dword(L"FloatingMonitorTransparentBackground", val)) floating_monitor_transparent_background_ = val != 0;
        if (read_dword(L"FloatingMonitorOpacity", val)) floating_monitor_opacity_ = FloatingMonitorLayout::ClampOpacity(static_cast<int>(val));
        if (read_dword(L"FloatingMonitorX", val)) floating_monitor_x_ = static_cast<int>(static_cast<int32_t>(val));
        if (read_dword(L"FloatingMonitorY", val)) floating_monitor_y_ = static_cast<int>(static_cast<int32_t>(val));
        // New names avoid reviving unrelated legacy overrides.
        if (read_dword(L"TaskbarAppearanceFont", val)) taskbar_appearance_.font = TaskbarAppearance::ReadFont(static_cast<int>(val));
        const wchar_t* taskbar_color_keys[] = { L"TaskbarAppearanceValue", L"TaskbarAppearanceUpload", L"TaskbarAppearanceDownload", L"TaskbarAppearanceCpu", L"TaskbarAppearanceMemory" };
        for (unsigned i = 0; i < TaskbarAppearance::color_count; ++i)
            if (read_dword(taskbar_color_keys[i], val)) taskbar_appearance_.colors[i] = TaskbarAppearance::ReadColor(val);
        if (read_dword(L"FloatingTextColor", val)) floating_monitor_text_color_ = static_cast<COLORREF>(val);
        if (read_dword(L"FloatingUploadColor", val)) floating_monitor_upload_color_ = static_cast<COLORREF>(val);
        if (read_dword(L"FloatingDownloadColor", val)) floating_monitor_download_color_ = static_cast<COLORREF>(val);
        if (read_dword(L"FloatingCpuColor", val)) floating_monitor_cpu_color_ = static_cast<COLORREF>(val);
        if (read_dword(L"FloatingMemoryColor", val)) floating_monitor_memory_color_ = static_cast<COLORREF>(val);

        // Ignore old family overrides. Missing weight keys intentionally get the
        // new Light default, without discarding saved size, colors, or behavior.
        if (read_dword(L"FloatingMonitorFontSize", val)) floating_monitor_font_size_ = FloatingMonitorLayout::ClampFontSize(static_cast<int>(val));
        if (read_dword(L"FloatingMonitorTextWeight", val)) floating_monitor_text_weight_ = FloatingMonitorText::FromSaved(static_cast<int>(val));
        DWORD display_type = REG_SZ;
        DWORD display_size = 0;
        if (RegQueryValueExW(hKey, L"FloatingMonitorDisplay", nullptr, &display_type, nullptr, &display_size) == ERROR_SUCCESS &&
            display_type == REG_SZ && display_size >= sizeof(wchar_t)) {
            std::vector<wchar_t> display_device((display_size / sizeof(wchar_t)) + 1, L'\0');
            if (RegQueryValueExW(
                    hKey,
                    L"FloatingMonitorDisplay",
                    nullptr,
                    &display_type,
                    reinterpret_cast<BYTE*>(display_device.data()),
                    &display_size
                ) == ERROR_SUCCESS) {
                floating_monitor_display_device_ = display_device.data();
            }
        }
        if (read_dword(L"WarningTrafficEnabled", val)) traffic_warning_enabled_ = val != 0;
        if (read_dword(L"WarningTrafficThreshold", val)) traffic_warning_threshold_ = static_cast<int>(val);
        if (read_dword(L"WarningTrafficGB", val)) traffic_warning_gigabytes_ = val != 0;
        if (read_dword(L"WarningMemoryEnabled", val)) memory_warning_enabled_ = val != 0;
        if (read_dword(L"WarningMemoryThreshold", val)) memory_warning_threshold_ = std::clamp(static_cast<int>(val), 0, 100);
        if (read_dword(L"WarningCpuTempEnabled", val)) cpu_temp_warning_enabled_ = val != 0;
        if (read_dword(L"WarningCpuTempThreshold", val)) cpu_temp_warning_threshold_ = static_cast<int>(std::clamp<DWORD>(val, 1, 150));
        if (read_dword(L"WarningGpuTempEnabled", val)) gpu_temp_warning_enabled_ = val != 0;
        if (read_dword(L"WarningGpuTempThreshold", val)) gpu_temp_warning_threshold_ = static_cast<int>(std::clamp<DWORD>(val, 1, 150));
        if (read_dword(L"WarningDiskTempEnabled", val)) disk_temp_warning_enabled_ = val != 0;
        if (read_dword(L"WarningDiskTempThreshold", val)) disk_temp_warning_threshold_ = static_cast<int>(std::clamp<DWORD>(val, 1, 150));
        if (read_dword(L"WarningMainboardTempEnabled", val)) mainboard_temp_warning_enabled_ = val != 0;
        if (read_dword(L"WarningMainboardTempThreshold", val)) mainboard_temp_warning_threshold_ = static_cast<int>(std::clamp<DWORD>(val, 1, 150));
        DWORD adapter_type = REG_SZ;
        DWORD adapter_size = 0;
        if (RegQueryValueExW(hKey, L"NetworkAdapterId", nullptr, &adapter_type, nullptr, &adapter_size) == ERROR_SUCCESS &&
            adapter_type == REG_SZ && adapter_size >= sizeof(wchar_t)) {
            std::vector<wchar_t> adapter_id((adapter_size / sizeof(wchar_t)) + 1, L'\0');
            if (RegQueryValueExW(
                    hKey,
                    L"NetworkAdapterId",
                    nullptr,
                    &adapter_type,
                    reinterpret_cast<BYTE*>(adapter_id.data()),
                    &adapter_size
                ) == ERROR_SUCCESS) {
                network_adapter_id_ = adapter_id.data();
            }
        }
        wchar_t gpu_id[1024]{};
        DWORD gpu_size = sizeof(gpu_id), gpu_type = 0;
        if (RegQueryValueExW(hKey, L"MonitoredGpuId", nullptr, &gpu_type,
                reinterpret_cast<BYTE*>(gpu_id), &gpu_size) == ERROR_SUCCESS &&
            gpu_type == REG_SZ && gpu_size >= sizeof(wchar_t) && gpu_size % sizeof(wchar_t) == 0 &&
            gpu_id[gpu_size / sizeof(wchar_t) - 1] == 0) monitored_gpu_id_ = gpu_id;
        if (read_dword(L"Theme", val)) {
            current_theme_ = UIStyle::NormalizeTheme(static_cast<int>(val));
            effective_theme_ = UIStyle::ResolveTheme(current_theme_, ReadWindowsLightTaskbarTheme());
            palette_ = UIStyle::GetPalette(effective_theme_);
        }
        ULONGLONG data_limit = 0;
        DWORD limit_type = REG_QWORD;
        DWORD limit_size = sizeof(data_limit);
        if (RegQueryValueExW(
                hKey,
                L"DataLimitBytes",
                nullptr,
                &limit_type,
                reinterpret_cast<BYTE*>(&data_limit),
                &limit_size
            ) == ERROR_SUCCESS && limit_type == REG_QWORD) {
            data_limit_bytes_ = data_limit;
        }
        RegCloseKey(hKey);
    }
    saved_preferences_ = SavedPreferences{CapturePreferences(), floating_monitor_x_, floating_monitor_y_};
}

bool AppRenderer::SaveSettings() {
    const SavedPreferences current{CapturePreferences(), floating_monitor_x_, floating_monitor_y_};
    if (saved_preferences_ && saved_preferences_->values == current.values &&
        saved_preferences_->x == current.x && saved_preferences_->y == current.y) return true;
#ifdef WATCHMAN_STARTUP_RECOVERY_TESTING
    // Owned fake-display/window tests must never modify the real user's HKCU.
    // Normal-EXE desktop smoke separately validates actual settings persistence.
    if (test_fail_settings_write_) {
        test_fail_settings_write_ = false;
        saved_preferences_.reset();
        return false;
    }
    saved_preferences_ = current;
    ++test_settings_writes_;
    return true;
#endif
    HKEY hKey;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Watchman", 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &hKey, nullptr) == ERROR_SUCCESS) {
        bool saved = true;
        const auto write_value = [&](const wchar_t* name, DWORD type, const BYTE* bytes, DWORD size) {
            const LONG result = RegSetValueExW(hKey, name, 0, type, bytes, size);
            saved = saved && result == ERROR_SUCCESS;
            return result;
        };
        DWORD val = autostart_enabled_ ? 1 : 0;
        write_value(L"Autostart", REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(DWORD));
        val = alerts_enabled_ ? 1 : 0;
        write_value(L"Alerts", REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(DWORD));
        val = widget_enabled_ ? 1 : 0;
        write_value(L"Widget", REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(DWORD));
        val = static_cast<DWORD>(widget_mode_);
        write_value(L"WidgetMode", REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(DWORD));
        val = IsWidgetNetworkOnly() ? 1 : 0;
        write_value(L"WidgetNetworkOnly", REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(DWORD));
        const auto write_dword = [&](const wchar_t* name, DWORD value) {
            write_value(name, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
        };
        write_dword(L"TaskbarAppearanceFont", static_cast<DWORD>(taskbar_appearance_.font));
        const wchar_t* taskbar_color_keys[] = { L"TaskbarAppearanceValue", L"TaskbarAppearanceUpload", L"TaskbarAppearanceDownload", L"TaskbarAppearanceCpu", L"TaskbarAppearanceMemory" };
        for (unsigned i = 0; i < TaskbarAppearance::color_count; ++i)
            write_dword(taskbar_color_keys[i], taskbar_appearance_.colors[i]);
        write_dword(L"UnitModeBits", use_bits_per_second_ ? 1 : 0);
        write_dword(L"HideHardwareGauges", hide_hardware_gauges_ ? 1 : 0);
        write_dword(L"FloatingMonitor", floating_monitor_enabled_ ? 1 : 0);
        write_dword(L"FloatingMonitorCpu", floating_monitor_show_cpu_ ? 1 : 0);
        write_dword(L"FloatingMonitorMemory", floating_monitor_show_memory_ ? 1 : 0);
        write_dword(L"FloatingMonitorTopmost", floating_monitor_always_on_top_ ? 1 : 0);
        write_dword(L"FloatingMonitorLocked", floating_monitor_lock_position_ ? 1 : 0);
        write_dword(L"FloatingMonitorClickThrough", floating_monitor_click_through_ ? 1 : 0);
        write_dword(L"FloatingMonitorTransparentBackground", floating_monitor_transparent_background_ ? 1 : 0);
        write_dword(L"FloatingMonitorOpacity", static_cast<DWORD>(FloatingMonitorLayout::ClampOpacity(floating_monitor_opacity_)));
        const DWORD display_device_size = static_cast<DWORD>((floating_monitor_display_device_.size() + 1) * sizeof(wchar_t));
        write_value(L"FloatingMonitorDisplay", REG_SZ,
            reinterpret_cast<const BYTE*>(floating_monitor_display_device_.c_str()),
            display_device_size
        );
        write_dword(L"FloatingMonitorX", static_cast<DWORD>(floating_monitor_x_));
        write_dword(L"FloatingMonitorY", static_cast<DWORD>(floating_monitor_y_));

        write_dword(L"FloatingTextColor", static_cast<DWORD>(floating_monitor_text_color_));
        write_dword(L"FloatingUploadColor", static_cast<DWORD>(floating_monitor_upload_color_));
        write_dword(L"FloatingDownloadColor", static_cast<DWORD>(floating_monitor_download_color_));
        write_dword(L"FloatingCpuColor", static_cast<DWORD>(floating_monitor_cpu_color_));
        write_dword(L"FloatingMemoryColor", static_cast<DWORD>(floating_monitor_memory_color_));

        write_dword(L"FloatingMonitorFontSize", static_cast<DWORD>(FloatingMonitorLayout::ClampFontSize(floating_monitor_font_size_)));
        write_dword(L"FloatingMonitorTextWeight", static_cast<DWORD>(FloatingMonitorText::Value(floating_monitor_text_weight_)));
        write_dword(L"WarningTrafficEnabled", traffic_warning_enabled_ ? 1 : 0);
        write_dword(L"WarningTrafficThreshold", static_cast<DWORD>(std::max(0, traffic_warning_threshold_)));
        write_dword(L"WarningTrafficGB", traffic_warning_gigabytes_ ? 1 : 0);
        write_dword(L"WarningMemoryEnabled", memory_warning_enabled_ ? 1 : 0);
        write_dword(L"WarningMemoryThreshold", static_cast<DWORD>(std::clamp(memory_warning_threshold_, 0, 100)));
        write_dword(L"WarningCpuTempEnabled", cpu_temp_warning_enabled_ ? 1 : 0);
        write_dword(L"WarningCpuTempThreshold", static_cast<DWORD>(std::max(0, cpu_temp_warning_threshold_)));
        write_dword(L"WarningGpuTempEnabled", gpu_temp_warning_enabled_ ? 1 : 0);
        write_dword(L"WarningGpuTempThreshold", static_cast<DWORD>(std::max(0, gpu_temp_warning_threshold_)));
        write_dword(L"WarningDiskTempEnabled", disk_temp_warning_enabled_ ? 1 : 0);
        write_dword(L"WarningDiskTempThreshold", static_cast<DWORD>(std::max(0, disk_temp_warning_threshold_)));
        write_dword(L"WarningMainboardTempEnabled", mainboard_temp_warning_enabled_ ? 1 : 0);
        write_dword(L"WarningMainboardTempThreshold", static_cast<DWORD>(std::max(0, mainboard_temp_warning_threshold_)));
        write_value(L"MonitoredGpuId", REG_SZ, reinterpret_cast<const BYTE*>(monitored_gpu_id_.c_str()),
            static_cast<DWORD>((monitored_gpu_id_.size() + 1) * sizeof(wchar_t)));
        const DWORD adapter_id_size = static_cast<DWORD>((network_adapter_id_.size() + 1) * sizeof(wchar_t));
        write_value(L"NetworkAdapterId", REG_SZ,
            reinterpret_cast<const BYTE*>(network_adapter_id_.c_str()),
            adapter_id_size
        );
        val = static_cast<DWORD>(current_theme_);
        write_value(L"Theme", REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(DWORD));
        const ULONGLONG data_limit = data_limit_bytes_;
        write_value(L"DataLimitBytes", REG_QWORD,
            reinterpret_cast<const BYTE*>(&data_limit),
            sizeof(data_limit)
        );
        RegCloseKey(hKey);
        if (saved) {
            saved_preferences_ = current;
            return true;
        }
        // A failed batch may have changed some values, so the last successful
        // snapshot can no longer be used to skip a retry.
        saved_preferences_.reset();
    }
    return false;
}

#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <dbt.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include "app_traffic_presentation.h"
#include <sddl.h>
#include <algorithm>
#include <atomic>
#include <functional>
#include <future>
#include <thread>
#include <iterator>
#include <memory>
#include <type_traits>
#include <stdexcept>
#include <utility>
#include <vector>
#include "renderer.h"
#include "bundled_fonts.h"
#include "floating_monitor_layout.h"
#include "metrics.h"
#include "app_tracker.h"
#include "ping_tester.h"
#include "storage.h"
#include "ui_style.h"
#include "speed_tester.h"
#include "taskbar_embed.h"
#include "taskbar_widget_layout.h"
#include "resource.h"
#include "runtime_policy.h"
#include "window_lifecycle.h"
#include "startup_diagnostics.h"
#include "startup_registration.h"
#ifdef WATCHMAN_INSTALLED
#include "legacy_migration.h"
#endif
#include "tray_registration.h"
#include "update_checker.h"
#include "update_notification.h"


// Window message handler declarations
LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
LRESULT CALLBACK WidgetWndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
LRESULT CALLBACK FloatingMonitorWndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
void UpdateWidgetState(bool force_reembed = false);
void UpdateFloatingMonitorState(bool reset_position = false);
bool AddTrayIcon(HWND hwnd);
void RemoveTrayIcon(HWND hwnd);
void ShowTrayMenu(HWND hwnd);
void ShowFloatingMonitorContextMenu(HWND owner_hwnd, POINT position);
void ShowNetworkAdapterPicker(HWND owner_hwnd);
void ShowFloatingMonitorDisplayPicker(HWND owner_hwnd);
void ShowToolsExportPicker(HWND owner_hwnd, ToolsExportPicker request);

#include "engine.h"

// Global App instances
AppRenderer* g_renderer = nullptr;
WatchmanEngine* g_engine = nullptr;

HWND g_main_hwnd = nullptr;
HWND g_widget_hwnd = nullptr;
HWND g_floating_monitor_hwnd = nullptr;

// The dashboard and embedded widget are painted by the same UI thread but at
// different moments. Publish one engine sample per second so both surfaces
// display the same network, CPU, and memory values for that interval.
DashboardSnapshot g_display_dashboard_snapshot{};
bool g_has_display_dashboard_snapshot = false;
uint64_t g_dashboard_hidden_at_sample = 0;
bool g_awaiting_hidden_widget_frame = false;
#ifdef WATCHMAN_STARTUP_RECOVERY_TESTING
std::atomic<bool> g_tray_ready_for_test{true};
std::atomic<HANDLE> g_tray_entered_for_test{nullptr}, g_tray_release_for_test{nullptr};
void WatchmanTrayReadyForTest(bool ready) { g_tray_ready_for_test = ready; }
void WatchmanBlockTrayForTest(HANDLE entered, HANDLE release) {
    g_tray_entered_for_test = entered;
    g_tray_release_for_test = release;
}
#endif

constexpr UINT WM_WATCHMAN_WIDGET_MENU = WM_APP + 10;
constexpr UINT WM_WATCHMAN_WIDGET_DATA = WM_APP + 11;
constexpr UINT WM_WATCHMAN_TRAY = WM_APP + 12;
constexpr UINT WM_WATCHMAN_ACTIVATE = WM_APP + 13;
constexpr UINT WM_WATCHMAN_RECOVER_WIDGET = WM_APP + 15;
constexpr UINT WM_WATCHMAN_DISPLAY_RECOVERY = WM_APP + 16;
constexpr UINT WM_WATCHMAN_PAINT_WIDGET = WM_APP + 17;
static_assert(WM_WATCHMAN_DISPLAY_RECOVERY != WatchmanWindowLifecycle::ExitMessage &&
    WM_WATCHMAN_DISPLAY_RECOVERY != WM_WATCHMAN_RECOVER_WIDGET, "Recovery messages must remain distinct");
static_assert(WM_WATCHMAN_RECOVER_WIDGET != WatchmanWindowLifecycle::ExitMessage,
    "Recovering a widget must never request application Exit");
constexpr UINT TRAY_ICON_ID = 1;
const UINT WM_TASKBAR_CREATED = RegisterWindowMessageW(L"TaskbarCreated");

namespace {

HMONITOR GetSelectedFloatingMonitorDisplay();

using WatchmanWidgetRuntime::Status;
using WatchmanWidgetRuntime::Result;
Result g_widget_result{};
bool g_shutting_down = false;
bool g_widget_cleanup_pending = false;
bool g_widget_binding_reset_pending = true;
WatchmanWidgetRuntime::RetrySchedule g_widget_retry;
WatchmanWidgetRuntime::DisplayRecovery g_display_recovery;
WatchmanTray::RetrySchedule g_tray_retry;
std::unique_ptr<WatchmanTray::Worker> g_tray_worker;
std::optional<bool> g_tray_last_logged;

void CompleteTrayRegistration(WatchmanTray::Result result, uint64_t now) {
    if (!g_tray_retry.Complete(result, now)) return;
    if (!g_tray_last_logged || *g_tray_last_logged != result.ready) {
        WatchmanStartupDiagnostics::Record("shell", result.ready ? "tray-ready" : "tray-unavailable");
        g_tray_last_logged = result.ready;
    }
}

void TickTrayRegistration(HWND hwnd, uint64_t now) {
    if (g_shutting_down) return;
    WatchmanTray::Result result;
    if (g_tray_worker && g_tray_worker->Take(result)) CompleteTrayRegistration(result, now);
    if (const auto generation = g_tray_retry.Begin(now)) {
        try {
            if (!g_tray_worker) g_tray_worker = std::make_unique<WatchmanTray::Worker>([hwnd] { return AddTrayIcon(hwnd); });
            if (g_tray_worker->Request(generation)) return;
        } catch (...) { /* Thread allocation failures use the same bounded retry. */ }
        CompleteTrayRegistration({generation, false}, now);
    }
}
WatchmanStartup::Worker g_startup_registration_worker(WatchmanStartup::ApplyForCurrentUser);
WatchmanStartup::Result g_startup_registration_result{};
uint64_t g_startup_registration_sequence = 0;
bool g_startup_registration_pending = false;
DWORD g_startup_registration_error = ERROR_SUCCESS;
WatchmanUpdates::Worker g_update_worker(WatchmanUpdates::CheckOfficialRelease);
WatchmanUpdates::Schedule g_update_schedule;
bool g_update_manual_pending = false;
bool g_update_balloon_active = false;
uint64_t g_update_notification_retry = 0;

void RequestUpdateCheck(bool manual) {
#ifndef WATCHMAN_STARTUP_RECOVERY_TESTING
    if (!g_renderer || g_shutting_down) return;
    const auto now = GetTickCount64();
    if (!g_update_schedule.Begin(now, manual)) {
        if (manual) g_renderer->SetUpdateActionStatus(L"Please wait a minute before checking again.");
        return;
    }
    try {
        if (!g_update_worker.Request()) throw std::runtime_error("Update worker unavailable");
        g_update_manual_pending = manual;
        g_renderer->SetUpdateResult({WatchmanUpdates::Status::Checking, {}, 0});
        WatchmanStartupDiagnostics::Record("updates", "check-started");
    } catch (...) {
        g_update_schedule.Complete(now, false);
        g_renderer->SetUpdateResult({WatchmanUpdates::Status::Unavailable, {}, ERROR_NOT_ENOUGH_MEMORY});
    }
#else
    (void)manual; // Owned-window tests must never perform a public HTTP check.
#endif
}

void TickUpdates(HWND hwnd) {
#ifndef WATCHMAN_STARTUP_RECOVERY_TESTING
    if (!g_renderer || g_shutting_down) return;
    const auto now = GetTickCount64();
    const bool interactive = IsWindowVisible(hwnd) && !IsIconic(hwnd) && GetForegroundWindow() == hwnd;
    WatchmanUpdates::Result result;
    if (g_update_worker.Take(result)) {
        g_update_schedule.Complete(now, result.status != WatchmanUpdates::Status::Unavailable);
        g_renderer->SetUpdateResult(result);
        WatchmanStartupDiagnostics::Record("updates", result.status == WatchmanUpdates::Status::Available ? "available" :
            result.status == WatchmanUpdates::Status::Unavailable ? "check-failed" : "checked", result.error);
        if (g_update_manual_pending && result.status == WatchmanUpdates::Status::Available)
            g_renderer->OfferUpdatePrompt(interactive, true);
        g_update_manual_pending = false;
    }
    const auto& notice = g_renderer->Updates();
    if (g_tray_retry.Ready() && g_renderer->IsAlertsEnabled() && notice.ShouldNotify() && now >= g_update_notification_retry && WatchmanVersion::Current()) {
        if (WatchmanUpdates::SendNotification(hwnd, TRAY_ICON_ID, *notice.Available(), *WatchmanVersion::Current())) {
            g_renderer->MarkUpdateNotified();
            g_update_balloon_active = true;
            WatchmanStartupDiagnostics::Record("updates", "notification-accepted");
        } else g_update_notification_retry = now + 60000;
    }
    // No foreground/focus request here. A quiet launch can notify, but cannot
    // pop up the dashboard or mark its unseen update prompt dismissed.
    g_renderer->OfferUpdatePrompt(interactive);
    if (g_update_schedule.Due(now)) RequestUpdateCheck(false);
#else
    (void)hwnd;
#endif
}


std::wstring StartupRegistrationDescription() {
    if (g_startup_registration_pending) return L"Startup: applying the saved preference in the background.";
    const auto& result = g_startup_registration_result;
    if (!g_startup_registration_sequence && !g_startup_registration_error) return L"Startup: not checked yet.";
    switch (result.status) {
    case WatchmanStartup::Status::TaskReady:
        return L"Startup: current-user Task Scheduler sign-in task, normal privileges, no added trigger delay. "
               L"The task is listed as Watchman Sign-in followed by your user SID. Windows still controls dispatch; "
               L"a registered task does not prove when the widget becomes visible.";
    case WatchmanStartup::Status::Disabled:
        return L"Startup: off. Watchman's sign-in task and previous Run entry are absent.";
    case WatchmanStartup::Status::ExternallyDisabled:
        return result.operation == WatchmanStartup::Operation::ReadLegacy
            ? L"Startup: the previous Run item is disabled in Windows, or its approval record is unrecognized. "
              L"It was not replaced by an enabled task. To enable startup deliberately, save Off then On in General."
            : L"Startup: disabled in Task Scheduler. Watchman did not re-enable it. "
              L"To enable startup deliberately, save Off then On in General.";
    default: {
        wchar_t error[32]{};
        swprintf_s(error, L"0x%08lX", static_cast<unsigned long>(g_startup_registration_error));
        std::wstring text = L"Startup: could not ";
        text += WatchmanStartup::OperationDescription(result.operation);
        text += L" (error " + std::wstring(error) + L"). The saved preference has not been fully applied. ";
        text += result.requested_enabled
            ? L"The previous Run command is kept until a task has been registered and verified."
            : L"Windows may still launch Watchman until the remaining startup registration can be removed.";
        if (result.rollback_error) text += L" Restoring the previous task also failed (error " +
            std::to_wstring(result.rollback_error) + L"); check Task Scheduler and Monitoring status before sign-out.";
        return text;
    }
    }
}

void RequestStartupRegistration(bool enabled, bool explicit_change) {
    try {
        g_startup_registration_sequence = g_startup_registration_worker.Submit(enabled, explicit_change);
        g_startup_registration_pending = g_startup_registration_sequence != 0;
        if (!g_startup_registration_pending) throw std::runtime_error("Startup worker has stopped");
        g_startup_registration_error = ERROR_SUCCESS;
    } catch (...) {
        g_startup_registration_sequence = 0;
        g_startup_registration_pending = false;
        g_startup_registration_error = static_cast<DWORD>(E_FAIL);
        g_startup_registration_result = {};
        g_startup_registration_result.requested_enabled = enabled;
        g_startup_registration_result.error = g_startup_registration_error;
        WatchmanStartupDiagnostics::Record("startup", "registration-failed", g_startup_registration_error);
    }
}

void PollStartupRegistration(HWND hwnd) {
    WatchmanStartup::Result result;
    if (!g_startup_registration_worker.TakeResult(result) || result.sequence != g_startup_registration_sequence) return;
    g_startup_registration_result = result;
    g_startup_registration_error = result.error;
    g_startup_registration_pending = false;
    if (result.changed) WatchmanStartupDiagnostics::Record("startup", "registration-changed");
    WatchmanStartupDiagnostics::Record("startup", WatchmanStartup::EventName(result.status), result.error);
    if (result.rollback_error) WatchmanStartupDiagnostics::Record("startup", "rollback-failed", result.rollback_error);
    if (IsWindow(hwnd)) InvalidateRect(hwnd, nullptr, FALSE);
    if (result.error && result.explicit_change && !g_shutting_down) {
        // This is a response to a user's saved change, never a sign-in popup.
        // Keep the requested preference for a later retry instead of claiming
        // an atomic rollback after a partially successful disable operation.
        MessageBoxW(hwnd, StartupRegistrationDescription().c_str(), L"Watchman startup", MB_OK | MB_ICONWARNING);
    }
}

// SetParent attaches the child thread's input queue to Explorer. Keeping
// the dashboard off that queue lets a second taskbar click minimize it.
// Only this small HWND and its message pump run here. Rendering, layout,
// monitoring and recovery all stay on the dashboard thread.
std::thread widget_thread;
DWORD widget_thread_id = 0;

bool IsWidgetHost(HWND hwnd) {
    DWORD process = 0;
    const DWORD thread = GetWindowThreadProcessId(hwnd, &process);
    wchar_t name[64]{};
    return IsWindow(hwnd) && process == GetCurrentProcessId() && thread == widget_thread_id &&
        GetClassNameW(hwnd, name, static_cast<int>(std::size(name))) &&
        wcscmp(name, L"WatchmanWidgetClass") == 0;
}

void StopWidgetHost() {
    if (!widget_thread.joinable()) return;
    if (IsWidgetHost(g_widget_hwnd)) SendMessageW(g_widget_hwnd, WM_CLOSE, 0, 0);
    widget_thread.join();
    widget_thread_id = 0;
    g_widget_hwnd = nullptr;
}

HWND CreateWidgetHost(HWND dashboard, int width, int height) {
    StopWidgetHost();
    struct Launch { HWND window; DWORD thread; DWORD error; };
    try {
        std::promise<Launch> ready;
        auto result = ready.get_future();
        widget_thread = std::thread([dashboard, width, height, start = std::move(ready)]() mutable {
            const HWND window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
                L"WatchmanWidgetClass", L"Watchman Widget", WS_POPUP,
                0, 0, width, height, nullptr, nullptr, GetModuleHandleW(nullptr), dashboard);
            const DWORD error = window ? ERROR_SUCCESS : GetLastError();
            start.set_value({window, GetCurrentThreadId(), error});
            if (!window) return;
            MSG msg{};
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            // Notify only after WM_NCDESTROY has returned. IsWindow can
            // still report true while the window procedure is unwinding.
            if (IsWindow(dashboard))
                PostMessageW(dashboard, WM_WATCHMAN_RECOVER_WIDGET, reinterpret_cast<WPARAM>(window), 0);
        });
        const auto host = result.get();
        widget_thread_id = host.thread;
        if (!host.window) SetLastError(host.error);
        return host.window;
    } catch (const std::system_error&) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
}

void SetWidgetResult(Result result) {
    if (g_widget_result != result) {
        g_widget_result = result;
        WatchmanStartupDiagnostics::Record("widget", WatchmanWidgetRuntime::EventName(result.status), result.error);
        if (IsWindow(g_main_hwnd)) InvalidateRect(g_main_hwnd, nullptr, FALSE);
    }
}

std::wstring GetMonitoringStatus(bool detailed) {
    std::wstring status;
#ifdef WATCHMAN_LICENSE_ACTIVATION
    if (g_renderer && g_renderer->LicensePaused()) return L"Monitoring paused. " + g_renderer->LicenseStatus();
#endif
    if (g_engine) {
        status = g_engine->GetStartupError();
        if (status.empty() && !g_engine->IsReady()) status = L"Monitoring is starting...";
        else if (status.empty() && g_display_dashboard_snapshot.sample_sequence == 0)
            status = L"Services are ready; waiting for the first measurement.";
    }
    if (status.empty() && !g_display_dashboard_snapshot.history_read_error.empty())
        status = L"History could not be read; last good data retained. See Monitoring status.";
    if (status.empty() && g_startup_registration_error != ERROR_SUCCESS)
        status = L"Windows startup registration needs attention. See Monitoring status.";
    if (status.empty() && !g_startup_registration_pending &&
        g_startup_registration_result.status == WatchmanStartup::Status::ExternallyDisabled)
        status = L"Windows startup is disabled externally. See Monitoring status.";
    const auto widget = g_widget_result;
    if (detailed) {
        if (status.empty()) status = L"Monitoring is running.";
        status += L"\n\n";
        status += WatchmanWidgetRuntime::Description(widget.status);
        if (widget.error) status += L" Windows error: " + std::to_wstring(widget.error) + L".";
        if (g_renderer && widget.status == Status::Ready) {
            const auto paint = g_renderer->GetWidgetPaintResult();
            status += paint.backend == WatchmanWidgetRuntime::Backend::Gdi
                ? L"\nGraphics: compatible GDI fallback (frame accepted)."
                : L"\nGraphics: DirectComposition (frame accepted).";
        }
        if (!g_display_dashboard_snapshot.history_profile_description.empty())
            status += L"\n\n" + g_display_dashboard_snapshot.history_profile_description;
        if (!g_display_dashboard_snapshot.history_read_error.empty())
            status += L"\n" + g_display_dashboard_snapshot.history_read_error;
        if (!g_display_dashboard_snapshot.history_save_error.empty())
            status += L"\nUnsaved history: " + g_display_dashboard_snapshot.history_save_error;
        status += L"\n\n" + StartupRegistrationDescription();
        status += L"\n\nWatchman keeps trying when Windows is not ready or safe space is unavailable. "
                  L"No Windows controls are covered.\n\nLocal diagnostics (no traffic/history contents):\n"
                  L"%LOCALAPPDATA%\\Watchman\\startup-recovery.log";
    } else if (status.empty() && widget.status != Status::Ready && widget.status != Status::Disabled &&
               widget.status != Status::HiddenFullscreen) {
        status = WatchmanWidgetRuntime::Description(widget.status);
    }
    return status;
}

unsigned g_main_animation_timer_interval = 0;
bool g_pointer_redraw_pending = false;
// Initial quiet sign-in / replacement display is not an interactive welcome.
// Later tray/widget/second-launch restores may offer an unseen tour.
bool g_welcome_presentation_ready = false;

void UpdateMainUiActivity(HWND hwnd, bool visible, bool minimized, bool foreground) {
    const auto activity = WatchmanRuntime::GetMainUiActivity(visible, minimized, foreground);
    if (!activity.keep_graphics && g_renderer) g_renderer->ReleaseMainWindowResources();
    const bool live = g_renderer && g_renderer->GetActiveTab() == ActiveTab::Network &&
        g_engine && g_engine->IsSpeedTestRunning();
    const unsigned interval = WatchmanUi::FrameTimerInterval(visible, minimized, foreground,
        g_renderer && g_renderer->NeedsAnimationFrame(), g_pointer_redraw_pending, live);
    if (interval != g_main_animation_timer_interval) {
        if (g_main_animation_timer_interval) KillTimer(hwnd, 1);
        g_main_animation_timer_interval = interval && SetTimer(hwnd, 1, interval, nullptr) ? interval : 0;
    }
}

void RequestPointerRepaint(HWND hwnd) {
    if (IsWindowVisible(hwnd) && !IsIconic(hwnd) && GetForegroundWindow() == hwnd) {
        g_pointer_redraw_pending = true;
        UpdateMainUiActivity(hwnd, true, false, true);
    } else InvalidateRect(hwnd, nullptr, FALSE);
}

void RefreshDisplayDashboardSnapshot() {
    if (!g_engine) {
        return;
    }

    g_display_dashboard_snapshot = g_engine->GetDashboardSnapshot();
    g_has_display_dashboard_snapshot = true;
    static bool recorded_first_sample = false;
    if (!recorded_first_sample && g_display_dashboard_snapshot.sample_sequence != 0) {
        recorded_first_sample = true;
        WatchmanStartupDiagnostics::Record("backend", "first-measurement");
    }
}

const DashboardSnapshot& GetDisplayDashboardSnapshot() {
    if (!g_has_display_dashboard_snapshot) {
        RefreshDisplayDashboardSnapshot();
    }
    return g_display_dashboard_snapshot;
}

void EvaluateWarningNotifications(HWND hwnd) {
    static WatchmanWarnings::Policy policy;
    static uint64_t last_sample = 0;
    static uint64_t retry_after_ms = 0;
    const auto& sample = g_display_dashboard_snapshot;
    if (!g_renderer || !g_tray_retry.Ready() || sample.sample_sequence == 0 || sample.sample_sequence == last_sample) return;
    last_sample = sample.sample_sequence;
    const auto preferences = g_renderer->GetWarningPreferences();
    const uint64_t now_ms = GetTickCount64();
    auto candidate = policy;
    const auto events = candidate.Evaluate(preferences, {sample.today_traffic_date,
        sample.today_download_bytes, sample.today_upload_bytes,
        WatchmanWarnings::FreshMemorySample(sample.ram_sample_available, sample.ram_total_bytes,
            sample.ram_sampled_at_ms, now_ms), sample.ram_usage_percent, sample.temperatures.readings}, now_ms);
    if (!events) { policy = std::move(candidate); return; }
    if (now_ms < retry_after_ms) return;

    std::wstring text;
    if (events.traffic) {
        text = L"Monitored traffic for " + sample.today_traffic_date + L" reached " + std::to_wstring(preferences.traffic_threshold)
            + (preferences.traffic_gigabytes ? L" GiB." : L" MiB.");
    }
    if (events.memory) {
        if (!text.empty()) text += L"\n";
        text += L"Memory usage reached " + std::to_wstring(static_cast<int>(sample.ram_usage_percent)) + L"%.";
    }
    for (size_t i = 0; i < WatchmanSensors::count; ++i) {
        if (!events.temperatures[i]) continue;
        if (!text.empty()) text += L"\n";
        const auto kind = static_cast<WatchmanSensors::Kind>(i);
        const auto& reading = sample.temperatures.readings[i];
        text += std::wstring(WatchmanSensors::Name(kind)) + L" temperature: " +
            WatchmanSensors::Format(reading, now_ms);
        if (kind == WatchmanSensors::Kind::Gpu && !reading.hardware_name.empty()) {
            auto name = reading.hardware_name.substr(0, 60);
            for (auto& c : name) if (c < L' ') c = L' ';
            text += L" (" + name + L")";
        }
        text += L".";
    }
    NOTIFYICONDATAW notification{};
    notification.cbSize = sizeof(notification);
    notification.hWnd = hwnd;
    notification.uID = TRAY_ICON_ID;
    notification.uFlags = NIF_INFO;
    notification.dwInfoFlags = NIIF_WARNING;
    wcscpy_s(notification.szInfoTitle, L"Watchman warning");
    wcsncpy_s(notification.szInfo, text.c_str(), _TRUNCATE);
    if (Shell_NotifyIconW(NIM_MODIFY, &notification)) {
        g_update_balloon_active = false;
        policy = std::move(candidate);
        retry_after_ms = 0;
    } else {
        retry_after_ms = now_ms + 60000;
        OutputDebugStringW(L"Watchman: Windows did not accept the warning notification; retrying after one minute.\n");
    }
}

int GetFloatingMonitorPreferredWidth() {
    return FloatingMonitorLayout::Width(g_renderer ? g_renderer->GetFloatingMonitorFontSize() : FloatingMonitorLayout::default_font_size);
}

int GetFloatingMonitorPreferredHeight() {
    return FloatingMonitorLayout::Height(
        g_renderer ? g_renderer->GetFloatingMonitorFontSize() : FloatingMonitorLayout::default_font_size,
        g_renderer ? g_renderer->IsFloatingMonitorCpuShown() : FloatingMonitorLayout::default_show_cpu,
        g_renderer ? g_renderer->IsFloatingMonitorMemoryShown() : FloatingMonitorLayout::default_show_memory);
}

POINT BoundFloatingMonitorPosition(POINT point, int width, int height) {
    MONITORINFO monitor_info{};
    monitor_info.cbSize = sizeof(monitor_info);
    if (GetMonitorInfoW(MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST), &monitor_info)) {
        const RECT& work = monitor_info.rcWork;
        point.x = std::clamp(point.x, work.left, (std::max)(work.left, work.right - width));
        point.y = std::clamp(point.y, work.top, (std::max)(work.top, work.bottom - height));
    }
    return point;
}

POINT GetFloatingMonitorDefaultPosition(int width, int height) {
    POINT point{};
    HMONITOR monitor = GetSelectedFloatingMonitorDisplay();
    MONITORINFO monitor_info{};
    monitor_info.cbSize = sizeof(monitor_info);
    if (GetMonitorInfoW(monitor, &monitor_info)) {
        point.x = monitor_info.rcWork.right - width - 18;
        point.y = monitor_info.rcWork.top + 72;
    } else {
        point.x = 24;
        point.y = 72;
    }
    return BoundFloatingMonitorPosition(point, width, height);
}

constexpr UINT kNetworkAdapterMenuFirstCommand = 1200;
void ApplyMainWindowCorners(HWND hwnd, int width, int height) {
    if (!hwnd || width <= 0 || height <= 0) {
        return;
    }

    if (IsZoomed(hwnd)) {
        SetWindowRgn(hwnd, nullptr, TRUE);
        return;
    }
    // Use the same rounded client corners on Windows 10 and 11.
    constexpr int kCornerDiameter = 16;
    HRGN region = CreateRoundRectRgn(0, 0, width + 1, height + 1,
                                      kCornerDiameter, kCornerDiameter);
    if (region) {
        SetWindowRgn(hwnd, region, TRUE);
    }
}

void ApplyMainWindowTheme(HWND hwnd) {
    if (!g_renderer) return;
    const BOOL dark_mode = g_renderer->GetEffectiveTheme() == ThemeMode::Dark;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark_mode, sizeof(dark_mode));
    // Keep Light's existing Mica treatment; Dark must be opaque, not wallpaper-tinted.
    const DWM_SYSTEMBACKDROP_TYPE backdrop = dark_mode ? DWMSBT_NONE : DWMSBT_MAINWINDOW;
    DwmSetWindowAttribute(hwnd, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof(backdrop));
    RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
}

void PreferNativeRoundedCorners(HWND hwnd) {
    const DWM_WINDOW_CORNER_PREFERENCE preference = DWMWCP_ROUND;
    DwmSetWindowAttribute(
        hwnd,
        DWMWA_WINDOW_CORNER_PREFERENCE,
        &preference,
        sizeof(preference)
    );
}

using OwnedIcon = std::unique_ptr<std::remove_pointer_t<HICON>, decltype(&DestroyIcon)>;
OwnedIcon LoadWatchmanIcon(HINSTANCE instance, int desired_size, UINT resource = IDI_WATCHMAN_APP) {
    // LR_SHARED may return a previously cached size. Request the actual
    // pixel size so the shell gets the small-size artwork on scaled displays.
    return OwnedIcon(static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(resource),
        IMAGE_ICON, desired_size, desired_size, LR_DEFAULTCOLOR)), DestroyIcon);
}

using NetworkAdapterMenuChoice = std::pair<UINT, std::wstring>;

struct FloatingMonitorDisplayInfo {
    HMONITOR monitor = nullptr;
    std::wstring device;
    std::wstring label;
    bool primary = false;
};


BOOL CALLBACK CollectFloatingMonitorDisplay(HMONITOR monitor, HDC, LPRECT, LPARAM context) {
    auto* displays = reinterpret_cast<std::vector<FloatingMonitorDisplayInfo>*>(context);
    if (!displays) {
        return FALSE;
    }

    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, &info)) {
        return TRUE;
    }

    const bool primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
    const int number = static_cast<int>(displays->size()) + 1;
    FloatingMonitorDisplayInfo display;
    display.monitor = monitor;
    display.device = info.szDevice;
    display.label = primary ? L"Primary display" : L"Display " + std::to_wstring(number);
    display.primary = primary;
    displays->push_back(std::move(display));
    return TRUE;
}

std::vector<FloatingMonitorDisplayInfo> GetFloatingMonitorDisplays() {
    std::vector<FloatingMonitorDisplayInfo> displays;
    EnumDisplayMonitors(nullptr, nullptr, CollectFloatingMonitorDisplay, reinterpret_cast<LPARAM>(&displays));
    return displays;
}

HMONITOR GetSelectedFloatingMonitorDisplay() {
    const std::wstring selected_device = g_renderer ? g_renderer->GetCommittedFloatingMonitorDisplayDevice() : L"";
    if (!selected_device.empty()) {
        for (const FloatingMonitorDisplayInfo& display : GetFloatingMonitorDisplays()) {
            if (_wcsicmp(display.device.c_str(), selected_device.c_str()) == 0) {
                return display.monitor;
            }
        }
    }
    return MonitorFromWindow(g_main_hwnd, MONITOR_DEFAULTTOPRIMARY);
}

std::wstring EscapeMenuText(const std::wstring& text) {
    std::wstring escaped;
    escaped.reserve(text.size());
    for (const wchar_t character : text) {
        if (character == L'&') {
            escaped += L"&&";
        } else {
            escaped += character;
        }
    }
    return escaped;
}

std::wstring NetworkAdapterMenuLabel(const InterfaceInfo& adapter) {
    // Meaningful adapters have short friendly descriptions such as the Wi-Fi
    // device name or a phone's USB tethering name. Prefer that over generic
    // aliases like "Wi-Fi 2" or "Ethernet".
    std::wstring label = !adapter.description.empty()
        ? adapter.description
        : (adapter.name.empty()
        ? (adapter.type.empty() ? L"Network adapter" : adapter.type)
        : adapter.name);
    if (!adapter.is_connected) {
        label += L" (not connected)";
    }
    return EscapeMenuText(label);
}

std::vector<NetworkAdapterMenuChoice> AppendNetworkAdapterChoices(HMENU menu, UINT first_command) {
    std::vector<NetworkAdapterMenuChoice> choices;
    if (!menu || !g_renderer || !g_engine) {
        return choices;
    }

    const std::wstring selected_id = g_renderer->GetNetworkAdapterId();
    const bool automatic = selected_id.empty();
    AppendMenuW(
        menu,
        MF_STRING | (automatic ? MF_CHECKED : 0),
        first_command,
        L"Auto (follow Windows default)"
    );
    choices.emplace_back(first_command, L"");

    const std::vector<InterfaceInfo> adapters = g_engine->GetNetworkAdapters();
    if (!adapters.empty()) {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    }

    bool selected_adapter_found = automatic;
    UINT command = first_command + 1;
    for (const InterfaceInfo& adapter : adapters) {
        const bool selected = !selected_id.empty() &&
            _wcsicmp(selected_id.c_str(), adapter.id.c_str()) == 0;
        selected_adapter_found = selected_adapter_found || selected;
        AppendMenuW(menu, MF_STRING | (selected ? MF_CHECKED : 0), command, NetworkAdapterMenuLabel(adapter).c_str());
        choices.emplace_back(command, adapter.id);
        ++command;
    }

    if (!selected_adapter_found) {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING | MF_GRAYED | MF_CHECKED, 0, L"Selected adapter unavailable");
    }
    return choices;
}

void ApplyNetworkAdapterSelection(const std::wstring& adapter_id) {
    if (!g_renderer || !g_engine) {
        return;
    }

    // Adapter selection inside Settings belongs to the staged draft. The
    // running engine must not switch until the user explicitly saves.
    const bool settings_open = g_renderer->IsSettingsOpen();
    g_renderer->SetNetworkAdapterId(adapter_id);
    if (settings_open) {
        if (g_main_hwnd) {
            InvalidateRect(g_main_hwnd, nullptr, FALSE);
        }
        return;
    }

    g_engine->SetNetworkAdapterId(adapter_id);
    // This only performs a WLAN query when the Network tab is already active.
    // It lets a newly selected Wi-Fi adapter update its SSID immediately.
    g_engine->RefreshNetworkDetails();
    g_renderer->SaveSettings();

    if (g_main_hwnd) {
        InvalidateRect(g_main_hwnd, nullptr, FALSE);
    }
    if (IsWidgetHost(g_widget_hwnd)) {
        InvalidateRect(g_widget_hwnd, nullptr, FALSE);
    }
}

bool ApplyNetworkAdapterMenuChoice(UINT command, const std::vector<NetworkAdapterMenuChoice>& choices) {
    for (const NetworkAdapterMenuChoice& choice : choices) {
        if (choice.first == command) {
            ApplyNetworkAdapterSelection(choice.second);
            return true;
        }
    }
    return false;
}

void ApplyFloatingMonitorDisplaySelection(const std::wstring& display_device) {
    if (!g_renderer) {
        return;
    }

    const bool settings_open = g_renderer->IsSettingsOpen();
    g_renderer->SetFloatingMonitorDisplayDevice(display_device);
    if (settings_open) {
        if (g_main_hwnd) {
            InvalidateRect(g_main_hwnd, nullptr, FALSE);
        }
        return;
    }

    g_renderer->SaveSettings();
    UpdateFloatingMonitorState(true);
}

bool IsFourDigitYear(const std::wstring& value, int& year) {
    if (value.size() < 4) return false;
    int parsed = 0;
    for (size_t index = 0; index < 4; ++index) {
        const wchar_t character = value[index];
        if (character < L'0' || character > L'9') return false;
        parsed = parsed * 10 + (character - L'0');
    }
    year = parsed;
    return true;
}

std::vector<std::wstring> GetSavedExportMonths(const TrafficHistorySnapshot& history) {
    std::vector<std::wstring> months;
    for (const TrafficHistoryItem& item : history.history) {
        if (item.date.size() == 10 && item.date[4] == L'-' && item.date[7] == L'-') {
            months.push_back(item.date.substr(0, 7));
        }
    }
    std::sort(months.begin(), months.end(), std::greater<>());
    months.erase(std::unique(months.begin(), months.end()), months.end());
    return months;
}

std::vector<int> GetSavedExportYears(const TrafficHistorySnapshot& history) {
    std::vector<int> years = history.available_years;
    for (const TrafficHistoryItem& item : history.history) {
        int year = 0;
        if (IsFourDigitYear(item.date, year) && year > 0) {
            years.push_back(year);
        }
    }
    std::sort(years.begin(), years.end(), std::greater<>());
    years.erase(std::unique(years.begin(), years.end()), years.end());
    return years;
}

std::wstring FormatExportMonthMenuLabel(const std::wstring& month_key) {
    static constexpr const wchar_t* kMonths[] = {
        L"January", L"February", L"March", L"April", L"May", L"June",
        L"July", L"August", L"September", L"October", L"November", L"December",
    };
    if (month_key.size() == 7 && month_key[4] == L'-') {
        const int month = (month_key[5] - L'0') * 10 + (month_key[6] - L'0');
        if (month >= 1 && month <= 12) {
            return std::wstring(kMonths[month - 1]) + L" " + month_key.substr(0, 4);
        }
    }
    return month_key;
}

LRESULT HitTestMainWindowFrame(HWND hwnd, LPARAM lParam) {
    POINT screen_point = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
    RECT window_rect{};
    GetWindowRect(hwnd, &window_rect);

    if (!IsZoomed(hwnd)) {
        const UINT dpi = GetDpiForWindow(hwnd);
        const int resize_border = std::max(
            6,
            GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi) +
            GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi)
        );
        const bool on_left = screen_point.x < window_rect.left + resize_border;
        const bool on_right = screen_point.x >= window_rect.right - resize_border;
        const bool on_top = screen_point.y < window_rect.top + resize_border;
        const bool on_bottom = screen_point.y >= window_rect.bottom - resize_border;

        if (on_top && on_left) return HTTOPLEFT;
        if (on_top && on_right) return HTTOPRIGHT;
        if (on_bottom && on_left) return HTBOTTOMLEFT;
        if (on_bottom && on_right) return HTBOTTOMRIGHT;
        if (on_left) return HTLEFT;
        if (on_right) return HTRIGHT;
        if (on_top) return HTTOP;
        if (on_bottom) return HTBOTTOM;
    }

    POINT client_point = screen_point;
    ScreenToClient(hwnd, &client_point);
    if (g_renderer && g_renderer->IsTitlebarDragRegion(client_point.x, client_point.y)) {
        return HTCAPTION;
    }
    return HTCLIENT;
}

} // namespace

auto GetWidgetPreferredSize(const TaskbarMetrics& metrics) {
    return TaskbarWidgetLayout::PreferredSize(
        g_renderer ? g_renderer->GetWidgetMode() : TaskbarWidgetMode::All,
        TaskbarWidgetLayout::IsVertical(metrics.edge), metrics.thickness, metrics.dpi,
        g_renderer ? g_renderer->GetTaskbarFont() : TaskbarAppearance::Font::JetBrainsMono);
}

bool ApplyWidgetTaskbarMetrics(HWND hwnd, const TaskbarMetrics& metrics) {
    const HANDLE edge = reinterpret_cast<HANDLE>(static_cast<INT_PTR>(metrics.edge + 1));
    const HANDLE dpi = reinterpret_cast<HANDLE>(static_cast<INT_PTR>(metrics.dpi));
    const bool changed = GetPropW(hwnd, L"Watchman.TaskbarEdge") != edge ||
                         GetPropW(hwnd, L"Watchman.TaskbarDpi") != dpi;
    SetPropW(hwnd, L"Watchman.TaskbarEdge", edge);
    SetPropW(hwnd, L"Watchman.TaskbarDpi", dpi);
    return changed;
}

using PickerRows = std::vector<WatchmanPopup::Option>;

void ShowGpuPicker(HWND) {
    if (!g_renderer || !g_renderer->IsSettingsOpen()) return;
    const auto& gpu = GetDisplayDashboardSnapshot().gpu;
    const auto& chosen = g_renderer->DraftGpuId();
    PickerRows rows{{L"Automatic", L"Follow the most active GPU", L"", chosen.empty()}};
    if (!chosen.empty() && !gpu.Find(chosen))
        rows.push_back({L"Saved GPU unavailable", L"Using Automatic until it returns", L"", false, false});
    for (const auto& d : gpu.devices) {
        const auto* match = gpu.Find(d.id);
        rows.push_back({d.DisplayName(), !match ? L"Device identity unavailable" :
            d.type.empty() ? L"Graphics adapter" : d.type, d.id, chosen == d.id, match != nullptr});
    }
    g_renderer->Popup().List(L"Monitored GPU", std::move(rows),
        [](const auto& id) { g_renderer->SetDraftGpuId(id); });
}

void ShowNetworkAdapterPicker(HWND) {
    if (!g_renderer) return;
    const auto& current = g_renderer->AdapterChoice();
    PickerRows rows{{L"Automatic", L"Follow the Windows default route", L"", current.empty()}};
    bool found = current.empty();
    for (const auto& d : g_renderer->AdapterChoices()) {
        const bool checked = _wcsicmp(current.c_str(),d.id.c_str()) == 0;
        found = found || checked;
        const auto name = d.description.empty() ? d.name : d.description;
        auto status = d.is_connected ? L"Connected" : L"Not connected";
        rows.push_back({name, d.type.empty() ? std::wstring(status) : d.type + L"  \u00B7  " + status,
                        d.id, checked, !d.id.empty()});
    }
    if (!found) rows.push_back({L"Saved adapter unavailable", L"Waiting for it to reconnect", L"", false, false});
    g_renderer->Popup().List(L"Network adapter", std::move(rows), ApplyNetworkAdapterSelection);
}

void ShowFloatingMonitorDisplayPicker(HWND) {
    if (!g_renderer) return;
    const auto& current = g_renderer->GetFloatingMonitorDisplayDevice();
    PickerRows rows{{L"Primary display",L"",L"",current.empty()}};
    bool found = current.empty();
    for (const auto& d : GetFloatingMonitorDisplays()) {
        if (d.primary) continue;
        const bool checked = _wcsicmp(current.c_str(),d.device.c_str()) == 0;
        found = found || checked;
        rows.push_back({d.label,L"",d.device,checked});
    }
    if (!found) rows.push_back({L"Saved display unavailable",L"",L"",false,false});
    g_renderer->Popup().List(L"Floating display",std::move(rows),ApplyFloatingMonitorDisplaySelection);
}

void ShowToolsExportPicker(HWND, ToolsExportPicker request) {
    if (!g_renderer || !g_engine || request == ToolsExportPicker::None) return;
    PickerRows rows;
    std::wstring title;
    if (request == ToolsExportPicker::Period) {
        title = L"Export period";
        static constexpr const wchar_t* periods[]{L"Daily", L"Weekly", L"Monthly", L"Yearly"};
        for (int i=0; i<4; ++i)
            rows.push_back({periods[i],L"",std::to_wstring(i),i==g_renderer->GetToolsExportPeriodIndex()});
    } else if (request == ToolsExportPicker::Month) {
        title = L"Export month";
        for (const auto& month : GetSavedExportMonths(g_engine->GetTrafficHistorySnapshot()))
            rows.push_back({FormatExportMonthMenuLabel(month),L"",month,month==g_renderer->GetToolsExportMonth()});
        if (rows.empty()) rows.push_back({L"No saved months yet",L"",L"",false,false});
    } else {
        title = L"Export year";
        for (int year : GetSavedExportYears(g_engine->GetTrafficHistorySnapshot()))
            rows.push_back({std::to_wstring(year),L"",std::to_wstring(year),year==g_renderer->GetToolsExportYear()});
        if (rows.empty()) rows.push_back({L"No saved years yet",L"",L"",false,false});
    }
    g_renderer->Popup().List(title,std::move(rows),[request](const std::wstring& value) {
        if (request==ToolsExportPicker::Month) g_renderer->SetToolsExportMonth(value);
        else if (request==ToolsExportPicker::Year) g_renderer->SetToolsExportYear(_wtoi(value.c_str()));
        else g_renderer->SetToolsExportPeriodIndex(_wtoi(value.c_str()));
    });
}

namespace {
bool RevealAppFile(const std::wstring& path) {
    if (!WatchmanApps::LocalPath(path)) return false;
    // Ask Explorer to select a local file. Never execute a captured path.
    wchar_t drive[] = L"A:\\";
    drive[0] = path[0];
    if (GetDriveTypeW(drive) == DRIVE_REMOTE) return false;
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
    auto* item = ILCreateFromPathW(path.c_str());
    if (!item) return false;
    const HRESULT hr = SHOpenFolderAndSelectItems(item, 0, nullptr, 0);
    ILFree(item);
    return SUCCEEDED(hr);
}

std::wstring AppSearchLink(const std::wstring& filename) {
    // Encode only a filename as one query value. No folder, PID or usage data.
    if (filename.empty() || filename.find_first_of(L"\\/:") != filename.npos) return {};
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, filename.data(),
        int(filename.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    std::string bytes(size, '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, filename.data(), int(filename.size()),
            bytes.data(), size, nullptr, nullptr)) return {};
    std::wstring url = L"https://www.google.com/search?q=";
    const wchar_t* hex = L"0123456789ABCDEF";
    for (unsigned char c : bytes) {
        url += L'%';
        url += hex[c >> 4];
        url += hex[c & 15];
    }
    return url;
}

void ShowAppDetails(HWND hwnd, AppActivityItem app) {
    const auto filename = WatchmanApps::FileName(app.path);
    const auto name = filename.empty() ? app.name : filename;
    const auto details = app.path.empty() ?
        (app.pid == 0 ? L"Windows did not identify a process for these bytes." :
         app.pid == 4 ? L"Windows kernel traffic has no individual app file." :
         L"Windows did not provide a file path. The process may have closed or access may be restricted.")
        : app.path;
    const auto totals = L"Down " + AppTrafficPresentation::FormatTotalBytes(app.total_download_bytes) +
        L"   \u00B7   Up " + AppTrafficPresentation::FormatTotalBytes(app.total_upload_bytes);
    PickerRows rows;
    if (app.processes.size() > 1)
        rows.push_back({L"View processes",std::to_wstring(app.processes.size()) + L" processes in this session",L"processes"});
    if (WatchmanApps::LocalPath(app.path))
        rows.push_back({L"Open file location",L"Select the file in Explorer",L"reveal"});
    rows.push_back({L"Copy name",name,L"name"});
    if (!app.path.empty()) rows.push_back({L"Copy full path",L"Copy the executable location",L"path"});
    if (!filename.empty())
        rows.push_back({L"Search online",L"Search Google for the filename only",L"search"});
    const auto subtitle = app.processes.size() == 1 ? L"PID " + std::to_wstring(app.pid) + L"   \u00B7   " + totals : totals;
    g_renderer->Popup().List(name,std::move(rows),
        [hwnd, app=std::move(app), filename, name](const std::wstring& action) {
            if (action == L"processes") {
                PickerRows members;
                for (const auto& process : app.processes) {
                    auto label = L"PID " + std::to_wstring(process.pid) + (process.running ? L"  \u00B7  Running" : L"  \u00B7  Recent");
                    auto detail = L"Down " + AppTrafficPresentation::FormatTotalBytes(process.received) +
                        L"   \u00B7   Up " + AppTrafficPresentation::FormatTotalBytes(process.sent);
                    members.push_back({label,detail,std::to_wstring(process.pid)});
                }
                g_renderer->Popup().List(name,std::move(members),[hwnd](const std::wstring& pid) {
                    g_renderer->AppActionStatus(WatchmanPopup::Copy(hwnd,pid) ? L"Process ID copied" : L"Clipboard unavailable");
                }, L"Session totals by process. Select a row to copy its PID.");
            } else if (action == L"reveal") {
                if (!RevealAppFile(app.path)) g_renderer->AppActionStatus(L"File unavailable. It may have been moved or deleted.");
            } else if (action == L"search") {
                const auto url = AppSearchLink(filename);
                if (url.empty() || reinterpret_cast<INT_PTR>(ShellExecuteW(hwnd,L"open",url.c_str(),nullptr,nullptr,SW_SHOWNORMAL)) <= 32)
                    g_renderer->AppActionStatus(L"Could not open the default browser.");
            } else if (action == L"name" || action == L"path") {
                const bool copied = WatchmanPopup::Copy(hwnd, action == L"name" ? name : app.path);
                g_renderer->AppActionStatus(!copied ? L"Clipboard unavailable" : action == L"name" ? L"Name copied" : L"Path copied");
            }
        }, subtitle, details);
}
} // namespace

#ifdef WATCHMAN_STARTUP_RECOVERY_TESTING
std::wstring AppSearchLinkForTest(const std::wstring& name) { return AppSearchLink(name); }
#endif

void ShowWidgetContextMenu(HWND owner_hwnd) {
    if (!g_renderer || !g_engine || !owner_hwnd) return;

    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    HWND shell = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (shell) {
        SendMessageW(shell, WM_CANCELMODE, 0, 0);
    }

    AppendMenuW(menu, MF_STRING, 1001, L"Open Watchman");
    AppendMenuW(menu, MF_STRING, 1002, L"Open History");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 1003, L"View Today");
    AppendMenuW(menu, MF_STRING, 1004, L"View Last 7 Days");
    AppendMenuW(menu, MF_STRING, 1005, L"View Monthly");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    HMENU widget_menu = CreatePopupMenu();
    const TaskbarWidgetMode mode = g_renderer->GetWidgetMode();
    AppendMenuW(widget_menu, MF_STRING, 1101, L"Upload && download");
    AppendMenuW(widget_menu, MF_STRING, 1102, L"CPU && memory");
    AppendMenuW(widget_menu, MF_STRING, 1103, L"All four");
    CheckMenuRadioItem(widget_menu, 1101, 1103,
        mode == TaskbarWidgetMode::Network ? 1101 : mode == TaskbarWidgetMode::System ? 1102 : 1103,
        MF_BYCOMMAND);
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(widget_menu), L"Widget");

    HMENU adapter_menu = CreatePopupMenu();
    const std::vector<NetworkAdapterMenuChoice> adapter_choices =
        AppendNetworkAdapterChoices(adapter_menu, kNetworkAdapterMenuFirstCommand);
    if (adapter_menu) {
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(adapter_menu), L"Network adapter");
    }

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 1006, L"Reset session counters");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 1007, L"Exit");

    POINT cursor{};
    GetCursorPos(&cursor);
    SetForegroundWindow(owner_hwnd);
    tm_set_widget_context_menu_open(owner_hwnd, 1);
    UINT selected = TrackPopupMenu(
        menu,
        TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON | TPM_RETURNCMD,
        cursor.x,
        cursor.y,
        0,
        owner_hwnd,
        nullptr
    );
    tm_set_widget_context_menu_open(owner_hwnd, 0);
    PostMessageW(owner_hwnd, WM_NULL, 0, 0);
    if (shell) {
        SendMessageW(shell, WM_CANCELMODE, 0, 0);
    }
    DestroyMenu(menu);

    if (ApplyNetworkAdapterMenuChoice(selected, adapter_choices)) {
        return;
    }

    switch (selected) {
    case 1001:
        ShowWindow(g_main_hwnd, SW_RESTORE);
        SetForegroundWindow(g_main_hwnd);
        g_renderer->SetActiveTab(ActiveTab::Dashboard);
        InvalidateRect(g_main_hwnd, nullptr, FALSE);
        break;
    case 1002:
        ShowWindow(g_main_hwnd, SW_RESTORE);
        SetForegroundWindow(g_main_hwnd);
        g_renderer->SetActiveTab(ActiveTab::Data);
        g_renderer->SetDataRangeIndex(1);
        InvalidateRect(g_main_hwnd, nullptr, FALSE);
        break;
    case 1003:
        ShowWindow(g_main_hwnd, SW_RESTORE);
        SetForegroundWindow(g_main_hwnd);
        g_renderer->SetActiveTab(ActiveTab::Data);
        g_renderer->SetDataRangeIndex(0);
        InvalidateRect(g_main_hwnd, nullptr, FALSE);
        break;
    case 1004:
        ShowWindow(g_main_hwnd, SW_RESTORE);
        SetForegroundWindow(g_main_hwnd);
        g_renderer->SetActiveTab(ActiveTab::Data);
        g_renderer->SetDataRangeIndex(1);
        InvalidateRect(g_main_hwnd, nullptr, FALSE);
        break;
    case 1005:
        ShowWindow(g_main_hwnd, SW_RESTORE);
        SetForegroundWindow(g_main_hwnd);
        g_renderer->SetActiveTab(ActiveTab::Data);
        g_renderer->SetDataRangeIndex(2);
        InvalidateRect(g_main_hwnd, nullptr, FALSE);
        break;
    case 1101:
    case 1102:
    case 1103:
        g_renderer->SetWidgetMode(selected == 1101 ? TaskbarWidgetMode::Network :
            selected == 1102 ? TaskbarWidgetMode::System : TaskbarWidgetMode::All);
        g_renderer->SaveSettings();
        UpdateWidgetState(true);
        InvalidateRect(g_main_hwnd, nullptr, FALSE);
        break;
    case 1006:
        g_engine->ResetSession();
        if (IsWidgetHost(g_widget_hwnd)) InvalidateRect(g_widget_hwnd, nullptr, FALSE);
        InvalidateRect(g_main_hwnd, nullptr, FALSE);
        break;
    case 1007:
        PostMessageW(g_main_hwnd, WatchmanWindowLifecycle::ExitMessage, 0, 0);
        break;
    default:
        break;
    }
}

bool AddTrayIcon(HWND hwnd) {
#ifdef WATCHMAN_STARTUP_RECOVERY_TESTING
    // Unit tests exercise owned fake shell windows, not the real tray.
    (void)hwnd;
    const HANDLE entered = g_tray_entered_for_test.load(), release = g_tray_release_for_test.load();
    if (entered && release) {
        SetEvent(entered);
        WaitForSingleObject(release, 10000);
    }
    return g_tray_ready_for_test.load();
#endif
    DWORD owner = 0;
    if (!IsWindow(hwnd) || !GetWindowThreadProcessId(hwnd, &owner) || owner != GetCurrentProcessId()) return false;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = TRAY_ICON_ID;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_WATCHMAN_TRAY;
    const int size = GetSystemMetrics(SM_CXSMICON);
    auto icon = LoadWatchmanIcon(GetModuleHandleW(nullptr), size, IDI_WATCHMAN_TRAY);
    if (!icon) icon = LoadWatchmanIcon(GetModuleHandleW(nullptr), size);
    nid.hIcon = icon ? icon.get() : LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
    wcscpy_s(nid.szTip, L"Watchman");
    // Refresh an existing icon, or recreate it if Explorer has dropped it.
    return Shell_NotifyIconW(NIM_MODIFY, &nid) != FALSE ||
        Shell_NotifyIconW(NIM_ADD, &nid) != FALSE;
}

void RemoveTrayIcon(HWND hwnd) {
#ifdef WATCHMAN_STARTUP_RECOVERY_TESTING
    (void)hwnd;
#else
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = TRAY_ICON_ID;
    Shell_NotifyIconW(NIM_DELETE, &nid);
#endif
}

void ShowFloatingMonitorContextMenu(HWND owner_hwnd, POINT position) {
    if (!g_renderer || !owner_hwnd) return;

    enum : UINT {
        lock_position = 3001,
        always_on_top,
        transparent_background,
        click_through,
        reset_position,
        settings,
        hide_monitor,
        show_cpu,
        show_memory,
        opacity_first = 3100,
        font_size_first = 3300,
        text_weight_first = 3400
    };

    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    auto append_toggle = [menu](UINT command, const wchar_t* label, bool checked) {
        AppendMenuW(menu, MF_STRING | (checked ? MF_CHECKED : 0), command, label);
    };
    append_toggle(show_cpu, L"Show CPU usage", g_renderer->IsFloatingMonitorCpuShown());
    append_toggle(show_memory, L"Show memory usage", g_renderer->IsFloatingMonitorMemoryShown());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    append_toggle(lock_position, L"Lock position", g_renderer->IsFloatingMonitorPositionLocked());
    append_toggle(always_on_top, L"Always on top", g_renderer->IsFloatingMonitorAlwaysOnTop());
    append_toggle(transparent_background, L"Transparent background", g_renderer->IsFloatingMonitorBackgroundTransparent());

    HMENU opacity_menu = CreatePopupMenu();
    if (opacity_menu) {
        const int current_opacity = g_renderer->GetFloatingMonitorOpacity();
        bool current_listed = false;
        for (int opacity = FloatingMonitorLayout::minimum_opacity;
             opacity <= FloatingMonitorLayout::maximum_opacity; opacity += 20) {
            const std::wstring label = std::to_wstring(opacity) + L"%";
            const bool checked = current_opacity == opacity;
            current_listed = current_listed || checked;
            AppendMenuW(opacity_menu, MF_STRING | (checked ? MF_CHECKED : 0),
                        opacity_first + opacity, label.c_str());
        }
        if (!current_listed) {
            const std::wstring label = L"Current: " + std::to_wstring(current_opacity) + L"%";
            AppendMenuW(opacity_menu, MF_STRING | MF_GRAYED | MF_CHECKED, 0, label.c_str());
        }
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(opacity_menu), L"Panel opacity");
    }

    HMENU font_size_menu = CreatePopupMenu();
    if (font_size_menu) {
        for (int size = FloatingMonitorLayout::minimum_font_size; size <= FloatingMonitorLayout::maximum_font_size; ++size) {
            const std::wstring label = std::to_wstring(size) + L" px" + (size == FloatingMonitorLayout::default_font_size ? L" (default)" : L"");
            AppendMenuW(font_size_menu, MF_STRING | (size == g_renderer->GetFloatingMonitorFontSize() ? MF_CHECKED : 0),
                        font_size_first + size, label.c_str());
        }
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(font_size_menu), L"Text size");
    }

    HMENU weight_menu = CreatePopupMenu();
    if (weight_menu) {
        UINT selected_index = 0;
        for (size_t index = 0; index < FloatingMonitorText::weights.size(); ++index) {
            const auto weight = FloatingMonitorText::weights[index];
            const std::wstring label = std::wstring(FloatingMonitorText::Label(weight)) +
                (weight == FloatingMonitorText::default_weight ? L" (default)" : L"");
            AppendMenuW(weight_menu, MF_STRING, text_weight_first + static_cast<UINT>(index), label.c_str());
            if (weight == g_renderer->GetFloatingMonitorTextWeight()) selected_index = static_cast<UINT>(index);
        }
        CheckMenuRadioItem(weight_menu, 0, static_cast<UINT>(FloatingMonitorText::weights.size() - 1), selected_index, MF_BYPOSITION);
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(weight_menu), L"Text weight");
    }

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    append_toggle(click_through, L"Click-through", g_renderer->IsFloatingMonitorClickThrough());
    AppendMenuW(menu, MF_STRING, reset_position, L"Reset position");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, settings, L"Floating monitor settings");
    AppendMenuW(menu, MF_STRING, hide_monitor, L"Hide monitor");

    SetForegroundWindow(owner_hwnd);
    const UINT selected = TrackPopupMenu(
        menu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON | TPM_RETURNCMD,
        position.x, position.y, 0, owner_hwnd, nullptr
    );
    PostMessageW(owner_hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);

    if (selected == settings) {
        g_renderer->OpenFloatingMonitorSettings();
        ShowWindow(g_main_hwnd, IsIconic(g_main_hwnd) ? SW_RESTORE : SW_SHOW);
        SetForegroundWindow(g_main_hwnd);
        SetFocus(g_main_hwnd);
        InvalidateRect(g_main_hwnd, nullptr, FALSE);
        return;
    }
    if (selected == reset_position) {
        UpdateFloatingMonitorState(true);
        g_renderer->SaveSettings();
        InvalidateRect(g_main_hwnd, nullptr, FALSE);
        return;
    }

    switch (selected) {
    case show_cpu:
        g_renderer->SetFloatingMonitorCpuShown(!g_renderer->IsFloatingMonitorCpuShown());
        break;
    case show_memory:
        g_renderer->SetFloatingMonitorMemoryShown(!g_renderer->IsFloatingMonitorMemoryShown());
        break;
    case lock_position:
        g_renderer->SetFloatingMonitorPositionLocked(!g_renderer->IsFloatingMonitorPositionLocked());
        break;
    case always_on_top:
        g_renderer->SetFloatingMonitorAlwaysOnTop(!g_renderer->IsFloatingMonitorAlwaysOnTop());
        break;
    case transparent_background:
        g_renderer->SetFloatingMonitorBackgroundTransparent(!g_renderer->IsFloatingMonitorBackgroundTransparent());
        break;
    case click_through:
        g_renderer->SetFloatingMonitorClickThrough(!g_renderer->IsFloatingMonitorClickThrough());
        break;
    case hide_monitor:
        g_renderer->SetFloatingMonitorEnabled(false);
        break;
    default:
        if (selected >= text_weight_first && selected < text_weight_first + FloatingMonitorText::weights.size()) {
            g_renderer->SetFloatingMonitorTextWeight(FloatingMonitorText::weights[selected - text_weight_first]);
            break;
        }
        if (selected >= font_size_first + FloatingMonitorLayout::minimum_font_size &&
            selected <= font_size_first + FloatingMonitorLayout::maximum_font_size) {
            g_renderer->SetFloatingMonitorFontSize(static_cast<int>(selected - font_size_first));
            break;
        }
        if (selected < opacity_first + FloatingMonitorLayout::minimum_opacity ||
            selected > opacity_first + FloatingMonitorLayout::maximum_opacity ||
            (selected - opacity_first) % 20 != 0) return;
        const int opacity = static_cast<int>(selected - opacity_first);
        g_renderer->SetFloatingMonitorOpacity(opacity);
        break;
    }

    g_renderer->SaveSettings();
    UpdateFloatingMonitorState(false);
    InvalidateRect(g_main_hwnd, nullptr, FALSE);
}

void RestartWatchman(HWND hwnd, bool as_admin = false) {
    static bool restart_pending = false;
    if (restart_pending || !g_renderer) return;
    const auto report_failure = [hwnd](DWORD error) {
        const std::wstring text = L"Watchman could not restart (Windows error " + std::to_wstring(error)
            + L"). The current instance is still running.";
        MessageBoxW(hwnd, text.c_str(), L"Watchman restart", MB_OK | MB_ICONERROR);
    };

    std::vector<wchar_t> path(32768);
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0) { report_failure(GetLastError()); return; }
    if (length >= path.size()) { report_failure(ERROR_INSUFFICIENT_BUFFER); return; }
    const std::wstring executable(path.data(), length);
    const bool start_hidden = !IsWindowVisible(hwnd) || IsIconic(hwnd);
    std::wstring command = WatchmanRuntime::RestartCommand(executable, GetCurrentProcessId(), start_hidden);
    if (command.empty()) { report_failure(ERROR_INVALID_NAME); return; }

    // Save committed preferences only, not an unsaved settings draft.
    g_renderer->SaveSettings();

    if (as_admin) {
        // Use "runas" verb for administrator elevation
        const std::wstring parameters = L"--replace-pid " + std::to_wstring(GetCurrentProcessId())
            + (start_hidden ? L" --startup" : L"");
        const HINSTANCE launched = ShellExecuteW(hwnd, L"runas", executable.c_str(), parameters.c_str(), nullptr, SW_SHOWNORMAL);
        if (reinterpret_cast<INT_PTR>(launched) <= 32) {
            // User cancelled UAC prompt or elevation failed
            return;
        }
        restart_pending = true;
        PostMessageW(hwnd, WatchmanWindowLifecycle::ExitMessage, 0, 0);
        return;
    }

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    // The calling token is retained, including elevation; no handles are inherited.
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, 0,
            nullptr, nullptr, &startup, &process)) {
        report_failure(GetLastError());
        return;
    }
    restart_pending = true;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    // The replacement waits for this process to finish normal engine/storage cleanup.
    PostMessageW(hwnd, WatchmanWindowLifecycle::ExitMessage, 0, 0);
}

void ShowTrayMenu(HWND hwnd) {
    if (!g_renderer || !g_engine) return;

    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    bool widget_enabled = g_renderer->IsWidgetEnabled();
    bool floating_enabled = g_renderer->IsFloatingMonitorEnabled();
    AppendMenuW(menu, MF_STRING, 2001, L"Open Watchman");
    AppendMenuW(menu, MF_STRING | (widget_enabled ? MF_CHECKED : 0), 2002, widget_enabled ? L"Hide Taskbar Widget" : L"Show Taskbar Widget");
    AppendMenuW(menu, MF_STRING | (floating_enabled ? MF_CHECKED : 0), 2004, floating_enabled ? L"Hide Floating Monitor" : L"Show Floating Monitor");
    AppendMenuW(menu, MF_STRING, 2005, L"Floating monitor options...");
#if defined(WATCHMAN_LICENSE_PREVIEW) || defined(WATCHMAN_LICENSE_ACTIVATION)
#ifdef WATCHMAN_PRODUCTION
    const auto label = L"License - " + g_renderer->LicenseStatus();
#elif defined(WATCHMAN_LICENSE_ACTIVATION)
    const auto label = L"Sandbox license - " + g_renderer->LicenseStatus();
#else
    const auto label = L"License preview - " + g_renderer->LicenseStatus();
#endif
    AppendMenuW(menu, MF_STRING, 2009, label.c_str());
#endif
    AppendMenuW(menu, MF_STRING, 2008, L"Monitoring status...");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 2007, L"Run as administrator");
    AppendMenuW(menu, MF_STRING, 2006, L"Restart Watchman");
    AppendMenuW(menu, MF_STRING, 2003, L"Exit");

    POINT cursor{};
    GetCursorPos(&cursor);
    SetForegroundWindow(hwnd);
    UINT selected = TrackPopupMenu(
        menu,
        TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON | TPM_RETURNCMD,
        cursor.x,
        cursor.y,
        0,
        hwnd,
        nullptr
    );
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);

    switch (selected) {
    case 2001:
        ShowWindow(g_main_hwnd, SW_RESTORE);
        SetForegroundWindow(g_main_hwnd);
        break;
    case 2002:
        g_renderer->SetWidgetEnabled(!widget_enabled);
        g_renderer->SaveSettings();
        UpdateWidgetState(true);
        break;
    case 2004:
        g_renderer->SetFloatingMonitorEnabled(!g_renderer->IsFloatingMonitorEnabled());
        g_renderer->SaveSettings();
        UpdateFloatingMonitorState(false);
        InvalidateRect(g_main_hwnd, nullptr, FALSE);
        break;
    case 2005:
        ShowFloatingMonitorContextMenu(hwnd, cursor);
        break;
#if defined(WATCHMAN_LICENSE_PREVIEW) || defined(WATCHMAN_LICENSE_ACTIVATION)
    case 2009:
        g_renderer->OpenLicensePreview();
        ShowWindow(hwnd, SW_RESTORE);
        SetForegroundWindow(hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
        break;
#endif
    case 2008:
        MessageBoxW(hwnd, GetMonitoringStatus(true).c_str(), L"Watchman monitoring status", MB_OK | MB_ICONINFORMATION);
        break;
    case 2007:
        RestartWatchman(hwnd, true);
        break;
    case 2006:
        RestartWatchman(hwnd, false);
        break;
    case 2003:
        PostMessageW(g_main_hwnd, WatchmanWindowLifecycle::ExitMessage, 0, 0);
        break;
    default:
        break;
    }
}



namespace {
class InstanceGuard {
public:
    ~InstanceGuard() {
        if (owns_) ReleaseMutex(handle_);
        if (handle_) CloseHandle(handle_);
    }
    bool Acquire() {
        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
        DWORD size = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &size);
        std::vector<BYTE> user(size);
        const BOOL queried = GetTokenInformation(token, TokenUser, user.data(), size, &size);
        CloseHandle(token);
        if (!queried) return false;
        LPWSTR sid = nullptr;
        if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid, &sid)) return false;
        const std::wstring name = L"Local\\Watchman.Session." + std::wstring(sid);
        LocalFree(sid);
        handle_ = CreateMutexExW(nullptr, name.c_str(), CREATE_MUTEX_INITIAL_OWNER, SYNCHRONIZE | MUTEX_MODIFY_STATE);
        const DWORD error = GetLastError();
        if (!handle_) {
            // An elevated instance may deny modify access to a normal launch.
            handle_ = OpenMutexW(SYNCHRONIZE, FALSE, name.c_str());
            existing_ = handle_ != nullptr;
            return false;
        }
        if (error == ERROR_ALREADY_EXISTS) {
            const DWORD wait = WaitForSingleObject(handle_, 0);
            owns_ = wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED;
            existing_ = !owns_;
        } else owns_ = true;
        return owns_;
    }
    bool Existing() const { return existing_; }
private:
    HANDLE handle_ = nullptr;
    bool owns_ = false;
    bool existing_ = false;
};
} // namespace

void PresentMainWindowForLaunch(const WatchmanRuntime::LaunchOptions& launch, int show_command) {
    g_tray_retry.Invalidate();
    TickTrayRegistration(g_main_hwnd, GetTickCount64());
    g_renderer->OfferWelcomeTour(WatchmanWelcome::IsInteractiveLaunch(launch.startup, launch.replace_pid));
    // A missing/slow Explorer tray is not permission to open the dashboard.
    // The widget already has its own host and safe shell recovery schedule.
    if (!launch.startup) {
        ShowWindow(g_main_hwnd, show_command);
        UpdateWindow(g_main_hwnd);
    }
    WatchmanStartupDiagnostics::Record("window", launch.startup ? "quiet-start-hidden" : "interactive-launch-show");
    g_welcome_presentation_ready = true;
}

void ShutdownWatchman() {
    g_shutting_down = true;
    tm_set_widget_command_target(nullptr, 0, 0);
    tm_restore_taskbar_layout();
    if (IsWindow(g_main_hwnd)) DestroyWindow(g_main_hwnd);
    StopWidgetHost();
    if (IsWindow(g_floating_monitor_hwnd)) DestroyWindow(g_floating_monitor_hwnd);
    delete g_engine; // Stop/join/flush is idempotent, including partial startup.
    g_engine = nullptr;
    delete g_renderer;
    g_renderer = nullptr;
    // A shell call can outlive its HWND. Join before the final delete so an
    // in-flight add cannot recreate an orphan tray icon after removal. History
    // is already flushed; no shell wait gates startup or widget presentation.
    if (g_tray_worker) g_tray_worker->Stop();
    if (g_main_hwnd) RemoveTrayIcon(g_main_hwnd);
    // Monitoring/history are flushed before joining optional network work.
    g_update_worker.Stop();
    // Flush monitoring before joining an unrelated native registration RPC.
    // Still drain the newest saved preference; never detach a COM worker.
    g_startup_registration_worker.Stop();
    PollStartupRegistration(nullptr);
}

int WINAPI wWinMain(_In_ HINSTANCE hInstance, _In_opt_ HINSTANCE hPrevInstance, _In_ LPWSTR lpCmdLine, _In_ int nCmdShow) {
    UNREFERENCED_PARAMETER(hPrevInstance);
    UNREFERENCED_PARAMETER(lpCmdLine);
    const uint64_t process_started_at_ms = GetTickCount64();
    int argument_count = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argument_count);
    std::vector<std::wstring> arguments;
    if (argv) {
        for (int index = 0; index < argument_count; ++index) arguments.emplace_back(argv[index]);
        LocalFree(argv);
    }
#ifdef WATCHMAN_INSTALLED
    if (std::find(arguments.begin(), arguments.end(), L"--uninstall-cleanup") != arguments.end()) {
        const auto result = WatchmanStartup::ApplyForCurrentUser({0, false, false, {}});
        return result.error ? 2 : 0;
    }
#endif
    const auto launch = WatchmanRuntime::ParseArguments(arguments);
    if (launch.replace_pid && launch.replace_pid != GetCurrentProcessId()) {
        HANDLE previous = OpenProcess(SYNCHRONIZE, FALSE, launch.replace_pid);
        if (previous) {
            const DWORD wait = WaitForSingleObject(previous, 15000);
            CloseHandle(previous);
            if (wait != WAIT_OBJECT_0) {
                MessageBoxW(nullptr, L"The previous Watchman instance is still shutting down. Wait for it to exit, then open Watchman again.",
                    L"Watchman restart", MB_OK | MB_ICONWARNING);
                return 1;
            }
        } else if (GetLastError() != ERROR_INVALID_PARAMETER) return 1;
    }
    InstanceGuard instance;
    if (!instance.Acquire()) {
        if (instance.Existing()) {
            if (!launch.startup) {
                // The class is the stable identity; a caption can be localized
                // or changed without breaking second-launch tray recovery.
                HWND existing = FindWindowW(L"WatchmanWindowClass", nullptr);
                if (existing) {
                    DWORD pid = 0;
                    GetWindowThreadProcessId(existing, &pid);
#ifdef WATCHMAN_TASKBAR_PREVIEW
                    // Do not silently activate the installed app and pretend the
                    // preview started: the shared instance guard spans builds.
                    wchar_t other_path[32768]{}, this_path[32768]{};
                    DWORD other_length = 32768;
                    HANDLE other = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
                    const bool other_known = other && QueryFullProcessImageNameW(other, 0, other_path, &other_length);
                    if (other) CloseHandle(other);
                    const DWORD this_length = GetModuleFileNameW(nullptr, this_path, 32768);
                    if (!other_known || !this_length || _wcsicmp(other_path, this_path) != 0) {
                        MessageBoxW(nullptr, L"Another Watchman is already running. Exit it from its tray menu, then open the TEST build again. Nothing was uninstalled.", L"Watchman TEST build", MB_OK | MB_ICONINFORMATION);
                        return 0;
                    }
#endif
                    AllowSetForegroundWindow(pid);
                    PostMessageW(existing, WM_WATCHMAN_ACTIVATE, 0, 0);
                } else MessageBoxW(nullptr, L"Watchman is already starting. Use its tray icon once startup completes.", L"Watchman", MB_OK | MB_ICONINFORMATION);
            }
            return 0;
        }
        MessageBoxW(nullptr, L"Watchman could not establish its single-instance guard. No monitoring was started.", L"Watchman", MB_OK | MB_ICONERROR);
        return 1;
    }

#ifdef WATCHMAN_INSTALLED
    // Migration-only mode exercises the same profile conversion without starting services.
    const bool migrate_only = std::find(arguments.begin(), arguments.end(), L"--migrate-only") != arguments.end();
    try { PrepareNativeProfile(); }
    catch (const std::exception& error) {
        if (!migrate_only) MessageBoxA(nullptr, error.what(), "Watchman could not prepare this profile. Original files retained.", MB_ICONERROR);
        return 2;
    }
    if (migrate_only) return 0;
#endif
    // Record only after owning the guard: duplicate launches must not open a
    // competing stream and overwrite the running instance's transition log.
    // Keep the original entry timestamp, including any replacement wait.
    WatchmanStartupDiagnostics::RecordAt("process", launch.startup ? "quiet-launch" : "interactive-launch",
                                         process_started_at_ms);

    WatchmanStartupDiagnostics::Record("process", "profile-ready");
    const HRESULT com_initialize_result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool com_initialized = SUCCEEDED(com_initialize_result);
    WatchmanFonts::GdiRegistration bundled_gdi_fonts;
    struct RuntimeCleanup {
        bool com;
        bool winsock = false;
        ~RuntimeCleanup() {
            ShutdownWatchman();
            if (winsock) WSACleanup();
            if (com) CoUninitialize();
        }
    } runtime_cleanup{com_initialized};

    // GDI's layered taskbar fallback also uses the embedded fonts in memory.
    // DirectWrite owns its own explicit resource collection in each renderer.
    if (FAILED(bundled_gdi_fonts.Initialize(hInstance))) {
        OutputDebugStringW(L"Watchman: could not register embedded fonts for the GDI fallback.\n");
    }

    // Settings are intentionally loaded before the engine so the taskbar
    // widget can appear without waiting for storage, app tracking, or WMI.
    g_renderer = new AppRenderer();
    g_renderer->LoadSettings();
    WatchmanStartupDiagnostics::Record("ui", "settings-ready");
    // Startup reconciliation starts only after the widget/tray/loop are ready.
    // Task Scheduler RPC and all registration I/O belong to a separate owner,
    // not this pre-widget window-thread path. Existing saved Off is respected.

    // 1. Register Main Window Class
    // The class and window borrow these handles for the whole message loop.
    const auto large_icon = LoadWatchmanIcon(hInstance, GetSystemMetrics(SM_CXICON));
    const auto small_icon = LoadWatchmanIcon(hInstance, GetSystemMetrics(SM_CXSMICON));
    WNDCLASSEXW wcex = {};
    wcex.cbSize = sizeof(WNDCLASSEXW);
    wcex.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wcex.lpfnWndProc = WndProc;
    wcex.hInstance = hInstance;
    wcex.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wcex.hIcon = large_icon ? large_icon.get() : LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
    wcex.hIconSm = small_icon ? small_icon.get() : wcex.hIcon;
    wcex.hbrBackground = nullptr; // Let Direct2D/DWM draw background
    wcex.lpszClassName = L"WatchmanWindowClass";
    RegisterClassExW(&wcex);

    // 2. Register Widget Window Class
    WNDCLASSEXW wcex_widget = {};
    wcex_widget.cbSize = sizeof(WNDCLASSEXW);
    wcex_widget.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wcex_widget.lpfnWndProc = WidgetWndProc;
    wcex_widget.hInstance = hInstance;
    wcex_widget.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wcex_widget.hbrBackground = nullptr;
    wcex_widget.lpszClassName = L"WatchmanWidgetClass";
    RegisterClassExW(&wcex_widget);

    // Keep the larger, readable default inside the available desktop, including
    // laptop screens with short work areas. These are final on-screen dimensions.
    RECT main_work_area{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &main_work_area, 0);
    const auto main_size = UIStyle::InitialWindowSize(
        main_work_area.right - main_work_area.left, main_work_area.bottom - main_work_area.top);
    g_main_hwnd = CreateWindowExW(
        WatchmanWindowLifecycle::MainExStyle,
        L"WatchmanWindowClass",
        L"WATCHMAN",
        WatchmanWindowLifecycle::MainStyle,
        main_work_area.left + (main_work_area.right - main_work_area.left - main_size.width) / 2,
        main_work_area.top + (main_work_area.bottom - main_work_area.top - main_size.height) / 2,
        main_size.width, main_size.height,
        nullptr, nullptr, hInstance, nullptr
    );

    if (!g_main_hwnd) {
        return FALSE;
    }

    // The embedded widget's hook posts commands straight to this UI thread.
    tm_set_widget_command_target(
        g_main_hwnd,
        WM_WATCHMAN_WIDGET_MENU,
        WM_WATCHMAN_WIDGET_DATA
    );

    // Try the widget as soon as its hidden message target exists. It can
    // show placeholders before Winsock, monitoring and the floating window.
    // Never create the child with a null repaint/recovery target.
    WatchmanStartupDiagnostics::Record("widget", "first-attempt");
    UpdateWidgetState(true);

    WSADATA wsaData{};
    runtime_cleanup.winsock = WSAStartup(MAKEWORD(2, 2), &wsaData) == 0;
    WNDCLASSEXW wcex_floating = {};
    wcex_floating.cbSize = sizeof(WNDCLASSEXW);
    wcex_floating.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wcex_floating.lpfnWndProc = FloatingMonitorWndProc;
    wcex_floating.hInstance = hInstance;
    wcex_floating.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wcex_floating.hbrBackground = nullptr;
    wcex_floating.lpszClassName = L"WatchmanFloatingMonitorClass";
    RegisterClassExW(&wcex_floating);

    g_floating_monitor_hwnd = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_LAYERED,
        L"WatchmanFloatingMonitorClass",
        L"Watchman Mini Monitor",
        WS_POPUP,
        0, 0, GetFloatingMonitorPreferredWidth(), GetFloatingMonitorPreferredHeight(),
        nullptr, nullptr, hInstance, nullptr
    );

    // Construction and Start only publish lightweight state/create a worker.
    // Storage, ETW, PDH and adapter setup run on that owned worker.
    g_engine = new WatchmanEngine();
#ifdef WATCHMAN_LICENSE_ACTIVATION
    g_engine->SetMonitoringSeconds(g_renderer->MonitoringSeconds());
#endif
    g_engine->SetNetworkAdapterId(g_renderer->GetNetworkAdapterId());
    g_engine->Start();

    SendMessageW(g_main_hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(wcex.hIcon));
    SendMessageW(g_main_hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(wcex.hIconSm));

    PreferNativeRoundedCorners(g_main_hwnd);
    ApplyMainWindowCorners(
        g_main_hwnd,
        main_size.width,
        main_size.height
    );

    ApplyMainWindowTheme(g_main_hwnd);

    // Main D2D/DWrite/fonts/logo are lazy: the first visible dashboard paint
    // initializes them. A quiet sign-in needs only the independent widgets.

    // Only this payload-free restore message crosses the elevation boundary.
    ChangeWindowMessageFilterEx(g_main_hwnd, WM_WATCHMAN_ACTIVATE, MSGFLT_ALLOW, nullptr);
    if (WM_TASKBAR_CREATED) ChangeWindowMessageFilterEx(g_main_hwnd, WM_TASKBAR_CREATED, MSGFLT_ALLOW, nullptr);
    PresentMainWindowForLaunch(launch, nCmdShow);

    UpdateFloatingMonitorState(false);

    // Timer 1 animates only the visible, restored foreground main window.
    UpdateMainUiActivity(g_main_hwnd, IsWindowVisible(g_main_hwnd) != FALSE,
        IsIconic(g_main_hwnd) != FALSE, GetForegroundWindow() == g_main_hwnd);
    // Timer 2: Stats Update loop (1000ms = 1s)
    SetTimer(g_main_hwnd, 2, 1000, nullptr);
    // Match TrafficMonitor: quick shell-layout checks with no widget redraw.
    SetTimer(g_main_hwnd, 3, 100, nullptr);

    WatchmanStartupDiagnostics::Record("ui", "message-loop-ready");
    g_update_schedule = WatchmanUpdates::Schedule(GetTickCount64());
    RequestStartupRegistration(g_renderer->IsAutostartEnabled(), false);
    // Main Message Loop
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    return static_cast<int>(msg.wParam);
}

void PaintWidget(HWND hwnd) {
    if (!g_renderer || hwnd != g_widget_hwnd || g_shutting_down || !g_renderer->IsWidgetEnabled() ||
        !IsWidgetHost(hwnd) || !IsWindowVisible(hwnd)) return;
    const DashboardSnapshot snapshot = GetDisplayDashboardSnapshot();
    g_renderer->AllowWidgetGpuRetry((!g_engine || !g_engine->IsSpeedTestRunning()) &&
        (!IsWindowVisible(g_main_hwnd) || GetForegroundWindow() != g_main_hwnd));
    g_renderer->RenderWidget(hwnd, snapshot);
    const auto paint = g_renderer->GetWidgetPaintResult();
    static bool first_frame_recorded = false;
    if (!first_frame_recorded && paint.success && paint.submitted) {
        first_frame_recorded = true;
        WatchmanStartupDiagnostics::Record("widget", "first-frame");
    }
    if (g_awaiting_hidden_widget_frame && !IsWindowVisible(g_main_hwnd) &&
        snapshot.sample_sequence > g_dashboard_hidden_at_sample && paint.success && paint.submitted) {
        g_awaiting_hidden_widget_frame = false;
        WatchmanStartupDiagnostics::Record("widget", "measurement-after-dashboard-hide");
    }
}

void UpdateWidgetState(bool force_reembed) {
    if (!g_renderer || g_shutting_down || !IsWindow(g_main_hwnd)) return;
    struct RetryCompletion {
        ~RetryCompletion() { g_widget_retry.Complete(g_widget_result, GetTickCount64()); }
    } retry_completion;
    const bool enabled = g_renderer->IsWidgetEnabled();

    const auto hide_and_restore = [] {
        if (IsWidgetHost(g_widget_hwnd) && IsWindowVisible(g_widget_hwnd)) {
            ShowWindow(g_widget_hwnd, SW_HIDE);
            g_renderer->InvalidateWidgetFrame();
        }
        g_widget_cleanup_pending = tm_restore_taskbar_layout() == 0;
    };
    const auto hide_with_result = [&](Result result) {
        hide_and_restore();
        SetWidgetResult(g_widget_cleanup_pending ? tm_get_widget_result() : result);
    };

    // Disable and deliberate shutdown never create replacement windows.
    if (!enabled) {
        hide_with_result({Status::Disabled, 0});
        return;
    }

    if (!IsWidgetHost(g_widget_hwnd)) {
        g_widget_hwnd = nullptr;
        g_widget_binding_reset_pending = true;
    }
    if (g_widget_cleanup_pending || g_widget_binding_reset_pending) {
        if (IsWidgetHost(g_widget_hwnd)) ShowWindow(g_widget_hwnd, SW_HIDE);
        if (!tm_reset_taskbar_binding()) {
            g_widget_cleanup_pending = true;
            SetWidgetResult(tm_get_widget_result());
            return;
        }
        g_widget_cleanup_pending = false;
        g_widget_binding_reset_pending = false;
        // New shell/new host needs a new graphics target, even when the
        // dashboard sample is byte-for-byte identical to the previous frame.
        g_renderer->ResetWidgetHost();
        force_reembed = true;
    }

    TaskbarMetrics metrics{};
    const bool has_metrics = tm_get_taskbar_metrics(&metrics) != 0;
    const Result metrics_result = tm_get_widget_result();
    const bool host_ready = WatchmanWidgetRuntime::EnsureHost(g_widget_hwnd, enabled, g_shutting_down,
        IsWidgetHost, [&] {
            const auto size = GetWidgetPreferredSize(metrics);
            const HWND host = CreateWidgetHost(g_main_hwnd, size.width, size.height);
            if (host) WatchmanStartupDiagnostics::Record("widget", "host-created");
            return host;
        });
    if (!host_ready) {
        const DWORD error = GetLastError();
        SetWidgetResult({Status::AttachFailed, error ? error : ERROR_INVALID_WINDOW_HANDLE});
        return;
    }
    // Keep a local non-null HWND across native calls. A reentrant shell
    // destruction may clear the global; never turn InvalidateRect(NULL) into
    // a desktop-wide repaint or report the old surface as a ready new host.
    const HWND host = g_widget_hwnd;
    const bool metrics_changed = has_metrics && ApplyWidgetTaskbarMetrics(host, metrics);
    if (!has_metrics) {
        hide_with_result(metrics_result);
        return;
    }

    int visible = 1;
    if (tm_should_widget_be_visible(host, g_main_hwnd, &visible) && !visible) {
        hide_with_result({Status::HiddenFullscreen, 0});
        return;
    }

    const HWND old_parent = GetParent(host);
    RECT old_rect{};
    GetWindowRect(host, &old_rect);
    TaskbarPlacement placement{};
    const auto size = GetWidgetPreferredSize(metrics);
    if (!tm_embed_widget(host, size.width, size.height, &placement)) {
        const auto result = tm_get_widget_result(); // capture before cleanup
        hide_with_result(result);
        return;
    }
    if (!IsWidgetHost(host) || g_widget_hwnd != host) {
        SetWidgetResult({Status::AttachFailed, ERROR_INVALID_WINDOW_HANDLE});
        return;
    }
    const bool reparented = old_parent != GetParent(host);
    const bool moved = old_rect.left != placement.x || old_rect.top != placement.y ||
        old_rect.right - old_rect.left != placement.width || old_rect.bottom - old_rect.top != placement.height;
    if (reparented) g_renderer->ResetWidgetHost();
    if (!tm_apply_widget_styles(host)) {
        hide_with_result(tm_get_widget_result());
        return;
    }

    const bool showing = !IsWindowVisible(host);
    if (showing || force_reembed || metrics_changed || reparented || moved) {
        g_renderer->InvalidateWidgetFrame();
        InvalidateRect(host, nullptr, FALSE);
        if (showing) ShowWindow(host, SW_SHOWNOACTIVATE);
        // Obtain an actual checked submission, not just a pending WM_PAINT.
        PaintWidget(host);
    }
    if (!IsWidgetHost(host) || g_widget_hwnd != host) {
        SetWidgetResult({Status::AttachFailed, ERROR_INVALID_WINDOW_HANDLE});
        return;
    }
    const auto paint = g_renderer->GetWidgetPaintResult();
    SetWidgetResult({paint.success ? Status::Ready : paint.backend == WatchmanWidgetRuntime::Backend::None
        ? Status::WaitingForFrame : Status::RenderFailed, paint.error});
}

#ifdef WATCHMAN_STARTUP_RECOVERY_TESTING
WatchmanWidgetRuntime::Result WatchmanWidgetStatusForTest() { return g_widget_result; }
bool WatchmanTrayRegisteredForTest() { return g_tray_retry.Ready(); }
bool WatchmanTrayPendingForTest() { return g_tray_retry.Pending(); }
uint64_t WatchmanTrayRetryAtForTest() { return g_tray_retry.Next(); }
void WatchmanTickTrayForTest(uint64_t now) { TickTrayRegistration(g_main_hwnd, now); }
void WatchmanJoinTrayForTest() { if (g_tray_worker) g_tray_worker->Stop(); }
#endif

void UpdateFloatingMonitorState(bool reset_position) {
    if (!g_floating_monitor_hwnd || !g_renderer) {
        return;
    }

    const int width = GetFloatingMonitorPreferredWidth();
    const int height = GetFloatingMonitorPreferredHeight();
    const int saved_x = g_renderer->GetFloatingMonitorX();
    const int saved_y = g_renderer->GetFloatingMonitorY();
    const POINT position = reset_position || saved_x == INT_MIN || saved_y == INT_MIN
        ? GetFloatingMonitorDefaultPosition(width, height)
        : BoundFloatingMonitorPosition(POINT{saved_x, saved_y}, width, height);
    if (position.x != saved_x || position.y != saved_y) {
        g_renderer->SetFloatingMonitorPosition(position.x, position.y);
        g_renderer->SaveSettings();
    }

    if (!g_renderer->IsFloatingMonitorEnabled()) {
        if (IsWindowVisible(g_floating_monitor_hwnd)) {
            ShowWindow(g_floating_monitor_hwnd, SW_HIDE);
        }
        return;
    }

    const LONG_PTR current_style = GetWindowLongPtrW(g_floating_monitor_hwnd, GWL_EXSTYLE);
    LONG_PTR ex_style = current_style | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED;
    if (g_renderer->IsFloatingMonitorClickThrough()) {
        ex_style |= WS_EX_TRANSPARENT;
    } else {
        ex_style &= ~static_cast<LONG_PTR>(WS_EX_TRANSPARENT);
    }
    const bool style_changed = current_style != ex_style;
    if (style_changed) {
        SetWindowLongPtrW(g_floating_monitor_hwnd, GWL_EXSTYLE, ex_style);
    }

    RECT current_rect{};
    const bool bounds_changed = !GetWindowRect(g_floating_monitor_hwnd, &current_rect) ||
        current_rect.left != position.x || current_rect.top != position.y ||
        current_rect.right - current_rect.left != width || current_rect.bottom - current_rect.top != height;
    const bool topmost_changed = ((current_style & WS_EX_TOPMOST) != 0) !=
        g_renderer->IsFloatingMonitorAlwaysOnTop();
    if (bounds_changed || style_changed || topmost_changed || !IsWindowVisible(g_floating_monitor_hwnd)) {
        SetWindowPos(
            g_floating_monitor_hwnd,
            g_renderer->IsFloatingMonitorAlwaysOnTop() ? HWND_TOPMOST : HWND_NOTOPMOST,
            position.x, position.y, width, height,
            SWP_NOACTIVATE | SWP_SHOWWINDOW | (style_changed ? SWP_FRAMECHANGED : 0)
        );
    }
    // The renderer owns per-pixel alpha and overall opacity through UpdateLayeredWindow.
    InvalidateRect(g_floating_monitor_hwnd, nullptr, FALSE);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    static bool previous_press_was_welcome = false;
    if (WM_TASKBAR_CREATED && message == WM_TASKBAR_CREATED) {
        if (g_shutting_down) return 0;
        // Explorer can broadcast before its tray is ready. Recover registration
        // off-thread without opening, restoring, or focusing the dashboard.
        g_tray_retry.Invalidate();
        TickTrayRegistration(hwnd, GetTickCount64());
        WatchmanStartupDiagnostics::Record("shell", "taskbar-created");
        g_widget_binding_reset_pending = true;
        UpdateWidgetState(true);
        return 0;
    }
    switch (message) {
    case WM_NCCALCSIZE:
        // Preserve WS_THICKFRAME for native resize, snap, and shadow behavior,
        // but let Watchman's client surface occupy that otherwise invisible frame.
        return 0;

    case WM_NCACTIVATE:
        // Keep the custom titlebar when Explorer activates the app.
        return DefWindowProcW(hwnd, message, wParam, -1);
    case WM_NCHITTEST:
        // No invisible native caption buttons over Watchman's own controls.
        return HitTestMainWindowFrame(hwnd, lParam);

    case WM_KEYDOWN:
        if (g_renderer && g_renderer->Popup().Open()) {
            const bool repeated = (static_cast<ULONG_PTR>(lParam) & (1ULL << 30)) != 0;
            if (!repeated || (wParam != VK_RETURN && wParam != VK_SPACE))
                g_renderer->Popup().Key(hwnd, wParam);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (g_renderer && g_renderer->MainGraphicsUnavailable()) {
            if (wParam == VK_ESCAPE) PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return 0; // No keyboard actions on an invisible modal/page.
        }
        if (g_renderer && g_renderer->IsUpdatePromptOpen()) {
            if ((static_cast<ULONG_PTR>(lParam) & (1ULL << 30)) == 0)
                g_renderer->HandleUpdatePromptKeyDown(hwnd, wParam, (GetKeyState(VK_SHIFT) & 0x8000) != 0);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (g_renderer && g_renderer->IsWelcomeTourOpen()) {
            // Holding Enter/right arrow must not skip through several pages.
            if ((static_cast<ULONG_PTR>(lParam) & (1ULL << 30)) == 0) {
                g_renderer->HandleWelcomeTourKeyDown(wParam, (GetKeyState(VK_SHIFT) & 0x8000) != 0);
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (g_renderer && wParam == VK_F1) {
            g_renderer->OpenWelcomeTour();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
#if defined(WATCHMAN_LICENSE_PREVIEW) || defined(WATCHMAN_LICENSE_ACTIVATION)
        if (g_renderer && (wParam != VK_RETURN || !(static_cast<ULONG_PTR>(lParam) & (1ULL << 30))) &&
            g_renderer->HandleLicenseKey(hwnd,wParam)) {
            InvalidateRect(hwnd,nullptr,FALSE);
            return 0;
        }
#endif
        if (g_renderer && g_renderer->HandleSettingsNumericKeyDown(wParam)) {
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        break;

    case WM_CHAR:
        if (g_renderer && g_renderer->Popup().Open()) {
            g_renderer->Popup().Character(static_cast<wchar_t>(wParam));
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (g_renderer && (g_renderer->MainGraphicsUnavailable() ||
                g_renderer->IsUpdatePromptOpen() || g_renderer->IsWelcomeTourOpen())) return 0;
#if defined(WATCHMAN_LICENSE_PREVIEW) || defined(WATCHMAN_LICENSE_ACTIVATION)
        if (g_renderer && g_renderer->HandleLicenseCharacter(static_cast<wchar_t>(wParam))) {
            InvalidateRect(hwnd,nullptr,FALSE);
            return 0;
        }
#endif
        if (g_renderer && g_renderer->HandleSettingsNumericCharacter(static_cast<wchar_t>(wParam))) {
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        break;

    case WM_TIMER:
        if (wParam == 1) {
            if (IsWindowVisible(hwnd) && !IsIconic(hwnd) && GetForegroundWindow() == hwnd) {
                g_pointer_redraw_pending = false;
                InvalidateRect(hwnd, nullptr, FALSE);
            } else UpdateMainUiActivity(hwnd, IsWindowVisible(hwnd) != FALSE,
                IsIconic(hwnd) != FALSE, GetForegroundWindow() == hwnd);
        }
        else if (wParam == 2) {
#if defined(WATCHMAN_LICENSE_PREVIEW) || defined(WATCHMAN_LICENSE_ACTIVATION)
            if (g_renderer) g_renderer->RefreshLicensePreview();
#endif
#ifdef WATCHMAN_LICENSE_ACTIVATION
            if (g_engine && g_renderer) g_engine->SetMonitoringSeconds(g_renderer->MonitoringSeconds());
#endif
            // All three surfaces consume one immutable copy of the engine sample.
            RefreshDisplayDashboardSnapshot();
            if (g_awaiting_hidden_widget_frame && !IsWindowVisible(hwnd) &&
                g_display_dashboard_snapshot.sample_sequence > g_dashboard_hidden_at_sample && g_renderer)
                g_renderer->InvalidateWidgetFrame(); // One new accepted sample after the visibility transition.
            TickUpdates(hwnd);
            if (g_engine && g_engine->MonitoringAllowed()) EvaluateWarningNotifications(hwnd);
            if (g_floating_monitor_hwnd && IsWindowVisible(g_floating_monitor_hwnd)) {
                InvalidateRect(g_floating_monitor_hwnd, nullptr, FALSE);
            }

            // We just need to trigger a Wi-Fi refresh command if needed.
            const bool is_network_tab_active =
                IsWindowVisible(hwnd) && !IsIconic(hwnd) &&
                (g_renderer->GetActiveTab() == ActiveTab::Network);
            static bool was_network_tab_active = false;
            static ULONGLONG last_wifi_refresh = 0;
            ULONGLONG now = GetTickCount64();

            if (is_network_tab_active != was_network_tab_active) {
                g_engine->SetNetworkHealthActive(is_network_tab_active);
            }

            if (is_network_tab_active) {
                if (!was_network_tab_active || (now - last_wifi_refresh > 1200000)) {
                    g_engine->RefreshNetworkDetails();
                    last_wifi_refresh = now;
                }
            }
            was_network_tab_active = is_network_tab_active;

            if (IsWindowVisible(hwnd) && !IsIconic(hwnd)) {
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            // Refresh on the renderer's own thread. Explorer can coalesce or
            // suppress child WM_PAINT messages while the dashboard is hidden.
            // Keep WM_PAINT for unsolicited exposure and layout changes.
            PaintWidget(g_widget_hwnd);
        }
        else if (wParam == 3) {
            PollStartupRegistration(hwnd);
            const uint64_t now = GetTickCount64();
            TickTrayRegistration(hwnd, now);
            if (g_display_recovery.Due(now)) {
                if (g_display_recovery.Consume()) {
                    g_widget_binding_reset_pending = true;
                    if (g_renderer) g_renderer->ReleaseMainWindowResources();
                    if (IsWindowVisible(hwnd) && !IsIconic(hwnd)) InvalidateRect(hwnd, nullptr, FALSE);
                }
                g_widget_retry.Wake();
                UpdateWidgetState(true);
                UpdateFloatingMonitorState(false);
            } else if (g_widget_retry.Due(now)) UpdateWidgetState(false);

            if (tm_take_widget_context_menu_request()) {
                PostMessageW(hwnd, WM_WATCHMAN_WIDGET_MENU, 0, 0);
            }
            if (tm_take_widget_double_click_request()) {
                PostMessageW(hwnd, WM_WATCHMAN_WIDGET_DATA, 0, 0);
            }
        }
        break;
    case WM_SHOWWINDOW:
        // WM_SHOWWINDOW precedes the visibility change, so use the requested state.
        UpdateMainUiActivity(hwnd, wParam != FALSE, IsIconic(hwnd) != FALSE, GetForegroundWindow() == hwnd);
        if (wParam && g_welcome_presentation_ready && g_renderer) {
            g_renderer->OfferWelcomeTour(true);
            g_renderer->OfferUpdatePrompt(GetForegroundWindow() == hwnd && !IsIconic(hwnd));
        }
        break;
    case WM_ACTIVATE:
        if (LOWORD(wParam) == WA_INACTIVE && g_renderer) g_renderer->Popup().Close();
        UpdateMainUiActivity(hwnd, IsWindowVisible(hwnd) != FALSE, HIWORD(wParam) != 0,
            LOWORD(wParam) != WA_INACTIVE);
        if (LOWORD(wParam) != WA_INACTIVE) {
            if (g_welcome_presentation_ready && g_renderer) {
                g_renderer->OfferWelcomeTour(true);
                g_renderer->OfferUpdatePrompt(HIWORD(wParam) == 0);
            }
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        break;
    case WM_CANCELMODE:
        EndMenu();
        break;
    case WM_WATCHMAN_PAINT_WIDGET:
        PaintWidget(reinterpret_cast<HWND>(wParam));
        return 0;
    case WM_WATCHMAN_RECOVER_WIDGET:
        if (g_shutting_down || reinterpret_cast<HWND>(wParam) != g_widget_hwnd ||
            IsWidgetHost(g_widget_hwnd)) return 0;
        StopWidgetHost();
        g_widget_binding_reset_pending = true;
        g_widget_retry.Wake();
        UpdateWidgetState(true);
        UpdateFloatingMonitorState(false);
        break;
    case WM_WATCHMAN_DISPLAY_RECOVERY:
        g_display_recovery.Request(GetTickCount64(), true);
        break;
    case WM_WATCHMAN_WIDGET_MENU:
        ShowWidgetContextMenu(hwnd);
        break;
    case WM_WATCHMAN_WIDGET_DATA:
        if (!g_renderer) break;
#if defined(WATCHMAN_LICENSE_PREVIEW) || defined(WATCHMAN_LICENSE_ACTIVATION)
        if (g_renderer->LicensePaused()) {
            g_renderer->OpenLicensePreview();
        } else
#endif
        {
            g_renderer->DismissSettings();
            g_renderer->SetActiveTab(ActiveTab::Data);
        }
        WatchmanWindowLifecycle::OpenFromWidget(hwnd);
        break;
    case WM_WATCHMAN_ACTIVATE:
        if (g_main_hwnd) {
            if (g_renderer) g_renderer->OfferWelcomeTour(true);
            ShowWindow(g_main_hwnd, SW_RESTORE);
            SetForegroundWindow(g_main_hwnd);
        }
        break;
    case WM_PAINT:
        {
            PAINTSTRUCT ps;
            BeginPaint(hwnd, &ps);
            
            if (g_renderer && g_engine && IsWindowVisible(hwnd) && !IsIconic(hwnd)) {
                const ActiveTab tab = g_renderer->GetActiveTab();
                const auto& dash = GetDisplayDashboardSnapshot();
                static uint64_t network_sequence = UINT64_MAX, app_sequence = UINT64_MAX, history_sequence = UINT64_MAX;
                static NetworkSnapshot net;
                static AppActivitySnapshot app;
                static TrafficHistorySnapshot hist;
                if (network_sequence != dash.sample_sequence) {
                    net = g_engine->GetNetworkSnapshot(); network_sequence = dash.sample_sequence;
                }
                SpeedTestSnapshot speed;
                DiagnosticsSnapshot diagnostics;
                if (tab == ActiveTab::Apps && app_sequence != dash.sample_sequence) {
                    app = g_engine->GetAppActivitySnapshot(); app_sequence = dash.sample_sequence;
                }
                if ((tab == ActiveTab::Dashboard || tab == ActiveTab::Data || tab == ActiveTab::Tools) &&
                    history_sequence != dash.sample_sequence) {
                    hist = g_engine->GetTrafficHistorySnapshot(); history_sequence = dash.sample_sequence;
                }
                if (tab == ActiveTab::Network) {
                    speed = g_engine->GetSpeedTestSnapshot();
                    static SpeedTestPhase shown_speed_phase = SpeedTestPhase::Idle;
                    if (shown_speed_phase != speed.phase) {
                        shown_speed_phase = speed.phase;
                        // No endpoints, IPs, measurements or traffic totals in the log.
                        WatchmanStartupDiagnostics::Record("speed-ui", SpeedTestPhaseName(speed.phase));
                    }
                }
                if (tab == ActiveTab::Tools && !g_renderer->IsSettingsOpen()) diagnostics = g_engine->GetDiagnosticsSnapshot();

                g_renderer->SetRuntimeStatus(GetMonitoringStatus(false));
                g_renderer->Render(
                    hwnd,
                    dash,
                    net,
                    app,
                    hist,
                    speed,
                    diagnostics
                );
            }
            
            EndPaint(hwnd, &ps);
            UpdateMainUiActivity(hwnd, IsWindowVisible(hwnd) != FALSE,
                IsIconic(hwnd) != FALSE, GetForegroundWindow() == hwnd);
        }
        break;

    case WM_CTLCOLOREDIT:
        if (g_renderer && g_renderer->GetEffectiveTheme() == ThemeMode::Dark) {
            HDC edit_dc = reinterpret_cast<HDC>(wParam);
            SetTextColor(edit_dc, RGB(255, 255, 255));
            SetBkColor(edit_dc, RGB(0, 0, 0));
            SetDCBrushColor(edit_dc, RGB(0, 0, 0));
            return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);

    case WM_GETMINMAXINFO: {
        auto* minmax = reinterpret_cast<MINMAXINFO*>(lParam);
        MONITORINFO monitor{sizeof(MONITORINFO)};
        const bool have_work_area = GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor) != FALSE;
        if (have_work_area) {
            // A full-client frame has no non-client border to extend off-screen.
            minmax->ptMaxPosition = {monitor.rcWork.left - monitor.rcMonitor.left,
                                     monitor.rcWork.top - monitor.rcMonitor.top};
            minmax->ptMaxSize = {monitor.rcWork.right - monitor.rcWork.left,
                                 monitor.rcWork.bottom - monitor.rcWork.top};
        }
        minmax->ptMinTrackSize.x = have_work_area
            ? (std::min)(static_cast<LONG>(UIStyle::MIN_WINDOW_WIDTH), monitor.rcWork.right - monitor.rcWork.left)
            : static_cast<LONG>(UIStyle::MIN_WINDOW_WIDTH);
        minmax->ptMinTrackSize.y = have_work_area
            ? (std::min)(static_cast<LONG>(UIStyle::MIN_WINDOW_HEIGHT), monitor.rcWork.bottom - monitor.rcWork.top)
            : static_cast<LONG>(UIStyle::MIN_WINDOW_HEIGHT);
        return 0;
    }

    case WM_SIZE:
        UpdateMainUiActivity(hwnd, IsWindowVisible(hwnd) != FALSE, wParam == SIZE_MINIMIZED,
            GetForegroundWindow() == hwnd);
        if (wParam != SIZE_MINIMIZED && LOWORD(lParam) > 0 && HIWORD(lParam) > 0) {
            ApplyMainWindowCorners(hwnd, LOWORD(lParam), HIWORD(lParam));
            if (g_renderer) g_renderer->Resize(LOWORD(lParam), HIWORD(lParam));
        }
        break;

    case WM_MOUSEMOVE:
        if (g_renderer) {
            TRACKMOUSEEVENT tracking{sizeof(TRACKMOUSEEVENT), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tracking);
            int x = static_cast<short>(LOWORD(lParam));
            int y = static_cast<short>(HIWORD(lParam));
            if (g_renderer->Popup().Open()) g_renderer->Popup().Move(float(x), float(y));
            else g_renderer->OnMouseMove(x, y);
            RequestPointerRepaint(hwnd);
        }
        break;

    case WM_LBUTTONUP:
        if (GetCapture() == hwnd) ReleaseCapture();
        break;

    case WM_CAPTURECHANGED:
        if (g_renderer) {
            g_renderer->Popup().EndDrag();
            g_renderer->EndSettingsScroll();
        }
        break;

    case WM_MOUSELEAVE:
        if (g_renderer) {
            if (g_renderer->Popup().Open() && GetCapture() != hwnd) g_renderer->Popup().Move(-10000,-10000);
            g_renderer->OnMouseMove(-10000, -10000);
            RequestPointerRepaint(hwnd);
        }
        break;

    case WM_MOUSEWHEEL:
        if (g_renderer) {
            if (g_renderer->Popup().Open()) g_renderer->Popup().Wheel(GET_WHEEL_DELTA_WPARAM(wParam));
            else g_renderer->OnMouseWheel(GET_WHEEL_DELTA_WPARAM(wParam), GetForegroundWindow() == hwnd);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_RBUTTONUP:
        if (g_renderer && g_renderer->Popup().Open()) {
            g_renderer->Popup().Close();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (g_renderer) {
            if (const auto* app = g_renderer->AppAt(GET_X_LPARAM(lParam),GET_Y_LPARAM(lParam))) {
                ShowAppDetails(hwnd, *app);
                InvalidateRect(hwnd,nullptr,FALSE);
                return 0;
            }
        }
        break;

    case WM_XBUTTONUP:
        if (GET_XBUTTON_WPARAM(wParam) == XBUTTON1 && g_renderer && g_renderer->IsSettingsOpen() &&
            !g_renderer->MainGraphicsUnavailable() && !g_renderer->IsWelcomeTourOpen() &&
            !g_renderer->IsUpdatePromptOpen()) {
            if (g_renderer->Popup().Open()) g_renderer->Popup().Close();
            else g_renderer->DismissSettings();
            InvalidateRect(hwnd, nullptr, FALSE);
            return TRUE;
        }
        break;

    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        if (g_renderer && g_renderer->Popup().Open()) {
            if (message == WM_LBUTTONDOWN)
                g_renderer->Popup().Down(hwnd, float(GET_X_LPARAM(lParam)), float(GET_Y_LPARAM(lParam)));
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (g_renderer) {
            // A double-click message replaces the second button-down. Do not
            // discard it for theme/+/- controls, but never let the second half
            // of a tour click reach a control exposed by dismissing the tour.
            if (message == WM_LBUTTONDBLCLK && (previous_press_was_welcome ||
                    !g_renderer->IsRepeatablePrimaryControl(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)))) return 0;
            previous_press_was_welcome = g_renderer->IsWelcomeTourOpen() || g_renderer->IsUpdatePromptOpen();
            int x = static_cast<short>(LOWORD(lParam));
            int y = static_cast<short>(HIWORD(lParam));
            bool widget_was_enabled = g_renderer->IsWidgetEnabled();
            const TaskbarWidgetMode previous_widget_mode = g_renderer->GetWidgetMode();
            const auto previous_taskbar_font = g_renderer->GetTaskbarFont();
            bool autostart_was_enabled = g_renderer->IsAutostartEnabled();
            const std::wstring adapter_was_selected = g_renderer->GetNetworkAdapterId();
            const ThemeMode previous_theme = g_renderer->GetTheme();
            const bool welcome_was_open = g_renderer->IsWelcomeTourOpen();
            const bool update_was_open = g_renderer->IsUpdatePromptOpen();
            
            // Handle clicks and update theme/settings
            if (g_engine) {
                g_renderer->OnLButtonDown(hwnd, x, y, *g_engine);
            }

            if (g_renderer->TakeGpuPickerRequest()) ShowGpuPicker(hwnd);
            if (g_renderer->TakeNetworkAdapterPickerRequest()) {
                ShowNetworkAdapterPicker(hwnd);
            }
            if (g_renderer->TakeFloatingMonitorDisplayPickerRequest()) {
                ShowFloatingMonitorDisplayPicker(hwnd);
            }
            ToolsExportPicker tools_export_picker = ToolsExportPicker::None;
            if (g_renderer->TakeToolsExportPickerRequest(tools_export_picker)) {
                ShowToolsExportPicker(hwnd, tools_export_picker);
            }

            const bool update_check_requested = g_renderer->TakeUpdateCheckRequest();
            if (update_check_requested) RequestUpdateCheck(true);
            const bool preferences_applied = g_renderer->TakePreferencesApplyRequest();
            if (previous_theme != g_renderer->GetTheme()) ApplyMainWindowTheme(hwnd);
            
            InvalidateRect(hwnd, nullptr, FALSE);
            // Settings saves report their own persistence result.
            if (!welcome_was_open && !update_was_open && !update_check_requested &&
                !g_renderer->IsSettingsOpen()) g_renderer->SaveSettings();
            
            if (autostart_was_enabled != g_renderer->IsAutostartEnabled())
                RequestStartupRegistration(g_renderer->IsAutostartEnabled(), true);

            bool widget_changed =
                widget_was_enabled != g_renderer->IsWidgetEnabled() ||
                previous_widget_mode != g_renderer->GetWidgetMode() ||
                previous_taskbar_font != g_renderer->GetTaskbarFont();
            if (widget_changed) {
                UpdateWidgetState(true);
            }

            if (preferences_applied) {
                const std::wstring adapter_now_selected = g_renderer->GetNetworkAdapterId();
                if (_wcsicmp(adapter_was_selected.c_str(), adapter_now_selected.c_str()) != 0) {
                    g_engine->SetNetworkAdapterId(adapter_now_selected);
                    g_engine->RefreshNetworkDetails();
                }
                UpdateFloatingMonitorState(g_renderer->TakeFloatingMonitorResetPositionRequest());
                if (IsWidgetHost(g_widget_hwnd)) {
                    InvalidateRect(g_widget_hwnd, nullptr, FALSE);
                }
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        break;

    case WM_WATCHMAN_TRAY:
        if (LOWORD(lParam) == NIN_BALLOONUSERCLICK && g_update_balloon_active) {
            g_update_balloon_active = false;
            ShowWindow(g_main_hwnd, SW_RESTORE);
            SetForegroundWindow(g_main_hwnd);
            if (g_renderer) g_renderer->OfferUpdatePrompt(true, true);
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (LOWORD(lParam) == NIN_BALLOONHIDE || LOWORD(lParam) == NIN_BALLOONTIMEOUT) {
            g_update_balloon_active = false;
        } else if (LOWORD(lParam) == WM_LBUTTONDOWN) {
            // A double-click sends DOWN, UP, DBLCLK, UP. Handle the first
            // press only, then keep the traditional double-click to open.
            WatchmanWindowLifecycle::ToggleFromTray(hwnd);
        } else if (LOWORD(lParam) == WM_LBUTTONDBLCLK) {
            WatchmanWindowLifecycle::OpenFromTray(hwnd);
        } else if (LOWORD(lParam) == WM_RBUTTONUP || LOWORD(lParam) == WM_CONTEXTMENU) {
            ShowTrayMenu(hwnd);
        }
        break;

    case WM_CLOSE: {
        // This is an explicit Close, not automatic startup/shell recovery.
        // Retain the existing accessibility check before hiding the dashboard.
        // Invalidate asynchronous results so an older Explorer call cannot
        // overwrite the outcome of this deliberate verification.
        g_tray_retry.Invalidate();
        const auto generation = g_tray_retry.Begin(GetTickCount64());
        const bool tray_ready = AddTrayIcon(hwnd);
        CompleteTrayRegistration({generation, tray_ready}, GetTickCount64());
        WatchmanWindowLifecycle::HandleMessage(hwnd, message, tray_ready);
        if (tray_ready) {
            // Only the dashboard is hidden. Reassert independent widgets after
            // the shell processes the disappearing dashboard/taskbar button.
            g_dashboard_hidden_at_sample = GetDisplayDashboardSnapshot().sample_sequence;
            g_awaiting_hidden_widget_frame = true;
            g_widget_retry.Wake();
            UpdateWidgetState(true);
            UpdateFloatingMonitorState(false);
            WatchmanStartupDiagnostics::Record("window", "dashboard-hidden");
        }
        if (!tray_ready) {
#ifndef WATCHMAN_STARTUP_RECOVERY_TESTING
            MessageBoxW(hwnd,
                L"Watchman could not create its system tray icon, so the window has been kept open. "
                L"Monitoring is still running. Try closing the window again after the tray is available.",
                L"Watchman system tray", MB_OK | MB_ICONWARNING);
#endif
        }
        return 0;
    }

    case WatchmanWindowLifecycle::ExitMessage:
        WatchmanWindowLifecycle::HandleMessage(hwnd, message, true);
        return 0;

    case WM_DESTROY:
        g_shutting_down = true;
        KillTimer(hwnd, 1);
        g_main_animation_timer_interval = 0;
        KillTimer(hwnd, 2);
        KillTimer(hwnd, 3);
        tm_set_widget_command_target(nullptr, 0, 0);
        if (g_tray_worker) g_tray_worker->Cancel(); // Join/remove after history flush, not inside WM_DESTROY.
        tm_restore_taskbar_layout();
        StopWidgetHost();
        if (g_floating_monitor_hwnd) {
            DestroyWindow(g_floating_monitor_hwnd);
        }
        PostQuitMessage(0);
        break;

    case WM_SETTINGCHANGE:
        if (g_renderer) {
            g_renderer->RefreshAnimationPreference();
            if (g_renderer->IsSettingsOpen()) g_renderer->RefreshTaskbarPreviewTheme();
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        if (g_renderer && g_renderer->GetTheme() == ThemeMode::System) {
            g_renderer->SetTheme(ThemeMode::System);
            ApplyMainWindowTheme(hwnd);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        g_display_recovery.Request(GetTickCount64(), false);
        break;

    case WM_DPICHANGED:
        if (lParam) {
            const RECT suggested = *reinterpret_cast<const RECT*>(lParam);
            if (suggested.right > suggested.left && suggested.bottom > suggested.top)
                SetWindowPos(hwnd, nullptr, suggested.left, suggested.top, suggested.right - suggested.left,
                    suggested.bottom - suggested.top, SWP_NOZORDER | SWP_NOACTIVATE);
        }
        g_display_recovery.Request(GetTickCount64(), true);
        break;

    case WM_DISPLAYCHANGE:
        g_display_recovery.Request(GetTickCount64(), true);
        break;

    case WM_DEVICECHANGE:
        if (wParam == DBT_DEVNODES_CHANGED) g_display_recovery.Request(GetTickCount64(), true);
        break;

    case WM_POWERBROADCAST:
        if (wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND) {
            g_display_recovery.Request(GetTickCount64(), true);
            if (g_engine) g_engine->RefreshNetworkDetails();
        }
        return TRUE;

    default:
        // This class is registered/created with the W APIs. Using the ANSI
        // default procedure here truncates its native caption at the first
        // UTF-16 NUL ("WATCHMAN" becomes "W" on non-UNICODE builds).
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    return 0;
}

LRESULT CALLBACK WidgetWndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    // Never call the renderer or synchronously send to the dashboard here.
    // The dashboard may already be waiting for a native window operation.
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    const auto dashboard = reinterpret_cast<HWND>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    const auto notify = [&](UINT event) {
        if (dashboard) PostMessageW(dashboard, event, reinterpret_cast<WPARAM>(hwnd), 0);
    };
    switch (message) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE; // Keep both clicks without activating the taskbar.
    case WM_NCHITTEST: return HTCLIENT;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd, &ps);
        EndPaint(hwnd, &ps);
        notify(WM_WATCHMAN_PAINT_WIDGET);
        return 0;
    }
    case WM_DPICHANGED:
    case WM_DISPLAYCHANGE:
        notify(WM_WATCHMAN_DISPLAY_RECOVERY);
        return 0;
    case WM_NCDESTROY: {
        const auto result = DefWindowProcW(hwnd, message, wParam, lParam);
        PostQuitMessage(0);
        return result;
    }
    case WM_LBUTTONDBLCLK:
    case WM_NCLBUTTONDBLCLK:
        notify(WM_WATCHMAN_WIDGET_DATA);
        return 0;
    case WM_RBUTTONDOWN:
    case WM_NCRBUTTONDOWN:
        return 0;
    case WM_CONTEXTMENU:
        notify(WM_WATCHMAN_WIDGET_MENU);
        return 0;
    default:
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
}

LRESULT CALLBACK FloatingMonitorWndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    static bool drag_pending = false;
    static POINT drag_origin{};
    switch (message) {
    case WM_NCHITTEST:
        if (g_renderer && g_renderer->IsFloatingMonitorClickThrough()) {
            return HTTRANSPARENT;
        }
        return HTCLIENT;

    case WM_LBUTTONDOWN:
        if (g_renderer && !g_renderer->IsFloatingMonitorPositionLocked() &&
            !g_renderer->IsFloatingMonitorClickThrough()) {
            drag_origin = POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ClientToScreen(hwnd, &drag_origin);
            drag_pending = true;
            SetCapture(hwnd);
        }
        return 0;

    case WM_MOUSEMOVE:
        if (drag_pending && GetCapture() == hwnd && (wParam & MK_LBUTTON)) {
            POINT position{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ClientToScreen(hwnd, &position);
            if (WatchmanRuntime::ExceedsDragThreshold(position.x - drag_origin.x, position.y - drag_origin.y,
                GetSystemMetrics(SM_CXDRAG), GetSystemMetrics(SM_CYDRAG))) {
                drag_pending = false;
                ReleaseCapture();
                // Start native moving only after a real drag, leaving clicks eligible for double-clicks.
                SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(position.x, position.y));
            }
        }
        return 0;

    case WM_LBUTTONUP:
    case WM_CANCELMODE:
        drag_pending = false;
        if (GetCapture() == hwnd) ReleaseCapture();
        return 0;

    case WM_CAPTURECHANGED:
        drag_pending = false;
        return 0;

    case WM_LBUTTONDBLCLK:
        drag_pending = false;
        if (GetCapture() == hwnd) ReleaseCapture();
        if (g_renderer && !g_renderer->IsFloatingMonitorClickThrough())
            PostMessageW(g_main_hwnd, WM_WATCHMAN_WIDGET_DATA, 0, 0);
        return 0;

    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT paint{};
        HDC hdc = BeginPaint(hwnd, &paint);
        if (g_renderer) {
            g_renderer->RenderFloatingMonitor(hwnd, hdc, GetDisplayDashboardSnapshot());
        }
        EndPaint(hwnd, &paint);
        return 0;
    }

    case WM_CONTEXTMENU: {
        POINT position{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        if (position.x == -1 && position.y == -1) {
            RECT rect{};
            if (GetWindowRect(hwnd, &rect)) {
                position = POINT{rect.left, rect.bottom};
            } else {
                GetCursorPos(&position);
            }
        }
        ShowFloatingMonitorContextMenu(hwnd, position);
        return 0;
    }

    case WM_DPICHANGED:
    case WM_DISPLAYCHANGE:
        if (!g_shutting_down && IsWindow(g_main_hwnd))
            PostMessageW(g_main_hwnd, WM_WATCHMAN_DISPLAY_RECOVERY, 0, 0);
        return 0;

    case WM_EXITSIZEMOVE:
        if (g_renderer && !g_renderer->IsFloatingMonitorPositionLocked() &&
            !g_renderer->IsFloatingMonitorClickThrough()) {
            RECT rect{};
            if (GetWindowRect(hwnd, &rect) &&
                (rect.left != g_renderer->GetFloatingMonitorX() || rect.top != g_renderer->GetFloatingMonitorY())) {
                g_renderer->SetFloatingMonitorPosition(rect.left, rect.top);
                g_renderer->SaveSettings();
                UpdateFloatingMonitorState(false);
                InvalidateRect(g_main_hwnd, nullptr, FALSE);
            }
        }
        return 0;

    case WM_DESTROY:
        if (hwnd == g_floating_monitor_hwnd) {
            g_floating_monitor_hwnd = nullptr;
        }
        return 0;

    default:
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
}

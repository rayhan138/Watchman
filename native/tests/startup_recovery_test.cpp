// Native owned-window regression tests. The production host, attachment and
// renderer code are linked with compile-time faults; no production EXE flags,
// real Explorer modifications, monitoring services or saved settings are used.
#include <winsock2.h>
#include <ctime>
#include "renderer.h"
#include "resource.h"
#include "floating_monitor_layout.h"
#include "engine.h"
#include "taskbar_embed.h"
#include "bundled_fonts.h"
#include "main_content_layout.h"
#include "taskbar_widget_layout.h"
#include "settings_layout.h"
#include "license_layout.h"
#include "floating_monitor_settings_layout.h"
#include "warnings_settings_layout.h"
#include "window_lifecycle.h"
#include <objbase.h>
#include <shobjidl.h>
#include <VersionHelpers.h>
#include <dwmapi.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>

extern AppRenderer* g_renderer;
extern WatchmanEngine* g_engine;
extern HWND g_main_hwnd;
extern HWND g_widget_hwnd;
extern HWND g_floating_monitor_hwnd;
extern DashboardSnapshot g_display_dashboard_snapshot;
extern bool g_has_display_dashboard_snapshot;
extern LRESULT CALLBACK FloatingMonitorWndProc(HWND, UINT, WPARAM, LPARAM);
void UpdateFloatingMonitorState(bool reset = false);
std::wstring AppSearchLinkForTest(const std::wstring& name);
void ShowNetworkAdapterPicker(HWND);
void ShowToolsExportPicker(HWND, ToolsExportPicker);
void WatchmanTrayReadyForTest(bool ready);
void WatchmanBlockTrayForTest(HANDLE entered, HANDLE release);
bool WatchmanTrayRegisteredForTest();
bool WatchmanTrayPendingForTest();
uint64_t WatchmanTrayRetryAtForTest();
void WatchmanTickTrayForTest(uint64_t now);
void WatchmanJoinTrayForTest();
void PresentMainWindowForLaunch(const WatchmanRuntime::LaunchOptions& launch, int show_command);
extern LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
extern LRESULT CALLBACK WidgetWndProc(HWND, UINT, WPARAM, LPARAM);
void UpdateWidgetState(bool force_reembed = false);
WatchmanWidgetRuntime::Result WatchmanWidgetStatusForTest();

namespace {
using namespace WatchmanWidgetRuntime;
unsigned checks = 0;
void Check(bool condition, const char* message) {
    ++checks;
    if (!condition) {
        const auto result = WatchmanWidgetStatusForTest();
        std::cerr << "Widget status=" << EventName(result.status) << ", error=" << result.error << '\n';
        throw std::runtime_error(message);
    }
}
void Register(const wchar_t* name, WNDPROC proc = DefWindowProcW) {
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpfnWndProc = proc;
    if (proc == WidgetWndProc) wc.style = CS_DBLCLKS;
    wc.lpszClassName = name;
    Check(RegisterClassW(&wc) != 0, "Could not register owned test window class");
}
HWND Window(const wchar_t* name, HWND parent, int x, int y, int width, int height, bool visible = true) {
    const HWND result = CreateWindowExW(0, name, L"Watchman test window",
        (parent ? WS_CHILD : WS_POPUP) | (visible ? WS_VISIBLE : 0),
        x, y, width, height, parent, nullptr, GetModuleHandleW(nullptr), nullptr);
    Check(result != nullptr, "Could not create owned test window");
    return result;
}
void Pump() {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message != WM_QUIT) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
}
template<class Predicate> bool Wait(Predicate predicate) {
    const auto until = GetTickCount64() + 5000;
    do {
        Pump();
        if (predicate()) return true;
        Sleep(1);
    } while (GetTickCount64() < until);
    return predicate();
}
void ShellEvent() {
    SendMessageW(g_main_hwnd, RegisterWindowMessageW(L"TaskbarCreated"), 0, 0);
    Pump();
}
void Expect(Status status, const char* message) { Check(WatchmanWidgetStatusForTest().status == status, message); }
void ExpectFrame(const char* message) {
    Check(g_renderer->GetWidgetPaintResult().success, message);
    Expect(Status::Ready, "A successful frame must publish Ready");
}
int Width(HWND window) {
    RECT rect{};
    Check(GetWindowRect(window, &rect) != FALSE, "Could not read owned test bounds");
    return rect.right - rect.left;
}
struct FakeShell {
    HWND bar = nullptr, list = nullptr, tray = nullptr, rebar = nullptr;
    explicit FakeShell(bool legacy = false, bool children = true) {
        bar = Window(L"Shell_TrayWnd", nullptr, 20, 300, 1000, 48);
        if (legacy) {
            rebar = Window(L"ReBarWindow32", bar, 0, 0, 1000, 48);
            list = Window(L"MSTaskListWClass", rebar, 0, 0, 900, 48);
        } else if (children) {
            list = Window(L"MSTaskListWClass", bar, 40, 0, 670, 48);
            tray = Window(L"TrayNotifyWnd", bar, 920, 0, 80, 48);
        }
        tm_use_taskbar_for_test(bar);
    }
    ~FakeShell() { if (IsWindow(bar)) DestroyWindow(bar); }
};

void QuietStartupWithUnavailableTray() {
    std::cout << "Native recovery: quiet startup while tray registration is blocked/failed" << std::endl;
    struct Gate {
        HANDLE entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        HANDLE release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        bool finished = false;
        ~Gate() {
            WatchmanBlockTrayForTest(nullptr, nullptr);
            if (release) SetEvent(release);
            if (!finished) WatchmanJoinTrayForTest();
            if (entered) CloseHandle(entered);
            if (release) CloseHandle(release);
        }
    } gate;
    Check(gate.entered && gate.release, "Could not create the owned tray-call gate");
    WatchmanTrayReadyForTest(false);
    g_renderer->SetWidgetTimeForTest(1000); // Deterministic first-GDI policy even on a slow runner.
    WatchmanBlockTrayForTest(gate.entered, gate.release);
    tm_use_taskbar_for_test(nullptr);
    const auto launch = WatchmanRuntime::ParseArguments({L"C:\\Watchman\\Watchman.exe", L"--startup"});
    PresentMainWindowForLaunch(launch, SW_SHOWNORMAL);
    Check(WaitForSingleObject(gate.entered, 5000) == WAIT_OBJECT_0,
        "The production startup path must submit the shell call on its worker");
    Check(!IsWindowVisible(g_main_hwnd) && GetForegroundWindow() != g_main_hwnd && !g_renderer->IsWelcomeTourOpen(),
        "Quiet startup must not show/focus a dashboard or welcome while the tray is blocked");
    Check(g_renderer->Initialize(g_main_hwnd) == S_FALSE && !g_renderer->MainResourcesInitializedForTest() &&
        g_renderer->MainInitializationAttemptsForTest() == 0,
        "Even an explicit hidden initialize request must not load dashboard resources");
    SendMessageW(g_main_hwnd, WM_PAINT, 0, 0);
    Check(g_renderer->MainInitializationAttemptsForTest() == 0, "Hidden paint messages must not initialize dashboard graphics");
    auto shell = std::make_unique<FakeShell>();
    ShellEvent(); // A replacement generation queues behind the blocked call.
    ExpectFrame("Widget must submit an independent first frame while tray registration is blocked");
    Check(reinterpret_cast<HWND>(GetWindowLongPtrW(g_widget_hwnd, GWLP_USERDATA)) == g_main_hwnd,
        "The first widget must route repaints to the live dashboard");
    Check(!IsWindowVisible(g_main_hwnd) && GetForegroundWindow() != g_main_hwnd &&
        !g_renderer->MainResourcesInitializedForTest() &&
        g_renderer->GetWidgetPaintResult().backend == Backend::Gdi && g_renderer->CompositionAttemptsForTest() == 0,
        "TaskbarCreated must not turn a blocked tray call into a visible dashboard or GPU startup dependency");
    WatchmanBlockTrayForTest(nullptr, nullptr);
    SetEvent(gate.release);
    Check(Wait([&] { WatchmanTickTrayForTest(0); return !WatchmanTrayPendingForTest(); }),
        "Failed shell calls must publish a result without another broadcast");
    Check(!WatchmanTrayRegisteredForTest() && WatchmanTrayRetryAtForTest() == 100 && !IsWindowVisible(g_main_hwnd),
        "Failed quiet tray registration must schedule a retry, never show a fallback dashboard");
    WatchmanTrayReadyForTest(true);
    WatchmanTickTrayForTest(99);
    Check(!WatchmanTrayPendingForTest() && !WatchmanTrayRegisteredForTest(), "Tray retry must not run before its cooldown");
    WatchmanTickTrayForTest(100);
    Check(Wait([&] { WatchmanTickTrayForTest(100); return WatchmanTrayRegisteredForTest(); }),
        "Tray registration must recover through polling without requiring a new TaskbarCreated");
    Check(!IsWindowVisible(g_main_hwnd) && !g_renderer->MainResourcesInitializedForTest(),
        "Successful delayed tray recovery must remain quiet and leave the dashboard unloaded");
    gate.finished = true;
    // Restore a pristine independent-widget first-frame state for the rest of
    // this suite; no monitoring services or preferences have been started.
    g_renderer->SetWidgetEnabled(false);
    UpdateWidgetState();
    if (IsWindow(g_widget_hwnd)) SendMessageW(g_widget_hwnd, WM_CLOSE, 0, 0);
    Check(Wait([&] { return g_widget_hwnd == nullptr; }), "Startup test host must finish shutdown");
    Check(tm_reset_taskbar_binding() != 0, "Could not restore the owned startup shell layout");
    shell.reset(); tm_use_taskbar_for_test(nullptr);
    g_renderer->SetWidgetEnabled(true);
    g_renderer->ResetWidgetHost();
    g_renderer->SetWidgetTimeForTest(0);
}

void WriteFixturePng(const wchar_t* folder, const wchar_t* name, int width, int height, BYTE* pixels) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    Check(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))), "Could not initialize PNG fixture encoder");
    Check(SUCCEEDED(factory->CreateStream(&stream)), "Could not create PNG fixture stream");
    const auto path = std::filesystem::path(folder) / name;
    Check(SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)), "Could not open PNG fixture file");
    Check(SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
        SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
        SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr)) &&
        SUCCEEDED(frame->SetSize(width, height)), "Could not start PNG fixture frame");
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    Check(SUCCEEDED(frame->SetPixelFormat(&format)), "Could not choose PNG fixture pixel format");
    Check(SUCCEEDED(frame->WritePixels(height, width * 4, width * height * 4, pixels)) &&
        SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit()), "Could not write PNG update fixture");
}

// Optional disposable-runner screenshots of production rendering with an
// explicitly synthetic release fixture. Never injects a fake update into the
// shipped EXE and never reads/captures a personal desktop outside this window.
void SaveOwnedWindowFixture(const wchar_t* name, bool footer_only = false) {
    wchar_t folder[32768]{}, actions[16]{};
    if (wcsncmp(name, L"settings-", 9) == 0) {
        if (!GetEnvironmentVariableW(L"WATCHMAN_SETTINGS_FIXTURES", folder, static_cast<DWORD>(std::size(folder)))) return;
        SetWindowPos(g_main_hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        UpdateWindow(g_main_hwnd);
    } else if (!GetEnvironmentVariableW(L"WATCHMAN_UPDATE_UI_EVIDENCE", folder, static_cast<DWORD>(std::size(folder))) ||
        !GetEnvironmentVariableW(L"GITHUB_ACTIONS", actions, static_cast<DWORD>(std::size(actions))) || wcscmp(actions, L"true") != 0) return;
    std::filesystem::create_directories(folder);
    RECT client{};
    Check(GetClientRect(g_main_hwnd, &client) != FALSE, "Could not capture update fixture bounds");
    const int width = client.right, height = footer_only ? 32 : client.bottom;
    const int top = footer_only ? client.bottom - 32 : 0;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width; info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1; info.bmiHeader.biBitCount = 32; info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC window = GetDC(g_main_hwnd), memory = CreateCompatibleDC(window);
    const auto close_bitmap = [](void* object) { if (object) DeleteObject(static_cast<HBITMAP>(object)); };
    std::unique_ptr<void, decltype(close_bitmap)> bitmap(CreateDIBSection(window, &info, DIB_RGB_COLORS, &bits, nullptr, 0), close_bitmap);
    const auto old = bitmap ? SelectObject(memory, bitmap.get()) : nullptr;
    DwmFlush();
    const bool copied = old && old != HGDI_ERROR && BitBlt(memory, 0, 0, width, height, window, 0, top, SRCCOPY);
    if (old && old != HGDI_ERROR) SelectObject(memory, old);
    DeleteDC(memory); ReleaseDC(g_main_hwnd, window);
    Check(copied && bits, "Could not capture owned update fixture pixels");
    auto* pixels = static_cast<BYTE*>(bits);
    for (int i = 3; i < width * height * 4; i += 4) pixels[i] = 255;
    WriteFixturePng(folder, name, width, height, pixels);
}

void FloatingTypographyPixels() {
    std::cout << "Native floating typography: actual GDI pixels, no color-dependent outline" << std::endl;
    const HWND floating = g_floating_monitor_hwnd;
    const auto engine = g_engine;
    const bool was_transparent = g_renderer->IsFloatingMonitorBackgroundTransparent();
    const int old_opacity = g_renderer->GetFloatingMonitorOpacity();
    DashboardSnapshot sample{};
    sample.sample_sequence = 42;
    sample.upload_speed_bps = 88.8 * 1024 * 8;
    sample.download_speed_bps = 888.8 * 1024 * 1024 * 8;
    sample.cpu_sample_available = sample.ram_sample_available = true;
    sample.cpu_sampled_at_ms = sample.ram_sampled_at_ms = GetTickCount64();
    sample.cpu_usage_percent = 88;
    sample.ram_usage_percent = 88;
    sample.ram_total_bytes = 8ULL * 1024 * 1024 * 1024;
    g_renderer->SetFloatingColorsForTest(RGB(255, 0, 0));
    uint64_t light_ink = 0, bold_ink = 0;
    for (const auto weight : FloatingMonitorText::weights) {
        g_renderer->SetFloatingMonitorTextWeight(weight);
        for (int font = FloatingMonitorLayout::minimum_font_size; font <= FloatingMonitorLayout::maximum_font_size; ++font) {
            g_renderer->SetFloatingMonitorFontSize(font);
            for (bool cpu : {false, true}) for (bool memory : {false, true}) {
                g_renderer->SetFloatingMonitorCpuShown(cpu);
                g_renderer->SetFloatingMonitorMemoryShown(memory);
                UpdateFloatingMonitorState();
                RECT bounds{}; GetWindowRect(floating, &bounds);
                Check(g_floating_monitor_hwnd == floating && g_engine == engine && bounds.left == 100 && bounds.top == 100,
                    "Typography must retain the HWND, position, readings and engine");
                for (bool transparent : {false, true}) {
                    uint64_t previous_ink = 0;
                    for (int opacity : {20, 92, 100}) {
                        g_renderer->SetFloatingMonitorBackgroundTransparent(transparent);
                        g_renderer->SetFloatingMonitorOpacity(opacity);
                        const auto submissions = g_renderer->FloatingSubmissionsForTest();
                        const HDC dc = GetDC(floating);
                        Check(dc != nullptr, "Could not paint the actual floating typography fixture");
                        sample.cpu_sampled_at_ms = sample.ram_sampled_at_ms = GetTickCount64();
                        g_renderer->RenderFloatingMonitor(floating, dc, sample);
                        ReleaseDC(floating, dc);
                        const auto& pixels = g_renderer->FloatingPixelsForTest();
                        Check(g_renderer->FloatingSubmissionsForTest() > submissions &&
                            pixels.size() == static_cast<size_t>(bounds.right - bounds.left) * (bounds.bottom - bounds.top),
                            "Each weight/background/opacity needs an accepted actual floating surface");
                        const int width = bounds.right - bounds.left;
                        const auto layout = FloatingMonitorLayout::Get(width, bounds.bottom - bounds.top, font, cpu, memory);
                        for (const auto& field : {layout.upload_value, layout.download_value,
                                                  layout.cpu_value, layout.memory_value}) {
                            if (field.right <= field.left) continue;
                            bool clear_edges = true, has_ink = false;
                            for (int y = field.top; y < field.bottom; ++y) {
                                const auto* row = pixels.data() + y * width;
                                clear_edges &= ((row[field.left] | row[field.right - 1]) & 0xffffffu) == 0;
                                for (int x = field.left; x < field.right; ++x)
                                    has_ink |= (row[x] & 0xffffffu) != 0;
                            }
                            Check(clear_edges && has_ink, "Digits and units need ink and a clear pixel on both sides");
                        }
                        if (!transparent && opacity == 100) {
                            bool soft_corner = false;
                            for (int x = 0; x < 8; ++x) {
                                const auto alpha = pixels[x] >> 24;
                                soft_corner |= alpha > 0 && alpha < 255;
                            }
                            Check(soft_corner, "Floating panel should have antialiased corners");
                        }
                        bool tinted_once = true, premultiplied = true;
                        uint64_t ink = 0;
                        for (const auto pixel : pixels) {
                            const DWORD red = (pixel >> 16) & 255u, alpha = pixel >> 24;
                            tinted_once = tinted_once && (pixel & 0xFFFFu) == 0;
                            premultiplied = premultiplied && red <= alpha;
                            ink += red;
                        }
                        Check(tinted_once && ink > 0,
                            "Pure red text must have no white halo or colored antialiasing fringe");
                        Check(premultiplied, "Every actual floating text pixel must remain premultiplied");
                        if (previous_ink) Check(ink == previous_ink, "Panel opacity must not fade or thicken the text");
                        previous_ink = ink;
                        if (font == 12 && cpu && memory && transparent && opacity == 100) {
                            if (weight == FloatingMonitorText::Weight::Light) light_ink = ink;
                            if (weight == FloatingMonitorText::Weight::Bold) bold_ink = ink;
                        }
                        if (transparent && opacity == 100) {
                            g_renderer->SetFloatingColorsForTest(RGB(255, 255, 255));
                            const HDC white_dc = GetDC(floating);
                            Check(white_dc != nullptr, "Could not inspect white floating text");
                            g_renderer->RenderFloatingMonitor(floating, white_dc, sample);
                            ReleaseDC(floating, white_dc);
                            bool no_dark_stroke = true;
                            for (const auto pixel : g_renderer->FloatingPixelsForTest()) {
                                const DWORD red = (pixel >> 16) & 255u, alpha = pixel >> 24;
                                // Transparent hit pixels add at most one alpha
                                // level. A black halo would add alpha, not ink.
                                no_dark_stroke = no_dark_stroke && red == ((pixel >> 8) & 255u) &&
                                    red == (pixel & 255u) && alpha >= red && alpha - red <= 1;
                            }
                            Check(no_dark_stroke, "White text must not contain a hidden dark outline on transparent desktops");
                            g_renderer->SetFloatingColorsForTest(RGB(255, 0, 0));
                        }
                    }
                }
            }
        }
    }
    wchar_t folder[32768]{};
    if (GetEnvironmentVariableW(L"WATCHMAN_SETTINGS_FIXTURES", folder, static_cast<DWORD>(std::size(folder)))) {
        std::filesystem::create_directories(folder);
        g_renderer->SetFloatingMonitorBackgroundTransparent(false);
        g_renderer->SetFloatingMonitorOpacity(100);
        g_renderer->SetFloatingColorsForTest(CLR_INVALID);
        for (const auto weight : FloatingMonitorText::weights) {
            g_renderer->SetFloatingMonitorTextWeight(weight);
            for (const int font : {11, 12, 16}) {
                g_renderer->SetFloatingMonitorFontSize(font);
                UpdateFloatingMonitorState();
                const HDC dc = GetDC(floating);
                sample.cpu_sampled_at_ms = sample.ram_sampled_at_ms = GetTickCount64();
                g_renderer->RenderFloatingMonitor(floating, dc, sample);
                ReleaseDC(floating, dc);
                auto pixels = g_renderer->FloatingPixelsForTest();
                const auto name = L"floating-" + std::to_wstring(font) + L"-" + FloatingMonitorText::Label(weight) + L".png";
                WriteFixturePng(folder, name.c_str(), FloatingMonitorLayout::Width(font),
                    FloatingMonitorLayout::Height(font), reinterpret_cast<BYTE*>(pixels.data()));
            }
        }
    }
    Check(light_ink > 0 && bold_ink > light_ink,
        "The genuine Light glyphs must use less ink than Bold; do not fake weight with a stroke");
    g_renderer->SetFloatingColorsForTest(CLR_INVALID);
    g_renderer->SetFloatingMonitorBackgroundTransparent(was_transparent);
    g_renderer->SetFloatingMonitorOpacity(old_opacity);
    g_renderer->SetFloatingMonitorTextWeight(FloatingMonitorText::default_weight);
    g_renderer->SetFloatingMonitorFontSize(FloatingMonitorLayout::default_font_size);
    g_renderer->SetFloatingMonitorCpuShown(true);
    g_renderer->SetFloatingMonitorMemoryShown(true);
    UpdateFloatingMonitorState();
}

void DashboardGraphicsRecovery(WatchmanEngine& engine) {
    std::cout << "Native recovery: deliberate dashboard graphics failure/retry without widget dependency" << std::endl;
    SetWindowPos(g_main_hwnd, nullptr, 50, 50, 480, 650, SWP_NOZORDER | SWP_NOACTIVATE);
    g_renderer->SetMainTimeForTest(10000);
    g_renderer->SetMainGraphicsFaultsForTest(E_FAIL);
    const auto initialization = g_renderer->MainInitializationAttemptsForTest();
    const auto frames = g_renderer->WidgetSubmissionsForTest();
    // The actual second-launch activation path still opens the same dashboard.
    SendMessageW(g_main_hwnd, WM_APP + 13, 0, 0);
    UpdateWindow(g_main_hwnd);
    Check(IsWindowVisible(g_main_hwnd) && g_renderer->MainGraphicsUnavailable() &&
        !g_renderer->MainResourcesInitializedForTest() &&
        g_renderer->MainInitializationAttemptsForTest() == initialization + 1 && g_renderer->MainFallbackPaintsForTest() > 0,
        "A deliberate opening with a partial font/factory failure must paint a readable GDI fallback");
    SaveOwnedWindowFixture(L"dashboard-graphics-unavailable-FIXTURE.png");
    const auto tab = g_renderer->GetActiveTab();
    SendMessageW(g_main_hwnd, WM_KEYDOWN, VK_RETURN, 1);
    g_renderer->OnLButtonDown(g_main_hwnd, 140, 65, engine);
    Check(g_renderer->GetActiveTab() == tab && g_renderer->IsWelcomeTourOpen(),
        "Fallback must consume keyboard/page actions instead of operating an unseen modal or tab");
    for (int paint = 0; paint < 20; ++paint)
        g_renderer->Render(g_main_hwnd, {}, {}, {}, {}, {}, {});
    Check(g_renderer->MainInitializationAttemptsForTest() == initialization + 1 && !g_renderer->NeedsAnimationFrame(),
        "Failed dashboard initialization must not hot-loop on paint or animation ticks");
    UpdateWidgetState(true);
    Check(g_renderer->WidgetSubmissionsForTest() > frames && g_renderer->GetWidgetPaintResult().success,
        "Failed dashboard setup and partial cleanup must leave independent widget presentation alive");
    g_renderer->OnLButtonDown(g_main_hwnd, 456, 24, engine); // Fallback's real close control.
    Pump();
    Check(!IsWindowVisible(g_main_hwnd), "The fallback close control must remain usable");
    g_renderer->SetMainGraphicsFaultsForTest(S_OK);
    g_renderer->SetMainTimeForTest(g_renderer->MainGraphicsRetryAtForTest());
    Check(g_renderer->Initialize(g_main_hwnd) == S_FALSE &&
        g_renderer->MainInitializationAttemptsForTest() == initialization + 1,
        "A due retry must not initialize graphics while the dashboard is hidden");
    SendMessageW(g_main_hwnd, WM_APP + 13, 0, 0);
    UpdateWindow(g_main_hwnd);
    Check(!g_renderer->MainGraphicsUnavailable() && g_renderer->MainResourcesInitializedForTest() &&
        g_renderer->MainInitializationAttemptsForTest() == initialization + 2 && g_renderer->MainPaintsForTest() > 0,
        "A transient main initialization failure must recover in the same process after its cooldown");
    g_renderer->CompleteWelcomeForTest(); // In-memory only: never write an owned fixture into HKCU preferences.
    const auto targets = g_renderer->MainTargetAttemptsForTest();
    g_renderer->ReleaseMainWindowResources();
    g_renderer->SetMainGraphicsFaultsForTest(S_OK, E_OUTOFMEMORY);
    g_renderer->SetMainTimeForTest(20000);
    g_renderer->Render(g_main_hwnd, {}, {}, {}, {}, {}, {});
    Check(g_renderer->MainGraphicsUnavailable() && g_renderer->MainResourcesInitializedForTest() &&
        g_renderer->MainTargetAttemptsForTest() == targets + 1,
        "HWND target failure must use the fallback without discarding healthy independent resources");
    for (int paint = 0; paint < 10; ++paint) g_renderer->Render(g_main_hwnd, {}, {}, {}, {}, {}, {});
    Check(g_renderer->MainTargetAttemptsForTest() == targets + 1, "A failed main target must also respect retry backoff");
    g_renderer->SetMainGraphicsFaultsForTest(S_OK);
    g_renderer->SetMainTimeForTest(g_renderer->MainGraphicsRetryAtForTest());
    g_renderer->Render(g_main_hwnd, {}, {}, {}, {}, {}, {});
    Check(!g_renderer->MainGraphicsUnavailable() && g_renderer->MainTargetAttemptsForTest() == targets + 2 &&
        g_renderer->MainInitializationAttemptsForTest() == initialization + 2,
        "HWND target recovery must reuse healthy factories and resume actual dashboard drawing");
    WatchmanTrayReadyForTest(false);
    ShowWindow(g_main_hwnd, SW_MINIMIZE);
    ShellEvent();
    Check(IsIconic(g_main_hwnd), "A failed tray recreation must not unminimize an intentionally minimized dashboard");
    // A normal interactive launch remains visible even when the tray fails.
    PresentMainWindowForLaunch({}, SW_RESTORE);
    Check(IsWindowVisible(g_main_hwnd) && !IsIconic(g_main_hwnd), "Interactive launch must still open without a usable tray");
    WatchmanTrayReadyForTest(true);
    SendMessageW(g_main_hwnd, WM_CLOSE, 0, 0);
    g_renderer->SetMainTimeForTest(0);
}

// Feed only the owned test window. Never collect actual process or network data for screenshots.
void CaptureWindowThemes(DashboardSnapshot d) {
    if (!GetEnvironmentVariableW(L"WATCHMAN_SETTINGS_FIXTURES", nullptr, 0)) return;
    auto& ui = *g_renderer;
    const auto original_theme = ui.GetTheme();
    const auto original_status = ui.RuntimeStatusForTest();
    ui.EnableNavigationAnimationForTest(false);
    NetworkSnapshot net;
    net.is_connected = true;
    net.active_adapter_type = L"Wi-Fi";
    net.active_adapter_name = L"Wireless adapter";
    net.wifi_ssid = L"Home network";
    net.wifi_signal_percent = 92;
    net.local_ip = L"192.0.2.4";
    net.latency_ms = 24;
    net.jitter_ms = 3;
    net.min_latency_ms = 21;
    net.max_latency_ms = 28;
    net.ping_samples_received = net.ping_samples_sent = 5;
    net.link_speed_bps = net.receive_link_speed_bps = 866000000;
    d.uptime_seconds = 15240;
    d.session_download_bytes = 728420000;
    d.session_upload_bytes = 91450000;
    d.today_download_bytes = 9184200000;
    d.today_upload_bytes = 625320000;
    d.temperatures.readings[static_cast<size_t>(WatchmanSensors::Kind::Cpu)] =
        {true, 52, GetTickCount64(), L"CPU", L"Sample processor", L"Fixture"};
    AppActivitySnapshot apps;
    apps.is_admin = apps.bandwidth_available = true;
    int n = 0;
    for (auto name : {L"Browser", L"Video calls", L"Cloud drive", L"Mail", L"System", L"Music"}) {
        AppActivityItem app;
        app.name = name;
        app.is_running = true;
        app.status = ++n % 3 ? L"live" : L"background";
        app.total_download_bytes = 856720000 / (n * n);
        app.total_upload_bytes = 25460000 / n;
        app.active_connections = 24 / n;
        app.current_download_bps = 3052000 / (n * n);
        app.current_upload_bps = 269100 / n;
        apps.active_apps.push_back(app);
    }
    TrafficHistorySnapshot history;
    for (int days = 13; days >= 0; --days) {
        const auto time = std::time(nullptr) - days * 86400;
        tm local{};
        localtime_s(&local, &time);
        wchar_t date[16]{};
        wcsftime(date, std::size(date), L"%Y-%m-%d", &local);
        history.history.push_back({date, days ? 2758000000ULL + 651200000ULL * ((days * 5) % 9) : d.today_download_bytes,
            days ? 210000000ULL * (1 + days % 4) : d.today_upload_bytes});
    }
    SpeedTestSnapshot speed;
    speed.available = true;
    const auto paint = [&] { ui.Render(g_main_hwnd, d, net, apps, history, speed, {}); };
    SendMessageW(g_main_hwnd, WM_MOUSELEAVE, 0, 0);
    UpdateWindow(g_main_hwnd);
    d.sample_sequence = 100;
    d.download_speed_bps = 8.0 * 1048576 * 4.53;
    d.upload_speed_bps = 8.0 * 1048576 * 1.97;
    const auto capture = [&](const wchar_t* name) {
        // Flush any pending native paint before drawing the complete fixture.
        UpdateWindow(g_main_hwnd);
        ui.SetRuntimeStatus(L"");
        paint();
        SaveOwnedWindowFixture(name);
    };
    for (const bool light : {true, false}) {
        ui.SetTheme(light ? ThemeMode::Light : ThemeMode::Dark);
        ui.SetActiveTab(ActiveTab::Dashboard);
        capture(light ? L"settings-overview-light.png" : L"settings-overview-dark.png");
        ui.OnMouseWheel(-24 * WHEEL_DELTA, false);
        capture(light ? L"settings-fold-light.png" : L"settings-fold-dark.png");
        ui.OnMouseWheel(24 * WHEEL_DELTA, false);
        ui.SetActiveTab(ActiveTab::Apps);
        capture(light ? L"settings-apps-light.png" : L"settings-apps-dark.png");
        ui.SetActiveTab(ActiveTab::Network);
        capture(light ? L"settings-network-light.png" : L"settings-network-dark.png");
        const auto wifi = net;
        net.active_adapter_type = L"Ethernet";
        net.wifi_ssid.clear();
        net.active_adapter_name = L"Wired adapter";
        capture(light ? L"settings-wired-light.png" : L"settings-wired-dark.png");
        net.active_adapter_type = L"VPN";
        net.active_adapter_name = L"Virtual adapter";
        capture(light ? L"settings-vpn-light.png" : L"settings-vpn-dark.png");
        net.active_adapter_type = L"Other";
        capture(light ? L"settings-other-light.png" : L"settings-other-dark.png");
        net = {};
        capture(light ? L"settings-offline-light.png" : L"settings-offline-dark.png");
        net = wifi;
        ui.SetActiveTab(ActiveTab::Tools);
        capture(light ? L"settings-tools-light.png" : L"settings-tools-dark.png");
        ui.SetActiveTab(ActiveTab::Data);
        capture(light ? L"settings-usage-light.png" : L"settings-usage-dark.png");
        ui.OnMouseWheel(-24 * WHEEL_DELTA, false);
        paint();
        SendMessageW(g_main_hwnd,WM_LBUTTONDOWN,MK_LBUTTON,MAKELPARAM(80,740));
        for (wchar_t ch : std::wstring(L"125.5")) SendMessageW(g_main_hwnd,WM_CHAR,ch,0);
        capture(light ? L"settings-limit-light.png" : L"settings-limit-dark.png");
        SendMessageW(g_main_hwnd,WM_KEYDOWN,VK_ESCAPE,0);
        ui.OnMouseWheel(24 * WHEEL_DELTA, false);
    }
    ui.SetActiveTab(ActiveTab::Dashboard);
    RECT bounds{};
    GetWindowRect(g_main_hwnd, &bounds);
    SetWindowPos(g_main_hwnd, nullptr, 0, 0, 460, 650, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    d.download_speed_bps = 1023.99 * 8 * 1048576;
    d.upload_speed_bps = 888.88 * 8 * 1048576;
    d.session_download_bytes = 1073730000;
    d.session_upload_bytes = 940564000;
    ++d.sample_sequence;
    capture(L"settings-overview-small.png");
    SetWindowPos(g_main_hwnd, nullptr, 0, 0, bounds.right - bounds.left, bounds.bottom - bounds.top,
        SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    ui.SetTheme(original_theme);
    ui.SetRuntimeStatus(original_status);
    ui.RefreshAnimationPreference();
}

void SettingsPages() {
    using TaskbarAppearance::Font;
    SetWindowPos(g_main_hwnd, nullptr, 50, 15, int(UIStyle::WINDOW_WIDTH), int(UIStyle::WINDOW_HEIGHT), SWP_NOZORDER | SWP_NOACTIVATE);
    ShowWindow(g_main_hwnd, SW_SHOWNOACTIVATE);
    UpdateWindow(g_main_hwnd);
    RECT client{}, original{};
    Check(GetClientRect(g_main_hwnd, &client) && GetWindowRect(g_widget_hwnd, &original),
        "Could not read Settings and widget bounds");
    TaskbarMetrics metrics{};
    Check(tm_get_taskbar_metrics(&metrics) != 0, "Could not read the owned taskbar DPI");
    Check(original.right - original.left == TaskbarWidgetLayout::Scale(148, metrics.dpi),
        "The default widget host must start at the stable width");

    const auto click = [](int x, int y) {
        SendMessageW(g_main_hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
        UpdateWindow(g_main_hwnd);
    };
    RECT before{};
    Check(GetWindowRect(g_main_hwnd, &before), "Could not read the original dashboard window bounds");
    const auto previous_snapshot = g_display_dashboard_snapshot;
    const bool previous_snapshot_ready = g_has_display_dashboard_snapshot;
    g_has_display_dashboard_snapshot = true;
    g_display_dashboard_snapshot.sample_sequence = 1;
    g_display_dashboard_snapshot.download_speed_bps = 84378;
    g_display_dashboard_snapshot.upload_speed_bps = 36864;
    InvalidateRect(g_main_hwnd, nullptr, FALSE);
    UpdateWindow(g_main_hwnd);
    SaveOwnedWindowFixture(L"settings-speed-cards.png");
    if (GetEnvironmentVariableW(L"WATCHMAN_SETTINGS_FIXTURES", nullptr, 0) > 0) {
        const auto theme_before = g_renderer->GetTheme();
        const auto titlebar = MainContentLayout::GetTitlebar(float(client.right));
        const auto capture_hover = [&](float left, const wchar_t* filename) {
            const int center = int(left + titlebar.action_size / 2);
            SendMessageW(g_main_hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(center, 24));
            InvalidateRect(g_main_hwnd, nullptr, FALSE);
            UpdateWindow(g_main_hwnd);
            SaveOwnedWindowFixture(filename);
        };
        g_renderer->SetTheme(ThemeMode::Light);
        capture_hover(titlebar.feedback_left, L"settings-hover-feedback.png");
        capture_hover(titlebar.globe_left, L"settings-hover-globe.png");
        capture_hover(titlebar.gear_left, L"settings-hover-gear.png");
        capture_hover(titlebar.theme_left, L"settings-hover-moon.png");
        g_renderer->SetTheme(ThemeMode::Dark);
        capture_hover(titlebar.theme_left, L"settings-hover-sun.png");
        g_renderer->SetTheme(theme_before);
        SendMessageW(g_main_hwnd, WM_MOUSELEAVE, 0, 0);
    }
    WatchmanGpu::Device integrated, dedicated;
    integrated.name = L"AMD Radeon Graphics";
    integrated.id = L"adapter-A";
    integrated.key = {11, 0};
    integrated.type = L"Integrated";
    integrated.available = true;
    integrated.percent_used = 12;
    integrated.active_engine = L"3D";
    integrated.temperature = {true, 68, GetTickCount64(), L"GPU temperature", integrated.name, L"Windows GPU driver"};
    dedicated.name = L"NVIDIA GeForce RTX 4060";
    dedicated.id = L"adapter-B";
    dedicated.key = {12, 0};
    dedicated.type = L"Dedicated";
    dedicated.available = true;
    dedicated.percent_used = 87;
    dedicated.active_engine = L"3D";
    dedicated.temperature = {true, 59, GetTickCount64(), L"GPU temperature", dedicated.name, L"Windows GPU driver"};
    g_display_dashboard_snapshot.gpu.devices = {integrated, dedicated};
    g_display_dashboard_snapshot.gpu.automatic = 1;
    g_display_dashboard_snapshot.gpu.MergeTemperatures(g_display_dashboard_snapshot.temperatures, GetTickCount64());
    g_display_dashboard_snapshot.cpu_sample_available = g_display_dashboard_snapshot.ram_sample_available = true;
    g_display_dashboard_snapshot.cpu_sampled_at_ms = g_display_dashboard_snapshot.ram_sampled_at_ms = GetTickCount64();
    g_display_dashboard_snapshot.cpu_usage_percent = 23;
    g_display_dashboard_snapshot.cpu_core_count = 12;
    g_display_dashboard_snapshot.ram_total_bytes = 16ULL << 30;
    g_display_dashboard_snapshot.ram_used_bytes = 10ULL << 30;
    g_display_dashboard_snapshot.ram_usage_percent = 62.5f;
    CaptureWindowThemes(g_display_dashboard_snapshot);
    SendMessageW(g_main_hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(client.right - 80, 668));
    InvalidateRect(g_main_hwnd, nullptr, FALSE);
    UpdateWindow(g_main_hwnd);
    SaveOwnedWindowFixture(L"settings-gpu-hover.png");
    SendMessageW(g_main_hwnd, WM_MOUSELEAVE, 0, 0);
    auto scroll_to_edge = [&](bool bottom) {
        g_renderer->OnMouseWheel((bottom ? -24 : 24) * WHEEL_DELTA, false);
        InvalidateRect(g_main_hwnd, nullptr, FALSE);
        UpdateWindow(g_main_hwnd);
    };
    scroll_to_edge(true);
    const int info_y = client.bottom - 76;
    const float collapsed_offset = g_renderer->ScrollOffsetForTest();
    click(100, info_y);
    scroll_to_edge(true);
    Check(g_renderer->ScrollOffsetForTest() >= collapsed_offset + 14 * 51,
        "Hardware details must include two extra device rows");
    SaveOwnedWindowFixture(L"settings-gpu-details.png");
    scroll_to_edge(false);
    g_renderer->OnMouseWheel(-7 * WHEEL_DELTA, false);
    click(100, info_y + int(collapsed_offset - g_renderer->ScrollOffsetForTest()));
    Check(g_renderer->PaintedOffsetForTest()==collapsed_offset &&
        g_renderer->ScrollOffsetForTest()==collapsed_offset, "System fold must use new scroll bounds on its first paint");
    click(100,info_y-72);
    scroll_to_edge(true);
    Check(g_renderer->ScrollOffsetForTest()==collapsed_offset + 469.f, "Network details must expand by nine rows");
    click(100,info_y-72-469);
    Check(g_renderer->PaintedOffsetForTest()==collapsed_offset &&
        g_renderer->ScrollOffsetForTest()==collapsed_offset, "Network fold left a gap on the first paint");
    SaveOwnedWindowFixture(L"settings-fold.png");

    g_renderer->EnableNavigationAnimationForTest(false);
    g_renderer->SetActiveTab(ActiveTab::Data);
    scroll_to_edge(false);
    scroll_to_edge(true);
    const int field_y = client.bottom - 77;
    const int button_x = client.right - 80;
    const auto enter_data = [&](const wchar_t* text) {
        for (;*text;++text) SendMessageW(g_main_hwnd,WM_CHAR,*text,0);
    };
    click(button_x,field_y);
    Check(g_renderer->EditingLimitForTest(),"Set limit must focus the inline field");
    enter_data(L"12,5");
    g_renderer->FailNextSettingsWriteForTest();
    click(button_x,field_y);
    Check(g_renderer->EditingLimitForTest() && g_renderer->DataLimitForTest()==0,
        "Unsuccessful save must keep the draft and the previous limit");
    SendMessageW(g_main_hwnd,WM_KEYDOWN,VK_RETURN,0);
    const auto cap = 25ULL << 29;
    Check(!g_renderer->EditingLimitForTest() && g_renderer->DataLimitForTest()==cap,"Retry must save the decimal limit");
    click(button_x,field_y);
    Check(g_renderer->DataLimitForTest()==cap,"Starting an edit must never clear a limit");
    enter_data(L"3");
    SendMessageW(g_main_hwnd,WM_KEYDOWN,VK_ESCAPE,0);
    Check(g_renderer->DataLimitForTest()==cap && !g_renderer->EditingLimitForTest(),"Escape must discard only the draft");
    click(80,field_y);
    SendMessageW(g_main_hwnd,WM_KEYDOWN,VK_DELETE,0);
    click(button_x,field_y);
    Check(g_renderer->DataLimitForTest()==cap && g_renderer->EditingLimitForTest(),"Blank draft must not delete a cap");
    enter_data(L"0");
    click(button_x,field_y);
    Check(g_renderer->DataLimitForTest()==0 && !g_renderer->EditingLimitForTest(),"Explicit zero removes a limit");
    scroll_to_edge(false);
    g_renderer->SetActiveTab(ActiveTab::Dashboard);
    g_renderer->RefreshAnimationPreference();
    scroll_to_edge(false);
    g_display_dashboard_snapshot = previous_snapshot;
    g_has_display_dashboard_snapshot = previous_snapshot_ready;
    click(client.right - 152, 24);
    Check(g_renderer->IsSettingsOpen(), "Settings must open through its titlebar control");
    RECT settings_bounds{};
    Check(GetWindowRect(g_main_hwnd, &settings_bounds) && EqualRect(&before, &settings_bounds),
        "Opening Settings must keep the existing dashboard window bounds");
    Check(GetClientRect(g_main_hwnd, &client), "Could not read the Settings client area");
    const auto m = SettingsLayout::Get(D2D1::SizeF(float(client.right), float(client.bottom)));
    Check(m.x == 0 && m.y == 0 && m.width == client.right && m.height == client.bottom,
        "Settings must fill the dashboard client area");
    const auto press = [&](D2D1_RECT_F r) {
        click(int((r.left + r.right) / 2), int((r.top + r.bottom) / 2));
    };
    const auto key = [](WPARAM key) {
        SendMessageW(g_main_hwnd, WM_KEYDOWN, key, 0);
        UpdateWindow(g_main_hwnd);
    };
    // Render animation frames against a controlled clock. The owned window may
    // be inactive, so do not depend on a foreground timer or real mouse input.
    const auto paint = [] {
        InvalidateRect(g_main_hwnd, nullptr, FALSE);
        UpdateWindow(g_main_hwnd);
    };
    g_renderer->EnableNavigationAnimationForTest();
    g_renderer->SetMainTimeForTest(40000);
    press(m.Navigation(SettingsLayout::alerts));
    Check(g_renderer->PageTranslationForTest() > 0, "Settings sections must slide on the first frame");
    g_renderer->SetMainTimeForTest(40048);
    paint();
    Check(g_renderer->PageTranslationForTest() > 0 && g_renderer->PageTranslationForTest() < 8,
        "The new Settings section must ease in over successive frames");
    press(m.Navigation(SettingsLayout::floating));
    g_renderer->SetMainTimeForTest(40200);
    paint();
    Check(g_renderer->PageTranslationForTest() == 0 && !g_renderer->NeedsAnimationFrame(),
        "Switching sections rapidly must settle on the latest one");
    g_renderer->OnMouseWheel(-WHEEL_DELTA);
    paint();
    Check(g_renderer->ScrollOffsetForTest() > 0 && g_renderer->ScrollOffsetForTest() < 52,
        "Settings wheel scroll must move on the first frame without jumping a full notch");
    g_renderer->SetMainTimeForTest(40400);
    paint();
    Check(g_renderer->ScrollOffsetForTest() == 52 && !g_renderer->NeedsAnimationFrame(),
        "Finished wheel motion must reach its destination and stop requesting frames");
    g_renderer->OnMouseWheel(30);
    paint();
    Check(g_renderer->ScrollOffsetForTest() == 39 && !g_renderer->NeedsAnimationFrame(),
        "Fractional input must move directly without starting an animation");
    press(m.Navigation(SettingsLayout::general));
    g_renderer->SetMainTimeForTest(40600);
    paint();
    g_renderer->SetMainTimeForTest(0);
    g_renderer->RefreshAnimationPreference();

    const auto general = SettingsLayout::GetGeneral(m, 0);
    const bool old_units = g_renderer->IsUseBitsPerSecond();
    SaveOwnedWindowFixture(L"settings-general.png");
#ifdef WATCHMAN_LICENSE_PREVIEW
    {
        using namespace WatchmanLicense;
        const auto theme = g_renderer->GetTheme();
        g_renderer->EnableNavigationAnimationForTest(false);
        g_renderer->SetTheme(ThemeMode::Light);
        press(m.Navigation(SettingsLayout::license));
        const auto& demo = g_renderer->LicenseForTest();
        const auto action = [&](Action requested) {
            const auto view = demo.Content();
            const auto layout = Arrange(m,demo,view,0);
            for (size_t i=0; i<view.actions.size(); ++i) {
                if (view.actions[i].action == requested) {
                    Check(layout.buttons[i].bottom <= m.Bottom(), "License action must fit in the standard window");
                    press(layout.buttons[i]);
                    return;
                }
            }
            throw std::runtime_error("Expected license action unavailable");
        };
        Check(demo.days==30 && !demo.Activated(), "New demo has all 30 days");
        SaveOwnedWindowFixture(L"settings-license-trial.png");
        action(Action::Buy);
        Check(demo.page==Page::Checkout,"License should lead to sample checkout");
        SaveOwnedWindowFixture(L"settings-license-checkout.png");
        SetWindowPos(g_main_hwnd,nullptr,0,0,460,650,SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE);
        paint();
        SaveOwnedWindowFixture(L"settings-license-small.png");
        SetWindowPos(g_main_hwnd,nullptr,0,0,int(m.width),int(m.height),SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE);
        paint();
        action(Action::Wait);
        Check(demo.record.state==State::Pending,"Pending charge retained");
        action(Action::Check);
        action(Action::Email);
        SaveOwnedWindowFixture(L"settings-license-email.png");
        action(Action::Fill);
        SaveOwnedWindowFixture(L"settings-license-entry.png");
        SendMessageW(g_main_hwnd,WM_CHAR,'X',0);
        key(VK_RETURN);
        Check(demo.page==Page::Invalid && !demo.Activated(),"Reject an unknown demo key");
        action(Action::Fill);
        g_renderer->SetMainTimeForTest(50000);
        g_renderer->EnableNavigationAnimationForTest();
        key(VK_RETURN);
        Check(demo.Activated() && demo.Status()==L"Activated","Enter must activate demo key");
        Check(g_renderer->NeedsAnimationFrame(),"The verified card should start its check and wave");
        SaveOwnedWindowFixture(L"settings-license-reveal-start.png");
        g_renderer->SetMainTimeForTest(50360);
        paint();
        Check(g_renderer->NeedsAnimationFrame(),"The card should still animate after the page transition");
        SaveOwnedWindowFixture(L"settings-license-reveal-check.png");
        g_renderer->SetMainTimeForTest(51450);
        paint();
        Check(!g_renderer->NeedsAnimationFrame(),"The license card must stop redrawing after the reveal");
        SaveOwnedWindowFixture(L"settings-license-activated-light.png");
        g_renderer->EnableNavigationAnimationForTest(false);
        g_renderer->SetMainTimeForTest(0);
        g_renderer->SetTheme(ThemeMode::Dark);
        paint();
        SaveOwnedWindowFixture(L"settings-license-activated.png");
        action(Action::Manage);
        action(Action::Disconnect);
        action(Action::Release);
        Check(demo.Paused(),"Releasing the PC should show the paused display");
        press(ScenarioButton(m));
        action(Action::LastWeek);
        Check(demo.days==7 && demo.Color()==Tone::Amber,"One week left needs the amber reminder");
        SaveOwnedWindowFixture(L"settings-license-seven-days.png");
        press(ScenarioButton(m));
        action(Action::LastDays);
        Check(demo.days==2 && demo.Color()==Tone::Red,"Last two days need the red reminder");
        SaveOwnedWindowFixture(L"settings-license-two-days.png");
        g_renderer->SetTheme(ThemeMode::Light);
        paint();
        SaveOwnedWindowFixture(L"settings-license-two-days-light.png");
        g_renderer->OfferForTest({749,1299,L"Winter offer",Motion::Fade,Palette::Ocean});
        paint();
        SaveOwnedWindowFixture(L"settings-offer-light.png");
        g_renderer->SetTheme(ThemeMode::Dark);
        paint();
        SaveOwnedWindowFixture(L"settings-offer-dark.png");
        for (auto effect : {Motion::Confetti, Motion::Snow, Motion::Crescent, Motion::Lights}) {
            const wchar_t* label = effect==Motion::Confetti ? L"launch" : effect==Motion::Snow ? L"snow" :
                                   effect==Motion::Crescent ? L"crescent" : L"lights";
            Offer card{499,999,L"Launch price",effect,Palette::Rose};
            if (effect != Motion::Confetti) {
                card.palette = effect==Motion::Snow ? Palette::Ocean : effect==Motion::Crescent ? Palette::Mint : Palette::Apricot;
                card.message = effect==Motion::Snow ? L"Winter offer" : effect==Motion::Crescent ? L"Eid Mubarak" : L"Happy Hanukkah";
                card.spotlight_title=L"Blink Eye";
                card.spotlight_text=L"Take screen breaks with Blink Eye";
            }
            g_renderer->OfferForTest(card);
            for (auto mode : {ThemeMode::Light, ThemeMode::Dark}) {
                g_renderer->SetTheme(mode);
                paint();
                const auto file=std::wstring(L"settings-promotion-")+label+(mode==ThemeMode::Light?L"-light.png":L"-dark.png");
                SaveOwnedWindowFixture(file.c_str());
            }
        }
        g_renderer->SetTheme(ThemeMode::Light);
        g_renderer->OfferForTest({});
        paint();
        press(ScenarioButton(m));
        action(Action::Expire);
        Check(demo.Paused(),"Expired preview pauses live display");
        press(m.Back());
        paint();
        SaveOwnedWindowFixture(L"settings-license-ended.png");
        press(PausedButton(m.width));
        Check(g_renderer->IsSettingsOpen(),"Expired dashboard must open License");
        press(ScenarioButton(m));
        action(Action::StartOver);
        Check(!demo.Paused() && demo.days==30,"Reset the trial without modifying saved settings");
        press(m.Navigation(SettingsLayout::general));
        g_renderer->SetTheme(theme);
        g_renderer->RefreshAnimationPreference();
        paint();
    }
#endif
    g_renderer->AdaptersForTest({
        {1,L"wifi",L"Wi-Fi",L"Tenda Wireless USB Adapter",L"Wi-Fi",true,true},
        {2,L"ethernet",L"Ethernet",L"Realtek PCIe GbE Family Controller",L"Ethernet",false,false},
        {3,L"vpn",L"VPN",L"TunnelBear Adapter V9",L"VPN",false,false},
        {4,L"long",L"Wi-Fi 2",L"Realtek RTL8188EU Wireless LAN 802.11n USB 2.0 Network Adapter",L"Wi-Fi",false,false}
    });
    ShowNetworkAdapterPicker(g_main_hwnd);
    paint();
    SaveOwnedWindowFixture(L"settings-modern-adapters.png");
    key(VK_DOWN);
    key(VK_RETURN);
    Check(g_renderer->AdapterChoice()==L"wifi" && g_renderer->GetNetworkAdapterId().empty(),
        "Adapter picker must stage the selected ID and leave monitoring alone");
    press(m.Undo());
    Check(g_renderer->AdapterChoice().empty(), "Undo adapter picker");
    g_renderer->AdaptersForTest({});
    std::vector<WatchmanPopup::Option> choices;
    for (int i=0; i<20; ++i) choices.push_back({L"Display",L"",std::to_wstring(i)});
    std::wstring selected;
    g_renderer->Popup().List(L"Floating display",std::move(choices),[&](const std::wstring& id) { selected=id; });
    paint();
    SendMessageW(g_main_hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0,-2*WHEEL_DELTA),0);
    paint();
    const int first_visible = (client.bottom - 60 - 14 - 8*46)/2+60+23;
    click(client.right/2,first_visible);
    Check(selected==L"2" && !g_renderer->Popup().Open(), "Scrolled list must activate the visible item");
    const auto original_gpu = g_display_dashboard_snapshot.gpu;
    const bool ready = g_has_display_dashboard_snapshot;
    g_has_display_dashboard_snapshot = true;
    auto& gpu = g_display_dashboard_snapshot.gpu;
    const auto old_network = g_renderer->GetNetworkAdapterId();
    gpu.devices = {integrated, dedicated};
    gpu.automatic = 1;
    paint();
    const auto dual = SettingsLayout::GetGeneral(m, 0, true);
    SaveOwnedWindowFixture(L"settings-gpu-auto.png");
    // Test the same hit path without blocking the test on a native popup.
    const auto hit_gpu = [&] {
        g_renderer->OnLButtonDown(g_main_hwnd, int(dual.gpu.left + 10), int(dual.gpu.top + 18), *g_engine);
        return g_renderer->TakeGpuPickerRequest();
    };
    Check(hit_gpu(), "Dual GPU picker must have a matching hit target");
    press(dual.gpu);
    Check(g_renderer->Popup().Open(),"GPU should open the themed list");
    SaveOwnedWindowFixture(L"settings-modern-gpu.png");
    key(VK_END);
    key(VK_RETURN);
    Check(g_renderer->DraftGpuId()==dedicated.id,"GPU menu selection keeps its ID");
    click(client.right - 63, 32);
    Check(g_renderer->IsWelcomeTourOpen(), "The Settings header must reopen the quick tour");
    for (int i = 0; i < WatchmanWelcome::page_count; ++i) key(VK_RIGHT);
    Check(!g_renderer->IsWelcomeTourOpen() && g_renderer->IsSettingsOpen() && g_renderer->DraftGpuId() == dedicated.id,
        "Finishing a replay must return to the unsaved Settings draft");
    press(m.Undo());
    g_renderer->SetDraftGpuId(dedicated.id);
    paint();
    Check(g_renderer->MonitoredGpuId().empty(), "GPU edits must stay in the draft");
    press(m.Undo());
    Check(g_renderer->DraftGpuId().empty(), "Undo must restore automatic GPU selection");
    g_renderer->SetDraftGpuId(dedicated.id);
    press(m.Save());
    Check(g_renderer->MonitoredGpuId() == dedicated.id && g_renderer->GetNetworkAdapterId() == old_network &&
        g_renderer->IsUseBitsPerSecond() == old_units, "Saving a GPU must leave network preferences alone");
    gpu.devices.pop_back();
    gpu.automatic = 0;
    paint();
    SaveOwnedWindowFixture(L"settings-gpu-fallback.png");
    Check(hit_gpu() && g_renderer->MonitoredGpuId() == dedicated.id, "Disconnected GPU must still allow a return to Auto");
    press(m.Defaults());
    Check(g_renderer->DraftGpuId().empty(), "General defaults must reset the GPU choice");
    press(m.Undo());
    g_renderer->SetDraftGpuId({});
    press(m.Save());
    paint();
    Check(!hit_gpu(), "Single GPU automatic mode must hide the selector");
    gpu = original_gpu;
    g_has_display_dashboard_snapshot = ready;
    paint();
    g_renderer->EnableNavigationAnimationForTest();
    g_renderer->SetMainTimeForTest(40800);
    press(general.units);
    Check(g_renderer->NeedsAnimationFrame() && g_renderer->IsUseBitsPerSecond() == old_units,
        "The switch must request animation frames before applying the settings draft");
    g_renderer->SetMainTimeForTest(41000);
    paint();
    Check(!g_renderer->NeedsAnimationFrame(), "The switch must stop requesting frames when the slide ends");
    press(m.Save());
    Check(g_renderer->SettingsSaveMessageForTest() && g_renderer->NeedsAnimationFrame(),
        "A successful save must show confirmation and start a short fade");
    g_renderer->SetMainTimeForTest(41200);
    paint();
    Check(g_renderer->SettingsSaveMessageForTest() && !g_renderer->NeedsAnimationFrame(),
        "The confirmation must remain visible after its fade settles");
    press(general.units);
    press(m.Save());
    g_renderer->SetMainTimeForTest(41400);
    paint();
    g_renderer->SetMainTimeForTest(0);
    g_renderer->RefreshAnimationPreference();
    press(general.units);
    press(m.Navigation(SettingsLayout::alerts));
    SaveOwnedWindowFixture(L"settings-alerts.png");
    const auto warnings = GetWarningsSettingsLayout(m.Left(), m.Right(), m.y);
    const auto cpu_setup = [&] {
        click(int(warnings.CpuSetupLinkLeft() + 20),
            int(warnings.CpuSetupLinkTop() + 10 + g_renderer->PageTranslationForTest()));
    };
    const auto initial_cpu_rule = g_renderer->GetWarningPreferences().temperatures[0];
    const auto old_temperatures = g_display_dashboard_snapshot.temperatures;
    g_display_dashboard_snapshot.temperatures = {};
    paint();
    cpu_setup();
    Check(g_renderer->CpuSetupOpenForTest(), "CPU Setup must open inline on the unavailable reading");
    SaveOwnedWindowFixture(L"settings-cpu-setup.png");
    auto& temperature = g_display_dashboard_snapshot.temperatures;
    temperature.provider_connected = true;
    paint();
    SaveOwnedWindowFixture(L"settings-cpu-connected.png");
    temperature.readings[0] = {true, 54, GetTickCount64(), L"CPU Package", L"Test CPU", L"LibreHardwareMonitor"};
    paint();
    Check(!g_renderer->CpuSetupOpenForTest(), "The inline help must close when a fresh CPU reading arrives");
    g_display_dashboard_snapshot.temperatures = old_temperatures;
    paint();
    const auto cpu_rule_after_setup = g_renderer->GetWarningPreferences().temperatures[0];
    Check(cpu_rule_after_setup.enabled == initial_cpu_rule.enabled &&
        cpu_rule_after_setup.threshold == initial_cpu_rule.threshold,
        "Opening CPU help must leave the saved alert rule intact");

    const bool old_alerts = g_renderer->IsAlertsEnabled();
    click(int(m.Right() - 40), int(warnings.alert_top + 30));
    press(m.Navigation(SettingsLayout::floating));
    SaveOwnedWindowFixture(L"settings-floating.png");
    const auto floating = GetFloatingMonitorSettingsLayout(m.Left(), m.Right(), m.y, m.height, 0);
    press(floating.cpu_row);
    key(VK_END);
    SaveOwnedWindowFixture(L"settings-position.png");
    const auto scrolled = GetFloatingMonitorSettingsLayout(m.Left(), m.Right(), m.y, m.height, floating.scroll_max);
    const bool old_lock = g_renderer->IsFloatingMonitorPositionLocked();
    const bool old_cpu = g_renderer->IsFloatingMonitorCpuShown();
    press(scrolled.lock_row);
    Check(g_renderer->IsUseBitsPerSecond() == old_units && g_renderer->IsAlertsEnabled() == old_alerts &&
        g_renderer->IsFloatingMonitorCpuShown() == old_cpu && g_renderer->IsFloatingMonitorPositionLocked() == old_lock,
        "Cross-page edits must stay in the Settings draft");
    press(m.Save());
    Check(g_renderer->IsUseBitsPerSecond() != old_units && g_renderer->IsAlertsEnabled() != old_alerts &&
        g_renderer->IsFloatingMonitorCpuShown() != old_cpu && g_renderer->IsFloatingMonitorPositionLocked() != old_lock,
        "Save must apply edits across pages, including scrolled controls");
    Check(g_renderer->GetWarningPreferences().temperatures[0].enabled == initial_cpu_rule.enabled,
        "The CPU Setup link must never stage a threshold switch toggle");
    press(scrolled.lock_row);
    key(VK_HOME);
    press(floating.cpu_row);
    press(m.Navigation(SettingsLayout::general));
    press(general.units);
    press(m.Navigation(SettingsLayout::alerts));
    click(int(m.Right() - 40), int(warnings.alert_top + 30));
    press(m.Save());
    press(m.Navigation(SettingsLayout::taskbar));
    const auto page = SettingsLayout::GetTaskbar(m, 0);
    const auto light = SettingsLayout::Option(page.font, 1, 2);
    press(light);
    press(m.Undo());
    press(m.Save());
    Check(g_renderer->GetTaskbarFont() == Font::JetBrainsMono, "Undo must discard the selected font");
    press(light);
    SaveOwnedWindowFixture(L"settings-taskbar.png");
    Check(g_renderer->GetTaskbarFont() == Font::JetBrainsMono && !g_renderer->SettingsSaveMessageForTest() &&
        Width(g_widget_hwnd) == original.right - original.left,
        "Choosing a font must leave the committed widget and save message alone until Save");
    const auto writes = g_renderer->SettingsWritesForTest();
    g_renderer->FailNextSettingsWriteForTest();
    press(m.Save());
    const wchar_t* feedback = g_renderer->SettingsSaveMessageForTest();
    Check(feedback && wcscmp(feedback, L"Couldn't save") == 0 && g_renderer->SettingsWritesForTest() == writes,
        "A failed settings write must show failure rather than confirmation");
    press(m.Save());
    feedback = g_renderer->SettingsSaveMessageForTest();
    RECT light_bounds{};
    Check(GetWindowRect(g_widget_hwnd, &light_bounds) && g_renderer->GetTaskbarFont() == Font::Bahnschrift &&
        EqualRect(&light_bounds, &original), "Bahnschrift must keep the original widget width and tray anchor");
    Check(feedback && wcscmp(feedback, L"Settings saved") == 0 && g_renderer->SettingsWritesForTest() == writes + 1,
        "Retry must report the successful settings write");

    press(SettingsLayout::Option(page.font, 0, 2));
    Check(!g_renderer->SettingsSaveMessageForTest(), "A fresh draft must clear the previous save confirmation");
    press(m.Save());
    RECT compact{};
    Check(GetWindowRect(g_widget_hwnd, &compact) && EqualRect(&compact, &original) &&
        g_renderer->GetTaskbarFont() == Font::JetBrainsMono,
        "Saving JetBrains Mono must immediately restore the original anchored bounds");
    const auto first_row = SettingsLayout::ColorRow(page.colors, 0);
    press(SettingsLayout::ColorPicker(first_row));
    Check(g_renderer->Popup().EditingColor(), "Taskbar swatch must open the color panel");
    const auto type_hex = [&](const wchar_t* value) {
        for (;*value; ++value) SendMessageW(g_main_hwnd,WM_CHAR,*value,0);
        paint();
    };
    const int color_top = (client.bottom-444)/2;
    click(client.right/2,color_top+122);
    SendMessageW(g_main_hwnd,WM_MOUSEMOVE,MK_LBUTTON,MAKELPARAM(client.right/2,color_top+218));
    SendMessageW(g_main_hwnd,WM_LBUTTONUP,0,MAKELPARAM(client.right/2,color_top+218));
    click(client.right/2+91,color_top+405);
    press(m.Save());
    Check(g_renderer->TaskbarValueColorForTest()==RGB(0,0,0), "Drag to black and apply to the taskbar");
    press(SettingsLayout::ResetColor(first_row));
    press(m.Save());
    press(SettingsLayout::ColorPicker(first_row));
    type_hex(L"#347");
    key(VK_RETURN);
    Check(g_renderer->Popup().EditingColor(), "Incomplete hex must stay open");
    type_hex(L"8EF");
    SaveOwnedWindowFixture(L"settings-modern-color.png");
    key(VK_ESCAPE);
    Check(!g_renderer->Popup().Open() && g_renderer->IsSettingsOpen(), "Escape closes only the color panel");
    press(SettingsLayout::ColorPicker(first_row));
    type_hex(L"ffffff");
    key(VK_RETURN);
    Check(!g_renderer->Popup().Open() && g_renderer->TaskbarValueColorForTest()==CLR_INVALID,
        "Color must stage until Save");
    press(m.Save());
    Check(g_renderer->TaskbarValueColorForTest()==RGB(255,255,255),"Typed hex must apply");
    press(SettingsLayout::ResetColor(first_row));
    press(m.Save());
    g_renderer->ChooseColorForTest(RGB(255, 255, 255));
    press(SettingsLayout::ColorPicker(first_row));
    press(m.Save());
    Check(g_renderer->TaskbarValueColorForTest() == RGB(255, 255, 255),
        "Explicit white must be distinct from automatic taskbar color");
    SaveOwnedWindowFixture(L"settings-white.png");
    press(SettingsLayout::ResetColor(first_row));
    press(m.Save());
    Check(g_renderer->TaskbarValueColorForTest() == CLR_INVALID, "Reset must restore the automatic palette");
    press(m.Navigation(SettingsLayout::general));
    press(general.limit);
    const auto type = [](const std::wstring& text) {
        for (wchar_t c : text) SendMessageW(g_main_hwnd, WM_CHAR, c, 0);
    };
    type(L"12.5");
    press(m.Save());
    press(general.limit);
    key(VK_RETURN);
    press(m.Save());
    Check(g_renderer->DataLimitForTest() == 25ULL * 512 * 1024 * 1024, "Opening a fractional cap must preserve it");
    press(general.limit);
    type(L"0");
    press(m.Save());
    press(m.Navigation(SettingsLayout::alerts));
    const auto initial_rules = g_renderer->GetWarningPreferences();
    const int rule_y = int(warnings.row[0] + warnings.input_offset + warnings.control_h / 2);
    click(int(warnings.input_left + 20), rule_y);
    type(L"275");
    click(int(warnings.unit_left + 10), rule_y);
    click(int(warnings.toggle_right - 10), int(warnings.row[0] + warnings.switch_offset + 11));
    press(m.Save());
    const auto new_rules = g_renderer->GetWarningPreferences();
    Check(new_rules.traffic_threshold == 275 && new_rules.traffic_enabled != initial_rules.traffic_enabled &&
        new_rules.traffic_gigabytes != initial_rules.traffic_gigabytes, "Threshold editor, units and switch must all work");
    press(m.Defaults());
    press(m.Save());
    press(m.Navigation(SettingsLayout::floating));
    const auto old_size = g_renderer->GetFloatingMonitorFontSize();
    const auto old_weight = g_renderer->GetFloatingMonitorTextWeight();
    press(floating.weight_controls[2]);
    press(floating.font_plus);
    press(m.Save());
    Check(g_renderer->GetFloatingMonitorFontSize() == old_size + 1 &&
        g_renderer->GetFloatingMonitorTextWeight() == FloatingMonitorText::Weight::Bold,
        "Floating text size and weight controls must remain independent");
    const auto thumb = SettingsLayout::ScrollThumb(m, 0, floating.scroll_max);
    const auto x = static_cast<int>(thumb.left + 2);
    click(x, int(thumb.top + 6));
    SendMessageW(g_main_hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(x, int(m.Bottom())));
    SendMessageW(g_main_hwnd, WM_LBUTTONUP, 0, MAKELPARAM(x, int(m.Bottom())));
    UpdateWindow(g_main_hwnd);
    const auto old_opacity = g_renderer->GetFloatingMonitorOpacity();
    press(scrolled.opacity_minus);
    press(m.Save());
    Check(g_renderer->GetFloatingMonitorOpacity() == old_opacity - 5, "Dragging the scrollbar must reveal the correct opacity buttons");
    press(scrolled.transparent_row);
    press(scrolled.opacity_minus);
    press(m.Save());
    Check(g_renderer->IsFloatingMonitorBackgroundTransparent() && g_renderer->GetFloatingMonitorOpacity() == old_opacity - 5,
        "A transparent panel must leave its previous opacity unchanged");
    press(m.Defaults());
    press(m.Save());
    Check(g_renderer->GetFloatingMonitorFontSize() == old_size && g_renderer->GetFloatingMonitorTextWeight() == old_weight &&
        !g_renderer->IsFloatingMonitorBackgroundTransparent(), "Floating defaults must restore typography and window behavior");
    const ActiveTab previous_tab = g_renderer->GetActiveTab();
    press(m.Back());
    RECT after{};
    Check(!g_renderer->IsSettingsOpen() && GetWindowRect(g_main_hwnd, &after) && EqualRect(&before, &after) &&
        g_renderer->GetActiveTab() == previous_tab && IsWindowVisible(g_main_hwnd),
        "Back must return to the same visible main tab and window bounds");

    const auto previous_theme = g_renderer->GetTheme();
    click(after.right - after.left - 152, 24);
    key(VK_END);
    const auto theme = SettingsLayout::GetGeneral(m, general.scroll_max).theme.options[0].bounds;
    click(int(theme.left + 15), int(theme.top + 15));
    press(m.Save());
    Check(g_renderer->GetTheme() == ThemeMode::Dark, "The theme choice must apply after Save");
    SaveOwnedWindowFixture(L"settings-general-dark.png");
    g_has_display_dashboard_snapshot = true;
    g_display_dashboard_snapshot.gpu.devices = {integrated, dedicated};
    g_renderer->SetDraftGpuId(integrated.id);
    paint();
    SaveOwnedWindowFixture(L"settings-gpu-dark.png");
    press(m.Undo());
    g_display_dashboard_snapshot.gpu = original_gpu;
    g_has_display_dashboard_snapshot = ready;
    paint();
    press(m.Navigation(SettingsLayout::taskbar));
    SaveOwnedWindowFixture(L"settings-taskbar-dark.png");
    press(m.Navigation(SettingsLayout::floating));
    SendMessageW(g_main_hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, -8 * WHEEL_DELTA), 0);
    UpdateWindow(g_main_hwnd);
    SaveOwnedWindowFixture(L"settings-colors-dark.png");
    const auto colors_page = GetFloatingMonitorSettingsLayout(m.Left(), m.Right(), m.y, m.height, 8 * 52.f);
    press(colors_page.color_controls[0]);
    Check(g_renderer->Popup().EditingColor(),"Floating colors should share the picker");
    type_hex(L"EF6DAD");
    SaveOwnedWindowFixture(L"settings-modern-color-dark.png");
    click(10,100);
    Check(!g_renderer->Popup().Open(), "Outside click cancels the color picker");
    g_renderer->ChooseColorForTest(RGB(0, 0, 0));
    press(colors_page.color_controls[0]);
    press(m.Save());
    Check(g_renderer->FloatingValueColorForTest() == RGB(0, 0, 0), "Black is a valid floating value color");
    SaveOwnedWindowFixture(L"settings-black.png");
    press(SettingsLayout::ResetColor(colors_page.color_rows[0]));
    press(m.Save());
    Check(g_renderer->FloatingValueColorForTest() == CLR_INVALID, "Reset must restore automatic floating text");
    key(VK_ESCAPE);
    Check(!g_renderer->IsSettingsOpen(), "Esc must close Settings with no active editor");
    SaveOwnedWindowFixture(L"settings-dashboard-dark.png");
    g_renderer->SetTheme(previous_theme);
    click(after.right - after.left - 152, 24);
    SetWindowPos(g_main_hwnd, nullptr, 50, 50, 460, 650, SWP_NOZORDER | SWP_NOACTIVATE);
    GetClientRect(g_main_hwnd, &client);
    const auto narrow = SettingsLayout::Get(D2D1::SizeF(float(client.right), float(client.bottom)));
    press(narrow.Navigation(SettingsLayout::taskbar));
    key(VK_END);
    SaveOwnedWindowFixture(L"settings-narrow.png");
    const auto end = SettingsLayout::GetTaskbar(narrow, 1000);
    g_renderer->ChooseColorForTest(RGB(21, 40, 89));
    press(SettingsLayout::ColorPicker(SettingsLayout::ColorRow(end.colors, 0)));
    press(narrow.Save());
    Check(g_renderer->TaskbarValueColorForTest() == RGB(21, 40, 89), "Narrow scrolled settings must use the drawn picker");
    press(narrow.Defaults());
    press(narrow.Save());
    Check(g_renderer->TaskbarValueColorForTest() == CLR_INVALID, "Taskbar Defaults must restore automatic colors");
    press(narrow.Back());
    SaveOwnedWindowFixture(L"settings-modern-narrow-title.png");
    SetWindowPos(g_main_hwnd, nullptr, before.left, before.top, before.right - before.left, before.bottom - before.top,
        SWP_NOZORDER | SWP_NOACTIVATE);
    g_renderer->EnableNavigationAnimationForTest();
    g_renderer->SetMainTimeForTest(41000);
    g_renderer->SetActiveTab(ActiveTab::Apps);
    paint();
    Check(g_renderer->PageTranslationForTest() > 0, "Main tabs must use the same lightweight slide");
    g_renderer->SetMainTimeForTest(41190);
    AppActivitySnapshot apps;
    apps.bandwidth_available = apps.is_admin = true;
    AppActivityItem sample;
    sample.name = L"Sample Browser";
    sample.path = L"C:\\Program Files\\Sample Browser\\browser.exe";
    sample.pid = 4012;
    sample.processes = {{4012,8192,1024,true},{7200,4096,512,false}};
    sample.status = L"live";
    sample.total_download_bytes = 12288;
    sample.total_upload_bytes = 1536;
    apps.active_apps.push_back(sample);
    AppActivityItem system;
    system.pid = 4;
    system.name = L"System";
    system.status = L"background";
    system.total_download_bytes = 124;
    apps.active_apps.push_back(system);
    const auto render_apps = [&] {
        g_renderer->Render(g_main_hwnd, g_display_dashboard_snapshot, {}, apps, {}, {}, {});
    };
    render_apps();
    Check(g_renderer->AppAt(100,301) && g_renderer->AppAt(100,301)->pid==4012,"Right click resolves the rendered app");
    SendMessageW(g_main_hwnd,WM_RBUTTONUP,0,MAKELPARAM(100,301));
    Check(g_renderer->Popup().Open(),"App details should open");
    UpdateWindow(g_main_hwnd);
    render_apps();
    SaveOwnedWindowFixture(L"settings-modern-apps.png");
    Check(AppSearchLinkForTest(sample.path).empty() && AppSearchLinkForTest(L"../private").empty() &&
        AppSearchLinkForTest(L"a&b.exe")==L"https://www.google.com/search?q=%61%26%62%2E%65%78%65",
        "Web search must encode one filename and reject paths");
    apps.active_apps.clear();
    key(VK_RETURN);
    Check(g_renderer->Popup().Open(),"Process list must retain the original snapshot");
    SaveOwnedWindowFixture(L"settings-modern-processes.png");
    key(VK_ESCAPE);
    ShowToolsExportPicker(g_main_hwnd,ToolsExportPicker::Period);
    paint();
    key(VK_HOME);
    key(VK_RETURN);
    Check(g_renderer->GetToolsExportPeriodIndex()==0,"Export period selection must apply");
    g_renderer->SetMainTimeForTest(41000);
    g_renderer->SetActiveTab(ActiveTab::Dashboard);
    g_renderer->SetMainTimeForTest(41200);
    paint();
    Check(g_renderer->GetActiveTab() == ActiveTab::Dashboard && g_renderer->PageTranslationForTest() == 0,
        "A second tab selection must take effect promptly");
    const float home = g_renderer->ScrollOffsetForTest();
    g_renderer->OnMouseWheel(-WHEEL_DELTA);
    paint();
    Check(g_renderer->ScrollOffsetForTest() > home && g_renderer->ScrollOffsetForTest() < home + 64,
        "Dashboard scroll must begin at the visible position");
    g_renderer->SetMainTimeForTest(41400);
    paint();
    Check(g_renderer->ScrollOffsetForTest() == home + 64, "Dashboard scroll must reach one full notch");
    g_renderer->OnMouseWheel(30 * WHEEL_DELTA);
    paint();
    g_renderer->SetMainTimeForTest(0);
    g_renderer->RefreshAnimationPreference();
}

void WelcomePages() {
    namespace Tour = WatchmanWelcome;
    RECT before{};
    GetWindowRect(g_main_hwnd, &before);
    const auto old_theme = g_renderer->GetTheme();
    const auto writes = g_renderer->SettingsWritesForTest();
    uint64_t now = 42000;
    const auto paint = [&](unsigned advance = 0) {
        g_renderer->SetMainTimeForTest(now += advance);
        InvalidateRect(g_main_hwnd, nullptr, FALSE);
        UpdateWindow(g_main_hwnd);
    };
    const auto key = [&](WPARAM code) { SendMessageW(g_main_hwnd, WM_KEYDOWN, code, 0); paint(); };
    const auto click = [&](Tour::Rect r) {
        SendMessageW(g_main_hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(int((r.left + r.right) / 2), int((r.top + r.bottom) / 2)));
        SendMessageW(g_main_hwnd, WM_LBUTTONUP, 0, MAKELPARAM(int((r.left + r.right) / 2), int((r.top + r.bottom) / 2)));
        paint();
    };
    for (const bool dark : {false, true}) {
        SetWindowPos(g_main_hwnd, nullptr, 50, 50, dark ? 460 : 560, dark ? 650 : 820, SWP_NOZORDER | SWP_NOACTIVATE);
        RECT client{};
        GetClientRect(g_main_hwnd, &client);
        g_renderer->SetTheme(dark ? ThemeMode::Dark : ThemeMode::Light);
        g_renderer->EnableNavigationAnimationForTest(!dark);
        paint();
        key(VK_F1);
        for (int i = 0; i < Tour::page_count; ++i) {
            const auto layout = Tour::GetLayout(float(client.right), float(client.bottom), i);
            Check(g_renderer->IsWelcomeTourOpen(), "Every preview must be reachable using Next");
            Check(g_renderer->NeedsAnimationFrame() == !dark, "Reduced motion must render the final state immediately");
            if (!dark) {
                paint(320);
                Check(g_renderer->NeedsAnimationFrame(), "The example animation must advance over multiple frames");
                if (i == 3) SaveOwnedWindowFixture(L"settings-welcome-tray-start.png");
            }
            paint(1600);
            Check(!g_renderer->NeedsAnimationFrame(), "Tour animations must settle without a continuous redraw");
            const std::wstring name = (dark ? L"settings-welcome-dark-" : L"settings-welcome-") + std::to_wstring(i + 1) + L".png";
            SaveOwnedWindowFixture(name.c_str());
            click(layout.illustration);
            Check(g_renderer->IsWelcomeTourOpen(), "Illustrations must not execute example actions");
            if (i == 1) { click(layout.back); key(VK_RIGHT); }
            click(layout.next);
        }
        Check(!g_renderer->IsWelcomeTourOpen() && g_renderer->GetActiveTab() == ActiveTab::Dashboard,
            "Open dashboard must return to Dashboard");
    }
    key(VK_F1);
    key(VK_RIGHT);
    key(VK_ESCAPE);
    Check(!g_renderer->IsWelcomeTourOpen() && g_renderer->SettingsWritesForTest() == writes,
        "Skipping or finishing the tour must not write monitoring settings");
    g_renderer->SetMainTimeForTest(0);
    g_renderer->RefreshAnimationPreference();
    g_renderer->SetTheme(old_theme);
    SetWindowPos(g_main_hwnd, nullptr, before.left, before.top, before.right - before.left, before.bottom - before.top,
        SWP_NOZORDER | SWP_NOACTIVATE);
}

void DataCalendarAndBack() {
    RECT before{};
    Check(GetWindowRect(g_main_hwnd, &before), "Could not read the Data fixture window bounds");
    SetWindowPos(g_main_hwnd, nullptr, 50, 50, 460, 650, SWP_NOZORDER | SWP_NOACTIVATE);
    RECT client{};
    Check(GetClientRect(g_main_hwnd, &client), "Could not read the compact Data client area");
    const ThemeMode old_theme = g_renderer->GetTheme();
    g_renderer->SetTheme(ThemeMode::Light);
    g_renderer->SetActiveTab(ActiveTab::Data);
    g_renderer->SetDataRangeIndex(2);
    const auto [initial_range, year, initial_month] = g_renderer->DataPeriodForTest();
    constexpr uint64_t gib = 1ULL << 30;
    TrafficHistorySnapshot history;
    for (int i = 0; i < 13; ++i) history.available_years.push_back(year - i);
    for (int i = 1; i <= 12; ++i) {
        wchar_t month[8]{};
        swprintf_s(month, L"%04d-%02d", year, i);
        history.monthly_history.push_back({month, (i % 7 + 1) * gib, (i % 3 + 1) * gib});
        for (int day = 1; day <= 28; ++day) {
            wchar_t date[11]{};
            swprintf_s(date, L"%s-%02d", month, day);
            history.history.push_back({date, (day % 7 + 1) * (gib / 8), (day % 4 + 1) * (gib / 16)});
        }
    }
    uint64_t now = 50000;
    const auto paint = [&] {
        UpdateWindow(g_main_hwnd);
        g_renderer->SetMainTimeForTest(now += 200);
        g_renderer->Render(g_main_hwnd, g_display_dashboard_snapshot, {}, {}, history, {}, {});
    };
    const auto click = [&](int x, int y) {
        SendMessageW(g_main_hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
        paint();
    };
    const int center_x = client.right / 2;
    const int trigger_y = int(UIStyle::TITLEBAR_HEIGHT + UIStyle::TABBAR_HEIGHT) + 310;
    const int picker_left = center_x - 152;
    const int viewport_bottom = client.bottom - int(UIStyle::STATUSBAR_HEIGHT);
    paint();
    SaveOwnedWindowFixture(L"settings-data-monthly.png");
    click(center_x + 80, trigger_y + 18);
    Check(g_renderer->DataPickerOpenForTest(), "The extended month button edge must open the calendar");
    SaveOwnedWindowFixture(L"settings-data-month-picker.png");
    const int month_picker_top = trigger_y - 10 - 254;
    click(picker_left + 28, month_picker_top + 82); // Previous year.
    click(picker_left + 48, month_picker_top + 144); // January.
    Check(!g_renderer->DataPickerOpenForTest() && g_renderer->DataPeriodForTest() == std::tuple{2, year - 1, 1},
        "The month grid must apply a month from the previous year");

    g_renderer->SetDataRangeIndex(3);
    g_renderer->SetTheme(ThemeMode::Dark);
    paint();
    SaveOwnedWindowFixture(L"settings-data-yearly.png");
    click(center_x + 61, trigger_y + 18);
    Check(!g_renderer->DataPickerOpenForTest(), "Outside the compact year button must stay inactive");
    click(center_x, trigger_y + 18);
    Check(g_renderer->DataPickerOpenForTest(), "Year button must open the year grid");
    SaveOwnedWindowFixture(L"settings-data-year-picker.png");
    const int year_picker_top = viewport_bottom - 10 - 460;
    click(picker_left + 28, year_picker_top + 82); // Older years page.
    click(picker_left + 60, year_picker_top + 125); // Oldest saved year.
    Check(!g_renderer->DataPickerOpenForTest() && g_renderer->DataPeriodForTest() == std::tuple{3, year - 12, initial_month},
        "The older years page must select the visible year");
    click(center_x, trigger_y + 18);
    Check(g_renderer->DataPickerOpenForTest(), "The selected year must be reopenable");
    SendMessageW(g_main_hwnd, WM_KEYDOWN, VK_ESCAPE, 0);
    paint();
    Check(!g_renderer->DataPickerOpenForTest(), "Escape must dismiss the calendar");

    g_renderer->OnMouseWheel(-WHEEL_DELTA, false);
    paint();
    const float previous_scroll = g_renderer->ScrollOffsetForTest();
    const auto previous_period = g_renderer->DataPeriodForTest();
#ifdef WATCHMAN_LICENSE_PREVIEW
    const auto badge = WatchmanLicense::Badge(float(client.right));
    Check(badge.right < MainContentLayout::GetTitlebar(float(client.right)).feedback_left &&
        badge.left >= 132 && badge.right - badge.left >= 74 &&
        !g_renderer->IsTitlebarDragRegion(int(badge.left + 12),24) && g_renderer->IsTitlebarDragRegion(70,24),
        "Trial status must stay separate from Feedback and the draggable wordmark");
    click(int(badge.left + 12),24);
    Check(g_renderer->IsSettingsOpen(), "Trial button beside Watchman must open Settings");
    SaveOwnedWindowFixture(L"settings-narrow-license.png");
    const auto return_button = SettingsLayout::Get(D2D1::SizeF(float(client.right), float(client.bottom))).Back();
    click(int(return_button.left + 24), int(return_button.top + 15));
    Check(!g_renderer->IsSettingsOpen() && g_renderer->GetActiveTab() == ActiveTab::Data &&
        g_renderer->DataPeriodForTest() == previous_period && g_renderer->ScrollOffsetForTest() == previous_scroll,
        "Leaving License must preserve the active Data view");
#endif
    const auto titlebar = MainContentLayout::GetTitlebar(float(client.right));
    const int gear_x = int(titlebar.gear_left + titlebar.action_size / 2);
    click(gear_x, 24);
    const auto settings = SettingsLayout::Get(D2D1::SizeF(float(client.right), float(client.bottom)));
    const auto back = settings.Back();
    const int back_x = int((back.left + back.right) / 2);
    const int back_y = int((back.top + back.bottom) / 2);
    POINT screen{back_x, back_y};
    ClientToScreen(g_main_hwnd, &screen);
    Check(g_renderer->IsSettingsOpen() &&
        SendMessageW(g_main_hwnd, WM_NCHITTEST, 0, MAKELPARAM(screen.x, screen.y)) == HTCLIENT,
        "Left Back button must receive a click instead of starting a window drag");
    SaveOwnedWindowFixture(L"settings-back-left.png");
    click(back_x, back_y);
    Check(!g_renderer->IsSettingsOpen() && g_renderer->GetActiveTab() == ActiveTab::Data &&
        g_renderer->DataPeriodForTest() == previous_period && g_renderer->ScrollOffsetForTest() == previous_scroll,
        "Back must restore the Data tab, selected year, and scroll position");
    click(gear_x, 24);
    g_renderer->SetDraftGpuId(L"unapplied-draft");
    const auto gpu_before = g_renderer->MonitoredGpuId();
    SendMessageW(g_main_hwnd, WM_XBUTTONUP, MAKEWPARAM(0, XBUTTON1), MAKELPARAM(12, 120));
    paint();
    Check(!g_renderer->IsSettingsOpen() && g_renderer->DataPeriodForTest() == previous_period &&
        g_renderer->ScrollOffsetForTest() == previous_scroll && g_renderer->MonitoredGpuId() == gpu_before,
        "Mouse Back must return to the same Data state without applying the Settings draft");
    g_renderer->SetTheme(old_theme);
    g_renderer->SetMainTimeForTest(0);
    g_renderer->SetActiveTab(ActiveTab::Dashboard);
    SetWindowPos(g_main_hwnd, nullptr, before.left, before.top, before.right - before.left,
        before.bottom - before.top, SWP_NOZORDER | SWP_NOACTIVATE);
}

void UpdateNoticeUiFixture(WatchmanEngine& engine) {
    std::cout << "Native recovery: three-surface update UI fixture (not a published release)" << std::endl;
    g_renderer->DismissSettings();
    g_renderer->SetActiveTab(ActiveTab::Dashboard);
    const auto saved = g_renderer->SettingsWritesForTest();
    const auto result = WatchmanUpdates::EvaluateResponse(200,
        R"({"tag_name":"v9.8.7","html_url":"https://github.com/rayhan138/Watchman/releases/tag/v9.8.7","draft":false,"prerelease":false})",
        WatchmanUpdates::Version{2, 0, 1, 0});
    Check(result.status == WatchmanUpdates::Status::Available, "Update UI needs an explicit newer-version fixture");
    g_renderer->SetUpdateResult(result);
    g_renderer->OfferUpdatePrompt(false);
    Check(!g_renderer->IsUpdatePromptOpen(), "Quiet startup must not open/consume the update prompt");
    g_renderer->OfferUpdatePrompt(true);
    Check(g_renderer->IsUpdatePromptOpen(), "A deliberate app opening should offer the update prompt");
    NetworkSnapshot network; network.is_connected = true;
    const auto paint = [&] {
        g_renderer->SetRuntimeStatus(L"");
        g_renderer->Render(g_main_hwnd, g_display_dashboard_snapshot, network, {}, {}, {}, {});
    };
    SetWindowPos(g_main_hwnd, HWND_TOP, 20, 20, 560, 700, SWP_SHOWWINDOW);
    g_renderer->SetTheme(ThemeMode::Light); paint();
    SaveOwnedWindowFixture(L"update-ui-light-FIXTURE.png");
    const auto tab = g_renderer->GetActiveTab();
    g_renderer->OnLButtonDown(g_main_hwnd, 150, 65, engine);
    Check(g_renderer->GetActiveTab() == tab && g_renderer->IsUpdatePromptOpen(), "Modal must consume clicks instead of activating the page behind it");
    g_renderer->SetTheme(ThemeMode::Dark); paint();
    SaveOwnedWindowFixture(L"update-ui-dark-FIXTURE.png");
    SetWindowPos(g_main_hwnd, HWND_TOP, 20, 20, 460, 650, 0); paint();
    SaveOwnedWindowFixture(L"update-ui-compact-FIXTURE.png");
    SendMessageW(g_main_hwnd, WM_KEYDOWN, VK_ESCAPE, 1);
    Check(!g_renderer->IsUpdatePromptOpen() && !g_renderer->Updates().MayPrompt() && g_renderer->Updates().Available(),
        "Escape must dismiss only this version's prompt, preserving the footer and monitoring");
    paint();
    SaveOwnedWindowFixture(L"update-footer-dark-FIXTURE.png", true);
    g_renderer->SetTheme(ThemeMode::Light); paint();
    SaveOwnedWindowFixture(L"update-footer-light-FIXTURE.png", true);
    g_renderer->OfferUpdatePrompt(true);
    Check(!g_renderer->IsUpdatePromptOpen(), "App activation must not nag after a version was dismissed");
    g_renderer->OfferUpdatePrompt(true, true);
    Check(g_renderer->IsUpdatePromptOpen(), "A deliberate update notification click can reopen a dismissed prompt");
    g_renderer->HandleUpdatePromptKeyDown(g_main_hwnd, VK_TAB, false); // Download -> Not now
    g_renderer->HandleUpdatePromptKeyDown(g_main_hwnd, VK_RETURN, false);
    Check(!g_renderer->IsUpdatePromptOpen(), "Keyboard focus must reach the non-download action");
    g_renderer->OfferUpdatePrompt(true, true);
    g_renderer->HandleUpdatePromptKeyDown(g_main_hwnd, VK_TAB, true); // Download -> cross
    g_renderer->HandleUpdatePromptKeyDown(g_main_hwnd, VK_SPACE, false);
    Check(!g_renderer->IsUpdatePromptOpen(), "Shift-Tab must reach the dismiss cross");
    g_renderer->OfferUpdatePrompt(true, true);
    const auto l = WatchmanUpdates::Presentation::GetLayout(460, 650);
    const LPARAM cross = MAKELPARAM(static_cast<int>((l.close.left + l.close.right) / 2), static_cast<int>((l.close.top + l.close.bottom) / 2));
    SendMessageW(g_main_hwnd, WM_LBUTTONDOWN, MK_LBUTTON, cross);
    SendMessageW(g_main_hwnd, WM_LBUTTONDBLCLK, MK_LBUTTON, cross);
    Check(!g_renderer->IsUpdatePromptOpen() && g_renderer->GetActiveTab() == tab, "Dismissal double-click must not reach a newly exposed page control");
    Check(g_renderer->SettingsWritesForTest() == saved, "Update notice actions must not rewrite unrelated settings");
    g_renderer->SetUpdateResult({WatchmanUpdates::Status::Unavailable, {}, 403});
    Check(g_renderer->Updates().Available() && !g_renderer->IsUpdatePromptOpen(), "Failed recheck must keep the last confirmed update without reopening it");
    g_renderer->SetUpdateResult({WatchmanUpdates::Status::UpToDate, {}, 0});
    Check(!g_renderer->Updates().Available(), "A genuinely current/withdrawn result must clear update UI");
    g_renderer->OpenWelcomeTour();
    g_renderer->SetUpdateResult(result);
    g_renderer->OfferUpdatePrompt(true, true);
    Check(g_renderer->IsWelcomeTourOpen() && !g_renderer->IsUpdatePromptOpen(), "An update prompt must queue behind the welcome tour, not stack on it");
}

void Exercise() {
    Register(L"WatchmanWindowClass", WndProc);
    Register(L"WatchmanWidgetClass", WidgetWndProc);
    Register(L"WatchmanFloatingMonitorClass", FloatingMonitorWndProc);
    for (const auto* name : {L"Shell_TrayWnd", L"MSTaskListWClass", L"TrayNotifyWnd", L"ReBarWindow32", L"Progman", L"WorkerW"}) Register(name);
    auto renderer = std::make_unique<AppRenderer>();
    WatchmanEngine engine; // Cheap construction; deliberately never Start.
    g_renderer = renderer.get();
    g_engine = &engine;
    // At launch, preferences may request the widget before CreateWindowExW
    // returns the dashboard. Never start a host with a permanently null target.
    g_renderer->SetWidgetEnabled(true);
    tm_use_taskbar_for_test(nullptr);
    UpdateWidgetState(true);
    Check(!g_widget_hwnd, "An early update must wait for the dashboard message target");
    g_main_hwnd = CreateWindowExW(WatchmanWindowLifecycle::MainExStyle, L"WatchmanWindowClass",
        L"Watchman test window", WatchmanWindowLifecycle::MainStyle, 100, 100, 480, 650,
        nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    Check(g_main_hwnd != nullptr, "Could not create the native main window");
    Check(!g_renderer->MainResourcesInitializedForTest(), "A hidden host must not initialize dashboard fonts/graphics");
    // The first frame must work before the engine or floating HWND exists.
    // Keep the same dashboard target when monitoring starts.
    {
        FakeShell shell;
        g_engine = nullptr;
        UpdateWidgetState(true);
        ExpectFrame("The startup widget must paint before monitoring starts");
        Check(!g_floating_monitor_hwnd && !IsWindowVisible(g_main_hwnd) &&
            reinterpret_cast<HWND>(GetWindowLongPtrW(g_widget_hwnd, GWLP_USERDATA)) == g_main_hwnd,
            "Widget-first startup must retain its hidden repaint target");
        g_engine = &engine;
        g_renderer->SetWidgetEnabled(false);
        UpdateWidgetState();
        SendMessageW(g_widget_hwnd, WM_CLOSE, 0, 0);
        Check(Wait([&] { return !g_widget_hwnd; }), "Release early host before simulated Explorer restart");
        g_renderer->SetWidgetEnabled(true);
        g_renderer->ResetWidgetHost();
    }
    QuietStartupWithUnavailableTray();
    g_renderer->SaveSettings();
    const auto saved = g_renderer->SettingsWritesForTest();
    g_renderer->SetActiveTab(ActiveTab::Data);
    g_renderer->OnMouseMove(20, 65);
    g_renderer->SaveSettings();
    Check(g_renderer->SettingsWritesForTest() == saved, "Tab/hover-only interactions must not rewrite Registry preferences");
    g_renderer->SetActiveTab(ActiveTab::Dashboard);
    g_renderer->SetWidgetEnabled(false); g_renderer->SaveSettings(); g_renderer->SaveSettings();
    Check(g_renderer->SettingsWritesForTest() == saved + 1, "A real preference change needs one persisted batch, not repeated batches");
    g_renderer->SetWidgetEnabled(true);
    const auto engine_identity = g_engine;

    tm_use_taskbar_for_test(nullptr);
    const HWND unrelated = Window(L"STATIC", nullptr, 0, 0, 10, 10, false);
    g_widget_hwnd = unrelated; // A recycled non-null HWND with the wrong class.
    UpdateWidgetState(true);
    Check(IsWindow(unrelated) && g_widget_hwnd != unrelated,
        "Stale host recovery must replace, not re-style or destroy, an unrelated owned window");
    DestroyWindow(unrelated);
    Expect(Status::WaitingForShell, "Missing taskbar must be distinguishable from an API failure");
    Check(IsWindow(g_widget_hwnd) && !IsWindowVisible(g_widget_hwnd), "Host may exist but cannot float over the desktop");

    auto shell = std::make_unique<FakeShell>(false, false);
    ShellEvent();
    Expect(Status::WaitingForLayout, "Incomplete shell hierarchy must wait for layout");
    shell->list = Window(L"MSTaskListWClass", shell->bar, 40, 0, 850, 48);
    shell->tray = Window(L"TrayNotifyWnd", shell->bar, 920, 0, 80, 48);
    UpdateWidgetState();
    Expect(Status::NoSpace, "An insufficient known gap must be a no-space outcome");
    Check(!IsWindowVisible(g_widget_hwnd) && GetParent(g_widget_hwnd) == nullptr && tm_input_widget_for_test() == nullptr,
        "No-space recovery must keep the popup hidden and detached");
    SetWindowPos(shell->list, nullptr, 40, 0, 1660, 48, SWP_NOZORDER);
    UpdateWidgetState();
    Expect(Status::UnsupportedLayout, "Out-of-taskbar bounds must be reported as unsupported, not empty");

    SetWindowPos(shell->list, nullptr, 40, 0, 670, 48, SWP_NOZORDER);
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    Check(GetMonitorInfoW(MonitorFromWindow(shell->bar, MONITOR_DEFAULTTONEAREST), &monitor) != FALSE,
        "Could not read the owned test monitor for fullscreen classification");
    const RECT screen = monitor.rcMonitor;
    for (const auto* desktop_class : {L"Progman", L"WorkerW"}) {
        const HWND desktop = Window(desktop_class, nullptr, screen.left, screen.top,
            screen.right - screen.left, screen.bottom - screen.top);
        tm_use_foreground_for_test(desktop);
        int visible = 0;
        Check(tm_should_widget_be_visible(g_widget_hwnd, g_main_hwnd, &visible) && visible,
            "Explorer wallpaper must not suppress recovery as if it were a fullscreen app");
        DestroyWindow(desktop);
    }
    const HWND fullscreen = Window(L"STATIC", nullptr, screen.left, screen.top,
        screen.right - screen.left, screen.bottom - screen.top);
    tm_use_foreground_for_test(fullscreen);
    int visible = 1;
    Check(tm_should_widget_be_visible(g_widget_hwnd, g_main_hwnd, &visible) && !visible,
        "A real fullscreen application must still suppress an unattached widget");
    UpdateWidgetState();
    Expect(Status::HiddenFullscreen, "Fullscreen app hiding must remain a distinct outcome");
    Check(!IsWindowVisible(g_widget_hwnd), "Fullscreen suppression must not create a visible top-level overlay");
    tm_use_foreground_for_test(nullptr);
    DestroyWindow(fullscreen);

    tm_fail_next_parent_for_test(ERROR_ACCESS_DENIED);
    UpdateWidgetState();
    Expect(Status::AttachFailed, "SetParent failure must be an actual attachment error");
    Check(WatchmanWidgetStatusForTest().error == ERROR_ACCESS_DENIED && !IsWindowVisible(g_widget_hwnd),
        "SetParent error must survive style rollback and remain hidden");
    tm_fail_next_position_for_test(ERROR_INVALID_PARAMETER);
    UpdateWidgetState();
    Expect(Status::AttachFailed, "Position failure must not count as successful attachment");
    Check(WatchmanWidgetStatusForTest().error == ERROR_INVALID_PARAMETER && GetParent(g_widget_hwnd) == nullptr,
        "A failed position must retain its error and detach the widget");
    UpdateWidgetState();
    ExpectFrame("Retry must submit a real frame without restarting the process");
    Check(GetParent(g_widget_hwnd) == shell->bar && IsWindowVisible(g_widget_hwnd), "Widget must be a visible taskbar child");
    Check(tm_input_widget_for_test() == g_widget_hwnd, "Mouse input must bind only to the successfully placed current host");
    Check(!g_renderer->MainResourcesInitializedForTest() &&
        g_renderer->GetWidgetPaintResult().backend == Backend::Gdi && g_renderer->CompositionAttemptsForTest() == 0,
        "First accepted widget frame must need neither dashboard resources nor Direct3D initialization");
    g_renderer->SetWidgetTimeForTest(GetTickCount64() + 2000);
    UpdateWidgetState(true); // Deferred, quiet optional GPU trial; no sleep needed.
    ExpectFrame("A deferred GPU trial must preserve a usable frame");
    const auto first = g_renderer->WidgetSubmissionsForTest();
    Check(first > 0, "At least one successful native presentation is required");

    const bool gpu = g_renderer->GetWidgetPaintResult().backend == Backend::Composition;
    g_renderer->RenderWidget(g_widget_hwnd, {});
    if (gpu) Check(g_renderer->WidgetSubmissionsForTest() == first && !g_renderer->GetWidgetPaintResult().submitted,
        "An unchanged GPU frame may be reused only while the surface remains valid");
    else std::cout << "NOTE: native GPU unavailable; real GDI success required, GPU cache assertion skipped.\n";
    const auto before_force = g_renderer->WidgetSubmissionsForTest();
    UpdateWidgetState(true);
    Check(g_renderer->WidgetSubmissionsForTest() > before_force,
        "Forced shell/DPI refresh must submit even with identical readings");

    const auto before_destroy = g_renderer->WidgetSubmissionsForTest();
    Check(GetWindowThreadProcessId(g_widget_hwnd, nullptr) != GetWindowThreadProcessId(g_main_hwnd, nullptr),
        "The Explorer child must never share the dashboard input thread");
    const HWND destroyed_host = g_widget_hwnd;
    SendMessageW(destroyed_host, WM_CLOSE, 0, 0);
    Check(Wait([&] { return g_widget_hwnd != destroyed_host && IsWindow(g_widget_hwnd); }),
        "Destroyed host must be replaced on the dashboard thread");
    ExpectFrame("Destroyed host must be recreated, rebound and painted");
    Check(g_renderer->WidgetSubmissionsForTest() > before_destroy && g_engine == engine_identity,
        "Host recovery must repaint without replacing the engine");

    const auto before_shell = g_renderer->WidgetSubmissionsForTest();
    const HWND old_child = g_widget_hwnd;
    shell.reset();
    tm_use_taskbar_for_test(nullptr);
    // Windows posts destruction to a child owned by another thread.
    Check(Wait([&] { return !IsWindow(old_child); }), "Shell loss must retire the old widget");
    Pump();
    UpdateWidgetState();
    Expect(Status::WaitingForShell, "A missing replacement Explorer must wait safely");
    shell = std::make_unique<FakeShell>();
    ShellEvent();
    ExpectFrame("Replacement shell must receive a newly bound frame");
    Check(g_renderer->WidgetSubmissionsForTest() > before_shell && g_engine == engine_identity,
        "Explorer-like parent loss must not restart backend monitoring");

    // Also cover a surviving HWND across shell replacement/reparent.
    const HWND survivor = g_widget_hwnd;
    Check(tm_reset_taskbar_binding() != 0, "Could not detach surviving owned host");
    shell.reset();
    shell = std::make_unique<FakeShell>();
    const auto before_reparent = g_renderer->WidgetSubmissionsForTest();
    ShellEvent();
    ExpectFrame("Surviving host needs fresh graphics after shell replacement");
    Check(g_widget_hwnd == survivor && g_renderer->WidgetSubmissionsForTest() > before_reparent,
        "Same-HWND shell recovery must bypass stale-value frame caching");

    DashboardGraphicsRecovery(engine);
    SettingsPages();
    WelcomePages();
    DataCalendarAndBack();
    std::cout << "Native recovery: production close/minimize/restore and independent widget frames" << std::endl;
    // Production close (not just the isolated lifecycle helper) must retain
    // independent HWNDs, resources and future accepted readings on both widgets.
    g_renderer->SetFloatingMonitorEnabled(true);
    g_renderer->SetFloatingMonitorPosition(100, 100);
    g_floating_monitor_hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED,
        L"WatchmanFloatingMonitorClass", L"Owned floating monitor", WS_POPUP,
        100, 100, 220, 54, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    Check(IsWindow(g_floating_monitor_hwnd), "Could not create the independent floating monitor");
    UpdateFloatingMonitorState();
    UpdateWindow(g_floating_monitor_hwnd);
    Check(IsWindowVisible(g_floating_monitor_hwnd) && GetWindow(g_floating_monitor_hwnd, GW_OWNER) == nullptr,
        "The floating monitor must be unowned, not an auto-hidden dashboard popup");
    const HWND floating = g_floating_monitor_hwnd;
    // All optional modes use the same independent window and existing samples.
    // Changing its height must retain position, text size, and engine identity.
    for (bool cpu : {false, true}) for (bool memory : {false, true}) {
        g_renderer->SetFloatingMonitorCpuShown(cpu);
        g_renderer->SetFloatingMonitorMemoryShown(memory);
        for (int font : {11, 12, 16}) {
            g_renderer->SetFloatingMonitorFontSize(font);
            UpdateFloatingMonitorState();
            UpdateWindow(floating);
            RECT bounds{}; GetWindowRect(floating, &bounds);
            Check(g_floating_monitor_hwnd == floating && bounds.left == 100 && bounds.top == 100 &&
                bounds.right - bounds.left == FloatingMonitorLayout::Width(font) &&
                bounds.bottom - bounds.top == FloatingMonitorLayout::Height(font, cpu, memory) && g_engine == engine_identity,
                "CPU/memory modes must resize in place without another window, font shrink, or backend restart");
        }
    }
    g_renderer->SetFloatingMonitorFontSize(FloatingMonitorLayout::default_font_size);
    g_renderer->SetFloatingMonitorCpuShown(true);
    g_renderer->SetFloatingMonitorMemoryShown(true);
    UpdateFloatingMonitorState();
    FloatingTypographyPixels();
    const HWND taskbar_widget = g_widget_hwnd;
    ShowWindow(g_main_hwnd, SW_SHOWNOACTIVATE);
    UpdateWindow(g_main_hwnd); // Real dashboard target/brushes must exist before close.
    Check(g_renderer->MainResourcesInitializedForTest(), "Interactive restore must lazily initialize the real dashboard");
    SendMessageW(g_main_hwnd, WM_CLOSE, 0, 0);
    Pump();
    Check(IsWindow(g_main_hwnd) && !IsWindowVisible(g_main_hwnd) &&
        g_widget_hwnd == taskbar_widget && IsWindowVisible(taskbar_widget) &&
        g_floating_monitor_hwnd == floating && IsWindowVisible(floating),
        "Close must hide only the dashboard and retain both enabled widget windows");
    const auto taskbar_before_sample = g_renderer->WidgetSubmissionsForTest();
    const auto floating_before_sample = g_renderer->FloatingSubmissionsForTest();
    g_has_display_dashboard_snapshot = true;
    g_display_dashboard_snapshot.sample_sequence = 42;
    g_display_dashboard_snapshot.download_speed_bps = 8192000;
    g_display_dashboard_snapshot.upload_speed_bps = 4096000;
    g_display_dashboard_snapshot.cpu_sample_available = true;
    g_display_dashboard_snapshot.cpu_sampled_at_ms = GetTickCount64();
    g_display_dashboard_snapshot.cpu_usage_percent = 24;
    g_display_dashboard_snapshot.ram_sample_available = true;
    g_display_dashboard_snapshot.ram_sampled_at_ms = GetTickCount64();
    g_display_dashboard_snapshot.ram_usage_percent = 58;
    g_display_dashboard_snapshot.ram_total_bytes = 8ULL * 1024 * 1024 * 1024;
    InvalidateRect(taskbar_widget, nullptr, FALSE); UpdateWindow(taskbar_widget);
    InvalidateRect(floating, nullptr, FALSE); UpdateWindow(floating);
    Check(Wait([&] {
        return g_renderer->WidgetSubmissionsForTest() > taskbar_before_sample &&
            g_renderer->FloatingSubmissionsForTest() > floating_before_sample && g_engine == engine_identity;
    }),
        "Both widgets must accept new readings after main-window graphics are released");
    // Alternate a nonzero sample and the unstarted engine's empty sample.
    // The timer must submit the change without pumping another WM_PAINT.
    const auto check_periodic_paint = [&] {
        g_display_dashboard_snapshot.sample_sequence = 43;
        g_display_dashboard_snapshot.download_speed_bps = 8400000;
        g_display_dashboard_snapshot.upload_speed_bps = 4800000;
        const auto previous_count = g_renderer->WidgetSubmissionsForTest();
        InvalidateRect(taskbar_widget, nullptr, FALSE);
        UpdateWindow(taskbar_widget);
        Check(Wait([&] { return g_renderer->WidgetSubmissionsForTest() > previous_count; }),
            "Child exposure should deliver the changed sample");
        const auto before = g_renderer->WidgetSubmissionsForTest();
        SendMessageW(g_main_hwnd, WM_TIMER, 2, 0);
        Check(g_renderer->WidgetSubmissionsForTest() > before,
            "One-second refresh must update the attached taskbar without relying on a child repaint");
    };
    check_periodic_paint();
    std::cout << "Native recovery: widget double-click, native and covered input" << std::endl;
    // SaveOwnedWindowFixture pins the fixture while capturing. Restore the
    // ordinary production window group before exercising widget activation.
    if (GetWindowLongPtrW(g_main_hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST)
        Check(SetWindowPos(g_main_hwnd, HWND_NOTOPMOST, 0, 0, 0, 0,
            SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOMOVE), "Could not release screenshot fixture");
    RECT widget_bounds{};
    Check(GetWindowRect(taskbar_widget, &widget_bounds) && tm_input_widget_for_test() == taskbar_widget,
        "Widget input must be connected to the owned host");
    const POINT inside{(widget_bounds.left + widget_bounds.right) / 2, (widget_bounds.top + widget_bounds.bottom) / 2};
    const auto hit_widget = [](POINT) -> HWND { return g_widget_hwnd; };
    const auto hit_shell = [](POINT) -> HWND { return nullptr; };
    Check(!tm_intercept_button_for_test(WM_MOUSEMOVE, inside, nullptr) &&
          !tm_intercept_button_for_test(WM_MOUSEWHEEL, inside, nullptr) &&
          !tm_intercept_button_for_test(WM_LBUTTONDOWN, inside, hit_widget) &&
          !tm_intercept_button_for_test(WM_LBUTTONUP, inside, hit_widget),
        "The hook must leave native widget input to Windows");
    const auto data_visible = [] {
        return IsWindowVisible(g_main_hwnd) && !IsIconic(g_main_hwnd) &&
            g_renderer->GetActiveTab() == ActiveTab::Data && !g_renderer->IsSettingsOpen();
    };
    const auto double_click = [&] {
        Check(PostMessageW(taskbar_widget, WM_LBUTTONDBLCLK, MK_LBUTTON, 0) && Wait(data_visible),
            "The widget must reveal Data on the existing dashboard");
        Check(!(GetWindowLongPtrW(g_main_hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST),
            "The dashboard must stay in the normal window group");
    };
    g_renderer->SetActiveTab(ActiveTab::Dashboard);
    double_click(); // hidden
    ShowWindow(g_main_hwnd, SW_MINIMIZE);
    double_click(); // minimized
    g_renderer->OpenFloatingMonitorSettings();
    Check(g_renderer->IsSettingsOpen(), "Test should start in settings");
    double_click(); // visible with a different page open
    HWND cover = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"Owned cover", WS_POPUP,
        150, 150, 120, 100, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    const auto above = [](HWND first, HWND second) {
        for (auto h = GetWindow(second, GW_HWNDPREV); h; h = GetWindow(h, GW_HWNDPREV))
            if (h == first) return true;
        return false;
    };
    Check(cover && SetWindowPos(cover, HWND_TOP, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW) && above(cover, g_main_hwnd),
        "The owned cover must start above the dashboard");
    g_renderer->SetActiveTab(ActiveTab::Tools);
    double_click();
    Check(above(g_main_hwnd, cover), "Double-click must raise the dashboard above the cover");
    DestroyWindow(cover);
    g_renderer->SetActiveTab(ActiveTab::Network);
    Check(tm_take_widget_double_click_request() == 0, "No duplicate history event from native input");
    for (int i = 0; i < 2; ++i) {
        Check(tm_intercept_button_for_test(WM_LBUTTONDOWN, inside, hit_shell) &&
              tm_intercept_button_for_test(WM_LBUTTONUP, inside, hit_shell),
            "Covered widgets still need the hook fallback");
        if (!i) Check(!tm_take_widget_double_click_request(), "Single click must not open history");
    }
    SendMessageW(g_main_hwnd, WM_TIMER, 3, 0);
    Check(Wait(data_visible) && !tm_take_widget_double_click_request(), "Covered widget must open Data once");
    SendMessageW(g_main_hwnd, WM_CLOSE, 0, 0);
    Pump();
    const auto style = GetWindowLongPtrW(g_main_hwnd, GWL_STYLE);
    Check((style & WS_OVERLAPPEDWINDOW) == WS_OVERLAPPEDWINDOW && !(style & WS_POPUP),
        "Explorer needs a normal application window for taskbar minimize");
    constexpr UINT tray_callback = WM_APP + 12;
    const auto tray_click = [] {
        SendMessageW(g_main_hwnd, tray_callback, 1, WM_LBUTTONDOWN);
        SendMessageW(g_main_hwnd, tray_callback, 1, WM_LBUTTONUP);
    };
    tray_click();
    Check(IsWindowVisible(g_main_hwnd) && !IsIconic(g_main_hwnd), "Tray click must open a hidden dashboard");
    tray_click();
    Check(IsIconic(g_main_hwnd), "A second tray click must minimize");
    tray_click();
    SendMessageW(g_main_hwnd, tray_callback, 1, WM_LBUTTONDBLCLK);
    SendMessageW(g_main_hwnd, tray_callback, 1, WM_LBUTTONUP);
    Check(!IsIconic(g_main_hwnd), "A tray double-click must end with Watchman open");
    UpdateWindow(g_main_hwnd);
    SendMessageW(g_main_hwnd, WM_SYSCOMMAND, SC_MINIMIZE, 0);
    Check(IsIconic(g_main_hwnd) && IsWindowVisible(g_main_hwnd) &&
        IsWindowVisible(floating) && IsWindowVisible(taskbar_widget),
        "Shell minimize must keep the taskbar button and both independent widgets");
    check_periodic_paint();
    SendMessageW(g_main_hwnd, WM_SYSCOMMAND, SC_RESTORE, 0);
    Check(!IsIconic(g_main_hwnd), "Shell restore must bring back the same dashboard");
    check_periodic_paint();
    UpdateWindow(g_main_hwnd);
    Check(IsWindowVisible(g_main_hwnd) && g_renderer->MainPaintsForTest() >= 2,
        "Restoring the same dashboard must recreate main graphics without replacing widgets");
    // Paint the production speed card at minimum supported size, not just its
    // formatting helper. Running/upload-95% and expanded failure states fit;
    // ordinary user scrolling must still override following the result card.
    std::cout << "Native recovery: speed card phase rendering and full result visibility" << std::endl;
    SetWindowPos(g_main_hwnd, nullptr, 50, 50, 460, 650, SWP_NOZORDER | SWP_NOACTIVATE);
    g_renderer->SetActiveTab(ActiveTab::Network);
    g_renderer->FollowSpeedCardForTest();
    SpeedTestSnapshot speed;
    NetworkSnapshot network;
    for (const auto phase : {SpeedTestPhase::Download, SpeedTestPhase::Upload, SpeedTestPhase::Finishing, SpeedTestPhase::Failed}) {
        speed.phase = phase; speed.progress = 95; speed.live_mbps = 123.4;
        if (phase != SpeedTestPhase::Download) {
            speed.result.download_state = network_test::TransferState::Complete;
            speed.result.download_speed_mbps = 81.6;
        }
        if (phase == SpeedTestPhase::Failed) {
            speed.result.upload_state = network_test::TransferState::Failed;
            speed.result.error_message = L"Owned regression failure";
        }
        g_renderer->Render(g_main_hwnd, g_display_dashboard_snapshot, network, {}, {}, speed, {});
        Check(g_renderer->SpeedCardVisibleForTest(), "Live speed card and expanded final notice must be fully inside the real content clip");
    }
    g_renderer->FollowSpeedCardForTest();
    speed.phase = SpeedTestPhase::Upload;
    g_renderer->OnMouseWheel(30 * WHEEL_DELTA);
    g_renderer->Render(g_main_hwnd, g_display_dashboard_snapshot, network, {}, {}, speed, {});
    Check(!g_renderer->SpeedCardVisibleForTest(), "Automatic result reveal must not fight explicit user wheel navigation");
    Sleep(200);
    g_renderer->Render(g_main_hwnd, g_display_dashboard_snapshot, network, {}, {}, speed, {});
    Check(!g_renderer->NeedsAnimationFrame(), "Settled Network content must stop full-cadence animation paints");
    g_renderer->SetActiveTab(ActiveTab::Dashboard);

    WatchmanTrayReadyForTest(false);
    SendMessageW(g_main_hwnd, WM_CLOSE, 0, 0);
    Check(IsWindowVisible(g_main_hwnd) && IsWindowVisible(floating) && IsWindowVisible(taskbar_widget),
        "Tray failure must keep a usable dashboard, without stopping or hiding widgets");
    WatchmanTrayReadyForTest(true);
    SendMessageW(g_main_hwnd, WM_CLOSE, 0, 0);

    std::cout << "Native recovery: display/DPI/resume burst handling" << std::endl;
    // Bursts are delayed/coalesced by the actual production handler. A retained
    // HWND still needs a fresh target/frame after DPI/display/sleep recovery.
    const auto before_display = g_renderer->WidgetSubmissionsForTest();
    for (int notification = 0; notification < 20; ++notification)
        SendMessageW(g_main_hwnd, WM_DISPLAYCHANGE, 32, MAKELPARAM(1280, 720));
    Check(g_renderer->WidgetSubmissionsForTest() == before_display,
        "Display notification bursts must not synchronously rebuild the renderer per message");
    Sleep(250);
    SendMessageW(g_main_hwnd, WM_TIMER, 3, 0);
    Check(g_renderer->WidgetSubmissionsForTest() > before_display && g_engine == engine_identity &&
        !IsWindowVisible(g_main_hwnd) && IsWindowVisible(floating),
        "Coalesced hidden-dashboard display recovery must repaint widgets without restarting monitoring");
    // The production resizable window observes WM_GETMINMAXINFO even on
    // programmatic DPI changes. Test both a clamped size and a valid one.
    const RECT too_small{120, 120, 600, 340};
    SendMessageW(g_main_hwnd, WM_DPICHANGED, MAKELONG(120, 120), reinterpret_cast<LPARAM>(&too_small));
    MINMAXINFO limits{};
    SendMessageW(g_main_hwnd, WM_GETMINMAXINFO, 0, reinterpret_cast<LPARAM>(&limits));
    RECT clamped{};
    GetWindowRect(g_main_hwnd, &clamped);
    Check(clamped.bottom - clamped.top >= limits.ptMinTrackSize.y,
        "A DPI change must not shrink the dashboard below the usable minimum");
    const RECT suggested{120, 120, 600, 790};
    SendMessageW(g_main_hwnd, WM_DPICHANGED, MAKELONG(144, 144), reinterpret_cast<LPARAM>(&suggested));
    RECT actual{}; GetWindowRect(g_main_hwnd, &actual);
    Check(EqualRect(&actual, &suggested), "DPI handler must apply Windows' suggested main-window rectangle");
    const auto before_resume = g_renderer->WidgetSubmissionsForTest();
    SendMessageW(g_main_hwnd, WM_POWERBROADCAST, PBT_APMRESUMEAUTOMATIC, 0);
    Sleep(250); SendMessageW(g_main_hwnd, WM_TIMER, 3, 0);
    Check(g_renderer->WidgetSubmissionsForTest() > before_resume,
        "Resume recovery must invalidate even a byte-for-byte identical cached widget frame");

    g_renderer->SetWidgetEnabled(false);
    UpdateWidgetState();
    Expect(Status::Disabled, "Disabled status must be explicit");
    SendMessageW(g_widget_hwnd, WM_CLOSE, 0, 0);
    Check(Wait([&] { return g_widget_hwnd == nullptr; }),
        "Disabled widgets must not be recreated by queued destruction recovery");
    g_renderer->SetWidgetEnabled(true);
    UpdateWidgetState();
    ExpectFrame("Re-enabling the widget must create an independent new host");

    // Faults exist only in this test binary. Test real GDI UpdateLayeredWindow
    // success as well as a captured API failure and a latched GPU fallback.
    g_renderer->ResetWidgetHost();
    g_renderer->SetWidgetFaultsForTest(true, ERROR_ACCESS_DENIED);
    const auto attempts = g_renderer->CompositionAttemptsForTest();
    UpdateWidgetState(true);
    Expect(Status::RenderFailed, "Failure of both paths must not be reported as a displayed frame");
    auto paint = g_renderer->GetWidgetPaintResult();
    Check(!paint.success && !paint.submitted && paint.error == ERROR_ACCESS_DENIED && paint.backend == Backend::Gdi,
        "Rejected GDI presentation must keep the immediate API error");
    for (int retry = 0; retry < 3; ++retry) UpdateWidgetState(true);
    Check(g_renderer->CompositionAttemptsForTest() == attempts + 1, "Repeated GDI failures must not thrash D3D initialization");
    g_renderer->SetWidgetFaultsForTest(true, 0);
    UpdateWidgetState(true);
    ExpectFrame("GDI retries must recover when Windows accepts frames again");
    Check(g_renderer->GetWidgetPaintResult().backend == Backend::Gdi,
        "Successful fallback must be distinguished from DirectComposition success");
    Check(g_renderer->CompositionAttemptsForTest() == attempts + 1, "GDI recovery must retain the fallback latch");
    const auto before_selection_failure = g_renderer->WidgetSubmissionsForTest();
    g_renderer->SetWidgetFaultsForTest(true, 0, ERROR_NOT_ENOUGH_MEMORY);
    UpdateWidgetState(true);
    Expect(Status::RenderFailed, "Failed GDI bitmap selection must not submit an empty or stale frame");
    Check(g_renderer->GetWidgetPaintResult().error == ERROR_NOT_ENOUGH_MEMORY &&
        g_renderer->WidgetSubmissionsForTest() == before_selection_failure,
        "Selection failure must keep its immediate error without counting a presentation");
    g_renderer->SetWidgetFaultsForTest(true);
    UpdateWidgetState(true);
    ExpectFrame("GDI selection cleanup must permit a later successful frame");
    Check(g_renderer->CompositionAttemptsForTest() == attempts + 1, "Resource failure must not clear the fallback latch");
    std::cout << "Native recovery: controlled real GDI-to-composition retry" << std::endl;
    // A healthy fallback gets a bounded retry without needing Explorer restart.
    for (int frame = 0; frame < 3; ++frame) UpdateWidgetState(true);
    const uint64_t retry_at = g_renderer->WidgetGpuRetryAtForTest();
    g_renderer->SetWidgetTimeForTest(retry_at - 1);
    UpdateWidgetState(true);
    Check(g_renderer->CompositionAttemptsForTest() == attempts + 1, "GPU retry must respect its initial cooldown");
    g_renderer->AllowWidgetGpuRetry(false);
    g_renderer->SetWidgetTimeForTest(retry_at);
    // Direct render: production blocks a retry during speed tests; the owned
    // unstarted engine in this test otherwise always reports a quiet UI.
    g_renderer->RenderWidget(g_widget_hwnd, g_display_dashboard_snapshot);
    Check(g_renderer->CompositionAttemptsForTest() == attempts + 1, "Busy transfer UI must defer a GPU retry");
    g_renderer->AllowWidgetGpuRetry(true);
    UpdateWidgetState(true);
    ExpectFrame("Failed scheduled GPU probe must restore and submit GDI within the same paint");
    Check(g_renderer->CompositionAttemptsForTest() == attempts + 2 &&
        g_renderer->GetWidgetPaintResult().backend == Backend::Gdi &&
        g_renderer->WidgetGpuRetryAtForTest() >= retry_at + 60000,
        "Repeated GPU failures need exponential cooldown, not per-frame initialization");
    const auto next_gpu = g_renderer->WidgetGpuRetryAtForTest();
    for (int frame = 0; frame < 3; ++frame) UpdateWidgetState(true);
    g_renderer->SetWidgetFaultsForTest(false);
    g_renderer->SetWidgetTimeForTest(next_gpu);
    UpdateWidgetState(true);
    ExpectFrame("Scheduled retry with the real compositor restored must preserve a usable frame");
    if (gpu) Check(g_renderer->GetWidgetPaintResult().backend == Backend::Composition,
        "When a real GPU path worked earlier, a later successful trial must return from GDI to it");
    g_renderer->SetWidgetTimeForTest(0);

    // The legacy reservation/rollback path must not double-shrink or overlap.
    Check(tm_reset_taskbar_binding() != 0, "Could not finish modern shell cleanup");
    shell.reset();
    shell = std::make_unique<FakeShell>(true);
    ShellEvent();
    ExpectFrame("Legacy placement must also render");
    const int reserved_width = Width(shell->list);
    Check(reserved_width < 900 && reserved_width > 0, "Legacy task list must reserve exactly one widget slot");
    for (int retry = 0; retry < 4; ++retry) UpdateWidgetState();
    Check(Width(shell->list) == reserved_width, "Repeated checks must not shorten the task list again");
    g_renderer->SetWidgetEnabled(false);
    UpdateWidgetState();
    Check(Width(shell->list) == 900, "Disabling must restore the original task-list extent");
    g_renderer->SetWidgetEnabled(true);
    tm_fail_next_position_for_test(ERROR_INVALID_PARAMETER, 1); // Fail after reservation, while moving widget.
    UpdateWidgetState();
    Expect(Status::AttachFailed, "Failed widget position after reservation must report attachment failure");
    Check(Width(shell->list) == 900 && !IsWindowVisible(g_widget_hwnd), "Partial reservation must roll back without overlap");
    UpdateWidgetState();
    ExpectFrame("Legacy reservation failure must be retryable");
    const int reserved = Width(shell->list);
    SetWindowPos(shell->list, nullptr, 0, 0, 603, 48, SWP_NOZORDER);
    g_renderer->SetWidgetEnabled(false);
    UpdateWidgetState();
    Expect(Status::CleanupPending, "Unknown Explorer geometry must remain cleanup-pending, never become a new baseline");
    Check(Width(shell->list) == 603, "Ambiguous geometry must not be guessed or expanded");
    SetWindowPos(shell->list, nullptr, 0, 0, reserved, 48, SWP_NOZORDER);
    UpdateWidgetState();
    Check(Width(shell->list) == 900, "Known reservation geometry must finish pending cleanup");

    g_renderer->SetWidgetEnabled(true);
    UpdateWidgetState();
    ExpectFrame("Widget should recover after delayed reservation cleanup");
    Check(g_engine == engine_identity && !engine.IsReady(), "Owned-window tests must not start or replace monitoring services");
    UpdateNoticeUiFixture(engine);
    g_renderer->ReleaseMainWindowResources();
    g_renderer->SetMainTimeForTest(30000);
    g_renderer->SetMainGraphicsFaultsForTest(S_OK, E_FAIL);
    g_renderer->Render(g_main_hwnd, {}, {}, {}, {}, {}, {});
    Check(g_renderer->MainGraphicsUnavailable(), "Explicit Exit fixture needs a real fallback surface");
    WatchmanTrayReadyForTest(false);
    g_renderer->OnLButtonDown(g_main_hwnd, 100, 257, engine); // Actual fallback Exit, even with no tray.
    Pump();
    WatchmanJoinTrayForTest();
    UpdateWidgetState(true);
    Check(g_widget_hwnd == nullptr && tm_input_widget_for_test() == nullptr && !IsWindow(floating),
        "Explicit Exit must destroy both widgets and suppress their recreation/input interception");
    Check(Width(shell->list) == 900, "Shutdown must restore the taskbar reservation");
    g_main_hwnd = nullptr;
    g_engine = nullptr;
    g_renderer = nullptr;
}
// Opt in only on an interactive desktop. Reproduce the Explorer input
// relationship without reserving taskbar space or recording traffic.
void InteractiveTaskbarCheck() {
    Check(SUCCEEDED(SetCurrentProcessExplicitAppUserModelID(L"Watchman.Test.Taskbar")), "Test AppID");
    Register(L"WatchmanWindowClass", WndProc);
    Register(L"WatchmanWidgetClass", WidgetWndProc);
    auto renderer = std::make_unique<AppRenderer>();
    WatchmanEngine engine;
    g_renderer = renderer.get();
    g_engine = &engine;
    g_main_hwnd = CreateWindowExW(WatchmanWindowLifecycle::MainExStyle, L"WatchmanWindowClass",
        L"Watchman taskbar check", WatchmanWindowLifecycle::MainStyle, 100, 100, 520, 660,
        nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    Check(g_main_hwnd != nullptr, "Taskbar test window");
    for (const int kind : {ICON_BIG, ICON_SMALL}) {
        const int size = GetSystemMetrics(kind == ICON_BIG ? SM_CXICON : SM_CXSMICON);
        const auto icon = LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_WATCHMAN_APP),
            IMAGE_ICON, size, size, LR_SHARED);
        Check(icon != nullptr, "Missing application artwork");
        SendMessageW(g_main_hwnd, WM_SETICON, kind, reinterpret_cast<LPARAM>(icon));
    }
    tm_use_taskbar_for_test(nullptr);
    g_renderer->SetWidgetEnabled(true);
    UpdateWidgetState();
    const auto bar = FindWindowW(L"Shell_TrayWnd", nullptr);
    Check(bar && IsWindow(g_widget_hwnd) && !IsWindowVisible(g_widget_hwnd), "Expected Explorer and hidden host");
    SetWindowLongPtrW(g_widget_hwnd, GWL_STYLE, WS_CHILD);
    SetParent(g_widget_hwnd, bar);
    Check(GetParent(g_widget_hwnd) == bar, "Failed to embed hidden test child");
    Check(reinterpret_cast<HWND>(GetWindowLongPtrW(g_widget_hwnd, GWLP_USERDATA)) == g_main_hwnd,
        "Explorer attachment lost the dashboard repaint target");
    ShowWindow(g_main_hwnd, SW_SHOW);
    const auto end = GetTickCount64() + 60000;
    while (IsWindow(g_main_hwnd) && IsWindowVisible(g_main_hwnd) && GetTickCount64() < end) {
        Pump();
        Sleep(10);
    }
    if (IsWindow(g_main_hwnd)) DestroyWindow(g_main_hwnd);
    g_main_hwnd = nullptr;
    g_renderer = nullptr;
    g_engine = nullptr;
}
} // namespace

int main(int argc, char** argv) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    wchar_t temp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, temp);
    const auto log_root = std::filesystem::path(temp) / (L"Watchman-recovery-tests-" + std::to_wstring(GetCurrentProcessId()));
    std::filesystem::create_directories(log_root);
    SetEnvironmentVariableW(L"LOCALAPPDATA", log_root.c_str());
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    struct ComScope { HRESULT result; ~ComScope() { if (SUCCEEDED(result)) CoUninitialize(); } } scope{com};
    WatchmanFonts::GdiRegistration fonts;
    try {
        Check(SUCCEEDED(com), "COM initialization failed");
        Check(IsWindows10OrGreater(), "The app and native test need the shared Windows 10/11 compatibility manifest for layered child windows");
        Check(SUCCEEDED(fonts.Initialize(GetModuleHandleW(nullptr))), "Bundled GDI fonts must load for native fallback tests");
        if (argc == 2 && std::string(argv[1]) == "--taskbar-click-check") {
            InteractiveTaskbarCheck();
            return 0;
        }
        Exercise();
        std::cout << "Native startup/recovery checks passed: " << checks << '\n';
        return 0;
    } catch (const std::exception& error) {
        // Do not dispatch more messages with pointers to unwound test objects.
        g_renderer = nullptr;
        g_engine = nullptr;
        if (g_main_hwnd && IsWindow(g_main_hwnd)) DestroyWindow(g_main_hwnd);
        WatchmanJoinTrayForTest();
        std::cerr << "Native recovery check " << checks << " failed: " << error.what() << '\n';
        return 1;
    }
}

#pragma once

#include <windows.h>

namespace WatchmanWindowLifecycle {
// Explorer needs a normal minimizable application window. WM_NCCALCSIZE
// removes the system frame without removing the caption style in the shell.
inline constexpr DWORD MainStyle = WS_OVERLAPPEDWINDOW;
inline constexpr DWORD MainExStyle = WS_EX_APPWINDOW;

inline void Reveal(HWND window) {
    if (IsIconic(window)) ShowWindow(window, SW_RESTORE);
    else if (!IsWindowVisible(window)) ShowWindow(window, SW_SHOW);
}

inline void OpenFromTray(HWND window) {
    Reveal(window);
    SetForegroundWindow(window);
}

// A widget double-click is an explicit Open, even if the dashboard is already
// visible or maximized. Explorer may have received the last input instead of us.
inline void OpenFromWidget(HWND window, BOOL (WINAPI *foreground)(HWND) = SetForegroundWindow) {
    Reveal(window);
    foreground(window);
    // Focus and stacking are separate. Even a successful foreground request
    // can leave a non-activating window in front of an already active dashboard.
    // Raise once without changing its size, position or always-on-top state.
    SetWindowPos(window, HWND_TOP, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    InvalidateRect(window, nullptr, FALSE);
    UpdateWindow(window);
}

inline void ToggleFromTray(HWND window) {
    if (IsWindowVisible(window) && !IsIconic(window)) ShowWindow(window, SW_MINIMIZE);
    else OpenFromTray(window);
}

// Deliberate Exit and an approved administrator restart must not become tray hides.
inline constexpr UINT ExitMessage = WM_APP + 14;

inline bool HandleMessage(HWND window, UINT message, bool tray_ready) {
    switch (message) {
    case WM_CLOSE:
        // Never leave an invisible process without a usable tray recovery path.
        ShowWindow(window, tray_ready ? SW_HIDE : SW_RESTORE);
        return true;
    case ExitMessage:
        DestroyWindow(window);
        return true;
    default:
        return false;
    }
}
} // namespace WatchmanWindowLifecycle

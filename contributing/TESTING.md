# Testing Watchman on Windows

[Contribution guide](../CONTRIBUTING.md) · [Report a bug](https://github.com/rayhan138/Watchman/issues/new?template=bug_report.md) · [Build instructions](DEVELOPMENT.md)

You can help with one PC and the [published Windows app](https://github.com/rayhan138/Watchman/releases/latest). Pick the row that matches the change. Report what you actually tested, even when the issue only happens occasionally.

## Before you test

- Record the Watchman version from Settings, Windows version, display scale, theme and whether Watchman is running as administrator. Add the adapter type or GPU model only when relevant.
- Write down the original setting so you can restore it. For a fix, try the same steps before and after with the same display, window size and data.
- Use sample data and an isolated test environment for activation, expiry, installation, migration and recovery checks. Keep your daily profile intact. A real checkout can charge money. Ordinary testing requires no purchase or private key.
- Never attach your profile, full logs, license or unedited exports. Report only the smallest useful observation.

## Manual checks by area

| Area | Try this | A good result |
| --- | --- | --- |
| Dashboard | With a transfer running, switch tabs. Scroll down, expand Network details and System information, then collapse them. | Numbers and units stay aligned. Scrolling stops at the end of the content without a large empty gap. |
| History | Compare Today, Last 7 days, Monthly and Yearly. Change the selected month and year. | The date, totals and bars describe the same period. Empty periods are understandable. |
| Apps | Compare a busy and an idle app. Right-click a row. Try **Copy name** on a harmless example. | The menu acts on the intended app. Missing data and administrator requirements are explained. |
| Network | Compare connected and disconnected states when convenient. Inspect the adapter menu. | Long names remain readable. Old values do not look like fresh measurements after disconnecting. |
| Speed test | Open the consent prompt and cancel. | No speed test starts. Only run a real test if you accept the data usage and publication of IP, test time and results. |
| Tools | Export a period with known sample history to a temporary CSV. Check the date range and totals. | The export matches the chosen period and preserves saved history. |
| Settings | Change a preference, Undo, then change it again and Save. Reopen Settings. | Undo restores the original. Save gives feedback and the saved choice persists. Back returns to the previous view. |
| Appearance | Test Light, Dark and Auto. Try a narrower window, 100% and 150% scaling if available. | Outlines, selected swatches, icons and text remain clear. Click targets follow their controls. |
| Alerts | Inspect available and unavailable sensor readings. Expand the setup explanation where offered. | A missing temperature is distinguishable from a genuine zero, and the explanation fits. |
| Taskbar | Switch between network speeds, CPU and memory, and both. Try both fonts. Double-click while monitoring. | Readings refresh beside the tray. The main window comes forward on Data. |
| Floating monitor | Show the monitor and compare it with its settings preview. Try wide digits, changing units and a second display if available. | Numbers, arrows and units fit. Moving or hiding the monitor leaves no unresponsive area. |
| Tour | Open **Settings → Quick tour**. Advance, go back and skip. | Text fits, sample data is identifiable and the tour closes cleanly. |
| License | Review the visible state without sharing the key. For code changes use the automated screen tests below. | Trial, checking, unavailable and activated states have clear labels and appropriate actions. |

## Investigating a reading

1. **Match the scope.** State whether you chose Auto, Wi-Fi, Ethernet or a VPN. Dashboard totals follow the selected adapter. Apps covers session activity across captured adapters and can require administrator rights.
2. **Match the units and interval.** Note bits or bytes, instantaneous rate or accumulated total, and the start and end time. Compare the same direction over the same interval. Different sample times can produce different peaks.
3. **Change one thing.** For example, compare idle traffic with one known transfer. For CPU, memory or GPU, name the Windows reading you used and the selected GPU or engine. Describe missing sensors separately.
4. **Report the difference.** Include actual and expected ranges, frequency and whether the issue survives a restart. If a visual change affects performance, compare idle CPU and memory over equal intervals after the app settles.

## Automated checks

After an [authorized build](DEVELOPMENT.md), rerun the build command after each edit. Select the group that fits the patch. Each CTest command below should run at least one test. Check the names in the output.

```powershell
# Themes, settings, text, icons and tour
ctest --test-dir builds/contributor -C Release --output-on-failure -R "Theme|Settings|Readability|BundledFonts|WelcomeTour|UiResponsiveness"

# Taskbar, tray and floating monitor
ctest --test-dir builds/contributor -C Release --output-on-failure -R "Taskbar|Widget|FloatingMonitor|TrayRegistration|WindowLifecycle"

# Network, hardware, per-app readings and alerts
ctest --test-dir builds/contributor -C Release --output-on-failure -R "Telemetry|Gpu|Temperature|AppTraffic|AppTracker|NetworkTest|SpeedTest|WarningPolicy"

# Saved history, export, startup, recovery and updates
ctest --test-dir builds/contributor -C Release --output-on-failure -R "History|TrafficExport|InstalledProfile|FirstLaunchFolderLock|Startup|Update"

# License state and presentation
ctest --test-dir builds/contributor -C Release --output-on-failure -R "License"

# All registered checks
ctest --test-dir builds/contributor -C Release --output-on-failure
```

The automated checks do not demonstrate that a real charge, email or activation succeeded. For packaging and upgrade coverage, see the [Windows verification guide](../migration/RELEASE_CANDIDATE.md).

## Share the result

Copy this into an existing issue or a pull request and fill in the relevant lines.

```text
Watchman version or commit —
Windows version, scale and theme —
Relevant setting or device —
Steps I tried —
Expected result —
Actual result and frequency —
Before and after the change —
Checks I could not run —
```

If you find a security issue during testing, stop posting details publicly and use the [private reporting instructions](../SECURITY.md).

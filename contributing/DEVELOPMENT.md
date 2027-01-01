# Developing the Windows app

[Contribution guide](../CONTRIBUTING.md) · [Design](DESIGN.md) · [Tests and manual checks](TESTING.md)

Use this guide for authorized changes to Watchman 2.0.3. The [license](../LICENSE.md) requires prior written permission from the copyright holder before you copy, modify or distribute project materials. For a report or suggestion, you can [open an issue](https://github.com/rayhan138/Watchman/issues/new/choose) without a development environment.

## 1. Choose the right project

The desktop app is C++17 and Win32. Direct2D draws the interface and DirectWrite renders the text. The current build starts at [native/CMakeLists.txt](../native/CMakeLists.txt). The old frontend under `src/` is historical. The installer uses selected files in `src-tauri/` to package the compiled Windows executable and its update verifier. Running the old Tauri development server opens the wrong generation of Watchman.

| Task | Start here | Follow the change into |
| --- | --- | --- |
| Window behavior, tray, double-click or startup | [main.cpp](../native/main.cpp), [window_lifecycle.h](../native/window_lifecycle.h) | [Tray registration](../native/tray_registration.h), [startup registration](../native/startup_registration.cpp) |
| Interface, icons, themes or text | [renderer.cpp](../native/renderer.cpp), [ui_style.h](../native/ui_style.h) | [Design walkthrough](DESIGN.md), [popup controls](../native/watchman_popup.cpp) |
| Settings, alerts or onboarding | [settings_layout.h](../native/settings_layout.h), [warning rules](../native/warning_policy.h) | [Settings text](../native/settings_text_layout.h), [quick tour](../native/welcome_tour.h) |
| Taskbar widget | [Appearance](../native/taskbar_appearance.h), [layout](../native/taskbar_widget_layout.h) | [Drawing](../native/widget_compositor.cpp), [taskbar integration](../native/taskbar_embed.cpp) |
| Floating monitor | [Monitor layout](../native/floating_monitor_layout.h), [text fitting](../native/floating_monitor_text.h) | [Settings preview](../native/floating_monitor_settings_layout.h), [main window](../native/main.cpp) |
| Download, upload, CPU or memory | [Metrics](../native/metrics.cpp), [calculation helpers](../native/telemetry_math.h) | [Sampling engine](../native/engine.cpp), [snapshots](../native/snapshots.h) |
| GPU or temperature | [GPU monitor](../native/gpu_monitor.cpp), [GPU selection](../native/gpu_policy.h) | [Temperature provider](../native/temperature_provider.cpp), [sensor selection](../native/temperature_sensors.h) |
| Per-app activity | [App tracker](../native/app_tracker.cpp) | [App traffic presentation](../native/app_traffic_presentation.h) |
| Connection health or speed tests | [Ping](../native/ping_tester.cpp), [diagnostics](../native/diagnostics.cpp) | [Speed tester](../native/speed_tester.cpp), [test protocol](../native/network_test_protocol.h) |
| History, CSV or upgrades | [SQLite storage](../native/storage.cpp), [CSV export](../native/traffic_export.cpp) | [Legacy migration](../native/legacy_migration.cpp), [profile commit](../native/profile_commit.h) |
| License screen | [Activation states](../native/license_activation_screen.h), [license view](../native/license_view.h) | [Layout](../native/license_layout.h), [screen tests](../native/tests/license_activation_screen_test.cpp) |
| Installer or update checks | [Build script](../migration/Build-Native.ps1), [package metadata](../src-tauri/native-package.json) | [Update policy](../native/update_policy.cpp), [Windows build and verification](../migration/RELEASE_CANDIDATE.md) |

## 2. Prepare an authorized working copy

Use Windows x64, Git, **Visual Studio 2022** with **Desktop development with C++** and a Windows SDK, and **CMake 3.20 or later**. The native build and tests below require no package manager for the old frontend, release credentials or paid license.

Use the repository and branch agreed with the maintainer. If your permission covers cloning the official repository, start in PowerShell with these commands. For an existing checkout, start at `git status` and make sure your work is saved before switching branches.

```powershell
git clone https://github.com/rayhan138/Watchman.git
cd Watchman
git status
git switch main
git pull --ff-only
git switch -c fix/floating-monitor-clipping
```

Use a short branch name specific to the issue. The example here is a layout fix.

## 3. Build and test before editing

Run each command from the repository root. Stop at the first failure so a previous build cannot mask a problem.

```powershell
cmake -S native -B builds/contributor -G "Visual Studio 17 2022" -A x64 -DBUILD_TESTING=ON
cmake --build builds/contributor --config Release --parallel 4
ctest --test-dir builds/contributor -C Release --output-on-failure
```

The executable is `builds/contributor/Release/Watchman.exe`. Start with the tests. This executable uses the production app identity, profile and licensing service. Launching it can act on your installed profile and start an online trial check. Use an isolated Windows test environment for live testing. A standalone build also lacks the installer’s complete update-verification setup.

- **Visual Studio generator missing?** Check that the 2022 C++ workload and Windows SDK are installed. Reopen the terminal after installing tools.
- **Generator or architecture mismatch?** Use a new empty build directory and substitute it in all three commands.
- **No tests found?** Confirm that you configured with `-DBUILD_TESTING=ON`, built Release and pointed CTest at the same directory. List tests with `ctest --test-dir builds/contributor -C Release -N`.
- **A test fails before you edit?** Record the commit, test name and a sanitized excerpt. Compare with the result after your change.

## 4. Make one change and prove it

**Example — a floating reading gets cut off.** Reproduce it with a wide value such as `88.8 MB/s`. Check the measured number, unit and padding in the floating layout and text helpers. Add a case to the [floating layout test](../native/tests/floating_monitor_layout_test.cpp). Confirm the case fails before the fix, adjust the layout, then rebuild and run the [widget checks](TESTING.md#automated-checks). Leave the sampled rate unchanged. Check the settings preview as well as the actual monitor.

**Example — a speed appears to double.** First compare the adapter, elapsed time and units. Trace the value from metrics through the snapshot to the formatted text. Add a known input to [telemetry_math_test.cpp](../native/tests/telemetry_math_test.cpp). A change of 1,024 bytes over 500 ms is 2,048 bytes per second. Check a reset counter and a zero interval too. Avoid adjusting a display multiplier to hide a sampling error.

For a new test executable, register it alongside the existing [CTest targets](../native/CMakeLists.txt) and confirm that it appears in the test list. Use temporary data and deterministic inputs. Keep disk, network and sensor polling out of paint handlers. Avoid allocating fonts and brushes on every frame.

## 5. Package only when the installer is in scope

For packaging, also use PowerShell 7, Rust with Cargo, Node.js with npm and 7-Zip in Program Files. Follow the [2.0.3 installer guide](../migration/RELEASE_CANDIDATE.md). The packaging command is separate from the quick native build.

```powershell
pwsh -File migration/Build-Native.ps1
```

The script uses `builds/native` and produces `builds/staged/Watchman_2.0.3_x64-setup.exe`. It uses Tauri tooling to package the native app as an NSIS installer. Keep generated files local. Leave installed upgrade tests that change Windows profiles, certificates or installed programs to disposable test machines.

## 6. Review and submit

Rebuild, rerun the relevant tests and finish with the full CTest command from step 3. Inspect the exact files you will submit. For the floating layout example, stage only the files you changed.

```powershell
git status --short
git diff
git add -- native/floating_monitor_layout.h native/tests/floating_monitor_layout_test.cpp
git diff --cached --check
git diff --cached
git commit -m "Keep wide floating monitor readings inside the card"
```

Push only to the agreed remote and branch. Open a pull request with the [review template](../.github/PULL_REQUEST_TEMPLATE.md) and link the issue.

### When will GitHub build the app?

Pull requests to `main` that change only Markdown files (`.md`) skip the [Windows build](../.github/workflows/build-windows.yml). For a README or guide edit, preview the page, check links and verify any instructions you changed. An empty checks list is expected for these edits.

If the same pull request also changes a source file, installer script, image or any other non-Markdown file, the Windows build runs. GitHub considers the whole pull request, so a final README edit on a code branch can still trigger a build. Manual builds and release verification remain available.

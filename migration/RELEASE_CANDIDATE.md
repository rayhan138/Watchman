# Watchman 2.0.3-rc.1 for Windows x64

This branch carries the native Windows application, installer and tests. The release candidate is unsigned. Keep the stable update feed on the published release.

## Build and check the installer

Use Windows x64, Visual Studio 2022 with Desktop development with C++, a Windows SDK, CMake 3.20 or later, PowerShell 7, Rust with Cargo, Node.js with npm and 7-Zip in Program Files. Run these commands at the repository root.

```powershell
pwsh -File migration/Build-ReleaseCandidate.ps1
pwsh -File migration/Test-ReleaseCandidate.ps1 -UsePublishedBaseline
```

The first command uses the locked Tauri CLI and Rust verifier, checks the NSIS template hash, builds the app and tests, runs CTest, and exercises trial pause and resume in a disposable profile. It validates the executable's production host, public verification key, profile and version before packaging. With the matching local CLI and release verifier already built, use `-ReuseBuildTools` to reuse them. No signing credentials are needed.

The second command downloads the 2.0.2 installer and signature, verifies the hash and signed installer, and extracts the old app without launching it. The checks compare the bundled binaries with the build outputs. A recompiled copy of the setup script writes to an isolated folder and temporary user registry key with shell and app launches redirected. To reuse a local signed release, also supply `-StableReleaseFolder` containing `Watchman_2.0.2_x64-setup.exe` and its decoded signature named `old.minisig`. Omit `-UsePublishedBaseline` only to read a supported local installation as a second baseline.

## What changes for users

- The native app adds the updated dashboard, widgets, GPU selection, onboarding and license controls. The 30-day trial starts on the first successful online trial check for eligible installations. Test activations stay separate.
- Setup uses the existing Watchman application identity and default machine-wide location. It accepts a clean destination, 2.0.2 and 2.0.3-test.1 through test.16. It transfers a matching Noman Dhoni registration to Dhoni Labs. It rejects a running monitor, conflicting folders, unsupported versions and repeat installation.
- Existing settings, startup handling and native SQLite history use the original migration and storage code. The installed profile test exercises migration and reopening saved data in isolation.

## Before stable release

Run installation, restart and update checks on disposable Windows machines. Confirm the trial and activation screens, saved settings and history, sign-in startup, tray, both widgets and uninstall behavior. The isolated tests do not exercise a real signed update. Direct installation over v1, earlier 2.0.x builds and custom paths is outside this candidate's supported upgrade paths.

The updater baseline remains 2.0.2 so a future stable 2.0.3 can supersede the candidate. The stable build must advance that baseline, accept upgrades from RC1, handle earlier supported installations, remove prerelease metadata and pass the signed update checks. The historical signing and promotion workflows still target older versions. Do not use them to publish RC1.

# Watchman 2.0.3 for Windows x64

The stable build uses the existing Watchman identity and the Dhoni Labs publisher. The desktop app uses production licensing. The installer is unsigned by Windows Authenticode. Watchman verifies in-app updates separately using a detached signature.

## Build and check locally

Use Windows x64, Visual Studio 2022 with Desktop development with C++, a Windows SDK, CMake 3.20 or later, PowerShell 7, Rust with Cargo, Node.js with npm and 7-Zip in Program Files. Run these commands at the repository root.

```powershell
pwsh -File migration/Build-Native.ps1
pwsh -File migration/Test-ReleaseCandidate.ps1 -UsePublishedBaseline -IncludeOlderReleases
```

The build runs CTest and the trial pause/resume probe, checks the production configuration and packages the native app and verifier. The output is `builds/staged/Watchman_2.0.3_x64-setup.exe` with a matching SHA-256 file. Use `-ReuseBuildTools` only with the pinned local CLI and an up-to-date release verifier already built. The old `Build-ReleaseCandidate.ps1` command forwards to this build.

The installer checks compare the packaged executable and verifier to the build outputs. They extract signed prior releases, then exercise a copy of the setup script with a temporary folder and a temporary registry key. No real baseline installer or desktop app runs. Add `-StableReleaseFolder` with a local 2.0.2 installer and its decoded signature in `old.minisig` to reuse that download. Run the check again without `-UsePublishedBaseline` to also test an eligible local installation such as RC1. The script reads a copy of the installed files.

## GitHub Actions

Pull requests that change only `.md` files skip both Windows builds and the [migration baseline](../.github/workflows/migration-baseline.yml). Changing a migration script still runs the baseline. See [when GitHub builds the app](../contributing/DEVELOPMENT.md#when-will-github-build-the-app).

1. [Build and test](../.github/workflows/build-windows.yml) runs on pull requests to main with non-Markdown changes or by manual request. It produces the **Watchman-2.0.3-windows-x64** artifact. It requires no release credentials. On a clean GitHub-hosted Windows runner it also installs the actual bundle, compares the installed program with the build and runs `--migrate-only` on fresh, reopened, older and damaged profiles. This stops before the interface, monitoring and online trial start.
2. [Stage and verify](../.github/workflows/release-windows.yml) is manual and restricted to the official main branch. It calls the build workflow, checks the resulting installer hash, signs that same installer for the updater and verifies the signature before generating the offline manifest. The two signing credentials are scoped to the signing step.
3. Four disposable Windows jobs test the same staged bytes against 1.0.5 and 2.0.0 through 2.0.2. They exercise the update protocol on localhost, including rejected responses, then check the installation, restart, history, settings and cleanup. These jobs use a fresh runner and modify its installation, profile and trust store. Do not run those installation scripts on a daily-use PC.
4. Check all four results before using **watchman-2.0.3-staged**. Neither workflow publishes, tags or changes the public update feed. Keep the installer, its matching detached signature and `latest.json` together. Any rebuild requires a fresh signature and verification.

## Release checklist

The first launch prepares a temporary profile and renames it to `Watchman.Native`. If Windows reports a possible lock, Watchman retries just this move after 50, 100, 200, 400 and 800 ms. A permanent failure preserves the staged copy and original files. An existing destination is never replaced. The `FirstLaunchFolderLock` test exercises temporary and persistent Windows directory locks and an existing destination.

- Use a disposable Windows machine or snapshot. Test a clean install and an upgrade over RC1. Exit Watchman from the tray before manual setup. Avoid uninstalling first. Stay on RC1 on the main PC if you want to test the final in-app upgrade. Setup refuses a second 2.0.3 installation.
- Confirm a single installation, the original folder, the Dhoni Labs publisher, **Version 2.0.3**, startup, tray, both widgets, history, theme and settings after restarting Windows. The installer checks registered locations for matching publisher, uninstall entry and file version before copying. It also accepts recognized test.1 through test.16 registrations.
- Check **Settings → License** on a trial. The first successful online trial check starts the 30 days for an eligible new installation. Check the Buy Premium price and Enter license key. This is real checkout. Never submit test cards or simulated orders here. Keep license keys private.
- Confirm automatic delivery, one license per order, activation and persistence on the first authorized customer purchase. Verify refund rejection separately in the test environment.
- Tauri may warn that the native C++ binary lacks its Rust bundle marker. Confirm the signed upgrade and restart on Windows with the shipped verifier. The app uses its native updater. The version comparison starts at 2.0.3, so a stable 2.0.3 installation must ignore an equal update.

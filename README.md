<p align="center">
  <img width="600" alt="Monitor your bandwidth with Watchman" src="https://github.com/user-attachments/assets/129137cc-38f1-4f77-bb13-f30b0d50d0c9" />
</p>

# Watchman for Windows

See what’s using your connection, how much data you’ve used and whether your network is healthy. Watchman puts live speeds next to the Windows system tray and keeps your traffic history on your PC.

**[Download Watchman 2.0.3 for Windows x64](https://github.com/rayhan138/Watchman/releases/download/v2.0.3/Watchman_2.0.3_x64-setup.exe)** · [Latest release](https://github.com/rayhan138/Watchman/releases/latest) · [Website](https://watchman.blinkeye.app/) · [Discord](https://discord.gg/RSrx4zs2Hh)

**30-day trial · No automatic charge · One-time Premium purchase**

<img alt="A preview of the Watchman interface on Windows" src="https://github.com/user-attachments/assets/35214cd2-1dcc-494c-894c-d68bbc74a0dd" />

## Get started

1. **Install or update.** Run the Windows x64 installer. If you already use Watchman, accept the in-app update or choose **Exit** from the tray menu before running the installer. You can keep your settings and history.
2. **Go online for the first check.** Your 30 days start when that check succeeds. Open **Settings → Quick tour** for a walkthrough.
3. **Pick a connection.** In **Settings → General**, leave the network adapter on Auto to follow Windows, or select the adapter you want to measure.
4. **Choose what stays on screen.** Open **Settings → Taskbar** for a compact readout or **Settings → Floating** for a separate monitor. Save your changes. While monitoring, double-click the taskbar widget to open **Data**.

The standalone installer has no Windows code-signing certificate, so Windows may show an unknown publisher warning. The [2.0.3 release notes](https://github.com/rayhan138/Watchman/releases/tag/v2.0.3) include the installer’s SHA-256 checksum. Watchman verifies in-app updates separately with its own update signature.

## Find the right view

| I want to… | Where to go | What to look for |
| --- | --- | --- |
| Check my connection at a glance | **Dashboard** | Live download and upload speeds, session totals, usage snapshot, CPU, RAM and GPU readings. |
| See how much data I used | **Data** | Today, the last seven days, a month or a year. Set a monthly limit to track your usage. |
| Identify a busy application | **Apps** | Live rates, session totals and connections. Right-click an entry to copy its name, locate its file when available or search online. |
| Investigate a slow connection | **Network** | Latency, jitter, packet loss, adapter details and an optional M-Lab speed test. |
| Run diagnostics or save a report | **Tools** | Troubleshoot connectivity, check for updates or export saved traffic history to CSV. |
| Customize Watchman | **Settings** | Choose Light, Dark or Auto, configure alerts and widgets, or manage your license. |

**Why can the numbers differ?** Dashboard traffic follows your selected adapter. Apps shows session activity across captured adapters. Windows requires administrator rights for live per-app transfer rates. If those readings are missing, the tray menu has a **Run as administrator** option. Hardware temperatures also depend on the sensors available on your PC.

## Trial and Premium

You can buy Premium from the first day of the trial. Open **Settings → License** to see the current price. The 2.0.3 launch offer is **US$4.99 once**, with no subscription.

- **Buying for the first time** — Select **Buy Premium** to open Polar checkout in your browser. Your license key is sent to the purchase email address.
- **Already have a key?** Select **Enter license key**, paste it and choose **Activate on this PC**. Keep the key private.
- **When the trial ends** — Monitoring pauses until you activate Premium. Activation and periodic license checks require internet access.

## Data and privacy

Watchman uses a local SQLite database at `%APPDATA%\Watchman.Native\watchman.db` for history, charts and exports. To back up that history, exit Watchman from the tray first and copy the **Watchman.Native** folder somewhere private. For a readable report, use **Tools → Export CSV**.

Upgrading from an older version? Watchman migrates supported SQLite history. It retains legacy `history.json` and `history.json.bak` files without importing them. See the [history and settings migration notes](migration/README.md#data-contract).

Some features use the network. Watchman checks GitHub for updates, contacts its service for trial, licensing and offer information, and uses network probes to measure connection health. **Search online** sends the selected filename to Google. The optional **M-Lab speed test** uses substantial data and publishes your IP address, test time and results. Review the consent screen before starting a test.

## Help improve Watchman

You can help without writing code. [Choose an issue template](https://github.com/rayhan138/Watchman/issues/new/choose) to share feedback or pick the guide that matches what you want to do.

| Contribution | Start here |
| --- | --- |
| Report a bug, suggest a feature or correct a guide | [Contribution guide](CONTRIBUTING.md) |
| Propose a theme, icon, layout or widget improvement | [Design guide](contributing/DESIGN.md) |
| Reproduce a problem or verify a fix on Windows | [Testing guide](contributing/TESTING.md) |
| Work on an approved native app or installer change | [Development guide](contributing/DEVELOPMENT.md) |
| Report a security or privacy concern | [Private reporting instructions](SECURITY.md) |

The Windows app uses C++17, Win32, Direct2D and DirectWrite. Tauri tooling packages the native executable into a Windows installer. The current app lives in [`native/`](native/).

Watchman is published by **Dhoni Labs** under a [proprietary license](LICENSE.md). Public feedback and issue reports are welcome. Copying, modifying or redistributing project materials requires prior written permission from the copyright holder. Please follow the [Code of Conduct](CODE_OF_CONDUCT.md).

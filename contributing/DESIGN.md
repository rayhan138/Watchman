# Designing for Watchman

[Contribution guide](../CONTRIBUTING.md) · [Open a design proposal](https://github.com/rayhan138/Watchman/issues/new?template=design_proposal.md) · [Testing guide](TESTING.md)

Watchman should answer a question quickly, even when the only space available is the strip next to the clock. Start with the reading or action that someone needs to find.

## Propose an idea without code

1. **Pick a task and a surface.** For example, “I’m trying to distinguish automatic white from custom white in Settings → Taskbar.”
2. **Describe where it breaks down.** Include the theme, Windows display scale, window size if known and the relevant state. A blank list, a paused reading and a measured zero mean different things.
3. **Describe the smallest useful change.** Say which label, spacing, icon or interaction should change and what should stay fixed. A written description or an original sketch is enough. No particular design tool is required.
4. **Explain the interaction.** What changes on hover, click, keyboard focus where supported, Save, Undo or reopening the app? Include the fallback when a reading is unavailable.
5. **Give a test someone else can repeat.** Specify the input and what a successful result looks like. Include a narrow window and both light and dark backgrounds where relevant.

Use your own words for public feedback. The [license](../LICENSE.md) requires prior written permission for copying, adapting or distributing project materials, including artwork and interface designs. Keep personal data out of examples.

### Worked example — a clearer color selector

> **Problem** — On a pale background a white swatch can blend into its button. Color alone also makes it hard to distinguish Auto from an explicitly chosen white.
>
> **Proposal** — Keep the same row height and button width. Give the swatch a visible outline, retain a readable hex value and show a text cue for Auto. Keep the other rows aligned.
>
> **Acceptance check** — Choose white and then black in each theme. Check the selected state before and after saving. Reset to Auto and confirm the text changes even when the resulting color is identical. Repeat at 150% scaling.

## Visual reference for 2.0.3

These are starting values from the Windows app. Measurements refer to the app’s layout coordinates. Windows scaling and the available work area affect what appears on screen.

| Element | Reference | What to preserve |
| --- | --- | --- |
| Main window | 560 × 820 by default, 460 × 650 minimum layout target | Keep content usable when the work area is smaller. Let content scroll without hiding the header or footer. |
| Header, tabs and status | 47, 37 and 32 high | Align the header actions, leave room for the license status and keep the five tabs together. |
| Logo and controls | 28 × 28 logo at (10, 10), 32 × 32 action areas, 8 gap | A small icon can keep a generous click area. The gear uses a 16 × 16 drawing box, globe and theme use 14 × 14. |
| Tabs | Dashboard 116, Data 72, Apps 78, Network 100, Tools 82 | Leave 4 units between tabs and 10 on each side. The tabs shrink together when space is tight. |
| Cards and controls | Shared corner radii 18 and 8 | Keep visible outlines and clear selected states. Check translucent cards over the brightest part of the gradient. |
| Main text | Inter for labels, Nunito Sans ExtraBold for large values, JetBrains Mono for monospaced readings | Keep units close to values and reserve room for changing digit widths. Small and body text defaults are 11 and 12. |
| Compact monitors | Taskbar defaults to JetBrains Mono Bold. The alternative is Bahnschrift Light (13 px at 100% scale). Floating uses Segoe UI Bold. | Check the preview and the live surface separately. Their text sizing is independent of the main window. |

See [shared styles](../native/ui_style.h), [header and tabs](../native/main_content_layout.h), [embedded fonts](../native/fonts/README.md) and [taskbar text layout](../native/taskbar_widget_layout.h).

### Color reference

| Role | Light | Dark |
| --- | --- | --- |
| Base | `#FFFFFF` with soft gradients | `#000000` |
| Default card / outline | `#FFFFFF` at 90% / `#121212` | `#161617` / `#383838` |
| Primary / secondary text | `#000000` / `#57545E` | `#FFFFFF` / `#B8B8C0` |
| Live download / upload | `#2767E9` / `#E26118` | `#62ACFF` / `#FFA16B` |
| System accent | `#089969` | `#47DBA3` |
| Action fill for white labels | `#2458CE` | `#1D4ED8` |
| History download / upload | `#1E3A8A` / `#60A5FA` | `#4D8FD6` / `#AACFF2` |

The [light background](../native/light_theme_reference.h) layers pink `#F472B6` at 50%, yellow `#FDE047` at 40% and peach `#FB923C` at 40% over white. Session and snapshot cards have their own warm fills. History bars use two blues with a legend. Keep labels and direction arrows understandable without relying on color.

## Choose the part you want to improve

| Surface | Show in your proposal | Code to review for an authorized patch |
| --- | --- | --- |
| Title bar and icons | Normal and hover states, trial and Activated badges, narrow layout | [Main geometry](../native/main_content_layout.h), `DrawTitlebar` and `DrawVectorIcon` in [renderer.cpp](../native/renderer.cpp) |
| Dashboard | Zero, large rates, missing sensors, hardware gauge fill, expanding and collapsing both detail cards | [Renderer](../native/renderer.cpp), [live readings](../native/live_readings.h) |
| Data | Empty history, a partial month, many years, long units and readable chart labels | [Main geometry](../native/main_content_layout.h), [history colors](../native/ui_style.h) |
| Apps | Long process names, missing file paths, limited permissions and a row that moves as rates change | [App presentation](../native/app_traffic_presentation.h), [popup controls](../native/watchman_popup.cpp) |
| Network and Tools | Disconnected state, long adapter names, progress, failure and retry. Keep consent visible. | [Speed test view](../native/speed_test_view.h), [renderer](../native/renderer.cpp) |
| Settings and alerts | Long labels, unsaved changes, Undo, Save, Back and unavailable sensors | [Settings layout](../native/settings_layout.h), [alert layout](../native/warnings_settings_layout.h) |
| Taskbar and floating monitor | Each reading mode, system tray spacing, manual and automatic colors, wide digits and units | [Taskbar](../native/taskbar_widget_layout.h), [floating layout](../native/floating_monitor_layout.h), [floating settings](../native/floating_monitor_settings_layout.h) |
| Tour and license | Small windows, skipped tour, pending check, offline message, trial and Activated screens using sample data | [Tour](../native/welcome_tour.h), [license layout](../native/license_layout.h), [license view](../native/license_view.h) |

For icon changes, check the intended surface. The [app icon](../native/watchman_shell.ico) supplies the title bar artwork. Windows uses a [separate tray icon](../native/assets/watchman-tray.ico). Both are registered in [watchman_resources.rc](../native/watchman_resources.rc). Check fine details at actual display size before judging a large preview.

## Walkthrough for a new theme

A theme proposal can start with one dashboard card, a chart and a settings panel. Give the theme a working name, assign a value to every role above and describe how it handles an inactive control, a warning and a selected button. Indicate whether it is a variant of an existing theme or a new saved choice.

For an **authorized implementation** of a new saved choice, work through the following in order.

1. **Keep saved preferences stable.** In [ui_style.h](../native/ui_style.h), preserve `Dark = 0`, `Light = 1` and `System = 2`. Add a distinct ID and update `theme_count`, `NormalizeTheme`, `ResolveTheme` and `ThemeOnQuickToggle`. Auto follows Windows. Define what pressing Sun or Moon does from the new choice.
2. **Cover every color role.** Extend `GetPalette` and `GetHistoryPalette`. Check text, outlines, hover fills, the chart legend and action buttons. Check the actual background under translucent text. Use the [palette tests](../native/tests/theme_palette_test.cpp) as a reference for contrast.
3. **Fit the selector.** In [theme_picker_layout.h](../native/theme_picker_layout.h), update the choice count, labels, geometry and hit testing together. The current picker maps the index directly to a saved ID. Use explicit mapping if the display order changes. Keep the Auto explanation and surrounding controls visible.
4. **Follow a click through the app.** In [renderer.cpp](../native/renderer.cpp), inspect `ThemePickerLayout::HitTest`, the draft settings, `SetTheme`, brush updates and saved `Theme` value. Check explicit Light/Dark comparisons in the renderer and [main window](../native/main.cpp). Check popup menus, the tour and the license screen too.
5. **Prove it works.** Extend the theme tests, including any old assumption that the next ID is invalid. Test Save, Undo, restart, Windows theme changes in Auto and repeated header toggles. Keep the taskbar’s custom color choices intact.

For a small palette adjustment, leave saved IDs and the selector alone. Follow the [build guide](DEVELOPMENT.md) and run the [relevant checks](TESTING.md).

## Ready for review

Describe before and after at the same window size. Give the Windows scale you actually tested and list untested cases. For motion, include how it begins, ends and responds to rapid clicks. For a frequently redrawn surface, compare idle CPU and memory before and after the change. Keep measurements separate from visual tweaks so a design patch cannot silently change a reported speed.

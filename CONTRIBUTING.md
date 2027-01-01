# Contributing to Watchman

If a speed looks wrong, a label gets cut off or a guide misses a step, tell us what you were trying to do. A short, reproducible example is useful even if you have never written C++.

**Start with feedback.** Watchman’s [proprietary license](LICENSE.md) permits public review, feedback and issue reporting. Get prior written permission from the copyright holder before copying, modifying or distributing code, artwork, UI or documentation. You can describe a problem or propose a change in your own words without a checkout or build. Follow the [Code of Conduct](CODE_OF_CONDUCT.md).

**Keep sensitive reports private.** Use [SECURITY.md](SECURITY.md) for vulnerabilities, exposed secrets or suspected data leaks. Never post a license key, receipt, personal email, activation data, database, registry export or unedited diagnostic log in a public issue.

## Pick your contribution

| What you want to do | What to share | Next step |
| --- | --- | --- |
| Report a bug | Steps, expected and actual behavior, version and frequency | [File a bug report](https://github.com/rayhan138/Watchman/issues/new?template=bug_report.md) |
| Improve a theme, icon, chart, widget or layout | The screen, the problem and what should change | [Read the design guide](contributing/DESIGN.md) |
| Improve readability or accessibility | Your display scale, input method and the task you could not complete | [Propose a design change](https://github.com/rayhan138/Watchman/issues/new?template=design_proposal.md) |
| Investigate a reading or test a fix | A repeatable comparison on one PC | [Use the Windows test guide](contributing/TESTING.md) |
| Suggest a feature | Who needs it, one example and how to tell it works | [Request a feature](https://github.com/rayhan138/Watchman/issues/new?template=feature_request.md) |
| Fix an instruction, typo or broken link | Page, heading, confusing step and suggested correction | [Suggest a documentation change](#documentation-and-wording) |
| Contribute an approved patch | A focused change and evidence it works | [Find the files and build the app](contributing/DEVELOPMENT.md) |

## Before opening an issue

1. [Search open and closed issues](https://github.com/rayhan138/Watchman/issues?q=is%3Aissue) for the same symptom. If you find it, add your version and any new reproduction steps there.
2. Note the Watchman version at the top of **Settings**. Include your Windows version, display scale and theme when relevant.
3. Pick one problem. Name the affected part and the result, for example **Floating monitor clips the last digit at 150% scaling**.
4. Describe the shortest way to see it. Separate what you saw from your theory about the cause.
5. Replace personal details with sample values. Crop or redact IP addresses, Wi-Fi names, file paths, app names and other private content. A written description is enough.

### Example of a useful report

> **Example only — Floating monitor, 150% display scale**
>
> I enabled the floating monitor on Windows 11 and moved it from a 100% display to a 150% display. When the rate reached 88.8 MB/s, the final digit touched the edge. I expected the full number and unit to remain visible. I saw this twice in three attempts. Moving the monitor back restored the label.

## Design and product ideas

For a visual change, identify the smallest part that causes the problem. Explain what should stay the same. A proposal for a new color theme should show how headings, buttons, charts and alerts remain readable. A widget change should explain how it fits beside other taskbar icons. The [design guide](contributing/DESIGN.md) includes a worked example and a checklist for each surface.

For a new feature, start with the decision it helps someone make. For example, “I want to compare two months before changing my data plan.” Include where it belongs, what happens with no history, and whether it would store more data or do work in the background. Describe any simpler alternative you tried.

## Documentation and wording

[Suggest a documentation change](https://github.com/rayhan138/Watchman/issues/new?template=feature_request.md) with the page link and heading. For instructions, name the step you tried, what appeared instead and what you expected to see. For a confusing label, include the screen and suggest a clearer phrase.

For an authorized edit, follow the path a reader will take. Check the visible button names against the current Windows app, follow each changed link and try any commands you recommend from the stated folder. Mark historical behavior with its version. Keep private operational instructions out of public guides.

## From an approved change to a pull request

1. **Agree on scope.** Link the issue and describe what counts as fixed. For changes to project materials, obtain written permission and agree on where to submit the patch. Issue discussion alone does not change the license.
2. **Establish a baseline.** Reproduce the issue on the current version. For a native code change, follow the [development guide](contributing/DEVELOPMENT.md) and record the initial test result.
3. **Keep the change focused.** Separate visual changes from measurement, storage, activation or installer behavior unless the fix needs both. Avoid unrelated formatting and version bumps.
4. **Check the result.** Choose the relevant [manual checks](contributing/TESTING.md). For a bug fix, add a regression test when possible. List the checks you ran, any failures and anything you could not test.
5. **Review the diff.** Include only the intended source, tests and documentation. Exclude installers, build folders, user profiles, private notes, credentials and customer data.
6. **Submit for review.** Target `main` unless the maintainer requested another branch. Complete the [pull request template](.github/PULL_REQUEST_TEMPLATE.md). Include concise before and after descriptions for visual work. Share images only when permitted and safe to publish.
7. **Follow up.** Reply to review comments, update the same branch and repeat affected checks. A maintainer handles merging, signing and publication.

[Back to Watchman](README.md) · [Design](contributing/DESIGN.md) · [Development](contributing/DEVELOPMENT.md) · [Testing](contributing/TESTING.md)

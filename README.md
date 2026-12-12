# Explorer Tab History

A Windhawk mod for Windows 11 File Explorer. The goal is browser-style closed-tab recovery that survives Explorer and Windows restarts.

## Current status

Development baseline (v0.1.0). Press Ctrl+Shift+T in an active Explorer window to reopen the last closed tab. The current behavior is session-only and retains up to 50 entries. Persistent history is planned for the next PR.

## Try the baseline

1. Open Windhawk and disable the existing File Explorer Reopen Closed Tab mod if installed.
2. Choose Create a new mod in Windhawk.
3. Replace the editor contents with [explorer-persistent-tab-history.wh.cpp](explorer-persistent-tab-history.wh.cpp).
4. Compile and enable the mod.
5. Follow the [testing checklist](docs/testing-checklist.md).

Target for initial testing: Windows 11 24H2 x64. Compatibility is not yet verified on this project.

## Development

See the [development plan](docs/development-plan.md). Changes go through feature branches and PRs. Test in Windhawk before merging. No external standalone application is required; Windhawk launches a dedicated tool process.

## Credits and license

Based on [File Explorer Reopen Closed Tab v1.0.0](https://github.com/ramensoftware/windhawk-mods/blob/main/mods/file-explorer-reopen-closed-tab.wh.cpp) by [Armaninyow](https://github.com/armaninyow). The original source had no separate license declaration; the [Windhawk mods submission rules](https://github.com/ramensoftware/windhawk-mods/blob/main/README.md) specify MIT as the default. See [LICENSE](LICENSE). The upstream source blob used for this baseline is `ce09c38e19d27db6b22ea38639189dde8aaf3d8c`.

This is an independent project, not an official Windhawk mod submission.

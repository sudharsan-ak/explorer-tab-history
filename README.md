# Explorer Tab History

A Windhawk mod for Windows 11 File Explorer that brings persistent, browser-style tab and window recovery.

## Features

- **Ctrl+Shift+T:** reopen the last closed tab or window.
- **Ctrl+Shift+Y:** search closed tabs and windows, restore individual tabs or entire windows, and switch directly to other open tabs.
- **Continue where you left off:** optionally restore the previous Explorer session on startup.
- **Restore all closed tabs:** optionally recover all saved tabs and windows at once.
- **Duplicate handling:** keep unique folder locations by default, or allow duplicates.
- **History limit:** keep up to 100 closed tabs by default (configurable up to 1,000).

History is stored locally and persists across restarts. Settings take effect without restarting the mod.

## Installation

1. Install [Windhawk](https://windhawk.net/).
2. Disable **File Explorer Reopen Closed Tab** if installed.
3. Create a new mod and replace its source with [explorer-persistent-tab-history.wh.cpp](explorer-persistent-tab-history.wh.cpp).
4. Compile and enable the mod.

**Current version:** v0.5.3 · Windows 11 (24H2 x64 test target).

Exact tab order and selected-tab restoration are not guaranteed. See the [testing checklist](docs/testing-checklist.md) and [changelog](CHANGELOG.md) for details.

## Credits & license

Based on [File Explorer Reopen Closed Tab](https://github.com/ramensoftware/windhawk-mods/blob/main/mods/file-explorer-reopen-closed-tab.wh.cpp) by [Armaninyow](https://github.com/armaninyow).

[MIT License](LICENSE) · Independent Windhawk project.

# Explorer Tab History

A Windhawk mod for Windows 11 File Explorer. The goal is browser-style closed-tab recovery that survives Explorer and Windows restarts.

## Current status

Development version (v0.4.5). Press Ctrl+Shift+T in an active Explorer window to reopen the last closed folder tab (including This PC). Enable **Restore all closed tabs** in Windhawk settings to reopen the entire stored history with one shortcut (oldest first). A batch stops on an unconfirmed restoration and retains remaining entries. Press Ctrl+Shift+Y to open the compact, searchable Recently closed tabs flyout. Click a folder row to restore it, click its X to permanently remove the entry, choose Clear history then Confirm clear to empty history, or choose Restore all to dismiss the flyout and reopen all saved tabs independently of the Ctrl+Shift+T setting. The flyout follows Windows light/dark app theme and displays the current history limit. The picker dismisses when it loses activation (click outside or switch apps). The picker is an Explorer-owned native tool window, not a permanent Explorer toolbar button. History is stored locally in `%LOCALAPPDATA%\ExplorerTabHistory\history.json`, oldest first. The Windhawk setting **Maximum closed tabs** defaults to 100 (up to 1000). An unreadable or malformed history file is preserved rather than overwritten. Basic persistence and restart behavior were validated by the user in v0.2.0. New restore modes and picker await Windows testing.

## Try the mod

1. Open Windhawk and disable the existing File Explorer Reopen Closed Tab mod if installed.
2. Choose Create a new mod in Windhawk.
3. Replace the editor contents with [explorer-persistent-tab-history.wh.cpp](explorer-persistent-tab-history.wh.cpp).
4. Compile and enable the mod.
5. Follow the [testing checklist](docs/testing-checklist.md).

Target for testing: Windows 11 24H2 x64. Basic close/reopen worked in v0.1.0 and v0.2.0 passed the user's persistence tests; v0.4.5 needs Windows testing. Current polling can miss very rapid closures; This PC is supported experimentally; other virtual folders are not recoverable yet. Restarting Explorer while tabs are open may record those tabs as closed because the polling mechanism cannot distinguish all shutdown causes. A failed restore may leave an empty new tab; the history entry is retained.

## Development

See the [development plan](docs/development-plan.md). Changes go through feature branches and PRs. Test in Windhawk before merging. No external standalone application is required; Windhawk launches a dedicated tool process.

## Credits and license

Based on [File Explorer Reopen Closed Tab v1.0.0](https://github.com/ramensoftware/windhawk-mods/blob/main/mods/file-explorer-reopen-closed-tab.wh.cpp) by [Armaninyow](https://github.com/armaninyow). The original source had no separate license declaration; the [Windhawk mods submission rules](https://github.com/ramensoftware/windhawk-mods/blob/main/README.md) specify MIT as the default. See [LICENSE](LICENSE). The upstream source blob used for this baseline is `ce09c38e19d27db6b22ea38639189dde8aaf3d8c`.

This is an independent project, not an official Windhawk mod submission.

### Unique locations
By default, the history is deduplicated by location, case-insensitively, with slash and trailing separator normalization. Closing an existing location moves it to the most recent position; startup cleans existing duplicates. Restore skips a matching location already open in the target window. Different drives or different paths remain distinct. Enable **Allow duplicate tabs** to retain every individual closure and restore duplicate tabs, including locations already open. Disabling it discards older duplicates and keeps the newest entry.

Settings apply without disabling or re-enabling the mod. The existing tracking loop refreshes settings and actions read them immediately before use.

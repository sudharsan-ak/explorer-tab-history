# Explorer Tab History

A Windhawk mod for Windows 11 File Explorer. The goal is browser-style closed-tab recovery that survives Explorer and Windows restarts.

## Current status

Stable v0.5.3 distinguishes closing one tab from closing an entire Explorer window. This experimental branch (v0.6.0) adds a default-off native tab-groups UI preview; creating or saving actual groups is not implemented yet. See the [Stage 1 test plan](docs/native-tab-groups-feasibility.md).

- **Ctrl+Shift+T:** restore the most recent closure action. A closed tab opens in the active Explorer window; a closed window opens separately with its saved tabs. Repeat to undo older closures.
- **Restore all closed tabs:** when enabled, the shortcut restores all saved actions (oldest first). Window groups remain separate.
- **Ctrl+Shift+Y:** context-aware Explorer tabs picker with two views. **Windows** lists other open windows (excluding the invoking window) and expandable closed window groups; use the Switch window or Restore window buttons for whole-window actions. **Closed tabs** lists every recoverable tab, including children of closed window groups. Restore or remove a single child without consuming the other tabs in its group. Both views share history and support search. Open window children use Switch tab to select the exact existing tab, even when folder names or paths repeat. No new tab is created; if foreground activation or native tab selection fails, the action stops.  Clear history and Restore all affect closed history only. Clicking outside dismisses the picker.
- **Continue where you left off:** optional, off by default. Save a live session snapshot of open windows and their tabs, and restore it when the next Explorer session starts. Closing windows one at a time leaves the final window as the startup session; earlier windows remain in undo history. An Explorer shell restart attempts to recover the last live snapshot. Ordinary new windows do not trigger session restoration.
- **Maximum closed tabs:** defaults to 100 (up to 1000), counting tabs within window groups individually.
- **Allow duplicate tabs:** controls duplicate folder locations in history and restoration.

History is stored locally in `%LOCALAPPDATA%\ExplorerTabHistory\history.json`; the separate live snapshot is `session.json`. Clear history only clears closed actions, not the live session. Existing paths-only history files are readable after upgrading. Window groups are now represented by nested JSON arrays. Settings apply live.

## Try the mod

1. Open Windhawk and disable the existing File Explorer Reopen Closed Tab mod if installed.
2. Choose Create a new mod in Windhawk.
3. Replace the editor contents with [explorer-persistent-tab-history.wh.cpp](explorer-persistent-tab-history.wh.cpp).
4. Compile and enable the mod.
5. Follow the [testing checklist](docs/testing-checklist.md).

Target for testing: Windows 11 24H2 x64. v0.6.0 requires local Windhawk compilation and Windows validation, especially new-window creation and session recovery. The mod uses polling plus window-destruction events: very short-lived tabs, simultaneous closures, virtual locations other than This PC, and exact visual tab order or active-tab restoration are not guaranteed. Windows' own folder restoration may affect startup behavior. A failed restore retains unconfirmed entries; it may leave an empty new tab or window. For safety, back up the local history before testing this version if you need to return to an older mod.

## Development

Two development sources, one installable Windhawk mod:

- [`src/explorer-persistent-tab-history.cpp`](src/explorer-persistent-tab-history.cpp): existing history, session restoration, picker, settings and Windhawk entry points.
- [`src/explorer-tab-groups.cpp`](src/explorer-tab-groups.cpp): optional native grouping UI and its lifecycle. The two module sections preserve the required include and implementation positions when generating the mod.
- [`explorer-persistent-tab-history.wh.cpp`](explorer-persistent-tab-history.wh.cpp): generated, self-contained installable source. Do not edit it directly. This is the only file to paste into Windhawk.

After changing either development source, run from the repository root (Python 3, no dependencies):

```sh
python scripts/build_windhawk.py
python scripts/build_windhawk.py --check
```

On Windows, `py -3` can be used instead of `python`. Commit both the source changes and the regenerated `.wh.cpp` in the same PR. The script does not compile C++; compile the generated file in Windhawk.

See the [development plan](docs/development-plan.md). Changes go through feature branches and PRs. Test in Windhawk before merging. No external standalone application is required; Windhawk launches a dedicated tool process.

## Credits and license

Based on [File Explorer Reopen Closed Tab v1.0.0](https://github.com/ramensoftware/windhawk-mods/blob/main/mods/file-explorer-reopen-closed-tab.wh.cpp) by [Armaninyow](https://github.com/armaninyow). The original source had no separate license declaration; the [Windhawk mods submission rules](https://github.com/ramensoftware/windhawk-mods/blob/main/README.md) specify MIT as the default. See [LICENSE](LICENSE). The upstream source blob used for this baseline is `ce09c38e19d27db6b22ea38639189dde8aaf3d8c`.

This is an independent project, not an official Windhawk mod submission.

### Unique locations
By default, the history is deduplicated by location, case-insensitively, with slash and trailing separator normalization. Closing an existing location moves it to the most recent position; startup cleans existing duplicates. Restore skips a matching location already open in the target window. Different drives or different paths remain distinct. Enable **Allow duplicate tabs** to retain every individual closure and restore duplicate tabs, including locations already open. Disabling it discards older duplicates and keeps the newest entry.

Settings apply without disabling or re-enabling the mod. The existing tracking loop refreshes settings and actions read them immediately before use.

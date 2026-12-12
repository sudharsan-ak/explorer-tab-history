# Testing checklist

## PR 1: baseline (Windows 11 24H2 x64)

Record the exact Windows build (winver) and Windhawk version.

- [ ] Disable the original mod if enabled.
- [ ] Compile the new mod without errors and enable it.
- [ ] Open a File Explorer window with two ordinary filesystem tabs; wait at least two seconds for tracking.
- [ ] Close one tab with its X button; wait at least two seconds, then press Ctrl+Shift+T. It should return in the current window.
- [ ] Repeat with Ctrl+W.
- [ ] Close several tabs one at a time, allowing two seconds between actions; verify repeated Ctrl+Shift+T restores newest first.
- [ ] Navigate within a tab; verify ordinary navigation is not treated as closing a tab.
- [ ] Verify the shortcut does not act in another application.
- [ ] Disable and re-enable the mod; verify Explorer remains responsive.
- [ ] Reproduce any issues with two Explorer windows and record actual behavior.

Known upstream limitations: history is memory-only and may clear when all windows close; rapid closure detection and multi-window restoration may be imperfect. Only ordinary filesystem paths are supported by the existing enumerator. Do not treat these limitations as new baseline regression tests.

## Later PRs

- [ ] Recover closed tab after closing every Explorer window.
- [ ] Recover closed tab after restarting Explorer and after reboot.
- [ ] Failed restoration retains its history entry.
- [ ] Correct target with multiple Explorer windows.
- [ ] Rapid close and close-all behavior.
- [ ] Deleted folders, disconnected drives, unavailable network paths.
- [ ] Corrupt or missing history file handled without crashes.
- [ ] Limit, duplicate tracking, history clearing, privacy exclusions.

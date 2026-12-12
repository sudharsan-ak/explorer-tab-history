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

## PR 2: persistence (v0.2.0)

Use ordinary test folders. Ensure the original mod is disabled. Edit the existing custom mod and compile v0.2.0.

1. Open Explorer with at least two tabs, e.g. Downloads and Documents. Wait two seconds.
2. Close Downloads, wait two seconds, and confirm Ctrl+Shift+T restores it.
3. Close it again, wait two seconds, close all Explorer windows, wait three seconds, then open Explorer and restore the last closed tab.
4. Close a known test tab, wait two seconds, then restart Explorer from Task Manager. Open Explorer and use Ctrl+Shift+T. Other tabs present at restart may also be recorded; exact intentional-closure distinction is a future reliability task.
5. Close another known test tab, wait two seconds, reboot Windows, reopen Explorer, then restore it.
6. Confirm the JSON file exists at %LOCALAPPDATA%\ExplorerTabHistory\history.json, with escaped Windows paths. Avoid sharing file contents publicly.
7. Repeat with several tabs closed at least two seconds apart; confirm successful restores consume entries.
8. Change the history limit in Windhawk settings to 3, close four tabs, and confirm only the newest three closed tabs are recoverable.
9. Close a tab for a temporary folder, then delete that folder. Attempt restoration; verify the entry remains in the history file. A failed restore may leave a blank tab.
10. Test two Explorer windows and verify that the reopened tab lands in the active target window.
11. If there is an issue, share the Windhawk compiler error or symptoms (not private folder paths).

Known limits: polling may miss very short-lived tabs or confuse forced shutdown with closure. Filesystem paths only. A corrupt history file is left untouched; the mod falls back to session history until the file is repaired or moved and the mod restarted.


## PR 3: restore modes and recently closed tabs (v0.3.0)

- [ ] Compile the updated source in the same Windhawk custom mod.
- [ ] Verify existing persistent history remains available after upgrade.
- [ ] With **Restore all closed tabs** disabled, close three test folders with two-second intervals; Ctrl+Shift+T restores one at a time, newest first.
- [ ] With **Restore all closed tabs** enabled, close three test folders with two-second intervals; one press restores them all, oldest first, in the active Explorer window.
- [ ] With a previously closed history entry whose folder is missing, confirm bulk restoration stops when navigation cannot be confirmed and preserves failed and remaining entries.
- [ ] Ctrl+Shift+Y opens the Recently closed tabs picker in the active Explorer window.
- [ ] Search by a folder or path substring and confirm list filtering, selection, Open tab, double-click, Close, and Escape behavior.
- [ ] With bulk mode enabled, select an individual older entry from the picker and confirm only that entry is restored.
- [ ] Open the picker with no history entries; confirm it displays an empty list and Open tab is disabled.
- [ ] Verify multi-window targeting and normal Explorer behavior.
- [ ] Toggle restore mode back and forth, including after restart.
- [ ] Verify Ctrl+Shift+T/Y do not intercept other applications.

Batch restoration is asynchronous, one tab after another. Avoid pressing repeated keys during a bulk operation. The native tool window does not yet include a permanent toolbar button, clear history, entry deletion or custom dark-mode styling.

- [ ] v0.3.1: click outside the picker in Explorer or switch applications; it should dismiss without consuming history. Clicking search, list or buttons inside must continue to work.


## PR 4: modern history flyout (v0.4.0)

- [ ] Compile v0.4.0 into the same mod; old persistent history is still readable.
- [ ] Ctrl+Shift+Y shows a compact rounded flyout rather than a titled window.
- [ ] Verify folder icons, names and paths, search, scroll and count/limit.
- [ ] Test light and dark Windows app themes; reopen picker after theme changes.
- [ ] Click a row to restore just that entry; picker closes.
- [ ] Click X on a specific row; it disappears without opening a tab and remains removed after restarting the mod.
- [ ] Click Clear history once; verify nothing is removed. Dismiss and reopen to cancel.
- [ ] Click Clear history then Confirm clear; history is emptied and remains empty on restart.
- [ ] With Ctrl+Shift+T restore-all setting off, click Restore all. Picker dismisses before the batch and all saved entries restore into the invoking window.
- [ ] Verify Restore all ignores the current search filter and restores the entire history.
- [ ] Verify click-outside, Escape, search, Up/Down, Enter and Delete still behave appropriately.
- [ ] Verify empty state and no-matching-folder state.
- [ ] Verify ordinary tabs, failed restore retention and multiple windows remain functional.

The flyout retains the original paths-only JSON file. Closing-time labels are not yet persisted. Native scrollbars may follow the operating system's control styling; test appearance locally. A permanent Explorer button is a separate PR.

- [ ] v0.4.1: with two or more entries and the first selected, click X on the second row. Only that second entry is removed and count decreases immediately. Repeat after scrolling and filtering; click a row body to restore exactly that folder.

- [ ] v0.4.2: one history entry uses a smaller flyout; removing entries shrinks it without clipping the footer. Test six or more entries and scroll.
- [ ] v0.4.2: open This PC as a tab, keep another Explorer tab open, wait for tracking, close This PC, and confirm it appears by name in the picker and can be reopened. Test when default new-tab location is This PC and when it is a different folder. Other virtual Shell locations are not supported by this change.

- [ ] v0.4.3: close This PC repeatedly and close the same filesystem folder multiple times; verify each location appears once, newest closure first. Existing duplicates disappear on upgrade. Restore all creates at most one tab for each location, and skips tabs already open in the invoking window. Verify different drives with identical folder names remain separate. Close a newly restored real folder and confirm it records normally; transient This PC placeholders must not create history.

- [ ] v0.4.4: turn Allow duplicate tabs on, close two tabs at the same location, confirm both history entries appear and Restore all opens both (even if the location is already open). Turn it off and verify duplicates in saved history collapse to the newest entry; confirm existing normal tabs are unaffected.

- [ ] v0.4.5: change Maximum closed tabs, Restore all closed tabs, and Allow duplicate tabs in Windhawk, click Save settings, switch to Explorer, and verify each changed behavior without disabling or enabling the mod. Test quickly after Save and after waiting, and verify the picker Restore all action remains independent.


## PR 5: grouped window history and session restoration (v0.5.0)

For first validation, keep Continue where you left off and Restore all closed tabs disabled. Allow at least two seconds after opening or closing tabs so the polling thread observes the changes.

- [ ] Compile the updated source. Prior closed history remains visible.
- [ ] Open two windows, with Downloads/Documents in A and Projects/Videos in B. Close A. From B, Ctrl+Shift+T creates a separate A with both tabs. B stays unchanged.
- [ ] Close A, then B, waiting after each closure. Launch Explorer and press Ctrl+Shift+T twice. B is restored first, then A.
- [ ] Close one tab, then a whole window, then one more tab. Undo in reverse closure order.
- [ ] Picker shows window groups with tab counts and folder names. Search by a child folder, click the group to restore it, or click X to delete the whole group. Clear history must not remove open session data.
- [ ] Restore all respects window groups and dismisses the picker. Verify the history limit counts folders, not rows.
- [ ] Test identical folder paths in one window and across two windows with Allow duplicate tabs on and off.
- [ ] Enable Continue where you left off via Save settings (no re-enable). Close one of two windows, then close the final window. Relaunch Explorer: final window is restored automatically; Ctrl+Shift+T restores the earlier one.
- [ ] Open another Explorer window while a session is already open. No automatic restoration should occur.
- [ ] Open two windows with distinct folders, wait for the session snapshot, restart Windows Explorer from Task Manager, then open Explorer and verify both sets of tabs restore separately. Repeat after a normal Windows restart.
- [ ] Turn Continue where you left off off and close/reopen Explorer. It opens normally and Ctrl+Shift+T still restores closures.
- [ ] Test a missing location, partial recovery, default This PC startup, and Windows' native folder restoration setting. Unconfirmed locations must remain recoverable through history.
- [ ] Verify the local JSON files are valid and the closed history remains independent from the open session. Do not share private paths.

Known: very rapid events can escape polling, exact visual order and selected tab are best effort/not restored, and Windows shell-specific behavior must be verified locally. Session restoration uses a short repeat-crash guard.


### v0.5.1: context-aware Explorer tabs picker

- [ ] Open two windows with distinct folder tabs. Press Ctrl+Shift+Y in the first window: only the second open window appears in the Other open windows section, with all its observed folder names and a tab count. Previously closed history appears separately below.
- [ ] Switch to the second window and open the picker: the first window now appears instead. With no other open window, only closed history appears.
- [ ] Click the open window row (or its arrow): focus shifts to the existing Explorer window without creating, closing or restoring tabs. Test a minimized and maximized window.
- [ ] Search by a folder name/path in another window and in closed history; matching groups remain visible. Test no matches.
- [ ] Click X or Delete on a closed history row, including after filtering and scrolling; only that entry is removed. Delete on an open window row and clicks on section headers do nothing.
- [ ] Restore all and Clear history still act on closed history only. They are disabled when closed history is empty, even when other windows are open.
- [ ] Test keyboard Up/Down/Home/End, Enter, Escape and click-outside dismissal, light/dark mode, different scaling, and a window with more than four tabs (continuation rows).
- [ ] Close a window, wait for tracking, and verify its group appears under Recently closed instead of Other open windows. Clicking it creates a separate window.
- [ ] Confirm the original v0.5.0 restoration/session tests still pass.

Other open windows are enumerated when the picker opens. A partially unavailable virtual location may display as Unknown location; Windows controls the actual foreground activation. 


### v0.5.2: Windows and Closed tabs views (design option 2)

- [ ] Compile v0.5.2 and open the picker with two Explorer windows and mixed closed history. Verify the native Explorer icon, This PC icon, two segments and matching outlined Clear history, X and Restore all buttons.
- [ ] Windows shows other open windows and only closed window groups. Click a group header/chevron to expand or collapse; no tab or window is restored by expansion. Large groups scroll as individual child rows with no repeated continuation header.
- [ ] Click Switch on an open window to focus it. Its expanded child rows also switch to the existing window (exact tab selection within that window is not implemented).
- [ ] Expand a closed group with at least three distinct tabs. Click Restore on a child: only that tab opens in the invoking window. Reopen picker; the group count decreases by one and remaining children persist.
- [ ] Closed tabs lists standalone tab closures and each member of closed windows, with source group context. Restore an individual group child from this view, then switch back to Windows to confirm the group reflects the change.
- [ ] Remove an individual child via X or Delete, including after filtering and scrolling. Only that occurrence disappears. Verify duplicate names/locations with Allow duplicate tabs enabled and that the group disappears only when its last child is consumed.
- [ ] Click Restore window to recreate the group with all remaining tabs. X on a parent removes the entire group.
- [ ] Search both views, switch views while searching, check count and empty states. Keyboard: Enter expands/collapses groups or restores individual tabs; Space on a parent performs its whole-window action, Left/Right collapses/expands, Delete removes a closed row.
- [ ] Restore all and Clear history still affect global closed history only, independent of active view/search.
- [ ] Confirm settings, session restoration and Ctrl+Shift+T are unchanged. Test actual native rendering and behavior in light/dark modes on Windows.

Portable model checks covered mixed grouped/single history, child index identity, duplicate occurrences, stale snapshot protection, restore failure retention, disk-write rollback, and Windows/Closed tabs row generation and filtering.

### v0.5.3: exact open-tab switching

- [ ] Open two windows. In the second window, open Downloads and Documents, leaving Documents selected. From the first window, expand the second window in the picker and click Switch tab on Downloads. The second window becomes active with its existing Downloads tab selected, and the picker dismisses. No tab is created or closed.
- [ ] Repeat by clicking the child row body, including when the target tab is already selected. Test with the target window minimized, and with more than two tabs.
- [ ] Open duplicate locations and same-named folders in the target window. Confirm each child switches to its own existing tab, not merely the first path or name match.
- [ ] Click Switch window on the parent: focus moves to that window without changing its selected tab. Clicking the parent header still expands/collapses the group.
- [ ] Confirm closed history and session recovery remain unchanged.

Nine simulated native selection cases passed. Explorer's actual active-tab identity and shortcut behavior require local Windhawk compilation and Windows testing. The switch is bounded and stops on stale handles, focus loss or no observed selection change.

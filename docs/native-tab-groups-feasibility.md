# Native tab groups: feasibility and acceptance plan

Status: Stage 1 experimental UI source is available on this branch (v0.6.0). Stable v0.5.3 remains unchanged. Windows compilation and runtime verification are pending.

## Agreed behavior

One Windhawk mod, one independently controlled `enableTabGroups` setting (default false). The group dropdown belongs on the left of the tab strip, not on a new row. Active groups are inline, named and colored; pinned groups are first in the dropdown. Collapse hides tab headers without closing tabs. Close group retains a saved folder definition. Ungroup preserves the open tabs. Deleting a group never deletes files. Disabling groups reveals all tabs, removes group-only UI, and keeps group definitions saved. Existing history, keyboard shortcuts, and session restoration must work in either setting state.

## Technical findings

- v0.5.3's history workers run in a separate `explorer.exe -tool-mod` process. The real Explorer processes currently launch the tool. A native group UI would require code in the actual Explorer XAML UI thread, with explicit lifetime, dispatcher and process coordination. The existing history worker must remain single-instance; the UI code must not start additional history workers.
- The [Explorer Styler guide](https://github.com/ramensoftware/windows-11-file-explorer-styling-guide) documents native `TabViewItem` controls. The [Styler source](https://github.com/ramensoftware/windhawk-mods/blob/main/mods/windows-11-file-explorer-styler.wh.cpp) demonstrates inspection/styling but is GPL-3.0; this MIT project will not copy that implementation. Reference documented APIs and write independent code.
- WinUI's [TabView.TabStripHeader](https://learn.microsoft.com/windows/windows-app-sdk/api/winrt/microsoft.ui.xaml.controls.tabview.tabstripheader) offers a candidate insertion point for the fixed Groups button. Explorer may use a subclass or template that does not expose the same insertion point. This does not solve inline group headers.
- The [XAML diagnostics APIs](https://learn.microsoft.com/windows/win32/api/_xaml_diagnostics/) can inspect visual trees and properties. They are not a supported File Explorer grouping API. Native Explorer behavior is build-sensitive; test on the user's exact build before committing hooks.
- Do not associate tabs by display title or folder path only. Duplicate paths can be live independently, and navigation can change a tab's path.

## Gate A — Native visual tree and visibility

1. Record Windows build (`winver`) and Windhawk version. Open a disposable Explorer window with three distinct ordinary folder tabs, e.g. Downloads, Documents, Pictures. Activate the first tab.
2. Download [UWPSpy from its official releases](https://github.com/m417z/UWPSpy/releases). It is an external inspection tool, not a required dependency of the eventual mod. If an Explorer styling mod is active, turn it off before attaching the inspector to avoid competing XAML diagnostic sessions. Do not modify a window during an active file operation.
3. Launch UWPSpy, select the actual Explorer UI process and WinUI 3 target. Inspect the tab strip; locate `FileExplorerExtensions.FileExplorerTabControl`, the actual TabView type (if present), the tab items and their layout parents. Send a screenshot of that branch of the tree, with private paths excluded. If the tool cannot attach, record the error and stop.
4. For the inactive middle tab only, inspect its `Visibility` property. Record its original value/source. If the inspector allows editing that exact native tab item, temporarily set Visibility to Collapsed. Do not alter the parent or the entire strip. If the control is not positively identified, stop.
5. Inspect whether only that tab header disappears, the remaining tabs use the available space, and the window stays responsive. Verify the tab is still open (e.g. from a second Explorer window via the existing Ctrl+Shift+Y live window picker).
6. Restore the original visibility value or clear the local override where appropriate. Confirm the original tab appears, with its same folder and navigation history. Compare closed-tab history before and after to ensure collapse did not record a closure. If anything behaves unexpectedly, revert; close the inspector and disable any experimental styling. Restart Explorer only if required, after finishing any file operations.

Acceptance: hide/show one existing inactive tab without closing or recreating it, without harming normal Explorer behavior. Screen-only hiding, blank gaps, closed/reopened tabs, or lost navigation state are failures. Note how keyboard cycling behaves while hidden.

## Gate B — Native control insertion (after Gate A)

Implement a minimal reversible, disabled-by-default experiment in the original C++ file to access the verified UI thread and place a test Groups button at the left edge of the strip. Independently evaluate an inline header that is not a real folder tab and never inserts an extra Explorer navigation session. Save original property values and remove only owned UI elements on toggle-off/unload. No changes to history or session file formats at this stage. Prevent hooks from attaching in unsupported builds; degrade cleanly to ordinary Explorer. Require a local compile and tests before expanding the feature.

Acceptance: button clicks reliably, consumes no extra vertical row, survives resizing and multiple windows, no duplicate buttons, disabling reveals all hidden tabs and fully restores pre-test layout. Existing keyboard shortcuts/close/restore, navigation, tab dragging, DPI, themes and overflow still work. No Explorer crash/hang on disable/recompile/restart.

## Later stages

1. Named/color groups and stable live tab membership; collapse/expand (without opening/closing tabs).
2. Persistent group definitions and optional pinning; close/reopen and saved groups dropdown.
3. Integrate group snapshots with the existing session restore lifecycle. One restore engine creates tabs; grouping only attaches metadata to the confirmed restored tabs using per-window/session occurrence IDs, not ambiguous paths. Group state persists independently of closed-history clearing.
4. Drag/drop, reorder and move across windows only after native identity and layout are proven.
5. Run a four-setting matrix: Continue where you left off on/off × Enable tab groups on/off. When both on preserve open group shape and collapse state. Closed saved groups stay closed. With grouping off, no group UI, normal session/history behavior, no group code changing UI. Re-enable reconstructs valid associations without opening duplicates.

No production source or settings change is included at this gate. Do not merge or call the proof complete until Windows evidence is available.

## Manual observations (2026-12-12)

- UWPSpy attached to an actual Explorer WinUI 3 UI thread. The visual tree contains `FileExplorerExtensions.FileExplorerTabControl`, `TabView`, `TabListView`, and native `TabViewItem` siblings.
- An inactive Assignments tab accepted `Visibility=Collapsed`. The visible strip changed from four tabs to three, with no blank gap. Removing the override returned Assignments to its original second position. Folder/navigation history, keyboard traversal and history/session tracking still need explicit verification.
- The actual TabView exposes an initially unset `TabStripHeader`. A temporary native WinUI button and then a DropDownButton with MenuFlyout displayed before the tabs in the same row. Clicking it opened the expected four placeholder menu items. No production handlers or data model were attached.
- These tests establish manual visibility and header insertion feasibility on the tested machine, not production hook reliability or inline per-group header placement. Windows build and Windhawk version still need recording.

- A temporary left `Margin` on the inactive Assignments `TabViewItem` (90, 200 and 350 DIPs) created successively wider gaps before that real tab. This is a candidate space-reservation mechanism for an independent inline group control, not proof of control insertion. The largest gap visibly pushed tabs toward the caption controls; overflow, sizing, scrolling, hit testing, drag/reorder and maintaining the group anchor when its member tabs are collapsed must be tested. Clear the temporary Margin and TabStripHeader overrides before detaching UWPSpy.

## Stage 1 experimental build (v0.6.0)

- Two development source files under `src/`, combined into one generated, self-contained `explorer-persistent-tab-history.wh.cpp` by `scripts/build_windhawk.py`. The `enableTabGroups` setting remains default-off. The existing tool process and its history/session/picker implementation are unchanged. The optional UI bridge starts only in real Explorer processes with the flag enabled, and waits for a local Explorer window and loaded WinUI runtime.
- The bridge uses XAML diagnostics to discover native `TabView` instances and marshals refresh/cleanup to the UI-owning thread. It does not overwrite existing header/margin values. A native dropdown includes a disabled preview menu item; an inert `Sample` marker is placed in a reserved gap before the second visible tab, only when the layout is suitable (two to four tabs and sufficient room). No real groups or collapse behavior are implemented yet. Unsupported layouts or unavailable SDK headers should leave the normal UI alone.
- Prototype limitation: a single diagnostics core per real Explorer process is observed. Separate processes can attach independently; additional UI threads, detach/re-attach and coexistence with other diagnostics consumers are not yet proven. Cleanup timeout retains an extra DLL reference rather than risking calls into unloaded code; restarting Explorer may be required for a fresh test.
- Local validation: existing five portable model-test executables passed; source comparison confirms the history/session/picker subsystem is unchanged; both XAML fragments parse as XML. The source split regenerates the identical Stage 1 installable file (byte-for-byte), and the generator rejects stale output and incorrect module markers. No Windows SDK or Windhawk runtime is available here, so this is not a compile-tested Windows build.

### Local Windows verification

1. Undo the UWPSpy Margin and TabStripHeader overrides and close its diagnostics session; if necessary restart Explorer after active file operations have finished. Temporarily disable other Explorer styling mods which attach XAML diagnostics. Save the stable v0.5.3 source before replacing it with the branch build.
2. Compile and run in Windhawk with Enable tab groups off. Test Ctrl+Shift+T/Y and ordinary tab navigation. No Groups preview should appear.
3. Open a wide Explorer window with two or three tabs. Enable tab groups, save settings and allow a few seconds. Expect the Groups button and a menu with a disabled preview item. Expect the Sample chip in the gap before the second tab only if the layout is eligible. Share a screenshot and Windhawk error/log output on failure.
4. Resize the window, add/close tabs, switch tabs and open a second Explorer window. Ensure no extra navigation tab, overlapping controls, duplicate buttons or loss of existing behavior. Toggle the flag off and save. Group controls and added margins should disappear without closing or reopening tabs. Toggle on again to test reattachment.
5. Only proceed to actual group operations after native attachment, lifecycle, clean disable and restoration regression checks pass. Do not merge this experimental branch yet.

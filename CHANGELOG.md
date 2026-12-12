# Changelog

## 0.4.5 (development)

- Apply saved Windhawk settings to the live tool process using its existing tracking loop as a fallback for missed settings callbacks.
- Refresh settings before shortcut or picker actions; explicit Restore all remains independent of the shortcut mode.
- Avoid repeated deduplication or disk writes when settings are unchanged.

## 0.4.4 (development)

- Add **Allow duplicate tabs** setting. Off preserves unique-location behavior; on restores each closed tab independently, including duplicate locations.
- When disabling duplicate mode, retain the newest occurrence of each location and persist the deduplicated history.

## 0.4.3 (development)

- Store one history entry per unique folder location, keeping the latest closure. Normalize case, slashes and non-root trailing separators for comparisons.
- Deduplicate existing history at startup and skip restoring locations already open in the invoking Explorer window.
- Suppress closed-history recording for temporary This PC placeholders created during restoration.

## 0.4.2 (development)

- Reduce flyout width from 480 to 440 logical pixels and row height from 54 to 48; fit the height to one through six entries and shrink after deletion.
- Record This PC as a stable Shell location and attempt native Shell restoration, with the same verified-location rule as filesystem tabs.
- Display and search This PC by name without changing the history file format.
- Correct singular history count wording.

## 0.4.1 (development)

- Use actual list item rectangles and stable history IDs for pointer hit testing.
- Do not change selection or scroll position when clicking a row's remove button.
- Cancel clicks if their target entry changes before mouse-up.
- Refresh the stored-count footer immediately after changes.

## 0.4.0 (development)

- Replace the traditional picker with a compact, borderless, rounded light/dark flyout and folder name/path rows.
- Restore individual tabs with one click or Enter, remove entries with the row X or Delete, and clear the entire history with confirmation.
- Restore all button dismisses the flyout first and restores the entire saved history, independent of shortcut mode.
- Show stored count and configured limit; keep search, keyboard navigation and click-outside dismissal.
- Roll back history deletions if a persistent file update fails; preserve existing JSON format.

Standalone C++ deletion, rollback and folder-name tests passed. Windows visual and runtime validation pending.

## 0.3.1 (development)

- Dismiss the history picker when its top-level window loses activation, without changing child-control interactions.

## 0.3.0 (development)

- Add **Restore all closed tabs** setting, disabled by default. Ctrl+Shift+T restores one tab when disabled, or restores the saved batch oldest-first when enabled.
- Add Ctrl+Shift+Y recently closed tabs picker with search, scrollable full paths, and individual restoration independent of the bulk setting.
- Capture the target Explorer window at shortcut time and prevent overlapping bulk requests.
- Preserve failed and not-yet-restored history entries if a batch cannot continue.

Standalone C++ restore-order and failure-handling tests passed. Native Windows picker and Windhawk compilation require user validation.

## 0.2.0 (development)

- Save and load closed-tab history in a local JSON file with atomic replacement.
- Preserve history when the last Explorer window closes.
- Configurable history size, default 100.
- Retain entries if navigation cannot be confirmed.
- Track the new tab by its HWND and target Explorer window rather than a global index.
- Continue slower background scans so final-window closure can be detected.
- Preserve unreadable history files and do not log folder paths.

JSON serialization was tested in a standalone C++ harness. Windows compile/runtime testing is pending.

## 0.1.0 (development baseline)

- Imported the upstream MIT-licensed v1.0.0 implementation with attribution.
- Assigned independent mod metadata; behavior is unchanged.
- Added project documentation and test checklist.

Persistent closed-tab storage is not implemented in this baseline.

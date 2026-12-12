# Changelog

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

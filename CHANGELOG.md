# Changelog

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

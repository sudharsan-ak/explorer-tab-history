# Development plan

## Goal

Recover closed File Explorer tabs with Ctrl+Shift+T even after all Explorer windows close or Windows restarts. Keep history local.

## Pull requests

1. Independent baseline: import the existing implementation with license and credit; test on Windows 11 24H2 x64.
2. Persistent history (v0.2.0, awaiting Windows tests): local storage in %LOCALAPPDATA%\ExplorerTabHistory\history.json, load/save, atomic replacement, default 100 entries, no reset when all windows close, preserve failed restore entries. Ensure history survives reboot.
3. Reliability: improve rapid closure tracking and distinguish deliberate closure from forced shutdown; further validate multi-window restore targeting, unavailable folders, virtual Shell locations, thread lifecycle and polling overhead.
4. Recently closed tabs UI: Ctrl+Shift+Y, search, restore selected entry, remove entries and confirm clear history; respect system theme.
5. Settings: configurable shortcuts and history behavior, folder exclusions and compatibility improvements.
6. Optional open-tab session recovery, separate from closed-tab history and disabled by default.

## Guardrails

- Preserve existing useful behavior until a change has been tested.
- Do not run the original and forked mod together.
- Never record a folder navigation as a tab closure.
- Do not discard a history entry on failed restoration.
- Avoid excessive polling and unnecessary new Explorer hooks.
- No telemetry; history remains on the device.
- Keep main stable; each feature has a PR and Windows testing before merge.
- Exact ordering of very rapid or simultaneous closures may require improved tracking. Do not claim support until verified.

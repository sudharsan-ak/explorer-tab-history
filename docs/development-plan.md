# Development plan

## Goal

Recover closed File Explorer tabs with Ctrl+Shift+T even after all Explorer windows close or Windows restarts. Keep history local.

## Pull requests

1. Independent baseline: import the existing implementation with license and credit; test on Windows 11 24H2 x64.
2. Persistent history (v0.2.0, validated and merged): local storage in %LOCALAPPDATA%\ExplorerTabHistory\history.json, load/save, atomic replacement, default 100 entries, no reset when all windows close, preserve failed restore entries. Ensure history survives reboot.
3. Restore mode and history picker (v0.3.0, awaiting Windows tests): single/all setting; Ctrl+Shift+Y searchable native picker and selected restoration. No native toolbar modification yet.
4. Reliability and picker polish: improve rapid closure tracking, distinguish deliberate closure from forced shutdown; further validate multi-window targeting, unavailable folders, virtual Shell locations, thread lifecycle and polling overhead. Add remove entries, confirm clear history, theme polish and consider a visible Explorer button after the picker is validated.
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

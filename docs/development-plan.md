# Development plan

## Goal

Recover closed File Explorer tabs with Ctrl+Shift+T even after all Explorer windows close or Windows restarts. Keep history local.

## Pull requests

1. Independent baseline: import the existing implementation with license and credit; test on Windows 11 24H2 x64.
2. Persistent history (v0.2.0, validated and merged): local storage in %LOCALAPPDATA%\ExplorerTabHistory\history.json, load/save, atomic replacement, default 100 entries, no reset when all windows close, preserve failed restore entries. Ensure history survives reboot.
3. Restore mode and history picker (v0.3.1, validated and merged): single/all setting; Ctrl+Shift+Y searchable native picker and selected restoration. No native toolbar modification yet.
4. Modern flyout (v0.4.0): compact light/dark layout, folder names and paths, single-click restoration, per-entry removal, confirmed clear, and restore-all action. Preserve history format.
5. Visible Explorer history button: research and implement separately after the flyout is validated, with compatibility checks and keyboard fallback.
6. Optional open-tab session recovery, separate from closed-tab history and disabled by default.
7. Further reliability and customization: rapid closure tracking, distinguish deliberate closure from forced shutdown, multi-window and virtual folders, shortcut and privacy options.


## Guardrails

- Preserve existing useful behavior until a change has been tested.
- Do not run the original and forked mod together.
- Never record a folder navigation as a tab closure.
- Do not discard a history entry on failed restoration.
- Avoid excessive polling and unnecessary new Explorer hooks.
- No telemetry; history remains on the device.
- Keep main stable; each feature has a PR and Windows testing before merge.
- Exact ordering of very rapid or simultaneous closures may require improved tracking. Do not claim support until verified.

## Open-session recovery design

Persist a distinct `session.json` containing last known open tabs, updated when tabs open, close or navigate. Keep it separate from `history.json` (closed-tab undo history). Preserve the last valid snapshot during a crash or shutdown, distinguish clean closure from interrupted sessions where possible, and avoid duplicate or unintended automatic reopens. Clear history must not clear the live session. Session restoration remains a separate PR.

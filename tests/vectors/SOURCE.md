# Shared test vectors

The test data every StrmQt app must compute identically: the StrmQt host (EmbyQt),
StrmLight Android, and StrmLight-PC (and its browser build).

This repo is the source of truth. Change a vector here, bump `VERSION` if the
protocol meaning changes, then update each app's copy (or submodule) and its tests.

Seeded 2026-12-10. All files were byte-identical in the host and Android at seeding.

| File | Seeded from |
|------|-------------|
| `sync/delay-moves.json` | EmbyQt `cea3716` `tests/mocks/sync/`; StrmLight `58811a9d` `app/src/test/resources/` |
| `calibration/chirps.json` | EmbyQt `cea3716` `tests/mocks/calibration/`; StrmLight `58811a9d` |
| `audio/packets.json`, `pass-bursts.json`, `surround-frames.json`, `flac-*.json` | EmbyQt `cea3716` `tests/mocks/audio/`; StrmLight `58811a9d` `audio/` |
| `audio/flac-extra.json` | StrmLight `58811a9d` only (not in the host) |
| `sync/video-report.json` | Written here 2026-12-10 for per-device bitrate step 1 (report v3, `spec/sync-report.md`); no app had it. Addresses are documentation ranges (RFC 5737/3849). |
| `settings/picture.json` | Written here 2026-12-11 for per-device bitrate phase 2 (`spec/strmlight-settings.md`); no app had it. Expected values computed by the rule with a throwaway script and checked by hand. |
| `sync/av-sync.json` | Written here 2026-12-12 for sync v4 (host as sync authority, `spec/sync-authority.md`); no app had it. Expected values computed by the rules with a throwaway script (x.x5 rounding edges avoided) and checked by hand. 2026-12-12 (final review M5): `resync` made self-consistent, `delayNowMs` now equals `groupMove`'s D at `hostNowNs` by DelayMove's arithmetic (mid-rise 216.4948 -> fromMs 216; falling 381.9608 -> 382; the half-up case's `hostNowNs` moved to 1006870833334, where D is 212.5 to 1e-7 ms); the top `about` says re-stamping applies only when the group's move is older than the solo move. |

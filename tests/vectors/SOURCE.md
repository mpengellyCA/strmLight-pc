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

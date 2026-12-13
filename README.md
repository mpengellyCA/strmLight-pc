# StrmLight for PC

**Watch [StrmQt](https://github.com/mpengellyCA/strmQt-linux) on another Linux computer, streamed from StrmQt's streaming host.**

StrmQt is a native Emby client for Linux. Its *streaming host* runs it on a computer with no screen of its own, for other screens to watch. StrmLight is the watching side. It finds that computer on your network by itself, pairs with one four-digit code, and streams StrmQt full screen. It plays in step with every other StrmLight watching the same StrmQt.

StrmLight for PC is a fork of [Moonlight Qt](https://github.com/moonlight-stream/moonlight-qt) 6.2, made for StrmQt, and the desktop sibling of [StrmLight for Android](https://github.com/mpengellyCA/strmLight-android). It is not affiliated with the Moonlight project.

## Install

Download the package for your system from Releases:

| System | File |
| --- | --- |
| Ubuntu 26.04 | `strmlight_<version>-1_ubuntu26.04_amd64.deb` |
| Ubuntu 24.04 | `strmlight_<version>-1_ubuntu24.04_amd64.deb` |
| Debian 13 | `strmlight_<version>-1_debian13_amd64.deb` |
| Debian 12 | `strmlight_<version>-1_debian12_amd64.deb` |
| Fedora 44 | `strmlight-<version>-1.fc44.x86_64.rpm` |
| Fedora 43 | `strmlight-<version>-1.fc43.x86_64.rpm` |
| Arch Linux | `strmlight-<version>-1-x86_64.pkg.tar.zst` |
| Any (Flatpak) | `StrmLight-<version>.flatpak` |
| Any (AppImage) | `StrmLight-<version>-x86_64.AppImage` |

It installs beside Moonlight and keeps its own settings and pairing.

## Set up

You need StrmQt 0.9.1 or newer on the host computer, with its streaming host set up once: StrmQt › Settings › StrmLight › **Streaming host**.

1. Open StrmLight. It looks for StrmQt on your network and shows a four-digit code. If it finds more than one StrmQt, it asks which, by name.
2. Type the code into StrmQt, under Settings › StrmLight › **Pair a StrmLight**, or on StrmQt's phone remote under **Pair a StrmLight**.
3. That one code pairs both the picture and the remote. StrmLight says *Connected* and starts the stream.

StrmLight streams from one StrmQt at a time; pairing with another makes it forget the one before. Several screens can pair with the same StrmQt.

## What it does

- **Finds StrmQt by itself** with a UDP broadcast to port 8338, answered only on the local network.
- **One code pairs everything.** The code is also the Sunshine PIN: StrmQt arms its remote with it and enters it into its own Sunshine.
- **Streams only StrmQt's own Sunshine.** StrmQt vouches for its Sunshine's certificate over the pinned Web Remote. A plain Sunshine, or another one on the same machine, is refused.
- **StrmQt sets the picture and sound.** Resolution, frame rate, bitrate, codec and sound are chosen in StrmQt (Settings › StrmLight › Picture and sound). Those rows in StrmLight's Settings are greyed out and say so.
- **Plays in step with the other screens.** Every StrmLight watching one StrmQt follows its clock and plays each sound and picture at the same moment. A screen that joins shows *Syncing with other devices…* and comes in without disturbing the others. Needs StrmQt 0.9.2 or newer.
- **Connects on launch and reconnects** after a dropped stream, and can start with your desktop session.
- **Follows StrmQt to a new port or address.**
- **Your keyboard, mouse and gamepad work in the stream.** The media keys (play/pause, stop, next, previous) go straight to StrmQt through its remote.
- **Looks like StrmQt**: the same warm black, amber accent and type.

The details, including the protocol and what has and has not been tested, are in [docs/strmqt-fork.md](docs/strmqt-fork.md).

## Building

Needs Qt 6 (Quick, QuickControls2, Svg, Network), SDL2, FFmpeg, Opus, OpenSSL, libva, libdrm, Wayland, EGL and PipeWire development packages.

```
git submodule update --init --recursive
mkdir -p build/dev && cd build/dev
qmake6 ../../moonlight-qt.pro CONFIG+=debug
make -j$(nproc)
./app/strmlight
```

Unit tests:

```
mkdir -p build/tests && cd build/tests
qmake6 ../../tests/tests.pro && make -j$(nproc) && make check
```

## Releases

A release is a push to `main` that names a new version. `.github/workflows/release.yml` runs on every push. When `app/version.txt` names a version with no `v<version>` tag, it runs the tests, builds every package, and only then creates the tag and publishes the files, with the notes in `docs/releases/<version>.md`.

## Licence and credits

GPL-3.0, as Moonlight Qt is; see [LICENSE](LICENSE) and [NOTICE](NOTICE), which lists what StrmLight changed and the fonts and artwork it bundles.

StrmLight for PC is built on Moonlight Qt by [Cameron Gutman](https://github.com/cgutman) and its contributors. If you want to stream games rather than StrmQt, use [Moonlight](https://moonlight-stream.org).

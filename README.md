# StrmLight for PC

**Watch [StrmQt](https://github.com/mpengellyCA/strmQt-linux) on another Linux computer, streamed from StrmQt's streaming host, and drive it with your keyboard and mouse as a remote.**

StrmQt is a native Emby client for Linux. Its *streaming host* runs it on a computer with no screen of its own, for other screens to watch. StrmLight is the watching side. It finds that computer on your network by itself, pairs with one four-digit code, and streams StrmQt full screen. It plays in step with every other StrmLight watching the same StrmQt, so a desktop and the TVs in other rooms sound as one.

StrmLight for PC is a fork of [Moonlight Qt](https://github.com/moonlight-stream/moonlight-qt) 6.2, made for StrmQt. It is the desktop sibling of [StrmLight for Android](https://github.com/mpengellyCA/strmLight-android), the Fire TV and Android TV client, and carries the same changes. It is not affiliated with the Moonlight project.

## Status

A pre-1.0 release candidate (0.9.4), built in lock step with StrmLight for Android: a change to how the screens play together lands in both, and the two are tested against the same StrmQt host and the same [protocol test data](https://github.com/mpengellyCA/strmqt-protocol). Version 1.0 comes for both once synchronized sound is right everywhere.

There are no packages yet: build it from source (below). It runs on Linux; the synchronized sound needs PipeWire.

## Set up

You need StrmQt 0.9.1 or newer on the host computer, with its streaming host set up once: StrmQt › Settings › StrmLight › **Streaming host**.

1. Open StrmLight. It looks for StrmQt on your network and shows a four-digit code. If it finds more than one StrmQt, it asks which, by name.
2. Type the code into StrmQt, under Settings › StrmLight › **Pair a StrmLight**, or on StrmQt's phone remote under **Pair a StrmLight**. Nothing is typed on the PC.
3. That one code pairs both the picture and the remote. StrmLight says *Connected* and starts the stream.

StrmLight streams from one StrmQt at a time; pairing with another makes it forget the one before. Several screens can pair with the same StrmQt. From then on, opening StrmLight goes straight to StrmQt.

## What it does

- **Finds StrmQt by itself** with a UDP broadcast to port 8338, answered only on the local network, and lets you pick by name when there is more than one.
- **One code pairs everything.** The code is also the Sunshine PIN: StrmQt arms its remote with it and enters it into its own Sunshine.
- **Streams only StrmQt's own Sunshine.** StrmQt vouches for its Sunshine's certificate over its pinned Web Remote. A plain Sunshine, or another one on the same machine, is refused.
- **StrmQt sets the picture and sound.** Resolution, frame rate, bitrate, codec and sound are chosen in StrmQt (Settings › StrmLight › Picture and sound). Those rows in StrmLight's Settings are greyed out and say so.
- **Plays in step with the other screens.** Every StrmLight watching one StrmQt follows its clock and plays the host's own sound, and the picture with it, at the same moment, with no echo between rooms. A screen that joins shows *Syncing with other devices…* and glides in without disturbing the others. Needs StrmQt 0.9.2 or newer.
- **Calibrates with the others.** From the Sync page of StrmQt's phone remote, the phone's microphone listens to each screen's chirps and StrmQt sets each one's sound offset, so a PC on a USB soundbar and a TV on Bluetooth land together. The offset is kept per output (HDMI, speaker, Bluetooth, other).
- **Instant in the menus, synced in playback.** With a StrmQt that runs both modes, menus and their sounds play as soon as they can on every screen, and a film or song plays on the shared delay. Each screen switches at the moment the host marks, and goes back onto the shared delay at once or glides onto it, as the host says.
- **Your keyboard and mouse are StrmQt's remote** (below). Your gamepad works in the stream as it does in Moonlight.
- **Connects on launch and reconnects** after a dropped stream, and can start with your desktop session.
- **Follows StrmQt to a new port or address**: it searches once and follows the StrmQt that announces the certificate it paired with.
- **Looks like StrmQt**: the same warm black, amber accent and type.

## Keyboard and mouse

While StrmLight streams a StrmQt whose remote it paired, your keyboard and mouse drive StrmQt directly, through its Web Remote, as a TV remote would. Nothing goes through the stream as key presses.

| Key | In StrmQt |
| --- | --- |
| Arrow keys | Move (held: repeat, faster the longer it is held) |
| Enter, Space | Select (in the player: play/pause) |
| Escape, Backspace | Back |
| Page Up, Page Down | Page up, page down |
| M | StrmQt's menu |
| Menu key | Context menu |
| K, Play/Pause | Play/pause |
| J, L | Seek back, forward (held: repeats, at most four a second) |
| Previous, Next, Stop | Previous, next, stop |

| Mouse | In StrmQt |
| --- | --- |
| Move | Like a thumbstick: moves the focus a step at a time in the direction you move it |
| Left button | A: select |
| Right button, Back button | B: back |
| Middle button | Menu |
| Wheel | Up and down (and left and right on a tilting wheel) |

To type into StrmQt, or for a host that reads them, **Ctrl+Alt+Shift+M** hands the keyboard and mouse to Sunshine instead; the same keys hand them back.

Moonlight's own shortcuts work as in Moonlight Qt, all with **Ctrl+Alt+Shift**:

| Ctrl+Alt+Shift + | Does |
| --- | --- |
| Q | End the stream |
| E | End the stream and quit StrmLight |
| X | Full screen on or off |
| Z | Release the mouse and keyboard to your desktop (again to take them back) |
| M | Keyboard and mouse: StrmQt's remote or Sunshine (on another host: Moonlight's mouse mode) |
| K | Capture system keys (Alt+Tab and others) on or off |
| S | Performance overlay on or off |
| C | Show the cursor (in desktop mouse mode) |
| D | Minimize |
| L | Keep the pointer in the window on or off |
| V | Type the clipboard's text |

## Building

Needs Qt 6 (Quick, QuickControls2, Svg, Network), SDL2 and SDL2_ttf, FFmpeg, Opus, OpenSSL, libva, libdrm, Wayland and EGL, and PipeWire 0.3.50 or newer for the synchronized sound.

- **Arch:** `qt6-base qt6-declarative qt6-svg qt6-wayland sdl2 sdl2_ttf ffmpeg opus openssl libva libdrm wayland pipewire`
- **Debian/Ubuntu:** `qt6-base-dev qt6-declarative-dev libqt6svg6-dev qt6-wayland qml6-module-qtquick-controls qml6-module-qtquick-templates qml6-module-qtquick-layouts qml6-module-qtqml-workerscript qml6-module-qtquick-window qml6-module-qtquick libegl1-mesa-dev libgl1-mesa-dev libopus-dev libsdl2-dev libsdl2-ttf-dev libssl-dev libavcodec-dev libavformat-dev libswscale-dev libva-dev libxkbcommon-dev wayland-protocols libdrm-dev libpipewire-0.3-dev`
- **Fedora** (RPM Fusion for FFmpeg): `qt6-qtsvg-devel qt6-qtdeclarative-devel openssl-devel SDL2-devel SDL2_ttf-devel ffmpeg-devel libva-devel opus-devel libdrm-devel pipewire-devel`

```
git clone --recursive https://github.com/mpengellyCA/strmLight-pc.git
cd strmLight-pc
mkdir -p build/release && cd build/release
qmake6 ../../moonlight-qt.pro
make -j$(nproc)
./app/strmlight
```

For a debug build, which logs what the synchronized sound does (joins, glides, mode switches):

```
mkdir -p build/debug && cd build/debug
qmake6 ../../moonlight-qt.pro CONFIG+=debug
make -j$(nproc)
QT_LOGGING_RULES="*.debug=false;default.debug=true" ./app/strmlight 2>&1 | tee ~/strmlight.log
```

Unit tests:

```
mkdir -p build/tests && cd build/tests
qmake6 ../../tests/tests.pro && make -j$(nproc) && ./strmlight-tests
```

`scripts/ci-local.sh tests ubsan integration app` runs the whole local CI: the unit tests, the same under UBSan, integration tests against a private PipeWire, and the app build.

## Licence and credits

GPL-3.0, as Moonlight Qt is; see [LICENSE](LICENSE) and [NOTICE](NOTICE), which lists what StrmLight changed and the fonts and artwork it bundles.

StrmLight for PC is built on Moonlight Qt by [Cameron Gutman](https://github.com/cgutman) and its contributors, and on [moonlight-common-c](https://github.com/moonlight-stream/moonlight-common-c) (StrmLight uses [a fork](https://github.com/mpengellyCA/moonlight-common-c) that exposes each audio sample's timing). If you want to stream games rather than StrmQt, use [Moonlight](https://moonlight-stream.org).

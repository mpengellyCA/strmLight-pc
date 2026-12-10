# StrmQt ⇄ StrmLight browser client: interface spec

Status: draft, 2026-12-09. **For the StrmQt session to build.** Nothing here is built in StrmLight-PC, nor in EmbyQt yet.
The design is in [plans/2026-12-09-cross-platform-and-browser-design.md](plans/2026-12-09-cross-platform-and-browser-design.md). It is decision D1, "C: split bridge".
Everything here is based on EmbyQt branch `synced-audio` (bc79fef).

## 1. What StrmQt does

1. **Fetches** a pinned version of the StrmLight browser bundle and **caches** it on disk (§2).
2. **Serves** the bundle under `/strmlight/` on the host's remote port, 8338, beside the Web Remote, with the headers in §3.
3. Shows the browser URL as text and a QR code on its own screen and in the Web Remote.
4. **Pairs** browser clients with the existing StrmLight code flow (§4).
5. **Bridges** each browser client to a Sunshine session it runs itself, through moonlight-common-c linked into StrmQt. It sends ready video access units, host audio and timing over one WebSocket, and takes input, clock pings, sync reports and stats back (§5).

## 2. Fetching and caching the bundle

- **Release asset:** `strmlight-web-<version>.zip`, attached to a StrmLight-PC GitHub release, with:
  - `strmlight-web-<version>.zip.sha256`
  - `strmlight-web-<version>.zip.minisig`: an Ed25519 signature made with minisign. The public key is compiled into StrmQt.
- **Pinned version:** each StrmQt release pins one version plus its SHA-256, in a source file next to the remote. StrmQt never fetches "latest", so a StrmQt and its browser client always speak the same protocol.
- **Fetch:**
  - **When:** at start-up, and when Settings asks for it, if the cached version doesn't match the pin.
  - **Check:** the SHA-256 against the pin and the signature against the key, before anything is unpacked.
  - **Retries:** a failed fetch is retried with backoff, and never blocks the rest of StrmQt.
- **Offline use:** a packager can also ship the zip beside StrmQt. A bundled copy that matches the pin is used without a fetch.
- **Cache:** `<AppDataLocation>/strmlight-web/<version>/`, unpacked.
  - Old versions are removed once the new one has been checked.
  - Files are served from disk, not from qrc, to keep the StrmQt binary small.
- **Contents:**
  - `index.html`
  - `strmlight.js`, `strmlight.wasm` (plus `.br` and `.gz` precompressed copies)
  - `qtloader.js`, `worklet.js`, fonts, icons
  - `manifest.json`, listing each file with its size and SHA-256

## 3. Serving

- **Path:** `https://<host>:8338/strmlight/`
  - `/strmlight/` → `index.html`
  - `/strmlight/<file>` → files from the manifest only. No directory walking; anything not in the manifest gets a 404.
- **MIME types:**

  | Extension | Content-Type |
  |---|---|
  | `.wasm` | `application/wasm` |
  | `.js` | `text/javascript` |
  | `.html` | `text/html; charset=utf-8` |
  | `.json` | `application/json` |
  | `.woff2` | `font/woff2` |

  Today `mimeTypeForPath` has no `.wasm` entry. Combined with `nosniff`, that would break `WebAssembly.instantiateStreaming`.
- **Headers on every `/strmlight/` response:**
  - `Cross-Origin-Opener-Policy: same-origin`
  - `Cross-Origin-Embedder-Policy: require-corp`
  - `Cross-Origin-Resource-Policy: same-origin`
  - `X-Content-Type-Options: nosniff` (as today)
- **Caching:**
  - `index.html` gets `Cache-Control: no-cache`.
  - Every other file gets `Cache-Control: public, max-age=31536000, immutable`, since its URL carries the version as a query (`?v=<version>`).
- **Compression:** if `Accept-Encoding` includes `br` (or `gzip`) and a `.br` (`.gz`) copy exists, serve it with `Content-Encoding` and `Vary: Accept-Encoding`.
- **Large responses:** the `.wasm` may be around 8 MB compressed.
  - Send it with `Content-Length` from a file, in pieces, without reading it all into memory.
  - Make sure the 20 s request timeout and 60 s idle timeout don't cut off a slow but healthy download.
- **Origin:** the page, the API and the WebSocket must share one origin, because StrmQt sends no CORS headers and should keep it that way.
- **TLS:**
  - **LAN:** the existing self-signed certificate. The browser shows a warning once, and again after each regeneration.
  - **Tailscale:** if StrmQt serves a MagicDNS name with a Tailscale certificate, the same paths apply on that origin.
  - Tokens are per device, not per origin, so one paired browser works on both. Local storage is per origin, though, so the browser pairs once on each origin.

## 4. Pairing browser clients

This is the existing StrmLight flow, unchanged on the wire:

- The browser shows a 4-digit code and polls `POST /api/auth/pin` with:
  - `X-StrmLight: Browser (<platform>)`, for example `Browser (Xbox)`
  - body `{"pin":"NNNN"}`
- Someone arms the code from the Web Remote or Settings (`POST /api/auth/strmlight {"code"}`).
- On success: `200 {token, sunshineFingerprint}`. The browser ignores `sunshineFingerprint`, because the bridge owns the Sunshine session.

New on the StrmQt side:

- **Device kind:** store browser devices with `kind: "strmlight"` and a flag `browser: true`, so the Web Remote's device list can show them and they can be revoked like any StrmLight.
- **Authenticating the WebSocket:**
  - A browser can't set an `Authorization` header on a WebSocket. The client therefore sends the token in its first message (§5.2), and StrmQt closes the socket if that message isn't a valid `hello` within 5 s.
  - The token must **not** go in the URL.
- **Revoking:** a revoked token closes any open bridge socket for that device.

## 5. The bridge WebSocket

**Endpoint:** `wss://<host>:8338/api/strmlight/web/stream`. WebRemoteServer needs WebSocket upgrade support (RFC 6455) if it doesn't have it.

### 5.1 Framing
- **Text frames:** JSON control messages, each with a `"t"` type field.
- **Binary frames:** media, each starting with a 1-byte kind, then a big-endian header.

| Binary kind | Direction | Header after the kind byte | Payload |
|---|---|---|---|
| `0x01` video AU | host → browser | `u64 captureNs` (host `CLOCK_MONOTONIC`, from the frame's RTP timestamp), `u32 frameNumber`, `u8 flags` (bit0 keyframe, bit1 carries a codec-config change) | one Annex-B access unit (H.264/HEVC) or OBU temporal unit (AV1) |
| `0x02` audio block | host → browser | `u64 captureNs` of the first frame, `u32 seq`, `u16 frames` | interleaved PCM in the session format (s16 or f32), or one Opus packet if `audio.format` is `opus` |
| `0x03` time ping | browser → host | `u32 seq`, `u64 t1` (browser clock, ns) | none |
| `0x04` time pong | host → browser | `u32 seq`, `u64 t1` (echoed), `u64 t2` (bridge receive, host ns), `u64 t3` (bridge send, host ns) | none |

`t2` and `t3` are taken in the bridge's socket thread at receive and send, as close to the wire as WebSocket allows. The pair works like TimeService's NTP exchange, with the same clock (`clockId` given in `ready`).

### 5.2 Control messages

**Browser → host**
- `{"t":"hello", "v":1, "token", "channel"?:string, "device":string, "can":{"video":[{"codec":"h264"|"hevc"|"av1","maxWidth","maxHeight","maxFps","hw":bool}], "audio":{"formats":["f32","s16","opus"],"rates":[48000],"channels":2,"chirp":1}, "isolated":bool}}`
  - The first message.
  - `can.video` is what `VideoDecoder.isConfigSupported` accepted.
- `{"t":"sync", …}`: the same body as `POST /api/strmlight/sync` v2. Sent at the same rate; answered with `{"t":"syncAnswer", …}`, with the same body as the HTTP answer. Sending it over the socket saves the browser a second connection; the HTTP endpoint still works too.
- `{"t":"input", "kind":"key"|"pad"|"mouse"|"touch", …}`: forwarded by the bridge to moonlight-common-c (`LiSendKeyboardEvent`, `LiSendMultiControllerEvent`, `LiSendMouseMoveEvent`, …). Field names mirror those functions' arguments.
- `{"t":"stats", "decodeMs", "dropped", "queueMs"}`, about once a second: the browser half of dynamic bitrate (see §6).
- `{"t":"idr"}`: asks for a keyframe after a decoder error. The bridge calls `LiRequestIdrFrame`.

**Host → browser**
- `{"t":"ready", "clockId", "video":{"codec","width","height","fps","bitrateKbps","config":"<base64 codec config>"?}, "audio":{"format","rate","channels","blockFrames"}, "tunables":{…}}`
  - Sent once the Sunshine session is up.
  - Sent again whenever the stream is reconfigured (dynamic bitrate, channel switch). The browser then reconfigures its decoder without leaving Play together.
- `{"t":"control", "move"?, "prev"?, "want"?, "chirps"?}`: the same content as UDP 8340 control packets, at the same moments.
- `{"t":"syncAnswer", …}`: as above.
- `{"t":"bye", "why":"revoked"|"shutdown"|"channelGone"|"sunshine"|"busy"}`, followed by a close.

### 5.3 Behaviour
- **One Sunshine session per browser socket.**
  - Each browser gets its own encode at its own codec and bitrate. This is per-device bitrate for free, and the stream settings come from `/api/strmlight/host`, stepped down to `can.video`.
  - StrmQt pairs its own internal Moonlight client with its Sunshine once, under the name `StrmQt bridge`.
- **Audio** is StrmQt's own host audio, the same capture as UDP 8340, sent over the socket in capture-time order.
  - There are no NACKs: TCP delivers in order.
  - If the socket falls behind by more than `aheadMs`, the bridge drops whole blocks and the browser conceals them, as Android does for lost blocks.
- **Video** is sent as fast as it arrives. If the socket's send buffer goes over about 250 ms, the bridge drops frames up to the next keyframe and asks Sunshine for an IDR.
- **Backpressure and link stats:** loss, RTT from the pings, and send-queue depth feed StrmQt's dynamic-bitrate logic, once that exists.
- **Limits:** at most 4 browser sockets per StrmQt by default (configurable), each holding its own Sunshine session. Excess sockets get `bye: busy`.

## 6. Hooks for features being designed now

- **Channels:** `hello.channel` picks one; empty means the default. `bye: channelGone` ends a socket whose channel was removed. The page URL carries `?channel=<id>`, and the page passes it into `hello`.
- **Dynamic bitrate:**
  - Inputs: the browser's `stats`, plus the bridge's own RTT and queue figures.
  - When StrmQt changes the bitrate, it restarts or reconfigures the encode and sends a fresh `ready`.
  - The sync report's optional `link` object (design §9) carries the same figures for native clients.

## 7. Errors and versions

- **`hello.v`:** 1 for now. StrmQt answers an unknown `v` with `bye: "version"` and keeps the browser bundle pinned, so this only happens with a stale cached page; the page then reloads.
- **HTTP:** 401 for a bad token, as `/api/strmlight/*` does today.

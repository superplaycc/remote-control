# Remote Control (bootstrap)

Native C++ desktop streaming client, WinUI viewer, Rust signaling/control service and static web management UI.

## Current deliverables

- Rust/Axum server with authenticated device registration, online device listing, WebSocket signaling relay, and health endpoint.
- C++20 client using libdatachannel for WebRTC peer negotiation and a secure data channel. STUN is used for direct ICE; TURN can be supplied with environment variables for media relay fallback.
- Web console served by the Rust process (see `web/`).
- DXGI desktop capture, Media Foundation software H.264 encoding/decoding, encrypted RTP video, WinUI BGRA rendering and opt-in keyboard/mouse control.
- The customized WinUI delivery generates and persists a random six-digit local device ID plus an eight-digit numeric per-device remote-access password on first setup. It is masked by default; the adjacent 修改密码 action rotates and saves it, revoking the active session. It automatically registers online and waits. To initiate a session, enter the other device's ID and its displayed password. The password file is ACL-restricted to the current Windows user; it is not logged. See `docs/client-setup.md`.

## Current limitations

The delivery embeds only the signaling WSS address and AGENT_TOKEN, never ADMIN_TOKEN. These registration defaults are separate from the per-device remote-access password. Runtime binaries contain the extractable shared registration token; source archives contain neither live server tokens nor device password files. Use matching new client/server versions on both computers.

The current Windows pipeline uses CPU color conversion and software H.264. Sustained 1440p120 is not verified; hardware encoding and real-network latency tests remain necessary. TURN fallback requires an external TURN deployment; the Rust process provides signaling and management. FEC and adaptive RTP bitrate control are not implemented. Input coordinates currently address the primary monitor, and elevated/UAC secure desktops are not supported.

## Run the Rust service

Install Rust stable, copy `.env.example` to `.env`, and replace both tokens with independent random secrets. In PowerShell:

```powershell
$env:ADMIN_TOKEN = "<long-random-admin-token>"
$env:AGENT_TOKEN = "<different-long-random-agent-token>"
$env:BIND_ADDR = "127.0.0.1:8080"
cargo run -p relay-control
```

Open `http://127.0.0.1:8080`. The web console uses the admin token as a bearer credential for `/api/devices`; `/api/health` is public. Put the service behind TLS before remote access. Device connections use `ws://127.0.0.1:8080/ws?device_id=<id>` and register with the agent token.

## Build the C++ client

Build libdatachannel v0.23.2 from source with media enabled. The pinned NuGet SDK supplies crypto/SCTP dependencies only. See `docs/media-build.md` for verified downloads and reproducible setup. Run with CMake 3.24+ and Visual Studio 2022 x64:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/bootstrap-media-deps.ps1
cmake -S client -B client/build -DCMAKE_CONFIGURATION_TYPES=Release -DBUILD_TESTING=ON
cmake --build client/build --config Release --parallel
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/export-windows-ca.ps1
```

The CMake project copies the newly built media DLL and crypto runtime beside `remote-client.exe`. Downloaded dependencies are not committed.

For WSS, keep the exported `client/build/Release/cacert.pem` beside the engine. It contains public certificates from the current Windows trusted root stores (not private keys); export again after trusted-root updates. A missing target issuer must be resolved through trusted-root/chain configuration, never by disabling verification. `REMOTE_TLS_CA_FILE` can override the engine's default bundle path; missing or invalid CA configuration fails the connection. CMake applies `scripts/patch-libdatachannel-tls.cmake` to preserve certificate and hostname verification with an explicit CA bundle on Windows. Publish WinUI after building and exporting the CA bundle; `scripts/package-delivery.ps1` requires matching published engine, media DLL and CA bundle hashes.

The client bootstraps a peer and encrypted control data channel, gathers ICE candidates, and reports the selected direct/relay path and transport statistics. `REMOTE_TURN_URL`, `REMOTE_TURN_USER`, and `REMOTE_TURN_PASS` configure TURN credentials. For a first signaling test, run one client per peer ID and ensure both IDs are registered; use `remote-client <ws-url> <device-id> <agent-token> <peer-id> [stun-url]`.

WinUI automatically registers in idle mode with an empty peer ID. The host's desktop/input permission switches default on but media/input is gated by successful remote-password challenge/response authentication. The viewer must enter the host's password and enable its input switch, then focus the video surface; Esc disables control. The UI passes `REMOTE_LOCAL_ACCESS_PASSWORD` (this device's password) and `REMOTE_PEER_ACCESS_PASSWORD` (target's password) to the engine. The separate `REMOTE_AGENT_TOKEN` is only for signaling registration and is not a remote-access password. "Stop remote control / offline" terminates the idle registration; it does not automatically reconnect. WinUI defaults to a 1280x720/30 FPS request. Video mode selection also includes 1440p120 as an unverified request target.

Example with two clients (use separate terminals, same signaling registration token, unique device IDs, and different strong local access passwords; do not pass the passwords as CLI arguments):

```powershell
$env:AGENT_TOKEN = "set-the-same-agent-token-as-the-server"
$env:REMOTE_AGENT_TOKEN = "shared-signaling-registration-token"
$env:REMOTE_LOCAL_ACCESS_PASSWORD = "host-a-local-access-password"
Start-Process -FilePath .\remote-client.exe -ArgumentList 'ws://127.0.0.1:8080/ws host-a ""' -NoNewWindow

# In another terminal / on the second computer:
$env:REMOTE_AGENT_TOKEN = "shared-signaling-registration-token"
$env:REMOTE_LOCAL_ACCESS_PASSWORD = "host-b-local-access-password"
$env:REMOTE_PEER_ACCESS_PASSWORD = "host-a-local-access-password"
.\remote-client.exe ws://127.0.0.1:8080/ws host-b host-a
```

## Protocol outline

The idle client registers as `{type: "register", device_id, token, name}` with an empty peer ID. Signaling messages (`offer`, `answer`, `candidate`) include `to`; the server injects `from` and forwards only to an online peer. Media travels through WebRTC ICE, directly when possible and via configured TURN when necessary. A distinct HMAC challenge-response proves the local access password before session negotiation; the shared registration token and six-digit ID do not authorize remote desktop access.

The included server smoke test checks health, admin authentication, device registration, and signaling relay:

```powershell
$env:REMOTE_TEST_URL = "http://127.0.0.1:8080"
$env:REMOTE_TEST_ADMIN_TOKEN = $env:ADMIN_TOKEN
$env:REMOTE_TEST_AGENT_TOKEN = $env:AGENT_TOKEN
node scripts/smoke-test.mjs
```

## Production acceptance targets

Measure glass-to-glass latency, p95 jitter, frame drops, bitrate, direct-vs-relay selection, and reconnect time at 2560x1440/120 Hz. Treat 120 Hz as a negotiated capability: report the actual encoder, decoder, and display refresh rate instead of promising it on unsupported hardware or networks.

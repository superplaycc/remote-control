# Media integration validation — 2026-11-25

Implemented: DXGI desktop duplication, CPU BGRA/NV12 conversion, Media Foundation software H.264 encoding and decoding, H.264 RTP packetization/depacketization over WebRTC SRTP, RTCP reporting/NACK response, control-channel keyframe requests, bounded decode queue, latest-frame BGRA IPC and WinUI rendering. Input travels over the encrypted control data channel and is accepted only when the host enables input.

Verified on this Windows machine:

- Release C++ build and WinUI publish succeeded.
- CTest media-roundtrip and input-controller: 2/2 passed. The input test covers 15 checks with a substituted SendInput; it does not inject real keyboard/mouse events.
- Dual-engine local 640x360/30 FPS request: 54 decoded BGRA frames, direct ICE on both peers, both processes exited 0; test wall time 3.92 seconds including startup/shutdown.
- Dual-engine local 1280x720/30 FPS request: 54 decoded BGRA frames, direct ICE on both peers, both processes exited 0; test wall time 3.90 seconds including startup/shutdown.
- Published WinUI launched from both publish and repository working directories, created a window, remained running, and closed normally with exit 0. Fixed missing App.xbf, MainWindow.xbf and application PRI in publish output.

These short integration tests prove local capture-to-RTP-to-decode-to-BGRA delivery. They do not measure sustained frame rate or glass-to-glass latency. Named-pipe EOF recorded during deliberate test disconnect is expected. Full visual playback inside WinUI, real keyboard/mouse end-to-end actions, WAN NAT traversal, TURN fallback, reconnect under packet loss, 1440p120 throughput and hardware codecs remain unverified.

Current limitations: software encoder/CPU conversion; no FEC, adaptive media bitrate or packet loss/jitter telemetry; control throughput excludes RTP media; input maps to the primary monitor; no secure-desktop/elevated input support. A display-mode change can require reconnecting the capture session.

# WinUI 3 client shell

This native Windows UI runs the C++ WebRTC engine as a child process, supports multiple STUN/TURN endpoints, and renders live ICE/RTT/byte telemetry emitted as one JSON object per stdout line. The customized delivery embeds the signaling address/token and generates a persistent six-digit ID plus a random eight-digit numeric remote-access password. The adjacent 修改密码 button rotates and saves it, ending the active session. The password is shown masked, can be revealed/copied, and its file ACL is restricted to the current Windows user. The client auto-registers in idle mode; the target ID plus that target's password are required to initiate a session. See `docs/client-setup.md`.

Build the engine first with CMake/MSVC. The project copies `client/build/Release/remote-client.exe` into `engine/` in the WinUI output when that build artifact exists.

```powershell
dotnet restore winui/RemoteControl.WinUI.csproj
dotnet publish winui/RemoteControl.WinUI.csproj -c Release -r win-x64 -p:WindowsAppSDKSelfContained=true -o dist/winui
```

Keep the entire publish directory together, including `engine/remote-client.exe` and its DLLs. The C++ engine captures DXGI frames, encodes/decodes software H.264, and transports RTP video over WebRTC. WinUI reads decoded BGRA frames through a per-session named pipe and renders them with WriteableBitmap.

The engine starts online waiting with empty `peer_id`. Sharing/input permission switches default on at the host, but the engine starts media and input only after verifying the separate remote-access password through challenge-response. The viewer must supply the host's password and enable its input switch; Esc disables input. The signaling `AGENT_TOKEN` only registers with the server and is not a remote-control password. “Stop remote control / offline” stops the engine and remains offline until explicitly brought online again. Default sharing mode is 720p30; 1440p120 is a request target without a throughput guarantee. The Rust service is signaling/management; TURN media relay is external.

Run `scripts/test-media-session.ps1` after building both server and engine to verify a local direct-ICE capture/RTP/decode/BGRA roundtrip. See `docs/media-build.md` for dependency setup.

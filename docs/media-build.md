# Windows media dependencies

Run from the repository root in Windows PowerShell 5.1 or PowerShell 7:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/bootstrap-media-deps.ps1
cmake -S client -B client/build -DCMAKE_CONFIGURATION_TYPES=Release -DBUILD_TESTING=ON
cmake --build client/build --config Release --parallel 8
ctest --test-dir client/build -C Release --output-on-failure
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/export-windows-ca.ps1
```

Install Visual Studio 2022 C++ desktop build tools, a Windows SDK, CMake 3.24+, and the Windows-provided curl.exe and tar.exe. Use the x64 developer shell if CMake is not on PATH. The WinUI project additionally needs its .NET/Windows App SDK toolchain.

The bootstrap verifies every downloaded archive with SHA256 before extraction. Existing complete dependency directories are reused. `-VerifyOnly` performs no download or extraction; it verifies cached archives and required extracted files. Hash verification authenticates the cached archives, not every file of an already extracted or locally edited source tree. Nonempty incomplete directories cause a concrete error instead of being overwritten. Extraction staging directories remain available for inspection.

Pinned dependency inventory:

| Dependency | Version/commit | Role |
|---|---|---|
| libdatachannel | v0.23.2 | Build WebRTC RTP/SRTP/media helpers from source |
| libjuice | b509b6c1f90e4a1d4753e6bde62ffbeb4d10c6bb | Build ICE transport from source |
| libsrtp | ee1a77c9f9dc02c42bda9901038c500c5efe4cfa | Build SRTP transport from source |
| libdatachannel NuGet SDK | 0.22.6 | OpenSSL runtime/import libraries, usrsctp and dependency headers only |

Do not ship the SDK's prebuilt `datachannel.dll` as the media engine: its RTP helper exports are missing. CMake must build the v0.23.2 source with `NO_MEDIA=OFF`. Keep the generated engine runtime DLLs beside `remote-client.exe`; the WinUI publish copies that engine directory.

## Windows WSS certificate verification

CMake includes `scripts/patch-libdatachannel-tls.cmake` before building libdatachannel. The idempotent patch preserves upstream certificate/hostname verification when an explicit CA PEM file is configured, instead of v0.23.2's unconditional Windows verification downgrade. An unrecognized upstream source layout fails configuration rather than silently skipping the patch. Ship the rebuilt DLL, not the SDK's DLL.

`scripts/export-windows-ca.ps1` exports only public, currently valid root certificates from the Windows CurrentUser/LocalMachine Root stores and excludes certificates present in the Disallowed stores. It writes `client/build/Release/cacert.pem` by default; use `-OutputPath` for a different location. No private keys are exported. The bundle reflects the exporting machine's current trust stores, not every possible public issuer. Ensure the target server's chain reaches an intended trusted root, then re-export after trusted-root updates; do not disable TLS verification to accommodate an incomplete bundle.

The C++ client requires a CA bundle for `wss://`, defaults to `cacert.pem` beside `remote-client.exe`, and accepts `REMOTE_TLS_CA_FILE` as an explicit override. It keeps TLS verification enabled and fails if the CA file is missing or the certificate/hostname cannot be verified. WinUI sets the override to its `engine/cacert.pem`. Publish WinUI only after the C++ build and CA export. `scripts/package-delivery.ps1` requires that CA file and compares SHA256 of `remote-client.exe`, `datachannel.dll`, and `cacert.pem` against the current build before creating delivery archives. The source archive includes the patch and CA export script, but excludes build/private deployment material.

The reproducible downloads and expected hashes are recorded in `scripts/bootstrap-media-deps.ps1`. An alternate cache directory can be supplied through `-BuildDirectory`; set `REMOTE_LIBDATACHANNEL_ROOT` and `REMOTE_LIBDATACHANNEL_SOURCE` to its matching extracted paths when configuring CMake.

The media smoke test captures the current Windows desktop and requires an interactive desktop session. End-to-end testing is available after building both the Rust server and C++ engine:

```powershell
cargo build --release -p relay-control
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/test-media-session.ps1
```

The Media Foundation H.264 encoder now prefers a hardware MFT and falls back to software in `auto` mode. `software` forces software; strict `hardware` fails explicitly if no compatible hardware encoder is available. The WinUI default is 1920×1080/30 FPS at 8 Mbps. Requested 2560×1440/120 FPS remains a configuration target, not a sustained-throughput guarantee; input end-to-end behavior and real-network latency need separate measurement. See [hardware encoding](hardware-encoding.md) and the root README for current defaults.

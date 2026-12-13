# OpenCode Unlimited (Reconstructed Project)

Reconstructed Win32 C++20 project matching the behavior and architecture of `opencode_unlimited.exe` (analyzed via Ghidra 12.2 / REA).

## Architecture

- **`src/main.cpp`**: Win32 GUI (`OpenCodeUnlimitedWnd`, `580x414`, dark mode via `DWMWA_USE_IMMERSIVE_DARK_MODE`), status bar, `Switch Fresh Address (Ctrl+Alt+H)` button & global hotkey, `Stop/Start Protection` toggle, `Clear Lockout` button, `Auto-Switch when Free Limit hits` checkbox, an `Upstream` field with `Detect` / `Apply & Test`, and a `Consolas` read-only log output.
- **`src/engine.hpp` / `src/engine.cpp`**:
  - **Pluggable upstream**: the local proxy's egress is no longer hardcoded to WARP. Supported kinds are `WARP` (SOCKS5 on `:40000`), `SOCKS5`, `HTTP CONNECT` (with optional `user:pass` auth), `Direct`, and `Auto` (probe WARP → Windows system proxy → common local proxy ports, first one that actually reaches the internet wins).
  - **Upstream detection**: reads the Windows system proxy (`HKCU\...\Internet Settings`, `ProxyEnable` / `ProxyServer`), then probes 20+ well-known local ports (Clash `7890/7891/7897/7898`, v2ray `10808/10809/10810`, Tor `9050/9150`, privoxy `8118`, squid `3128`, generic `1080/1081/1086/2080/2081/8080/8888`).
  - **WARP control** (only when WARP is the chosen upstream): discovers `warp-cli.exe`, starts the `CloudflareWARP` Windows service via UAC (`sc.exe start CloudflareWARP`) if stopped, configures `mode proxy` on port `40000`, and rotates keys/endpoints (`tunnel rotate-keys`, `tunnel endpoint reset`, or `registration new` when IP is unchanged).
  - **Local HTTP CONNECT Proxy (`127.0.0.1:41987`)**: accepts `CONNECT host:port`, tunnels upstream through the resolved upstream (WARP SOCKS5 with IPv6 `CloudflareWARP` adapter fallback, or the configured SOCKS5 / HTTP CONNECT proxy), and blocks direct fallback for OpenCode domains (`opencode.ai`, `opencode.com`, `*.opencode.ai`, `*.opencode.com`).
  - **Egress verification**: `ProbeUpstream` performs a real no-TLS HTTP request through the candidate tunnel. `1.1.1.1:80` now answers `301 -> https`, so the probe tries `api.ipify.org`, `icanhazip.com`, `checkip.amazonaws.com`, `ip-api.com`, and only then the Cloudflare trace endpoint, extracting the exit IP from the body.
  - **OpenCode Wiring**: updates `~/.config/opencode/service.json` and runs `opencode service set env` / `unset env` + `service restart` for `HTTPS_PROXY`, `HTTP_PROXY`, and `NO_PROXY`.
  - **Rate-Limit Monitor & Recovery**: polls `~/.local/share/opencode/opencode.log` and the latest `*.db` in `~/.local/share/opencode/` (`session_message` / `session_v2`) every 2s (with 45s cooldown), purges lockout rows in `drafts.sqlite`, rotates the upstream, and dispatches `opencode run --session <id> continue`.
- **`src/sqlite_dyn.hpp`**: Dynamic loader for Windows' built-in `winsqlite3.dll` (no external SQLite dependency required).

## Upstream selection

Accepted specs (case-insensitive scheme, credentials preserved verbatim):

| Spec | Meaning |
|------|---------|
| `auto` | Probe WARP, then system proxy, then local ports (default) |
| `warp` | Cloudflare WARP SOCKS5 on `127.0.0.1:40000` |
| `socks5://127.0.0.1:1080` | Local SOCKS5 |
| `socks5://user:pass@127.0.0.1:1080` | SOCKS5 with username/password auth |
| `http://127.0.0.1:7890` | Local HTTP CONNECT proxy |
| `127.0.0.1:7891` | Bare `host:port`, protocol guessed from the port |
| `direct` | No upstream (local proxy only) |

The choice persists to `%APPDATA%\opencode_unlimited\upstream.txt`. `Detect` runs the full probe chain and writes the winner.

**On networks that block Cloudflare WARP** (`162.159.198.2`, `engage.cloudflareclient.com`), WARP cannot connect at all. Point the tool at any working local proxy instead — `Detect` will find a running one automatically.

Rotation semantics differ per upstream:

- **WARP**: full key/endpoint rotation, new exit IP.
- **Third-party proxy**: the app cannot rotate someone else's exit node. `Switch Fresh Address` drops every live tunneled connection so new requests leave on fresh sessions, re-probes the exit IP, and tells you if the IP did not change (switch the exit in your VPN client, then hit it again).

## Dev tools

`tools/upstream_test.cpp` — console harness that drives the upstream API without the GUI, without touching the real OpenCode config (`UPSTREAM_TEST_APPDATA` isolates it), and without purging lockouts:

```bat
build\upstream_test.exe detect
build\upstream_test.exe test socks5://127.0.0.1:1080
build\upstream_test.exe set  http://127.0.0.1:7890
```

## Build

Run `build.bat` (requires Visual Studio 2026 Build Tools / Community) or CMake:

```bat
build.bat
```

Output binary: `build\opencode_unlimited.exe`

Linked libraries: `ws2_32 iphlpapi shell32 user32 gdi32 comctl32 ole32 dwmapi advapi32`.
"# open-code-unlimited" 

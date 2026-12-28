# Farlink

Farlink is a remote desktop app for low-latency, high-frame-rate streaming. Control a computer from another desktop, phone or tablet. Connect directly by IP on a local network, or use a device ID with a [self-hosted signalling server](#self-hosting).

[Download](#download) · [Quick start](#quick-start) · [Build from source](#build) · [Report an issue](https://github.com/R0smontis/farlink/issues)

## Download

Download Farlink from [GitHub Releases](https://github.com/R0smontis/farlink/releases). Check the assets for your release to see which of these packages are available.

| Platform | Role | Package |
| --- | --- | --- |
| Windows 10 or later, x64 | Host and controller | `.exe` installer or portable ZIP |
| macOS 14 or later, Apple Silicon | Host and controller | DMG |
| Linux, x86-64 | Host and controller | `.tar.gz` archive |
| Android 8 or later, arm64 | Controller and [attended host](docs/USER_GUIDE_EN.md#android) | APK |
| iOS 16 or later, arm64 | Controller | Unsigned IPA (sign before installing) |

### Windows service

The [Windows installer](apps/flutter/windows/packaging/farlink_flutter_setup.iss) defaults to an all-users installation with the input service. To allow remote access before Windows sign-in, select that option during administrator setup. A current-user installation skips the service.

## Quick start

On the computer you want to control, open **远程协助 → 开始协助** (Remote assistance → Start assistance) and enable **允许他人远程协助** (Allow remote assistance). On a Mac, grant **Screen Recording** for screen sharing and **Accessibility** for keyboard and mouse control.

### Connect directly over LAN

1. On the host, check that **局域网直连** shows **监听中** (listening). Note the IP address, port and **局域网直连密码** (LAN password).
2. Open **开始协助** (Start assistance) on desktop or **远程协助** (Remote assistance) on mobile. The same field accepts a device ID or an IP address. Enter the host address, for example `192.168.1.20:52888` or `[2001:db8::20]:52888`. If you omit the port, Farlink uses `52888`.
3. Select **连接** (Connect) on desktop or **开始远控** (Start control) on mobile. Enter the LAN password when prompted. For a read-only session, select **仅观看模式** (View only) before confirming.

### Connect by device ID

Farlink has no default signalling server. Use the address supplied by your administrator or [run your own server](#self-hosting).

1. Open **设置 → 网络** (Settings → Network) on the desktop or **信令服务器设置** (Signalling server settings) on mobile. Enable **使用自建信令服务器** (Use a self-hosted server) and enter the same server address and port on both devices.
2. Save the settings. If prompted to trust a certificate, verify its fingerprint with the server administrator first.
3. Once both devices are online, enter the host's nine-digit **设备 ID** in the same field. Spaces between groups of digits are optional. When prompted, use the host's **访问密码** (access password). The LAN password is separate.

## Desktop sessions

- Switch monitors, change the remote resolution and adjust the video bitrate. Compatible devices can use HDR or HEVC 4:4:4.
- Choose a frame rate preset up to 144 fps or set a custom target from 15 to 240 fps. Check the network panel for the actual frame rate, latency and packet loss.
- Switch between viewing and controlling the desktop. Use relative mouse input for games and listen to remote audio in stereo when both devices support it.
- Sync the clipboard. Use the dual-pane file browser to transfer files in either direction.

Under **设置 → 安全** (Settings → Security), the host can restrict access to trusted devices, require local approval for incoming connections and disable file transfers.

## Self-hosting

The included [Farlink server](server/) handles device ID signalling and account sync. To start it from a source checkout, install the Go version specified in [server/go.mod](server/go.mod) and supply a TLS certificate and private key for your server.

```sh
cd server
go run ./cmd/farlink-server serve --cert /path/to/fullchain.pem --key /path/to/privkey.pem
```

The server listens on TCP port `9099` by default and creates `farlink-server.db` in the working directory. For relay support, deploy a TURN server separately. Create a private `config.json` with the [server settings](server/internal/config/config.go) `turn_host`, `turn_port` and `turn_secret`, then add `--config config.json` to the command above.

## Desktop MCP

Open **Settings → MCP** on the Windows or macOS controller to copy the Codex CLI command or JSON configuration. [Farlink MCP](apps/mcp/README.md) connects a local stdio client to an existing control window. The operator chooses the device, permission and duration and can pause or revoke access. Workspace adds remote UI inspection, app launch, optional file transfers and reviewed command jobs through an operator-selected OpenSSH profile. Keyboard access can also interact with a terminal.

## Build

The desktop app uses [Flutter](apps/flutter/) and the [native C++ core](core/farlink_core/). The release workflow uses Xmake 3.1.2 and Flutter 3.50.1. Install the [build dependencies for your platform](.github/workflows/release.yml), then clone the repository with its submodules.

```sh
git clone --recurse-submodules https://github.com/R0smontis/farlink.git
cd farlink
```

For an existing checkout, run `git submodule update --init --recursive`. From the repository root, run the configuration command for your platform.

| Platform | Configure the native core |
| --- | --- |
| Windows x64 (Visual Studio C++, LLVM and Python 3) | `xmake f -y -p windows -a x64 -m release` |
| macOS on Apple Silicon (Xcode) | `xmake f -y -p macosx -a arm64 -m release` |
| Linux x86-64 (GTK 3, X11 and Wayland development packages) | `xmake f -y -p linux -a x86_64 -m release --USE_WAYLAND=y` |

Build the core first, then the app. The example below targets Windows. For macOS or Linux, replace `windows` in the last command with `macos` or `linux`.

```sh
xmake b -y farlink_core
cd apps/flutter
flutter pub get --enforce-lockfile
flutter build windows --release --no-pub
```

See the [release workflow](.github/workflows/release.yml) for platform dependencies, Windows service helpers, mobile builds and packaging.

## Licence and attribution

Farlink is a [GPL-3.0-only](LICENSE) fork of [CrossDesk](https://github.com/kunkundi/crossdesk) (Copyright © 2026 JUNKUN DI). See the [modification notice](docs/FORK_CHANGES.md) and [technical notes on the media pipeline](docs/FARLINK.md) (in Chinese).

The bundled [Farlink fork of MiniRTC](https://github.com/R0smontis/minirtc) is based on [kunkundi/minirtc](https://github.com/kunkundi/minirtc) and licensed under LGPL-3.0-only.

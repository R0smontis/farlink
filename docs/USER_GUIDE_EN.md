# CrossDesk user guide

[Project overview](../README.md) · [中文](USER_GUIDE.md)

Start with [download and installation](../README.md#download). This guide covers connections and everyday controls. Some new features may not be included in released packages; check the notes for your version.

[Installation and permissions](#installation) · [Quick start](#quick-start) · [Direct IP](#lan-direct) · [Trusted devices](#trusted-devices) · [DeskHub](#deskhub) · [Session controls](#session) · [Settings and updates](#settings) · [iOS](#ios) · [Android](#android) · [HarmonyOS](#harmonyos) · [Windows unattended access](#windows-service) · [Self-hosting](#self-hosting)

<a id="installation"></a>

## Installation details and permissions

Linux provides two standalone packages per architecture. **Choose one**:

| Package | Intended use |
| --- | --- |
| `crossdesk-linux-<arch>-<version>.deb` (recommended) | Computers with an existing desktop; does not install Xfce or Xvfb |
| `crossdesk-virtual-desktop-xfce-linux-<arch>-<version>.deb` | Servers needing an independent desktop; APT additionally installs **Xfce, Xvfb and D-Bus session tools** |

To install the standard package, replace the example filename with your download (use arm64 for that architecture):

```bash
sudo apt install "./crossdesk-linux-amd64-<version>.deb"
```

For the virtual desktop package, install this file instead:

```bash
sudo apt install "./crossdesk-virtual-desktop-xfce-linux-amd64-<version>.deb"
```

Both contain the same complete application, replace each other and preserve user settings. The standard package can also create virtual desktops after you install the optional dependencies. Installing the virtual desktop package does not start a session or change the default desktop. See [Linux headless operation](HEADLESS_EN.md) to start one. On the Farlink release page, choose the package that matches your current installation type and architecture. Upgrading an existing installation does not automatically remove previously installed Xfce components.

**First launch on macOS:** follow the app prompts to grant **Screen Recording** (called **Screen & System Audio Recording** on newer systems) and **Accessibility** under **System Settings → Privacy & Security**. Reopen the app if prompted. These permissions allow desktop capture and remote keyboard/mouse input respectively.

<a id="quick-start"></a>

## Quick start

### Connect from another computer by device ID

1. **Prepare the host.** Open **Remote Assistance → Start Assistance** on the host. Wait for the signalling server to connect and locate the device ID and access password.
2. **Enter the remote ID.** On the controller, open **Start Assistance**. Enter the host's **9-digit ID** in the **Device ID or IP address** field and click **Connect**. Spaces between groups of digits are optional.
3. **Verify the password.** Enter the host's current connection password when prompted and confirm. Select **Remember password** if you want to save it.
4. **Reconnect later.** Previously connected devices appear under **Recent Connections**. Reconnect from a card, open its top-right **…** menu to rename it, edit its groups, or remove its record, and use the bottom-right button to connect / disconnect. Use the group filter beside the heading to narrow the list.

If an ID or direct IP connection fails, choose **Retry** to try the same device again, or **Cancel**. Enter a password only when the host requires one or rejects the password you supplied.

Use **Copy password** to copy the current local password, even when it is hidden. The eye button shows or hides the password, Refresh generates a random six-character password, and the pencil opens the editor. Custom passwords accept **6–64 printable ASCII characters** and are case-sensitive. Spaces count. The `@` character and all-space passwords are invalid.

An ID password changes after the signaling server confirms it. Stock CrossDesk Server accepts only six characters when setting a password. Installing the patch on a compatible self-hosted server enables longer ID passwords. Updated clients can connect by ID with a longer password set by the compatible server. Controllers that saved the old password need to enter the new one. [Self-hosted setup for longer ID passwords](SELF_HOSTING_EN.md#long-id-passwords)

<a id="lan-direct"></a>

### Connect directly over LAN

The regular Windows, macOS, and Linux desktop clients can initiate and accept direct IP sessions. Android phones and tablets can also accept a connection after the user starts a sharing session. Android, iOS, and HarmonyOS devices can initiate connections. The controller and desktop host need mutually reachable IPv4 or IPv6 addresses. A signaling server connection is optional.

1. **Get the host address.** On the host, open **Remote Assistance → Start Assistance**. Check that the LAN status shows **Listening** and click the address to copy the full `IP:port`.
2. **Enter the address.** Open **Start Assistance** on desktop or **Remote Assistance** on Android or iOS. Paste the address into **Device ID or IP address**. Examples include `192.168.1.20:52888` and `[2001:db8::20]:52888`. The default port is **52888**.
3. **Verify the connection.** Select **Connect** on desktop or **Start control** on mobile. Enter the LAN password when prompted. You can choose to remember it or use view-only mode. On iOS, allow Local Network access when prompted.

A recent card shows **Online** only after a fresh response from the peer. IP cards use the saved endpoint and verify the host certificate. Reconnect once to verify an older record without a certificate. In ID mode, a server's login status alone does not confirm that the peer is responding. Unconfirmed cards remain clickable.

<p align="center">
  <img src="images/desktop-lan-password-en.png" width="720" alt="Direct IP password dialog with Remember password and demonstration LAN devices in the background" />
</p>

**Addresses and ports:** use **Switch IP** to choose the displayed address and **Edit port** to change its port. By default all interfaces share one port. When **Listen on all IP interfaces** is disabled, the app listens on available physical-interface IPv4 and IPv6 addresses simultaneously and saves a separate port for each IP. Selecting a displayed address keeps the others listening. The first port assignment for an IP tries **52888**; if busy, it allocates and saves an available port. A conflict on an already saved port is reported and requires a manual change. Valid ports are **1–65535**; failed changes preserve the previous settings. Connect using the actual port displayed on the host. The LAN firewall must allow CrossDesk's TCP negotiation connection and UDP remote-control traffic.

**Listen on all interfaces:** enabled by default, this shares one port across Ethernet, Wi-Fi, VPN, and virtual interfaces. Editing any displayed address’s port changes the shared port. Turning it off restores separate physical-interface ports. Save to apply changes. Use the actual displayed address, not `0.0.0.0` or `::`. Both VPN ends must allow TCP and UDP; loopback remote control and automatic public NAT traversal are not supported.

**IPv6 addresses:** use `2001:db8::20` with the default port, or `[2001:db8::20]:52888` with an explicit port. Link-local addresses need the controller’s interface zone, for example `[fe80::1234%14]:52888` or a supported name such as `%en0`. Replace a copied host zone with the controller’s interface index or name for that network.

**Passwords.** Direct IP uses its own password of **6–64 printable ASCII characters** with the same character rules as ID mode. Automatic passwords are six characters. Use **Copy password** in the IP panel to copy the current password. A successful change takes effect immediately and works without a signaling server. Controllers that saved the old password need to enter the new one. Update both clients before using a longer password.

**Automatic detection.** The same field accepts device IDs and IP addresses. IDs use the signalling server. IP addresses connect directly to the host. Your input does not change local listening settings.

### Connect from a browser

1. Keep CrossDesk running and connected to the server on the host computer.
2. Open the [Web Client](https://web.crossdesk.cn/), enter the **Remote Device ID** and **Password**, and click **Connect**.
3. Use the page's display, mouse-mode, and keyboard controls during the session. Phone and tablet browsers can also connect.

For self-hosting, connect both sides to the same service. Browser deployment is documented in [CrossDesk Web Client](https://github.com/kunkundi/crossdesk-web-client).

<p align="center">
  <img src="images/web-client.png" width="800" alt="Web client connection page (Chinese)" />
</p>

<a id="deskhub"></a>

## DeskHub: view and control multiple devices

Click **DeskHub** at the top left of the main window to open a separate window. The connection window remains available for ordinary remote sessions and global settings. DeskHub saves its device membership, groups, order, and window layout; connections must be started manually after relaunching.

1. **Add devices.** Choose **Add → Add by device ID**, enter an ID, password, and optional group, then click **Add and connect**. Credentials are saved only when you select **Remember password**. Alternatively, choose **Add from recent** and import multiple records; use **Select → Connect** to connect after importing.
2. **Arrange the view.** Switch from **All devices** to a group, drag grid dividers to resize all previews, or drag a device onto another to swap positions. **Compact** hides device names and management controls; fullscreen provides more viewing space. Changing pages keeps connections open.
3. **Enlarge and control.** Click a preview to open a read-only enlarged view. Switch devices with the thumbnails above it, and drag the divider to resize the two areas. Click **Control** to send keyboard and mouse input. Click **Release** or press **Ctrl / ⌘ + Shift + Esc** to release; switching devices or losing window focus also releases control.
4. **Apply batch actions.** Click **Select**, choose devices or **Select all**, and connect, disconnect with **Close**, or use **More** to mute / unmute or send a file. **Select all** includes every page in the current group; switching groups clears the selection.

<p align="center">
  <img src="images/desktop-deskhub-focus-en.png" width="960" alt="DeskHub enlarged view with thumbnails above the main preview and View only status, Group control, and Control buttons; screens are illustrative" />
</p>

**Group control:** click **Group control** in the enlarged view to mirror input from the current device to **all connected devices**, including other groups, pages, and connections not displayed in the wall. The scope is independent of the batch selection. Devices receive the same coordinates and keys without additional scaling for different screen sizes. Releasing control also ends group control.

DeskHub connections are muted by default. Enable sound with **Select → More → Unmute**. The bottom **Network** button shows direct / relay mode, encryption, receive/send rates, video latency, packet loss, resolution, and frame rate for all connected devices. For the full single-session toolbar, including display switching and privacy screens, click a connected device under **Recent Connections** in the main window to open its separate session window.

**Closing DeskHub disconnects all remote devices and closes session windows sharing those connections; minimizing it keeps connections open.** The disconnect scope includes all groups and pages, regardless of selection. See the [DeskHub guide](deskhub.md) (Chinese) for further controls, preview behavior, and compatibility details.

<a id="session"></a>

## Session controls

**Multiple controllers on one computer**

In **Settings → Security**, set whether multiple devices may control the same computer. This account-wide option defaults to on. Turning it off keeps existing sessions connected. New controllers must take over when a computer is already in use. Viewing and file transfers do not occupy a control slot.

Expand the blue status bar on a device card to see the controllers, aliases, modes and elapsed times. Bring an existing local window to the front without reconnecting. Mutually trusted devices can confirm a takeover. Only the control sessions covered by the confirmation may be ended, and only after authentication succeeds. Cancelling, failing to connect or choosing view-only mode keeps the previous controller connected.

Cross-device status and control policy require a compatible server and updated clients. Offline desktop hosts keep the last synchronized policy until they reconnect.

Each connection opens its own control window. The first connection uses the default window size. Reconnecting restores the last windowed size for that device. You can view multiple devices at once. Focus a window to direct keyboard and mouse input to that device. Closing a control window disconnects that device and leaves the other connections running. If DeskHub is using the device, its preview stays connected. Expand the control bar if it is collapsed, and hover over icons to see their tooltips.

| Control | Action |
| --- | --- |
| Display | Select a monitor tab, press **+** to create a virtual display with default settings, or use **×** on its tab to remove it. Updated Mac hosts support up to four session displays depending on available streams. Under **Control center → Display → Create virtual display**, choose 1080p, 1440p or 4K at 30, 60 or 120 Hz. The default is 1080p at 60 Hz. A tab appears once macOS confirms the mode. Older Mac hosts support one virtual display |
| Peripherals → Keyboard | Choose shortcut handling or swap Ctrl and Command when controlling Windows from macOS or macOS from Windows. Sending `Ctrl+Alt+Del` to Windows requires the host service |
| Peripherals → Mouse mode | Choose Smart, Controller or Host per device. Game Mouse has a separate switch |
| Peripherals → Release Mouse (Windows) | You can also press `Ctrl+Alt+G` while the session has focus. Click the remote picture or choose Control Mouse to resume. The first click to resume stays local |
| Watch mode / Return to control | Switch with the title bar button or the button beside the fullscreen control. When the title starts with “Watch mode”, scroll to zoom, drag to pan, or double-click to fit. Keyboard and pointer input stay local |
| Speaker | Play / mute remote audio |
| Peripherals → Gamepad | Desktop, Android and iOS clients automatically forward up to four standard controllers while the control session is in the foreground. Watch and file-only sessions reject gamepad input |
| Peripherals → Microphone | Send microphone audio from a desktop controller after the host grants access for this run and the connection is encrypted |
| Folder | Open the dual-pane file browser and transfer files or folders between local and remote directories |
| Video settings | Adjust video quality, capture frame rate, supported remote display resolution, and video preference |
| Quality → Edit bitrate tiers | Drag a row by its handle to reorder it. Auto stays at the top. Reordering does not change any device’s selected bitrate cap |
| Tools → Sync settings | Send local preferences to the remote device, or import its preferences. Both devices must support sync, the session must be authenticated and encrypted, and the host must approve each request locally |
| Network statistics | Inspect traffic, packet loss, frame rate, resolution, direct / relay mode, encryption status, the remote encoder, and the local decoder |
| Privacy screen | Enable or disable the host's privacy screen; hover to see its status and available actions |
| Fullscreen | Enter / exit fullscreen |
| Disconnect | End the session. Updated hosts do not lock on disconnect. The operating system's own lock policy still applies |

### Gamepads and voice

Windows hosts emulate Xbox 360 controllers with an installed [ViGEmBus](https://github.com/nefarius/ViGEmBus/releases) driver. The project is [retired](https://docs.nefarius.at/projects/ViGEm/End-of-Life/). Check compatibility before installing. Linux hosts require write access to `/dev/uinput`. macOS hosts require a build signed with Apple's virtual HID entitlement. Farlink leaves drivers and OS permissions under your control. Sticks, triggers, the D-pad and standard buttons are supported. Rumble is currently unavailable.

On a Windows host, install [VB-CABLE](https://vb-audio.com/Cable/) and restart if requested. Keep the actual speakers or headphones as the default playback device. Enable both **CABLE Input** (playback) and **CABLE Output** (recording). Start Farlink as the signed-in user, open **Settings → Security** and allow the controller microphone for this run. On the controller, enable the microphone under **Control Center → Peripherals** and grant the system recording permission. Select **CABLE Output** as the microphone in the host game or meeting app. The Windows route stops when the cable is unavailable.

If the recording meter stays at zero, check the receiving microphone row in the Windows host’s security settings. **CABLE Input** can be muted even at 100% volume. Confirm **Unmute** on the host to restore this playback endpoint, then retry the controller microphone. Other applications using this cable will also receive sound. If the warning names **CABLE Output** or Farlink, check that specific input or application in Windows sound settings or the volume mixer. Check the destination before enabling on legacy or non-Windows hosts, which may play voice over speakers.

Controller Mouse uses absolute coordinates, draws the remote cursor shape locally and disables automatic pointer lock. Switch back to Smart Mouse for games that lock the camera to the pointer. Smart Mouse checks pointer confinement and recentering. When a Windows game menu hides the system pointer, moving the mouse briefly reveals a local arrow. Host Mouse shows the cursor in the video. The controller remembers the choice per device and hides its local copy when the video already includes the system cursor.

The network overlay starts in the bottom-right corner of the remote picture. Moving it saves its position for future sessions.

Choose **Tools → Network overlay settings → Edit**, then close settings. Drag the inside of the card to move it, any edge to change one dimension, or a corner to change both. The opposite edge stays put and the card stops at the video boundary. Choose **Lock** to pass pointer input through the card to the video.

**Quality → Automatic stall compensation** controls the extra playback buffer. Two distinct gaps within 1.5 seconds of continuous motion must each exceed the source frame interval by at least 48 ms before the buffer grows. After 1.5 seconds without another gap, the extra delay drains over subsequent frames. Turning the switch off removes the extra delay immediately and preserves the base jitter buffer.

In an individual session, three consecutive seconds of significant video loss limit the encoded long edge to two thirds of the host display’s native long edge. Three more seconds of loss lower it to half. Each 15 seconds of healthy video restores one step. A 4K landscape display goes from 3840 to 2560 to 1920 pixels. Portrait displays use their height. Turning compensation off restores the original size request. The host must support resolution subscriptions.

**Quality → HDR** enables 10-bit PQ streaming when both devices support it. On a Windows controller, turn on HDR for the current display in Windows settings. Video stays on the same HDR layer while the control center, network details or security menu is open. SDR displays can still use SDR mode.

On a Windows controller, open **Quality → HDR brightness** and center a white test patch in the remote picture for a second. The center reading is the peak decoded luminance in a 16 × 16 pixel area before compensation. Windows reports the display’s peak and full-screen capabilities. Actual light output depends on the display settings and the size of the bright area. Highlight compensation ranges from 100% (default) to 150% for this connection. Diffuse white stays unchanged. Raising the gain may clip details above the display’s peak.

When a controller connects, the host shows **Controlled** and the number of connected devices to the left of the **☰** menu in the upper-right corner of the main window. Select **Controlled** to open a dropdown listing the controllers. From there you can send a file or disconnect a session. Click outside the dropdown or press Esc to close it.

Desktop clients synchronize text clipboard contents. Configure the receiving directory under **Settings → General → File Save Path**. Closing the main window hides it and keeps the app running; use the system tray or menu-bar exit command to quit completely.

Windows, macOS, and Linux desktop clients support bidirectional file copy and paste when both ends use a version with on-demand pasting. Copy files in the system file manager and return to the current remote session to synchronize the file list only. The transfer starts when you paste on the other computer, using the context menu or `Ctrl+V` on Windows/Linux and `⌘V` in macOS Finder. A compact receiving progress card appears on the destination computer, and the original paste continues automatically after downloading; no second paste is needed. You can also copy remotely and paste locally without opening the transfer window.

Copy up to 128 regular files at a time; use the dual-pane transfer window for folders. Clipboard transfers copy files without deleting their sources. Cancel the whole batch from the receiving card. The card closes automatically after completion or cancellation; no sending progress window appears on the source. Keep both CrossDesk apps and the connection running until pasting finishes. Downloaded files are cached for repeated pastes and cleaned up when the clipboard is replaced, the session disconnects, or CrossDesk exits. A newer clipboard copy invalidates the old file list. Background sessions and DeskHub previews do not receive locally copied files.

Linux receivers support both FUSE 2 and FUSE 3, using the installed runtime and mount helper for on-demand file reads. CrossDesk first tries FUSE 3 (`libfuse3.so.3` or `libfuse3.so.4`), then FUSE 2 (`libfuse.so.2`) if unavailable. The current user still needs access to `/dev/fuse` and permission to mount FUSE filesystems.

The Debian package declares the alternative dependency `fuse3 (>= 3.2) | fuse (>= 2.9)`. APT installation and in-app upgrades accept either installed version without forcing a replacement; if neither is installed, the package manager installs FUSE 3 and its runtime. In-app upgrades retain the protection against automatic package removal. Unlike APT, `dpkg -i` does not download missing dependencies; use `sudo apt install ./package.deb` instead.

If a manually deployed environment lacks FUSE, or container/system permissions prevent mounting, the receiver suggests checking the FUSE installation and mount permissions. The file transfer window, remote control, text clipboard, and copying files to other devices remain available.

On macOS, paste into a local folder in Finder; existing files are preserved by adding a numbered suffix to conflicting names.

On Windows, the main window and remote control windows use separate taskbar groups, so you can switch to or minimize either window independently. Closing the main window leaves the remote control window and its connections running; reopen the main window from the system tray. The remote control button appears only while the session window is present; use the main window's button to pin the application.

On Linux, the main and remote control windows use different application grouping IDs on X11, XWayland, and native Wayland. Taskbar presentation depends on the desktop environment and its grouping settings. Closing the main window keeps remote connections running; reopen it from the system tray. Use the main application's launcher for pinning.

On macOS, CrossDesk keeps one application icon in the Dock. The main and remote control windows can be switched and minimized independently and do not automatically merge into native window tabs. Closing the main window keeps the Dock icon while another window is visible or minimized, and remote connections continue running. Once all windows are closed, the application remains in the menu bar, where you can reopen the main window.

Network statistics show the host encoder and controller decoder actually in use, including software fallback. These details can help diagnose video performance. “—” means the information is unavailable or the host version does not support reporting it.

### Browse directories and transfer files

With compatible Windows or macOS desktop versions at both ends, switch to control mode and drag one or more files from local File Explorer or Finder into a folder in the remote view. To transfer files the other way, drag them out of the remote file manager into a local folder. You can drop onto a folder icon or the empty space in an open folder window.

A regular drag copies the files. To move them, hold the right mouse button while dragging and choose **Move Here** when you release it. Choose **Cancel** to abandon the transfer. The sender moves the originals only after the receiver confirms the whole batch. If a name is already in use, the incoming file gets a new name. If macOS cannot identify the folder from a Finder window’s background, drop onto its folder icon. Use the two-pane window below to transfer a whole folder.

Open the folder button in the session toolbar to view local and remote file lists side by side. Enter a path, go to the parent directory, filter by name, select files or folders, then click **Send to remote** / **Send to local**, or drag between panes. The destination directory must exist; conflicting names are saved under an alternate name. Remote directory browsing requires a compatible host.

The task list shows transfer status and progress, with controls to cancel unfinished tasks and clear completed records. Paths, filenames, and completion states in the image are illustrative.

<p align="center">
  <img src="images/desktop-files-en.png" width="960" alt="File transfer window with local and remote file lists, transfer direction, and task status; all data is illustrative" />
</p>

### Adjust video during a session

Open **Quality** in the session window to switch between 30, 60, 90, 120 and 144 fps without reconnecting. Rates above 60 require a host with high-frame-rate support and a display that can present the selected rate. The source’s refresh rate, encoder capacity and network determine the frame rate you see.

When a Mac host’s encoder falls behind the selected frame rate, Farlink tries a faster hardware mode at the same resolution. Open **Network status** to see the frame rate and resolution you receive.

Adjust horizontal and vertical scrolling under **Video settings → Scroll sensitivity**. The controller remembers the value for each host and restores it on reconnect. DeskHub group control uses each host’s own scroll sensitivity.

On a Mac controller, choose the two-finger option under **System Settings → Trackpad → Secondary click**. Click or tap the remote picture with two fingers to right-click. Slide two fingers vertically or horizontally to scroll the remote content. In watch mode, scrolling zooms the local view.

For Windows, macOS, and Linux X11 hosts, **Video settings → Resolution** also lists supported desktop resolutions for the selected monitor. Changes take effect without reconnecting; when the last controller disconnects, the display mode from before the first change is restored. Linux requires X11 capture and a RandR-capable display server. Wayland, XWayland, and custom scaling or panning configurations are not supported. Choices come from the monitor or virtual display server; no additional modes are created for virtual screens that expose only one mode.

<p align="center">
  <img src="images/desktop-stream-video-settings-en.png" width="800" alt="Current session video menu with resolution, quality, capture frame rate, and video preference; the background is a public page used for demonstration" />
</p>

Desktop and native mobile controllers remember confirmed resolutions per remote device and display. On reconnection, a saved mode is requested again if still supported. The host still restores the original mode when the last controller disconnects.

<a id="settings"></a>

## Client settings and updates

**Wireless display.** Sign in to the same account on the same server on your Windows PC or Mac and the mobile device. Enable Remote Assistance and same-account control on the computer. Keep the updated mobile app in the foreground on the unlocked phone or tablet. Click the two-display icon in the upper right on the computer, select the online device and confirm on the computer if prompted. Windows requires a working virtual display driver and both Privacy Screen and Super Screen turned off. A mobile device already in a session keeps its current connection. Use Layout to arrange displays or Disconnect to end the display session.

**Connection history.** Click the bell on Windows, macOS or Linux to open the history window. On Android or iOS, open **Me → Connection History**. Filter by direction or search by device name or ID. Each account and server has a separate local history with up to 200 records. Only established connections are recorded. Deleting an entry or clearing the list preserves active sessions, devices, saved passwords and Quick Launch settings.

**Connection progress.** The highlighted line shows the current step. Steps vary by route, including device ID, direct LAN and relay connections. Android checks signaling when returning to the foreground, when network access resumes and when you start a connection by ID. It wakes a pending retry without replacing a healthy connection. If certificate verification fails, review the certificate under **Me → Signaling Server Settings**.

**Account and services.** Click your desktop avatar to sign in, sync devices or sign out. Open device details to remove a device from the account. On Windows and macOS, open the More menu in the upper right for Service Status, About and Check for Updates.

Open **☰ → Settings**. General, DeskHub and Advanced share a draft. **Save** applies your choices and **Cancel** discards them.

**Settings file.** Desktop preferences are stored in `config.ini`, including migrated window layouts, DeskHub settings, preferred remote resolutions, and device aliases. Open **Settings → General → Settings file** to export a JSON file or import it on another device. Import replaces portable preferences without changing device identity, passwords, trust, server addresses, connection history, or system services. Active sessions keep their negotiated connection parameters.

<p align="center">
  <img src="images/desktop-settings-en.png" width="720" alt="Updated General settings with General and DeskHub tabs, language, video codec, and networking options" />
</p>

| Setting | Purpose |
| --- | --- |
| Language | Follow the system by default, or select Simplified / Traditional Chinese, English, Russian, Japanese, Korean, German, French, Spanish, or Brazilian Portuguese; see [localization](../localization/README.md) (Chinese) |
| Capture Method (Windows) | Auto / DXGI / WGC / GDI; choose Auto for automatic headless adaptation |
| Video Encode Format | H.264 / AV1; H.264 automatically prefers hardware codecs, with software fallback when unavailable or initialization fails; desktop AV1 uses software codecs |
| Enable direct IP | Controls IP listeners on the host. Disabling them disconnects IP sessions and leaves device ID connections available. |
| Device ID connections (Advanced) | Auto prefers a direct connection and permits TURN fallback. Other choices are Direct only, Force UDP relay and Force TCP relay. Choose Direct only on both devices to keep media off your relay |
| Compare paths on reconnect | Compare the saved address and a verified physical LAN candidate when reconnecting to a saved device. Turn this off to use the saved address |
| Network overlay | Choose whether new sessions show the overlay and save up to eight named layouts. You can still toggle its visibility within a session |
| Default bitrate cap and pointer mode | New devices inherit these defaults. An individual device's saved choices take precedence. You can also toggle automatic stall compensation here |
| Save remote screen previews | The default source is the remote wallpaper. If it does not finish loading, the device card keeps the previous wallpaper or shows a placeholder. Only screenshot mode saves video frames. Turning off previews clears both caches and preserves connection history and saved passwords. |
| Privacy screen on connect | Automatically enable privacy when this computer is controlled remotely; the controller can toggle it from the session toolbar |
| Self-Hosted Config | Click Edit to set the server address and signaling port, then enable the switch on the right |
| Auto Start / Hide window at login | Choose whether the main window opens at login or stays in the tray. Open Farlink manually or from the tray to show it. Windows unattended boot access uses the service |
| Enable Daemon | On Windows / macOS / Linux desktops, saving immediately enables or disables restart after an abnormal exit. Normal exit or logoff does not relaunch the app; headless console mode does not use the built-in daemon |
| File Save Path | Choose where received files are saved |

The direct IP switch in the Network group is independent of the relay settings used for ID connections:

<p align="center">
  <img src="images/desktop-settings-network-en.png" width="720" alt="Network settings with Enable direct IP and an explanation of what happens when disabled" />
</p>

<details>
<summary>Advanced: adjust initial connection bandwidth</summary>

Most users can keep the defaults. Try the session’s video quality and frame rate controls first.

Quit the client, edit the `[Settings]` section in its cache directory's `config.ini`, then restart:

```ini
[Settings]
direct_start_bitrate_bps = 2500000
relay_start_bitrate_bps = 1500000
disable_receiver_padding_probing = true
```

Both values are in bps and set the local native media sender's initial congestion-control estimate for P2P / direct IP and TURN relay paths, respectively. Desktop defaults are 2.5 Mbps and 1.5 Mbps; the accepted range is 300000–20000000. Missing or invalid values use the corresponding default, which is written to the file on startup. Network feedback continues to adjust bandwidth, and DeskHub bandwidth budgets still apply. To change the stream you watch remotely, edit the host that sends the video. Browser connections use separate bandwidth control and are unaffected.

The file is in `~/.cache/CrossDesk/` on macOS / Linux (`CrossDesk/` under `XDG_CACHE_HOME` when set), and `%LOCALAPPDATA%\Programs\Farlink\data\` for installed Windows Release builds. Windows Debug builds use `cache/` under the working directory; portable builds use `data/` beside the executable.

With a Windows background host configured, the INI string in `host_config` inside `%ProgramData%\CrossDeskUnattended\shared-identity.json` is authoritative. An administrator must stop both the GUI and background service before editing these entries there, then restart both. Editing only the user cache or `host/config.ini` is overwritten by the shared configuration on startup.

The desktop default for `disable_receiver_padding_probing` is `true`, suppressing padding probes on connections that have not yet sent local video. Set it to `false` to restore receiver-side padding probes. After local video starts, normal probing and bandwidth recovery during static content remain available. Missing or invalid values use the default; existing explicit settings are preserved. It applies to native direct and relay connections, uses the configuration locations and restart procedure above, and is included in the Windows background host's shared configuration.

</details>

### Check for updates

From the desktop main window, open **☰ → About → Check for updates**. If Farlink finds a newer version, click **Open release page** to review its release notes and choose an installer in your browser. Beta builds check both prereleases and stable releases. Stable builds check stable releases only.

By default, Farlink checks GitHub Releases at most once every 24 hours when you launch the desktop app yourself. The main menu shows when a new version is available. To check only on demand, turn off **Check for updates on startup** in **☰ → Settings → General** and save.

### DeskHub video transmission

Use **Settings → DeskHub** to configure wall sessions together. Saving applies changes immediately to current DeskHub sessions and future connections; ordinary connections are unaffected.

| Setting | Purpose |
| --- | --- |
| Resolution limit | Auto, 320 × 180, 640 × 360, 1280 × 720, 1920 × 1080, 2560 × 1440, 3840 × 2160, or Original resolution; Auto adapts to grid / enlarged views, while fixed limits preserve aspect ratio without upscaling the source |
| Frame rate | Follow device settings, or choose 15 / 30 / 60 FPS |
| Video budget | Defaults to 20 Mbps; choose 2 / 5 / 10 / 20 / 50 / 100 Mbps, shared by compatible DeskHub sessions with priority for enlarged views. Audio, file transfers, and ordinary connections are excluded; this is not a hard limit on instantaneous traffic |

<p align="center">
  <img src="images/desktop-settings-deskhub-en.png" width="720" alt="DeskHub video settings with Auto resolution, Follow device settings frame rate, and a 20 Mbps video budget" />
</p>

Devices supporting preview subscriptions can pause video while their views are hidden and resume when visible. Older hosts fall back according to their capabilities, so not every resolution, frame-rate, or bandwidth setting will apply.

<a id="feedback"></a>

### Feedback and diagnostic logs

Open **☰ → Feedback & suggestions** in the main window. **Give feedback on GitHub** opens the issue page; **Export diagnostic logs** saves CrossDesk and MiniRTC logs with basic version information as a ZIP archive. After export, the panel shows the saved path. Attach the archive to a report with both systems, client versions, connection mode, and reproduction steps.

<p align="center">
  <img src="images/desktop-feedback-en.png" width="720" alt="Feedback and suggestions with GitHub feedback and diagnostic log export buttons" />
</p>

<a id="trusted-devices"></a>

## Trusted devices and pairing

If the computer enables **Only allow trusted devices**, first copy the controller’s pairing information, add it to the computer’s trusted list, and compare fingerprints. On desktop, open **Settings → General → Privacy → Manage trusted devices**; on iOS, Android, and HarmonyOS mobile, open **Settings → This device’s pairing info**. The connection password is still required.

Check that every controller you intend to use supports pairing before enabling the restriction. The current terminal CLI does not. See the [pairing and migration guide](CONNECTIONS.md#trusted-devices) (Chinese).

<a id="ios"></a>

## Native iOS / iPadOS client

Install the native controller on your iPhone or iPad to access a remote computer. It cannot share the iPhone or iPad as a remotely controlled desktop.

1. Install from the [App Store](https://apps.apple.com/app/id6828859211), checking the listing for OS requirements. Alternatively, follow the [iOS guide](../apps/ios/README.md) to build and sign with Xcode; current source targets iOS 16+.
2. Enter a remote ID on the home screen, connect, and enter its password. Successful connections become available in the recent devices list.
3. Choose a mouse mode in Settings: **Relative Position** works like a trackpad; **Absolute Position** maps touches directly to the remote screen.
4. Tap the floating icon to expand the menu, then switch displays, open the keyboard, toggle audio, or send files. Received files are stored in `Documents/Received` and can be exported using the share button beside the transfer status.

The app receives remote text into the iOS clipboard. Tap **剪贴板** (Clipboard) in the floating menu to send local text to the remote computer. Text is limited to **128 KiB** per transfer; empty or oversized text displays a hint.

Pinch to zoom and use two fingers to pan the enlarged view. Native and browser controls may differ. The app follows the system or per-app language; see the [language guide](../localization/README.md).

<a id="android"></a>

## Android phones and tablets

The [Farlink APK](https://github.com/R0smontis/farlink/releases) supports arm64 devices running Android 8.0 or later.

### Share the Android screen

1. Open **Remote assistance → Host this device**. To allow remote control, first enable Farlink in Android Accessibility settings. If both builds are installed, choose the service for the build you are using. Viewing alone does not require accessibility permission.
2. Standard mode is the default. For **Shizuku enhanced mode** on Android 14 or later, [start Shizuku](https://shizuku.rikka.app/guide/setup/) version 13 or newer using wireless debugging. Return to Farlink and enable the switch. You may need to start Shizuku again after a reboot.
3. Start a session and keep Farlink in the foreground. The invitation expires after ten minutes. Share the device ID or direct IP address and its password only with someone you trust. ID and LAN passwords differ. Each invitation generates a new LAN password.
4. Verify the requester. Viewing is the default. Allow control only if needed. Enable sharing notifications and follow the prompts to share the entire screen in standard mode or authorize Shizuku in enhanced mode. Hide sensitive content first, including personal notifications.
5. After you allow control, Farlink returns to the home screen if it is still in the foreground when the connection starts. Left-click or drag for touch gestures, scroll to swipe, right-click to go back, and press Home to return to the home screen. Enhanced mode can send basic physical keys to the foreground app on supported systems. Farlink blocks remote input on its own hosting screen. Touches follow screen coordinates. Stop sharing before handling sensitive information or permission prompts locally. On Android 13 or later, update both clients, click a standard text field and use the desktop input method to select a Chinese or other Unicode candidate. Only committed text is forwarded. Changing fields cancels the composition. Leaving the editor restores physical game keys. Password fields, system prompts and some custom controls are restricted. File transfer and power controls are unavailable.
6. If the input service stops, the session switches to view-only. Once the service is available again, tap **Allow control again** on the host and confirm. Sessions that started as view-only require a new connection for control.
7. Tap **Stop sharing** or the ongoing notification to disconnect. Locking the screen, revoking capture or disconnecting also ends sharing. A new session requires fresh local approval. Stop the current session to change modes.

**Device audio.** On Android 10 or later, select **Share device audio** for this connection and grant audio recording and Android screen sharing permissions, including in enhanced mode. Only eligible game and media playback is captured. Microphone input is excluded. Enable audio playback on the controller. Some apps disable capture.

**Prefer H.265 hardware encoding.** Both ends must support HEVC Main 8-bit for this option to take effect. Otherwise the connection uses H.264. If a device advertises an encoder that fails to start, switch this option off and reconnect. Under low memory or severe thermal pressure, capture is capped at the 1080p tier and 60 fps. The previous settings are retried after 30 healthy seconds.

Standard mode targets up to 60 fps. Enhanced mode adds 90 and 120 fps on supported displays and encoders. Change the frame rate in the desktop Control Center during a session. Network Status shows the requested and confirmed rates. Use the receive, decode and render counters below them to check actual performance. Both prefer MediaCodec Surface input and fall back to the compatibility path if needed. Choose Original for native resolution, up to 3840 pixels on the long edge and 2160 on the short edge. For example, the 1080p preset uses 1080×2400 on a 1440×3200 phone in portrait orientation. Actual frame rates depend on screen activity, system refresh rate, encoding and network conditions.

### Control another device

Enter its ID or direct IP address under **Remote assistance**. Open **Actions** and enable the virtual mouse in touch mode. Drag the floating icon to reposition it. Tap it for mouse buttons, a wheel and a movement area. Pointer mode has a separate option for displaying mouse buttons.

Open **Actions** to check the network status or change the stream quality and frame rate. On supported computer hosts you can also switch displays, transfer files, send clipboard text and toggle the privacy screen.

Tap **Keyboard** to open Android’s input method. Committed text goes directly to the remote device. Unicode requires host support. Switch to shortcuts or a desktop keyboard along the bottom.

Opening or closing the toolbar, Actions panel or keyboard preserves the picture's position and zoom. In touch mode, drag with one finger to reveal covered areas, even at 100% zoom. Press and hold before dragging to move a remote window. Tap **Reset** to recenter the picture.

<a id="harmonyos"></a>

## HarmonyOS support

HarmonyOS PC, phone, and tablet clients are development builds that need building and signing before installation. Select the package for your device type.

| Client | System and architecture | Features |
| --- | --- | --- |
| HarmonyOS PC (`2in1`) | API 26, arm64 | Controller and host roles, with the desktop UI, session management, DeskHub, and file transfer |
| HarmonyOS phones / tablets | API 20+, arm64 | Native mobile controller with remote video/audio, touch and external keyboard/mouse input, display switching, text clipboard, and bidirectional file transfer |

Mobile clients use the system file picker to send and export files; PC users can choose the receiving directory in Settings.

These are development builds. Follow the [HarmonyOS build guide](../apps/harmony/README.md) to build and sign them with DevEco before installation. PC screen capture and input control require system authorization, and physical-device and long-session validation are ongoing. See the [PC guide](../apps/harmony/desktop-port/README.md) and [mobile feature guide](../apps/harmony/MOBILE_PARITY.md) for permissions, platform differences, and validation coverage (Chinese).

<a id="windows-service"></a>

## Windows lock screens and sign-in

**CrossDesk Service** (`CrossDeskService`) reports protected desktop states and forwards `Ctrl+Alt+Del`, keyboard, and mouse input on lock screens, sign-in screens, credential prompts, and secure desktops.

The installer does not register the service. Both installed and portable builds offer service installation in the prompt or **Settings → Lock Screen Service**, with administrator privileges. CrossDesk tries to start a registered service on launch; unless unattended mode is enabled, the service exits when no local CrossDesk client is running.

In installed Windows Release builds, **Auto Start** enables remote access before sign-in with the same ID and password. After sign-in, the client starts in the system tray. Existing connections stay active. Turning this off disables unattended startup. **Enable Daemon** separately controls recovery after an interface crash. Portable and Debug builds do not offer unattended Auto Start.

If Auto Start was enabled in the old version, the upgrade configures unattended access with the existing device ID, password, and paired devices. If the old credentials need conversion, the client finishes setup the next time it runs. A newer setting that explicitly disabled unattended startup takes precedence.

<a id="windows-service-development-update"></a>

### Updating the service in a manual deployment

Launching a newly compiled client only tries to start the registered service. It does not change the service executable path or restart an older running service. If the computer keyboard works but the system IME fails in both Notepad and the lock screen, and the log contains `Secure desktop text injection failed: error=unknown_command`, update the service binaries and registration first.

Open an **administrator PowerShell** in the complete new build directory containing `CrossDesk.exe`, `crossdesk_service.exe` and `crossdesk_session_helper.exe`, then run:

```powershell
$crossdeskExe = (Resolve-Path .\CrossDesk.exe).Path;
foreach ($serviceAction in '--service-stop', '--service-install', '--service-start') {
    $serviceProcess = Start-Process -FilePath $crossdeskExe -ArgumentList $serviceAction -Wait -PassThru;
    if ($serviceProcess.ExitCode -ne 0) {
        throw "$serviceAction failed: $($serviceProcess.ExitCode)"
    }
}
```

Remote control may briefly disconnect while the service restarts. Reconnect and test text input on both the ordinary desktop and lock screen. Keep this build directory in place because the service now uses its binaries. To return to the installed release, run the complete installer package again, then re-register the service from the prompt or Settings.

### Remote access before Windows sign-in

Enable **Settings → Auto Start** and save to use the main window's device ID and password before and after sign-in. The same feature can be enabled from an **administrator PowerShell** in the complete installation directory. Close the ordinary client before first enabling it through the CLI, or use the running client's settings switch:

```powershell
.\CrossDesk.exe --unattended-enable
# Show the shared device ID, password, online state, and current hosting mode
.\CrossDesk.exe --unattended-status
```

Connect using the existing `device_id` and `password`. Password changes, device identity keys, and trusted-device records are shared between hosting modes. Re-enabling reuses this identity instead of creating a new ID. Self-hosted server root certificates must be trusted in the Local Computer certificate store.

Once enabled, the service starts with Windows without automatic sign-in or saved Windows login passwords. Closing the CrossDesk interface leaves remote viewing and input available. Signing out, switching users, restarting the service, or losing the network can interrupt the connection.

Before sign-in, video, input, monitor switching, and secure-desktop controls are available. Audio, files, clipboard, and privacy screen require the user to sign in and run the CrossDesk interface. Shared identity is in `%ProgramData%\CrossDeskUnattended`, accessible to administrators and SYSTEM; logs are in its `logs` subdirectory.

Without a physical monitor, the unattended host attempts to prepare a virtual display before accepting connections, preferring a previously recorded resolution and using 1920 × 1080 when no valid record exists. These temporary modes do not overwrite persistent Windows display configuration. Once a physical display is stable, the temporary virtual display is released while preserving the remote stream index.

```powershell
# Stop the unattended host and restore on-demand service startup
.\CrossDesk.exe --unattended-disable
```

Turning off **Auto Start** disables unattended mode; CLI enable/disable operations are also reflected in the switch. Disabling or uninstalling the service disarms unattended startup but retains the protected machine profile. To erase its credentials, stop the service and delete that directory as an administrator.

<details>
<summary>Manual deployment and service commands</summary>

Keep the complete installation directory. For manual deployment, place `CrossDesk.exe`, `crossdesk_service.exe`, `crossdesk_session_helper.exe`, and all `.dll` files from the same build together. Open an administrator PowerShell in that directory and run the commands you need:

```powershell
.\CrossDesk.exe --service-install
.\CrossDesk.exe --service-start
.\CrossDesk.exe --service-status
.\CrossDesk.exe --service-ping
# Stop or uninstall the service
.\CrossDesk.exe --service-stop
.\CrossDesk.exe --service-uninstall
```

</details>

If **Remote Windows service unavailable** appears, check installation and service status on the host. Ordinary desktop connections remain available, while control of protected screens is limited.

<a id="self-hosting"></a>

## Self-hosting

Host your own signaling and TURN services, then enter their connection details under **☰ → Settings → General → Self-Hosted Config**. Enable the same server configuration on both the controller and host.

- [Self-hosting guide](SELF_HOSTING_EN.md): current Compose deployment, client settings, certificate trust, and troubleshooting.
- [CrossDesk Server](https://github.com/kunkundi/crossdesk-server): server source and release configuration.
- [CrossDesk Web Client](https://github.com/kunkundi/crossdesk-web-client): browser source and deployment instructions.

<p align="center">
  <img src="images/desktop-self-hosted-en.png" width="720" alt="Self-hosted server settings" />
</p>

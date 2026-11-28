# Farlink 总体架构

桌面入口在 `apps/desktop/src/app/main.cpp`，媒体引擎在 `deps/submodules/minirtc`。本页从一次连接追到视频呈现、音频播放和输入处理。历史测量与测试条件见 [FARLINK.md](FARLINK.md) 和 [farlink/GAP.md](farlink/GAP.md)。

## 1. 阅读路径

按下面顺序读，先建立入口、会话和媒体路径的对应关系。

| 顺序 | 入口 | 关注点 |
| --- | --- | --- |
| 1 | [`main.cpp`](../apps/desktop/src/app/main.cpp) | 单实例、LAN 命令行、Windows 服务、Linux 无头、应用启动分支 |
| 2 | [`render.cpp`](../apps/desktop/src/gui/render.cpp) → [`gui_application.cpp`](../apps/desktop/src/gui/application/gui_application.cpp) | Slint 外壳、16 ms Tick、窗口和视频呈现器生命周期 |
| 3 | [`gui_runtime.cpp`](../apps/desktop/src/gui/runtime/gui_runtime.cpp) | 常驻 Peer、配置快照、设备管理器和功能模块的装配 |
| 4 | [`connection_runtime.cpp`](../apps/desktop/src/gui/runtime/connection_runtime.cpp) / [`lan_runtime.cpp`](../apps/desktop/src/gui/runtime/lan_runtime.cpp) | ID 连接和 LAN 直连如何落到 MiniRTC |
| 5 | [`peer_event_handler.cpp`](../apps/desktop/src/gui/runtime/peer_event_handler.cpp) | MiniRTC 回调如何分发给媒体、输入和业务模块 |
| 6 | [`session_device_manager.cpp`](../apps/desktop/src/gui/features/devices/session_device_manager.cpp) | 采集、编码前送帧、音频播放的真实入口 |

桌面 GUI 的更细目录规则、状态归属和依赖限制见 [GUI 架构](gui-architecture.md)。

## 2. 产物与代码路径

仓库同时包含已发布桌面端、可构建但未随本 fork 发布的目标，以及共享给移动端和 CLI 的库。先分清这三类，避免把“源码存在”当成“当前 Release 提供”。下表按当前打包脚本和 Release 产物整理，发布页仍是最终准绳。

| 形态 | 当前是否随 fork Release 发布 | 代码入口或打包脚本 | 说明 |
| --- | --- | --- | --- |
| macOS 桌面端 | 是，Apple Silicon | [`targets.lua`](../apps/desktop/xmake/targets.lua) 的 `farlink`；[`pkg_arm64.sh`](../apps/desktop/scripts/macos/pkg_arm64.sh) | 最低 macOS 14.0；当前发布物为 arm64 |
| Windows 桌面端 | 是，x64 | [`farlink` 目标](../apps/desktop/xmake/targets.lua)；[`farlink_setup.iss`](../apps/desktop/scripts/windows/farlink_setup.iss)、[`build_setup.ps1`](../apps/desktop/scripts/windows/build_setup.ps1) | 便携 ZIP 与当前用户 Inno Setup 安装器使用同一组文件；安装器写入 `%LOCALAPPDATA%\Programs\Farlink`。服务与虚拟显示驱动由用户另行启用。 |
| Windows 登录前服务 | 随 Windows 桌面端 | [`service_host.cpp`](../apps/desktop/src/platform/windows/service/service_host.cpp)；入口分支在 [`main.cpp`](../apps/desktop/src/app/main.cpp) | `farlink_service` 目标；SYSTEM 会话与用户桌面通过本地管道衔接 |
| Linux 桌面端 | 构建路径存在，当前 fork Release 未发布 | [`package_deb.sh`](../apps/desktop/scripts/linux/package_deb.sh)、[`pkg_amd64.sh`](../apps/desktop/scripts/linux/pkg_amd64.sh) | X11、Wayland/PipeWire、DRM 后端都在源码内 |
| Linux 无头控制台 | 否，属于 Linux 桌面构建路径 | [`headless_console.h`](../apps/desktop/src/platform/linux/headless/headless_console.h) | 不走 Slint 主窗口，仍复用同一运行时 |
| 终端 CLI | 独立 npm 包，不随桌面安装包 | [`apps/cli/main.cpp`](../apps/cli/main.cpp)、[`apps/cli/xmake.lua`](../apps/cli/xmake.lua) | `--CROSSDESK_BUILD_CLI=y`；默认只读、静音 |
| iOS / Android / 鸿蒙移动端 | 源码内支持，当前 fork Release 不提供移动安装包 | [iOS Bridge](../apps/ios/CrossDeskMobile/Bridge/CrossDeskRTCBridge.mm)、[Android bridge](../apps/android/native/rtc_bridge.cpp)、[鸿蒙会话](../apps/harmony/native/mobile_session.cpp) | 共享 `libs/controller`；移动端只做控制端，不监听 LAN |
| 鸿蒙 PC（开发版） | 否 | [`apps/harmony/desktop-port`](../apps/harmony/desktop-port) | 控制/被控都走桌面端口，DevEco 构建，未进入当前桌面安装包 |
| Web 客户端 | fork 不运营、不发布 | MiniRTC 的 [`datachannel_connection.cpp`](../deps/submodules/minirtc/src/pc/datachannel_connection.cpp) 提供 WebRTC 适配 | 仓库里没有 Web 前端；浏览器路径按 ID 模式接入 |
| MCP 宿主集成 | 独立 npm 插件，不随桌面安装包 | [`apps/mcp`](../apps/mcp) | 通过 CLI/自动化桥接操作远端 |

桌面端和 CLI 共享的部分要保持边界清楚：

- [`libs/wire`](../libs/wire/include) 是线上契约，桌面、CLI、iOS 和移动端都依赖它。它不能反向依赖桌面 GUI 或操作系统头文件。
- [`libs/controller`](../libs/controller/include/controller_session.h) 是控制端会话逻辑，CLI、iOS、Android、鸿蒙共用。移动端直接连接入口在 [`mobile_direct_connection.h`](../libs/controller/include/mobile_direct_connection.h)。
- [`libs/terminal`](../libs/terminal/include/terminal_renderer.h) 只服务终端渲染。

## 3. 进程与入口

```mermaid
flowchart LR
    MAIN["桌面 main.cpp"] --> GUI["Render → GuiApplication"]
    SVC["Windows farlink_service"] --> HOST["farlink --unattended-host"]
    MAIN --> HEAD["Linux RunWithLinuxDisplay"]
    MAIN --> AUX["--wol / 维护命令"]
    GUI --> RT["GuiRuntime"]
    RT --> SESS["RemoteSession / PeerEventHandler"]
    RT --> MINI["MiniRTC Peer"]
    HEAD --> RT
    HOST --> RT
    CLI["apps/cli/main.cpp"] --> CTRL["libs/controller"]
    MOBILE["iOS / Android / 鸿蒙"] --> CTRL
    CTRL --> MINI
    MINI --> NET["WSS + ICE / DTLS / SRTP"]
```

`--wol` 与服务维护命令在 GUI 启动前处理。`--lan-connect` 解析地址后进入桌面会话。普通启动路径从 `RunApplication` 经 `Render` 进入 `GuiApplication::Run`。

`GuiApplication` 负责 Slint 窗口、事件循环、16 ms `Tick()` 和退出清理。它不实现连接协议。连接、会话、设备和功能模块由 `GuiRuntime` 协调。

## 4. 顶层模块

```mermaid
flowchart TD
    UI["gui/application<br/>Slint 外壳"] --> RUNTIME["gui/runtime<br/>协调层"]
    UI --> RENDER["gui/rendering<br/>Slint ↔ 原生渲染"]
    RUNTIME --> FEATURES["gui/features<br/>设备 / 输入 / 文件 / 剪贴板 / 设置"]
    RUNTIME --> EVENTS["PeerEventHandler<br/>MiniRTC 回调"]
    RUNTIME --> LAN["network/lan<br/>本地信令 + WSS"]
    RUNTIME --> PEER["MiniRTC<br/>托管信令 / 直连 Peer"]
    EVENTS --> FEATURES
    LAN --> PEER
    PEER --> MEDIA["RTP / FEC / RTX / pacer<br/>ICE / DTLS / SRTP"]
    FEATURES --> PLATFORM["platform 目录<br/>采集 / 渲染 / 输入 / 托盘 / 服务"]
    RENDER --> PLATFORM
```

| 目录 | 职责 | 不应该放什么 |
| --- | --- | --- |
| [`apps/desktop/src/app`](../apps/desktop/src/app) | 进程入口、命令行、单实例与守护进程分支 | 连接状态、面板逻辑 |
| [`gui/application`](../apps/desktop/src/gui/application) | Slint 窗口、回调绑定、状态同步、退出顺序 | 协议实现、文件传输细节 |
| [`gui/runtime`](../apps/desktop/src/gui/runtime) | 连接、会话、Peer 回调、平台运行时装配 | Slint 控件、具体平台 API |
| [`gui/rendering`](../apps/desktop/src/gui/rendering) | Slint 与原生视频呈现器的桥 | 编解码、网络 |
| [`gui/features`](../apps/desktop/src/gui/features) | 设备、输入、文件、剪贴板、设置 | 窗口生命周期 |
| [`network/lan`](../apps/desktop/src/network/lan) | LAN 发现、TLS/WSS、认证、直连协商 | 界面状态 |
| [`screen_capturer`](../apps/desktop/src/screen_capturer) / [`speaker_capturer`](../apps/desktop/src/speaker_capturer) | 平台采集接口与工厂 | 编码、传输 |
| [`device_controller`](../apps/desktop/src/device_controller) | 键鼠注入接口 | 输入排队与网络 |
| [`platform`](../apps/desktop/src/platform) | 各系统的采集、渲染、输入、权限、服务 | 跨平台业务规则 |
| [`libs/wire`](../libs/wire/include) | 线上字段、流名、能力位 | 平台 API、GUI 状态 |
| [`deps/submodules/minirtc`](../deps/submodules/minirtc) | 信令、ICE、RTP、编解码、播放缓冲 | 产品策略、界面 |

依赖方向保持向下：公开入口 → 应用层 → 运行时 → 功能模块 → 底层库。功能模块不要反向依赖具体窗口或工具栏。

## 5. 控制面

控制面解决三件事：本机是谁、对端在哪里、谁有权控制谁。媒体数据不走 WSS。

### 5.1 身份与凭据

| 用途 | 存储与算法 | 代码 |
| --- | --- | --- |
| ID 模式登录 | 设备私钥保存在缓存目录的 `identity.json`；登录挑战用 Ed25519 签名，协议域 `crossdesk.device-login.v1` | [`trusted_devices.h`](../apps/desktop/src/gui/runtime/trusted_devices.h)、[`device_login.cpp`](../apps/desktop/src/gui/runtime/device_login.cpp)、[`device_identity_store.h`](../apps/desktop/src/gui/runtime/device_identity_store.h) |
| ID 模式连接密码 | 由服务端校验目标设备密码；本机只保存近期记录中用户选择记住的密码 | [`connection_runtime.cpp`](../apps/desktop/src/gui/runtime/connection_runtime.cpp)、[`thumbnail.cpp`](../apps/desktop/src/thumbnail/thumbnail.cpp) |
| LAN 直连密码 | 6 位 ASCII 字母或数字；Argon2id 验证记录，另有本机加密副本用于界面显示和重启恢复 | [`lan_password.h`](../apps/desktop/src/network/lan/lan_password.h)、[`lan_identity.h`](../apps/desktop/src/network/lan/lan_identity.h) |
| 可信设备 | 应用层挑战签名，协议域 `crossdesk.device-trust.v1`；名单只存公钥、名称和 ID | [`trusted_devices.h`](../apps/desktop/src/gui/runtime/trusted_devices.h)、[`device_trust_runtime.cpp`](../apps/desktop/src/gui/runtime/device_trust_runtime.cpp) |

ID 登录和可信设备认证复用同一份设备私钥，用不同协议域区分用途。LAN 直连不复用设备 ID，也不做历史证书信任，密码通过 TLS 内提交，被控端本地验证。

详细字段、限流和证书规则见 [连接架构](connection-architecture.md) 第 4 节。

### 5.2 ID 模式：托管信令

ID 模式依赖外部信令服务。fork 不运营服务器，也不带默认地址。设置页为空时 ID 模式不可用。

```mermaid
sequenceDiagram
    participant C as 控制端
    participant S as 信令服务
    participant H as 被控端
    H->>S: 常驻 Peer 登录，保持在线
    C->>S: 常驻 Peer 登录，必要时探测目标在线
    C->>S: 会话 Peer 以 C-本机ID 登录
    C->>S: Join(目标ID@密码)
    S->>H: user_join_transmission
    H->>S: offer + ICE 配置
    S->>C: offer
    C->>S: answer + candidates
    S->>H: answer + candidates
    Note over C,H: ICE 选路，P2P 或 TURN
    Note over C,H: 本图为支持音视频及数据 SRTP 的双方，旧端协商见连接架构 §4.1
```

关键代码：

- 常驻 Peer 和参数快照：[`GuiRuntime::CreateConnectionPeer`](../apps/desktop/src/gui/runtime/gui_runtime.cpp)。
- 单次会话 Peer 和控制端登录：[`GuiRuntime::ConnectTo`](../apps/desktop/src/gui/runtime/connection_runtime.cpp)。
- 登录挑战、签名和重连令牌替换：[`PeerEventHandler::OnSignalExchange`](../apps/desktop/src/gui/runtime/peer_event_handler.cpp)、[`DeviceLogin::Exchange`](../apps/desktop/src/gui/runtime/device_login.cpp)。
- MiniRTC 登录、Join、会话 Peer 管理：[`peer_connection.cpp`](../deps/submodules/minirtc/src/pc/peer_connection.cpp)。
- WSS 连接、心跳和重连：[`ws_client.cpp`](../deps/submodules/minirtc/src/ws/ws_client.cpp)。
- 浏览器适配：[`datachannel_connection.cpp`](../deps/submodules/minirtc/src/pc/datachannel_connection.cpp)。

控制端会同时保留常驻 Peer 和会话 Peer。常驻 Peer 负责在线状态和被发现；会话 Peer 以 `C-<本机ID>` 登录，只承载一次目标连接。不要把信令重连当成新建远控会话。信令服务端实现不在本仓库，消息字段以独立的 [crossdesk-server](https://github.com/kunkundi/crossdesk-server) 项目为准。

### 5.3 LAN 直连：本地信令

LAN 模式把信令搬到了被控端本机。控制端连接 `IP:端口` 的 WSS，密码在被控端验证，随后双方在同一 WSS 上交换 SDP 和 ICE 候选，媒体走 `HostOnly` UDP。

```mermaid
sequenceDiagram
    participant C as 控制端 SessionManager
    participant H as 被控端 SessionManager
    participant CP as 控制端 MiniRTC
    participant HP as 被控端 MiniRTC
    C->>H: TLS 1.3 / WSS /crossdesk/lan/v2
    C->>H: auth(request_id, password, capabilities)
    H->>H: 限流 + Argon2id 异步验证
    H-->>C: auth_result(session_id, peer ids)
    H->>HP: InitDirectPeer + StartDirectSession(false)
    C->>CP: InitDirectPeer + StartDirectSession(true)
    CP-->>C: offer / candidate
    C->>H: offer / candidate
    H->>HP: ReceiveDirectSignal
    HP-->>H: answer / candidate
    H->>C: answer / candidate
    C->>CP: ReceiveDirectSignal
    Note over CP,HP: HostOnly ICE → DTLS → SRTP
    CP->>HP: 加密控制数据
    HP-->>CP: 加密画面与音频
```

关键代码：

- 启动监听和连接入口：[`GuiRuntime::InitializeLan`](../apps/desktop/src/gui/runtime/lan_runtime.cpp)、[`GuiRuntime::ConnectLan`](../apps/desktop/src/gui/runtime/lan_runtime.cpp)。
- 会话状态机、认证、消息排序：[`lan_session_manager.cpp`](../apps/desktop/src/network/lan/lan_session_manager.cpp)。
- WSS/TLS 传输和单网络线程：[`lan_transport.h`](../apps/desktop/src/network/lan/lan_transport.h)。
- 密码验证与限流：[`lan_password.cpp`](../apps/desktop/src/network/lan/lan_password.cpp)、[`lan_auth_limiter.h`](../apps/desktop/src/network/lan/lan_auth_limiter.h)。
- UDP 发现信标：[`lan_discovery.h`](../apps/desktop/src/network/lan/lan_discovery.h)。发现只广播存在性，不代替密码认证。
- 直连 ICE 策略与候选校验：[`direct_ice_policy.h`](../deps/submodules/minirtc/src/ice/direct_ice_policy.h)。
- 直连 Peer 生命周期：[`direct_peer.cpp`](../deps/submodules/minirtc/src/pc/direct_peer.cpp)。

每个 LAN 会话拥有独立 Direct Peer，内部 ID 使用 `lan/` 前缀。SessionManager 的公开方法在 GUI 线程运行，Transport 只有一个 Asio 网络线程，回调只提交有界事件。WSS 的 TLS 只保护认证和协商，画面与音频的加密由 DTLS/SRTP 负责，两条路径不要混为一谈。

### 5.4 可信设备

可信设备限制是应用层授权，不改变 MiniRTC 传输。被控端为每次新会话生成随机挑战，控制端在可靠数据通道上返回签名，被控端同时校验签名和本地名单中的公钥。

入口在 [`device_trust_runtime.cpp`](../apps/desktop/src/gui/runtime/device_trust_runtime.cpp)，消息经 [`peer_data_callbacks.cpp`](../apps/desktop/src/gui/runtime/peer_data_callbacks.cpp) 的 `control_data` 流进入。关闭限制时保留原连接行为；开启时未完成证明的会话拿不到控制权限。

### 5.5 会话状态与关闭顺序

`RemoteSession` 保存一次远端连接的 Peer、媒体状态、控制状态和统计对象。`PeerEventHandler` 是 MiniRTC 回调和 GUI 运行时之间的统一适配层。

每个 Peer 的 `SessionCallbackGate` 在回调进入时计数，关闭时先拒绝新回调，再等待运行中的回调退出。Peer 的销毁不在网络回调里直接执行：会话先标记关闭、取消传输、关闭 WSS，由后台任务排空后再调用 `MiniRtcDestroyPeer`。

关闭顺序的代码在 [`session_lifecycle.h`](../apps/desktop/src/gui/runtime/session_lifecycle.h)、[`session_lifecycle.cpp`](../apps/desktop/src/gui/runtime/session_lifecycle.cpp) 和 [`connection_runtime.cpp`](../apps/desktop/src/gui/runtime/connection_runtime.cpp) 的 `CloseRemoteSession` / `HandleSessionCleanup`。

## 6. 媒体面

### 6.1 视频发送

```mermaid
flowchart LR
    CAP["平台采集<br/>SCK / WGC / DXGI / PipeWire"] --> FRAME["MiniRtcVideoFrame<br/>native 或 NV12"]
    FRAME --> ADMIT["SendVideo 准入<br/>暂停 / 码率 / 传输就绪"]
    ADMIT --> SCALE["缩放与分辨率自适应"]
    SCALE --> ENC["VideoToolbox / WMF / NVENC / 软编"]
    ENC --> PKT["RTP 打包 + FEC + RTX"]
    PKT --> PACE["PacedSender<br/>拥塞控制 / 优先级"]
    PACE --> ICE["ICE / DTLS / SRTP"]
```

1. **采集。** `SessionDeviceManager::InitializeScreenCapturer` 创建平台采集器，启动后按帧回调。macOS 走 ScreenCaptureKit，Windows 走 WGC/DXGI，Linux 走 X11、PipeWire 或 DRM。采集帧优先携带平台原生句柄，CPU NV12 是回退。
2. **送帧。** 采集回调构造 `MiniRtcVideoFrame`，按显示器流 ID 发给每个已授权会话。发送前设置 `captured_timestamp`，用于接收端还原采集时刻。
3. **准入与自适应。** `IceTransportController::SendVideo` 检查暂停、码率耗尽和传输就绪，然后进入缩放、编码队列和编码器。分辨率、帧率和编码吞吐策略在 minirtc 内，相关文件是 [`video_adaptation_policy.h`](../deps/submodules/minirtc/src/media/resolution_adapter/video_adaptation_policy.h)、[`encoder_throughput_ceiling.h`](../deps/submodules/minirtc/src/transport/encoder_throughput_ceiling.h)。
4. **编码。** 编码器由 [`video_encoder_factory.cpp`](../deps/submodules/minirtc/src/media/video/encode/video_encoder_factory.cpp) 选择。macOS 用 VideoToolbox，Windows 用 WMF 或 NVENC，Linux 用 NVENC 或软件编码。编码完成回调进入 RTP 发送。
5. **打包与修复。** [`VideoChannelSend::SendVideo`](../deps/submodules/minirtc/src/transport/channel/video_channel_send.cpp) 负责 RTP 分包、FEC 和 RTX。FEC 策略在 [`fec_adaptation_controller.h`](../deps/submodules/minirtc/src/fec/fec_adaptation_controller.h)，线格式在 [`rtp_fec.h`](../deps/submodules/minirtc/src/fec/rtp_fec.h)；NACK 在 [`nack_requester.h`](../deps/submodules/minirtc/src/qos/nack_requester.h)。
6. **Pacer。** [`PacedSender`](../deps/submodules/minirtc/src/transport/paced_sender/paced_sender.cpp) 按拥塞控制给出的预算发车，队列优先级为音频、音频 RTX、视频 RTX、视频/FEC、padding。桌面音频实际走独立 RTP 发送器，不经过这里。拥塞控制在 [`congestion_control.h`](../deps/submodules/minirtc/src/qos/congestion_control.h)。
7. **传输。** [`IceTransport`](../deps/submodules/minirtc/src/transport/ice_transport.cpp) 负责 ICE、DTLS 和 SRTP。ID 模式按服务端配置选 P2P 或 TURN；LAN 模式只收集指定本机地址的 host 候选。

### 6.2 视频接收与呈现

```mermaid
flowchart LR
    ICE["ICE / SRTP"] --> RX["RtpVideoReceiver<br/>重组 / FEC / NACK"]
    RX --> PLAY["VideoPlayoutBuffer<br/>目标延迟"]
    PLAY --> DEC["VideoToolbox 直接提交 / 解码任务队列"]
    DEC --> CB["OnReceiveVideoBuffer"]
    CB --> PREVIEW["桌面墙预览<br/>离 UI 线程转换"]
    CB --> RENDER["原生 Metal / OpenGL 呈现器"]
    CB --> PRES["CPU 回退 → SlintVideoPresenter"]
```

- RTP 重组、FEC 恢复和 NACK 在 [`rtp_video_receiver.cpp`](../deps/submodules/minirtc/src/transport/channel/rtp_video_receiver.cpp)。完整帧进入 [`VideoPlayoutBuffer`](../deps/submodules/minirtc/src/media/video/playout/video_playout_buffer.h)，按自适应目标延迟投放。
- 解码准入在 [`IceTransportController::OnReceiveCompleteFrame`](../deps/submodules/minirtc/src/transport/ice_transport_controller.cpp)。解码后端由 [`video_decoder_factory.cpp`](../deps/submodules/minirtc/src/media/video/decode/video_decoder_factory.cpp) 选择。
- 解码完成回调进入 [`PeerEventHandler::OnReceiveVideoBuffer`](../apps/desktop/src/gui/runtime/peer_media_callbacks.cpp)。桌面墙预览在这里离 UI 线程转换，普通会话直接交给呈现器。
- 呈现器契约在 [`video_renderer.h`](../apps/desktop/src/platform/video_renderer.h)，Slint 桥在 [`slint_video_presenter.h`](../apps/desktop/src/gui/rendering/slint_video_presenter.h)。macOS 使用 [`metal_video_renderer.h`](../apps/desktop/src/platform/macos/gui/metal_video_renderer.h)，Windows/Linux 使用 [`opengl_video_renderer.h`](../apps/desktop/src/platform/common/gui/opengl_video_renderer.h)。

macOS 的 Metal 渲染器把呈现放到独立的 user-interactive 队列，主线程只做几何检查和帧通知。OpenGL 路径依附 Slint 的渲染上下文。

### 6.3 音频

- 采集：`SpeakerCaptureController` 串行化平台采集。macOS 用 ScreenCaptureKit 音频，Windows 用 WASAPI 环回，Linux 用平台音频后端。
- 编码：48 kHz PCM 按 10 ms 帧进入 Opus 编码器，单声道 960 字节，立体声 1920 字节。
- 发送：[`AudioChannelSend`](../deps/submodules/minirtc/src/transport/channel/audio_channel_send.cpp) 使用独立 RTP 发送器和自己的时间戳生成器，不经过视频 pacer。
- 接收：[`RtpAudioReceiver`](../deps/submodules/minirtc/src/transport/channel/rtp_audio_receiver.cpp) 先经过 [`AudioJitterBuffer`](../deps/submodules/minirtc/src/media/audio/jitter/audio_jitter_buffer.h)，再解码。
- 播放：`SessionDeviceManager::PushAudio` 把 PCM 推入 SDL 流，[`audio_output_trim.h`](../apps/desktop/src/gui/features/devices/audio_output_trim.h) 把播放队列限制在 150 ms，超出时丢最旧数据。

### 6.4 输入

控制端把键鼠事件转成 `RemoteAction`，由 [`RemoteInputDispatcher`](../apps/desktop/src/gui/features/input/remote_input_dispatcher.h) 按会话串行化。连续移动会合并，每控制器最多 128 条待处理事件；队列溢出时丢弃并记录，不阻塞 UI。

线上格式有两类：

- 可靠流：点击、滚轮、按键、组合键。MiniRTC 的可靠数据通道用 KCP，发送后立即 flush，避免交互多等一个更新周期。
- 不可靠流：鼠标移动，以及按对端能力选择不可靠发送的光标更新。发送失败时回退到可靠的 `mouse` 流，避免旧端完全丢失光标反馈。

二进制输入帧由 [`input_wire.h`](../libs/wire/include/input_wire.h) 定义，带序号和会话世代；旧 JSON 路径仍在，供兼容端使用。被控端在 [`peer_data_callbacks.cpp`](../apps/desktop/src/gui/runtime/peer_data_callbacks.cpp) 解码，经 `GuiRuntime::ApplyRemoteInput` 进入平台 [`DeviceController`](../apps/desktop/src/device_controller/device_controller.h)。

游戏模式的相对鼠标、按键卡住保护和修饰键恢复都在 `gui/features/input` 与平台输入目录内，入口仍是同一条 dispatcher。

### 6.5 数据通道

流名是线上契约，统一在 [`stream_names.h`](../libs/wire/include/stream_names.h)。

| 流 | 可靠性 | 用途 |
| --- | --- | --- |
| `control_audio` | RTP 音频 | 远端声音 |
| `data` | 不可靠 | 鼠标移动、部分光标更新等可丢消息 |
| `mouse` / `keyboard` | 可靠 KCP | 点击、按键 |
| `control_data` | 可靠 KCP | 可信设备证明、会话控制、能力交换 |
| `file` / `file_feedback` | 可靠 KCP | 文件内容与确认 |
| `clipboard` | 可靠 KCP | 文本和图片剪贴板 |
| `clipboard_files` | 可靠 KCP | 文件剪贴板 |
| `port_forward` | 可靠 KCP | 回环端口转发 |
| `data-stream` | 可靠 | 浏览器控制通道 |

业务分发在 [`peer_data_callbacks.cpp`](../apps/desktop/src/gui/runtime/peer_data_callbacks.cpp)。文件队列在 [`file_transfer_manager.h`](../apps/desktop/src/gui/features/file_transfer/file_transfer_manager.h)，剪贴板在 [`clipboard_controller.h`](../apps/desktop/src/gui/features/clipboard/clipboard_controller.h)，端口转发在 [`port_forward_runtime.cpp`](../apps/desktop/src/gui/runtime/port_forward_runtime.cpp)。

LAN 会话在加密就绪前可能已有少量控制消息到达。运行时用有界 `early_data` 队列暂存，授权后按序放行；其他业务数据不因排队提前获得授权。

## 7. 线程与资源边界

| 执行体 | 跑什么 | 约束 |
| --- | --- | --- |
| GUI 主线程 | Slint 事件循环、`GuiApplication::Tick`、`GuiRuntime` 公开操作、LAN SessionManager | 不做阻塞密码计算、Peer 准备或大帧转换 |
| GUI 后台任务 | 连接 Peer 清理、会话清理、密码计算、Peer 准备 | 每个 LAN 管理器最多 2 个认证任务、2 个准备任务 |
| LAN Transport | 一个 Asio 线程，负责 TLS/WSS、监听、连接和收发 | 回调只提交有界事件，不调用 MiniRTC，不销毁 Peer |
| MiniRTC 信令 | WSS endpoint 线程、回调分发线程、心跳线程、重连线程 | 回调必须快速返回，不能阻塞网络线程 |
| MiniRTC ICE | 每个 Peer 的 ICE worker | Peer 的销毁要排空该 worker 后再执行 |
| MiniRTC 接收 | `RtpVideoReceiver` 的 `ThreadBase`、播放缓冲；数据通道另有 KCP 定时器 | 播放缓冲按 deadline 缩短等待 |
| MiniRTC 解码 | 直接提交或解码任务队列，常规在途上限 2 帧 | 硬件回调释放名额。超时后允许一个关键帧恢复任务。 |
| MiniRTC 发送 | 编码队列、异步编码器回调、pacer 任务、FEC flush | 帧准入和丢帧归因都在发送路径 |
| 平台采集 | SCK / WGC / DXGI / PipeWire 自己的线程或队列 | 采集回调不等待 UI，不持有会话生命周期 |
| 平台渲染 | macOS Metal 渲染队列；OpenGL 跟随 Slint | 原生 surface 的 attach/detach 在主线程 |
| 输入 | `RemoteInputDispatcher` 单 worker | 每控制器 128 条上限，移动合并 |
| 音频 | SDL 播放回调、平台采集线程 | 播放队列上限 150 ms PCM |

LAN 管理器的硬边界：

- 通道总数 24，未认证接入 16。
- 每个来源的昂贵认证工作 60 次/分钟；来源失败 20 次、目标失败 5 次进入 900 秒冷却。
- 同时准入的准备中或已授权会话 8 个。
- 协商消息单条 256 KiB，单会话累计 1 MiB；乱序暂存最多 128 条。
- 这些计数在 SessionManager 内存中，进程重启后清零。

回调生命周期由 `SessionCallbackGate` 管理。任何在 MiniRTC 回调里直接销毁 Peer、关闭窗口或等待 UI 的写法都会破坏关闭顺序。

## 8. 指标与时钟

现有指标能定位瓶颈，但不能当成“用户看到的端到端真值”。读数前先看这张表。

| 指标 | 产生位置 | 它表示什么 | 限制 |
| --- | --- | --- | --- |
| `rtt_ms` | [`MiniRtcNetTrafficStats`](../deps/submodules/minirtc/src/api/minirtc.h) | 最近统计区间内 RTCP RTT 采样的平均值 | `-1` 表示没有有效样本；HUD 另做三次中位数和 3 秒过期 |
| 平滑 RTT（HUD） | [`ConnectionLatencyStats`](../apps/desktop/src/gui/runtime/connection_latency.h) | 最近三次有效 RTT 的中位数 | 超过 3 秒没有新样本就显示不可用 |
| 解码 fps | [`ReceivedVideoStats`](../apps/desktop/src/gui/runtime/received_video_stats.h) | 解码回调交付帧率 | 不是显示帧率，后台窗口也会计入 |
| 呈现 fps | [`VideoLatencyStats`](../apps/desktop/src/gui/rendering/video_latency.h) | 真实 `MarkPresented` 计数 | 依赖渲染后端能报告 presentation；部分路径只能报 GPU 提交 |
| `mapped_capture_to_present_mean_ms` | `VideoLatencyStats::Record` | 将采集时刻映射到接收端单调时钟后，到真实呈现的会话均值 | 同时报告有效样本数。校准依赖双向时延对称，尚未校准时显示 `none`。 |
| `decode_p95_ms` | MiniRTC 接收帧时间戳 | 重组完毕到解码完成，包含播放缓冲、准入等待和解码器处理 | 最近 60 个有效样本，适合与播放缓冲目标对照。 |
| 渲染耗时 | `VideoLatencyStats` | 接收回调到呈现端点 | GPU 完成或提交只算估计，不等于光子到达屏幕 |
| 播放目标延迟 | [`VideoPlayoutBuffer`](../deps/submodules/minirtc/src/media/video/playout/video_playout_buffer.h) | 当前自适应目标，不是单帧实际等待 | `-1` 表示禁用或无视频，`0` 是合法的零抖动直通 |
| 帧间呈现间隔 | `VideoLatencyStats` 的累计分布 | 同一流两次真实呈现之间的本地单调时间 | 静态画面本来就会拉长间隔，不能直接当卡顿 |
| 网络码率/丢包 | [`IOStatistics`](../deps/submodules/minirtc/src/statistics/io_statistics.h) | 最新报告区间的码率和丢包比例 | RTP 包计数自统计对象创建起累计；码率是区间值 |
| 发送阶段计数 | `MiniRtcNetTrafficStats` 的 `video_*` 字段 | 采集输入、码率丢帧、CWND 丢帧、pacer 拒绝、编码队列丢弃 | 只解释“提交到编码”的差额，不覆盖编码器内部丢帧 |

时钟边界：

- [`SystemClock`](../deps/submodules/minirtc/src/common/clock/system_clock.cpp) 以本地单调时钟为主，构造时采样一次 UTC 偏移，再换算 NTP。它不提供跨机器共享的墙上时钟。
- 视频接收端的采集时间来自 [`RemoteCaptureTimeEstimator`](../deps/submodules/minirtc/src/rtp/rtp_packet/remote_capture_time_estimator.h)。它用匹配的 RTT 交换估计偏移，默认上下行对称。路径不对称时，采集到呈现会被低估或高估。
- 映射要求至少 3 个发送端样本，并在 5 秒内保持有效；冷启动、长停顿或时钟跳变后，采集时间会暂时不可用。
- `VideoLatencyStats` 的 `capture_valid` 还要求采集时间不晚于本地时间且差值不超过 5 秒。映射失败时，呈现 cadence 仍继续统计，只是没有采集到呈现的样本。
- [`VideoFrameStage`](../apps/desktop/src/gui/rendering/video_latency.h) 的 `presented` 与 `gpu_completed` 分开计数。`MarkEstimated` 记录的是提交或 GPU 完成，不能和真实呈现混在一起。
- 解码和渲染耗时使用固定 60 个样本的滚动窗口，HUD 约每秒刷新一次。单帧尖峰会被窗口平滑，排障时要同时看最大值和阶段计数。
- `inter_present_gap` 只用本地单调时钟，衡量两次呈现的间隔。它不是采集到光子延迟，也不判断用户是否感到卡顿。

因此，回环或单机实验里的数字不能直接外推到 WAN、TURN 或跨设备时钟场景。对外发布测量结果时，同时写明拓扑、时钟来源和指标口径。

## 9. 改代码时放哪里

| 改动 | 位置 |
| --- | --- |
| 新窗口、面板、对话框 | `gui/ui/*.slint`，回调绑定放 `gui/application/` |
| 新连接入口或会话状态 | `gui/runtime/`，不要塞进 Slint 文件 |
| 新业务功能 | `gui/features/<domain>/`，用 Manager/Controller 持有状态 |
| 新线上字段 | `libs/wire/include/`，同时更新桌面、CLI、移动端的消费点 |
| 新平台能力 | `platform/<os>/`，接口放 `platform/` 顶层 |
| MiniRTC 传输、编解码、播放缓冲 | `deps/submodules/minirtc`，按子模块自己的构建和测试流程 |
| LAN 协议、认证、发现 | `network/lan/` |
| 打包、签名、发布 | macOS 脚本在 `apps/desktop/scripts/macos/`；Windows 使用 [`farlink_setup.iss`](../apps/desktop/scripts/windows/farlink_setup.iss) 与 [`build_setup.ps1`](../apps/desktop/scripts/windows/build_setup.ps1)，签名模板为 [`signpath-installer.xml`](../apps/desktop/scripts/windows/signpath-installer.xml)；发布页见 [GitHub Releases](https://github.com/R0smontis/farlink/releases) |

具体目录规则和状态归属见 [GUI 架构](gui-architecture.md)。线上能力位、帧率档位和流名属于兼容契约，改动前先读 [FARLINK.md](FARLINK.md) 第 3 节和 [FORK_CHANGES.md](FORK_CHANGES.md)。

## 10. 文档地图

| 文档 | 用途 |
| --- | --- |
| [docs/README.md](README.md) | 用户和构建文档的总入口 |
| [connection-architecture.md](connection-architecture.md) | ID / LAN 拓扑、认证、候选、端口和关闭顺序的完整说明 |
| [gui-architecture.md](gui-architecture.md) | `apps/desktop/src/gui` 的目录、状态和依赖规则 |
| [FARLINK.md](FARLINK.md) | 构建、运行、权限、实测结果和已知限制 |
| [FORK_CHANGES.md](FORK_CHANGES.md) | GPL/LGPL 要求的修改声明和文件级变更摘要 |
| [farlink/GAP.md](farlink/GAP.md) | 与商业产品的能力差距、历史测量轮次和未验证项 |
| [farlink/BENCHMARK.md](farlink/BENCHMARK.md) | 商业产品对标维度和公开能力线索 |
| [BUILD.md](BUILD.md) / [BUILD_EN.md](BUILD_EN.md) | 各平台构建、打包、签名 |
| [USER_GUIDE.md](USER_GUIDE.md) / [USER_GUIDE_EN.md](USER_GUIDE_EN.md) | 安装、权限、会话操作 |
| [SELF_HOSTING.md](SELF_HOSTING.md) / [SELF_HOSTING_EN.md](SELF_HOSTING_EN.md) | 自建信令和 TURN |
| [HEADLESS.md](HEADLESS.md) / [HEADLESS_EN.md](HEADLESS_EN.md) | Linux 无头运行 |
| [deskhub.md](deskhub.md) | 桌面墙订阅和带宽接口 |

维护这份文档时，优先更新组件边界和入口链接。功能清单、提交哈希和测量数字放在专门文档里，避免两处漂移。

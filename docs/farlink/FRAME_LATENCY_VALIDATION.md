# Flutter Farlink 改版后的帧延迟对比

当前 Farlink 产品使用 **Flutter**。优先在 Flutter 正式客户端做下述同路径光学对测；两款客户端的 HUD 只作为原始记录。本文没有设备实测数据，未核实改版后所显示的“帧延迟”的起止点、时钟及统计窗口，不能直接相减或算倍数。

## 当前产品：Flutter 终点未测量

- Flutter 的 core snapshot 提供接收视频统计，包括分辨率和接收视频 FPS；那不是显示刷新率或物理呈现 FPS。ABI 视频帧回调没有提供用于“主机到屏幕”测量的采集／呈现时间戳。代码见 [Flutter core snapshot](../../core/farlink_core/src/farlink_core.cpp)。
- macOS 的纹理取帧及 Windows 的 texture-ready 通知、raster callback 都不代表屏幕呈现。Windows 下文的 `Present(0, 0)` 估计属于旧版 Slint，**不可套用到 Flutter**。
- [Flutter 纹理 smoke](../../apps/flutter/tool/native_texture_smoke.md) 可在真机检查尺寸切换、重新显示与注销流程，不是视频流或光学延迟测试。

## 两款软件交叉实测：1920×1080 / 60fps

1. **固定硬件和实际档位。** 同一主机、客户端、显示器、源画面和窗口位置；选同一物理源屏（不在物理／虚拟屏之间切换），两块屏均固定 60Hz，关闭 VRR/HDR，保持相同缩放、亮度和电源模式。流请求设为 1920×1080/60fps，在每段核对实际分辨率、实际视频帧率和是否降档（尽量记录编码／接收帧率及来源）（60Hz 屏幕不证明发送了 60fps）。两侧均可确认时对齐编码格式、硬解、4:2:0 和码率档；不能确认的记 `unknown`，不猜。记录 Farlink 提交、客户端/渲染后端与改版后的构建号。仅运行正在测试的一款，避免并行捕获。
2. **先测同一条有线 LAN 的直连。** Farlink 记录连接详情的直连／中继、端点与 RTT/丢包；用可见连接详情确认，必要时在自己的设备上核对活动视频流的目的端点。没有证据就把路径标为未知。同在 LAN 不自动等于两款都直连。若要复现外网差距，另做一组双方路径匹配的测试（双直连或双中继），记录更换网络、RTT/丢包和档位；不同路径的结果分开报告，不归因给编解码或渲染。两端即使接不同网络，也可放在同一镜头内；不能从两台未经同步的系统时钟跨网络直接相减。
3. **用同一相机记录两块屏。** 源窗口循环播放同一确定性运动背景，以伪随机间隔（例如 250–650ms）变更高对比度、可唯一辨认的编号块。两块屏的标记尽量对齐在相同面板纵向位置和相机同一水平行。固定曝光、焦距和机位，确认两块屏均未镜像到额外的显示设备，使用真实 ≥240fps（检查录像丢帧／插帧，VFR 用实际帧时间）。对每个编号，取主屏和远程画面首次稳定可辨的位置之差：`延迟 ms = (接收录像帧号 − 主屏录像帧号) × 1000 / 相机实际帧率`。用固定规则逐次配对，记录未出现、乱序或不可判读编号，别把它们记为零。保留负差并核查配对；主机有可能捕获已合成画面时，本地对应像素尚未扫出。240fps 每格约 4.17ms，差值量化误差可达约一格，另有滚动快门／曝光／面板扫描差异；要分辨个位数毫秒，优先 ≥480/1000fps 或共用时钟的双光电传感器。这里测的是**主屏像素变化→接收屏像素变化**，不是按键到发光；后者需同一时基观测实体触发点，另开测试。
4. **交替跑，保留每轮样本。** 每轮独立连接，先预热 10 秒并确认档位；Flutter 没有同口径的呈现时延字段，记为 unavailable，不拿 0 填。每轮再采约 60 秒、至少 100 次编号变化。每种路径至少 3 对，随机决定第一轮顺序，后续交替采用 A→B、B→A。每轮同时存档相机片段、编号差值、两款 HUD 原始读数和所见状态。报告每轮 p50/p95、匹配/尝试次数，不只挑最好成绩；波动与量化误差须随结论报告。

记录模板（应用、路径和档位变化另起一行）：

```text
pair,app_build,backend,path_proof,req_WxH_fps,actual_WxH_fps,host_Hz,client_Hz,codec_hw_color,Mbps,RTT_ms,loss_pct,camera_fps,paired,attempted,p50_ms,p95_ms,unmatched_reason,HUD_value_unit_endpoint,evidence
2,Farlink <SHA>,Flutter/macOS,<direct/endpoints>,1920x1080@60,<observed>,60,60,<observed>,<Mbps>,<ms>,<pct>,<fps>,<n>,<n>,<ms>,<ms>,<reason>,<value/ms/presented-or-estimated-or-unavailable>,<log/video>
```

### 解读和 Farlink 传输／解码验证

- 两边光学结果相近但 HUD 不同，优先查定义（不要据此猜内部实现）。路径和档位确认一样、光学差仍复现，再逐段排查 Farlink：源屏变化到取时之前的采集／转换、传输与播放缓冲／准入、解码以及渲染／屏幕。屏幕到采集取时和扫描发光是旧版 Slint HUD 也未覆盖的部分；不能拿混合窗口的差值填补。
- 想隔离 Farlink 的传输／解码，可用仓库现有 xmake [`frame_rate_harness`](../../apps/desktop/tests/frame_rate_harness.cpp) 以本机实际 LAN 地址运行 `--address <LAN-IP> --width 1920 --height 1080 --fps 60 --seconds 60 --codec h265`，各跑 `--jitter-buffer` 和 `--no-jitter-buffer`，每组重新开始。它在同一进程内喂合成帧；`lat_p50_ms` / `lat_p95_ms` / `lat_p99_ms` 到解码器产出，`inter_present` 也是解码产出的间隔。它不测真实屏幕采集、渲染、扫出或双设备路径；即便图案可在解码回调识别，也不能叫光学延迟。

## 历史参考：旧版 Slint 的时钟和端点

本节仅为历史数据释义，以 Farlink `a6ababbc85ced4cd4467af93bcbd4393196ecfd7`、其 MiniRTC 子模块 `34686597cc89c566288fa8ed9a585fb32a691152` 为准。这些 Slint 埋点及后端不代表当前 Flutter 产品，也不属于 Flutter 发布目标。

| 指标或事件 | 从哪里到哪里 | 怎么读 |
| --- | --- | --- |
| Slint HUD 帧延迟；调试日志 `Latency stats: video_ms=… video_samples=… video_endpoint=…` | 主机采集回调在调用 MiniRTC 送入原始帧前取时 → 接收端渲染器的真实呈现事件或估计端点 | 覆盖取时后的发送端排队／编码／发送、传输／重组、接收端等待／解码以及至该渲染端点的时间。起点已晚于屏幕采集交付及此前的处理；终点没有测量屏幕发光。最近 1 秒、最多 240 个样本；只要有真实呈现样本就只平均该类，否则显示估计。静态重绘不应刷新旧帧样本。 |
| `playout_wait_*`、`decode_*` | 帧重组完成取时 → 通过播放缓冲及解码准入、派往解码；派往解码 → 解码器产出 | 两段使用接收端同一时钟。前者包含缓冲、准入和派发前等待；后者是派发至产出的历时，若进入解码任务队列，也包含队列等待，不是硬件纯执行时间。旧后端没有有效派发时间时，`decode` 降级为重组完成→解码产出，`playout_wait` 缺失。 |
| `render_*` | 应用收到已解码帧的回调时刻 → 本帧的呈现或估计端点 | 可能含回调到提交、格式转换／上传、待渲染槽和 UI／调度、渲染器工作以及到端点的等待。不含接收端播放缓冲及解码。真实呈现可替换同帧估计；窗口仍可能含其他帧未获替换的估计。各阶段是独立的最近最多 60 个有效样本，不能相加各 p95 或据此计算端到端占比。 |
| `mapped_capture_samples`、`mapped_capture_to_present_*` | 有效映射的主机取时 → 新帧的真实呈现事件 | 断开时的会话累计指标，不纳入 GPU／提交估计。p95 给出直方图桶的上界（溢出桶用样本最大值），不是精确分位。没有有效同类样本时，计数为 0，延时字段为 `none`。 |
| `inter_present`、`fps_seconds`、`avg_presented_fps` | 接收端本地的呈现间隔、按秒计数或会话平均 | 间隔不是端到端延迟。真实呈现计数不含静态重绘；间隔统计只覆盖首次到末次有效端点，同一流静止不更新也可能出现大间隔，最后一帧之后的静默不纳入（会话平均 FPS 则以首次呈现至断开为分母）。间隔超过 200ms 才记为 freeze。HUD 的 FPS 另有估计／回退，不能当作光学呈现频率或屏幕刷新率。 |
| `First frame presented` | 连接开始／已就绪 → 记录到的首帧呈现事件 | 用于启动排查；不是稳态帧延迟。没有可用的呈现事件时不应拿其他端点冒充；编解码等元数据未齐可推迟该日志。 |

**主客机时钟不同，不能直接相减。** MiniRTC 用至少 3 个 RTP/RTCP 发送者报告样本拟合发送时钟，并用近期最低 RTT 配对探测的时钟偏移换到接收端时钟；该估计假定往返路径近似对称。无校准、过期、时钟跳变、落在接收端未来或超出 5 秒有效窗口等情况会丢弃映射。渲染回调仍可记录本地阶段和呈现间隔，但 HUD 可以没有 `video_ms`（调试日志为 `-1`、`video_samples=0`、`video_endpoint=unavailable`）；没有以接收时刻冒充主机取时的回退。路径不对称会偏移有效的跨主机读数；RTT 或 RTT/2 也不是测得的单向视频传输时间。

旧版 Slint 渲染后端的**最终端点**不同：

- **Slint / macOS Metal**：有效 `MTLDrawable.presentedTime` 经主机时钟转换后作为呈现端点，不以回调到达时刻代替；没有有效时间时，符合条件的 GPU `GPUEndTime` 可以提供估计。提交、GPU 完成、实际呈现是不同事件；真实呈现也不等于外部摄像机看到指定像素变化的时刻。
- **Slint / Windows D3D11 + DirectComposition**：这一版本的估计到视频交换链 `Present(0, 0)` 返回为止，仍可能包含调用期间的等待，但没有得到 DWM／DXGI 扫出时间。Slint OpenGL／CPU 后备路径也使用提交估计。没有 `mapped_capture_to_present` 样本不表示没有画面。

### 旧版 Slint 分段诊断，不适用于 Flutter

- Slint 开着连接详情可在 debug 日志找到约每秒的 `Latency stats`（同时保留 `video_endpoint` 和 `video_samples`）；INFO 构建用 `FARLINK_FRAME_DIAGNOSTICS=1` 启动，使 `Video frame pipeline`、`Video frame cadence`、`Video frame gaps` 用 INFO 等级记录。两组应保持相同 HUD 和诊断设置；要测日志开销，可另开一轮双方普通配置的光学对照。断开后保存 `Session metrics (controller)` 和 `Video render stages (controller)`。主机 debug 日志中 `Capture delivery` 可核对采集回调、跳帧、转发速率及送帧调用历时；转发速率并非实际编码帧率，送帧调用历时也不是采集耗时。
- `receive_to_commit` 从**应用解码回调**到渲染器的 commit 标记；`pre_submit` 到渲染器接受帧，`committed_pending` 是已接受帧在待提交槽的时间，`committed_drawable_wait` 是支持后端记录的 drawable 等待。它们可能重叠、按不同样本计数；没有埋点的后端不表示这段耗时为零。阶段计数支持找丢帧、替换、唤醒或调度迹象，不能仅凭计数断定被遮挡或 GPU 遇到瓶颈。

旧版 Slint 代码索引：主机取时 [session_device_manager.cpp](../../apps/desktop/src/gui/features/devices/session_device_manager.cpp)，应用回调与阶段拆分 [peer_media_callbacks.cpp](../../apps/desktop/src/gui/runtime/peer_media_callbacks.cpp)，[video_latency.h](../../apps/desktop/src/gui/rendering/video_latency.h) 和 [video_latency.cpp](../../apps/desktop/src/gui/rendering/video_latency.cpp)，[Metal](../../apps/desktop/src/platform/macos/gui/metal_video_renderer.mm)／[D3D11](../../apps/desktop/src/platform/windows/gui/d3d11_video_renderer.cpp)。MiniRTC 子模块内的重组、派发取时位于 `src/transport/channel/rtp_video_receiver.cpp`；校准逻辑见 `src/rtp/rtp_packet/remote_capture_time_estimator.h`。

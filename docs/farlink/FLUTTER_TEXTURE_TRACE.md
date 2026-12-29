# Flutter 桌面：解码到纹理读取的测试口径

**离线测试区分解码回调、runner 发布和栅格读取。** 本文后半部分的离线合约以 Farlink `ec40c2ca20d72ff457db30d23aa40dd5b56bf82a` 为基线。下面先说明当前 macOS 客户端的实测指标。

## macOS 真彩画面

macOS 收到 BGRA 真彩画面时使用独立的 Metal 图层，HDR 画面继续按原有的 PQ 路径处理。网络面板的「渲染取帧」统计绘制时取得的新画面。「系统呈现」统计 Core Animation 返回的有效唯一呈现时间，窗口为一秒，额外预留 50 毫秒供回调到达。这段时间只用于统计。重绘、重复时间戳和无效时间戳均不计入。系统未提供时间戳时隐藏此项。

窗口遮挡、显示器刷新率、合成器调度都可能影响两项读数。呈现时间戳不能测量面板扫描与像素响应。普通 Flutter 纹理仍保留原有的取帧统计和兼容回退。

设置 `FARLINK_TRACE_PULLS=1` 启动测试客户端，可在本地日志查看 `Farlink pulls fps` 和 `Farlink presented fps`。两项独立采样，比较时取同一时段的均值。该开关默认关闭。

## 要区分的四个事件

| 事件 | 记录位置（如以后实现隔离试验） | 不代表 |
| --- | --- | --- |
| A `decoded_arrival` | [PeerEventHandler::OnReceiveVideoBuffer](../../apps/desktop/src/gui/runtime/peer_media_callbacks.cpp) 成功找到当前会话后的应用入口，格式转换和交给 CoreVideoBridge 之前。需要在该点绑定试验帧身份，保留到 runner；原有 frame clock 可以参考，但当前 Flutter ABI 不导出它。 | 主机采集、包到达、GPU/解码器纯执行时间。 |
| B `runner_arrival` | Windows 或 macOS 原生 video callback 入口。记录已进入的 cheap count；按注册代关联时，只有已证明由当前 producer/registration 到达的样本可计时。Windows 的 CoreVideoBridge 对 D3D11 帧在此之前已经做了 staging/Map 等读回；Apple CVPixelBuffer 则可借用传入。 | 成功转换、接受或发布。合成 smoke 从这里起，没有 A→B。 |
| C `texture_published` | Windows [VideoTextureState::Submit](../../apps/flutter/windows/runner/farlink_native_plugin.cpp) 在锁中写成功后赋值 `latest_frame_`；macOS [FarlinkTextureMailbox.publish](../../apps/flutter/macos/Runner/FarlinkTextureMailbox.swift) 在锁中成功赋值 `latest`。记录**同一锁下**被发布帧的身份和时刻。 | Windows `MarkTextureFrameAvailable` 返回；Mac `publish` 返回 `false` 也可能已更新帧，只是已有主线程 wake。 |
| D `raster_acquired` | Windows `CopyPixelBuffer` 成功建立实际 RGBA lease，按被 lease 的帧记录；macOS [copyPixelBuffer](../../apps/flutter/macos/Runner/FarlinkVideoTexture.swift) 成功 snapshot/retains 对应的 CVPixelBuffer，在取同一份记录时定位选中的帧。不是每次调用都成功，也可反复读同一帧。 | GPU upload/采样完成、帧提交、DWM/WindowServer 合成、scanout、玻璃到玻璃。Windows release 只是可归还 CPU 输入，Mac texture registry wake 只是通知。 |

由此可分别量 A→B（接收回调、桥接及其预处理）、B→C（runner 校验、锁、转换/拷贝及发布）、C→D（已发布帧到第一次栅格获取）。A→D 只按同帧、四个事件因果顺序一致的完整样本报；各段 P95 不相加。一个已发布但没有 D 的帧可能被覆盖、在不可见窗口没有绘制、在窗口结束后才取到，或只是缺失探针记录，不自动算作掉帧。

## 计数、时钟、身份

1. **只用本地整数单调时钟和同一时基的差值。** Windows 原生用 QPC 及本次进程的频率；macOS 若跨 C++/Swift，要都使用同一 Mach clock API 和同一个 timebase/基准，不把 uptime、continuous clock、`steady_clock` 或 Dart Stopwatch 各自的起点混算。保留 clock domain 和整数 tick，先求差再换算；不能跨进程/重启或不同频率配对。非零跨度落到同一 tick 可测得 0，与时间逆序、缺少端点或无法认领返回 `none` 不同。合成测试整数 ticks/s 仅定义样本口径，不替代 Mac timebase 实现。
2. **以完整来源键关联：`(producer_epoch, registration_epoch, frame_key)`。** producer epoch 跟随实际 core/流的连接代，新的注册/重连不得继承旧 pending 身份；不使用 remote ID、内存指针、Flutter 可复用纹理 ID 或孤立的 sequence 作全局键。当前 CoreVideoBridge 在 [Dispatch](../../core/farlink_core/src/core_video_bridge.h) 才生成序号，两个 desktop runner 丢弃该参数；Windows 的 registry token 只可证明 runner 注册代（不能代替 producer epoch），macOS 目前 callback userdata 为 nil、按 remote ID 查询。对于迟到旧 producer 与同 ID 新注册不能可靠区分的 macOS 路径，**只计 runner/纹理计数，不给该事件拼完整时序**。独立试验如果需要 A→D，应先以同线程明确的 per-frame trace 关联或其他经过验证的入口，把同一个身份从预处理前绑定到实际 runner callback；没有合约就不开这段测量，不改现有 ABI。时间和 frame 顺序分开：按同一 key 定位，不依赖从多个线程导出的日志先后。
3. **先做计数，取样与画面分离。** 若有独立编译的测试入口，以固定容量、只存数字的缓冲记录粗计数：A、B、C、D（区分尝试/成功）、同帧重复 D、时间对不齐/世代不明/缓冲溢出。C 和 D 的样本身份跟实际 backing 或 mailbox snapshot 一起从状态锁中取得；锁外异步输出，禁逐帧格式化、视频数据拷贝或持久化标识。若做稀疏 timing，入口选中同帧才采后续阶段，不额外锁 core 热路径；状态不明或容量满只报告缺失，不补造跨度。记录发布覆盖可单列为“pending 未被 D 获取时被替换”，不代表丢失呈现。正式默认构建没有该入口、计数器、时钟读取或额外通知。
4. **首次读取只计一次。** C 在一代一帧只能出现一次，多个 C 是歧义；即使输入日志乱序，只要 D 与 C 同一时钟、同一完整键且 D 不早于 C，取首个有效 D。可以同时报告重复读取次数，但不会拿重复读充当新帧。对实际 A/B 要单列总数、可配对分母、未配原因和 p50/p95；窗口末尾未取不是 0 ms。

## 最小验证顺序

- 仅运行控制合同：`cd apps/flutter; flutter test test/native_texture_trace_contract_test.dart test/native_texture_smoke_source_test.dart`。前者用显式时钟验证大 tick/短跨度、乱序输入、重复读取、重复或缺失发布、重连复用序号、未知来源与跨时钟拒绝；后者验证合成 producer 和 ABI 参数，不加载 native renderer。此处没有实时事件源/解析器或自动开启 tracing。
- 若下一轮有 Windows/macOS 真机，再在原有 [纹理 smoke](../../apps/flutter/tool/native_texture_smoke.md) 验证 B/C/D 的顺序和内容：单帧、隐藏/重挂、最后一次发布后不补帧、隔离后台 burst、分辨率变化、注销后迟到回调及同 ID 重连。合成测试没有 A，先确定 C 不等于 mark、D 不等于 release/paint。对真实视频额外验证绑定 A 的身份，并确认不同实验组的实际解码路径、窗口活动状态与样本分母一致。要把外部屏幕延迟纳入结论，另跑 [光学对测](FRAME_LATENCY_VALIDATION.md)。

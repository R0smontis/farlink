# Farlink MCP 与 Flutter 控制窗口集成

从仓库根目录执行 `node apps/mcp/server.mjs`。需要 Node.js 22 或更高版本，无安装步骤。每个 stdio 进程持有至多一个配对请求或一份授权。Flutter 保持原有加密远控会话，Node 只在本机接收已连接窗口的回连。Node 负责校验和转发。Flutter 在审核通过后调用远控核心或本机 OpenSSH 客户端。

## MCP 客户端

用 UTF-8 发送单行 JSON-RPC 2.0，以 LF 分隔。stdout 只写协议消息。依次发送 `initialize`、`notifications/initialized`，再调用 `tools/list` 或 `tools/call`。支持 `ping`。协商版本为 2025-11-25、2025-06-18、2025-03-26 或 2024-11-05，未知版本返回最新支持版本。仅 2025-03-26 接受批消息，每批最多 32 项。stdin 每行最多 64 KiB，超长则报错并退出。stdout 每行最多 12 MiB。上限按 UTF-8 字节计算，不含 LF。

| 工具 | 调用约定 |
| --- | --- |
| `farlink_request_access` | `mode` 默认 `view`。仅返回 `code`、`mode`、`instructions`。等待期间重复请求沿用原码、模式和截止时间。已有授权时须先释放。 |
| `farlink_status` | `wait_ms` 为 0–25000，默认立即返回。仅待配对时等待。状态为 `{"state":"idle"}`、`{"state":"pending","mode":…,"expires":…}` 或 `{"state":"authorized","mode":…,"device":…,"expires":…}`。授权状态使用实际授予的模式。 |
| `farlink_release` | 空对象。撤销本进程的请求或授权，返回空闲状态。保留原远程会话。 |
| `farlink_screenshot` | 所有授权模式可用。`max_width` 320–2560，默认 1440。`max_height` 240–1600，默认 900。 |
| `farlink_action` | 需要 `control` 或更高权限。传入 `frame_id`、`operation_id`、`type` 和对应字段。`wait_ms` 为 0–2000，默认 220。 |
| `farlink_terminal` | 需要 `terminal` 或更高权限。传入 `frame_id`、`operation_id` 和单行 `command`，长度 1–1000。`wait_ms` 为 0–2000，默认 600。每次由本地用户确认后输入到已聚焦的远端终端，返回画面，不采集 stdout。 |

动作使用最近截图上的非负整数像素坐标。`move`、`click`、`double_click`、`drag`、`scroll` 带 `x,y`。拖动另带 `to_x,to_y`。点击、双击和拖动可指定 `button` 为 `left`、`right` 或 `middle`。滚动另带整数 `delta`，范围 −12 到 12，正值向上。`key` 带 1–5 个字符串组成的 `keys`，如 `["CTRL","A"]`。`type` 带 1–1000 个字符的 `text`。每次操作使用新的 `operation_id`，仅允许 8–64 个 ASCII 字母、数字、下划线或连字符。所有改变状态的操作共用去重集合，发出后即占用该 ID。

## 桌面与任务协议

`farlink_session {}` 可在所有已授权模式读取本次会话信息。检查 `workspace`、`files`、`file_window_authorized`、`ssh` 及 `jobs_running`，`recent` 最多返回最近 12 条记录。下列六个工具仅在 `workspace` 可用。带 `operation_id` 的操作会使上次截图失效。

| 工具 | 请求及回执 |
| --- | --- |
| `farlink_inspect` | `{"kind":"windows"}` 或 `{"kind":"tree","max_nodes":64,"max_depth":8}`。可为树同时传入上一快照的 `snapshot_id` 和 `element_id` 观察子树。节点上限 128，最大深度 16，坐标属于远端原生桌面。最新快照最多有效 30 秒。用 `{"kind":"apps","offset":0,"limit":50}` 分页读取应用名称与临时 ID。 |
| `farlink_element` | 将最新的 `snapshot_id`、`element_id` 与 `operation_id`、`action` 一起传入。支持 `activate`、`focus`、`press`、`set_value`。仅最后一种需要 `value`。操作后重新检查 UI。 |
| `farlink_launch` | 传入最近一页的 `app_id` 和 `operation_id`。在本机确认应用名及路径，收到被控端接受回执后返回。 |
| `farlink_files` | `action` 为 `list` 时传远端 `path`（默认 `@quick_access`，磁盘用 `@roots`），可用 `offset` 和 `limit`（1–100）分页。`mkdir` 另需 `name`。`upload` 和 `download` 传来源 `path`、目标目录 `destination`，本机一侧使用绝对路径。后三项均需新 `operation_id` 和本机确认。`transfers` 查询实际进度。 |
| `farlink_exec` | `{"command":"whoami","operation_id":"example_02","timeout_ms":60000,"wait_ms":1000}`。命令限单行 1–1000 字符，超时 1000–300000 毫秒，等待 0–10000 毫秒。调用方不能指定主机、登录账号、SSH 参数或凭据。 |
| `farlink_job` | `{"action":"list"}` 仅列元数据。`get` 需 `job_id`，可选 `wait_ms`（0–10000）。`cancel` 需 `job_id` 和新 `operation_id`。 |

每份授权最多并行 2 个 SSH 任务，保留最近 16 个任务。每个输出流只保留前 32 KiB，超出部分继续排空，返回对应的 `stdout_truncated` 或 `stderr_truncated`。`finished` 时检查 `exit_code`。`ssh_error` 表示退出码 255，也可能来自命令本身。`ssh_unavailable` 表示本机启动或读取失败。`timeout` 与 `cancelled` 仅结束本机 SSH 连接，`remote_exit_unconfirmed` 提醒核对远端实际状态。暂停和撤销会清空任务及其输出。未收到回执的操作不自动重试。

## 人工配对

1. Node 只监听 `127.0.0.1` 随机 TCP 端口。macOS/Linux 请求目录为 `$HOME/.farlink/mcp`，Windows 为 `%LOCALAPPDATA%/Farlink/mcp`。POSIX 目录权限为 0700，文件为 0600。Windows 依赖用户私有 LocalAppData 的继承 ACL。Node 拒绝目录符号链接，使用同目录临时文件和硬链接原子发布，不覆盖已有文件。
2. Flutter 在已有的桌面远控窗口中每 1.25 秒查找 `request-<id>.json`。忽略临时文件、链接、过期文件、版本或字段不符的文件。文件字段为 `{version:1,id,code,client,mode,port,expires,secret,proof}`。文件名和内容中的 `id` 一致，为 32 位小写十六进制。`code` 为保留前导零的 6 位十进制字符串。`client` 为清理过的客户端名，仅作显示。时间戳均为 UTC Unix 毫秒，请求有效 120 秒。`secret` 和 `proof` 为分别随机生成的 64 位小写十六进制字符串。禁止记录或展示文件内容、凭据、端口。配对码仅供人核对。
3. 用户核对窗口、配对码和模式并确认后，Flutter 只连接 `127.0.0.1:port`。使用原始 TCP，双向 UTF-8 单行 JSON 加 LF。首行在 3 秒内发完，最多 4096 字节。最多同时接收 8 个候选连接。首行字段为 `{version:1,id,secret,granted,device,expires}`。其中 `device` 是用户可见别名，授权截止时间须在未来 30 分钟内。权限从低到高依次为 `view`、`control`、`terminal`、`workspace`，允许降权。
4. Node 仅接受首个有效握手，关闭监听和其他候选连接，删除配对文件，回复 `{ok:true,proof}`。Flutter 必须在连接前保存本次请求的 proof，校验回复成功且 proof 一致后才能处理工具。握手失败直接断开。禁止自动批准、重连、切换目标或扩大权限。

## 授权连接

每行最多 12 MiB。Node 同时只发一个请求，使用连接内递增的正整数 ID。示例中的 frame_id 由窗口产生。

```json
{"id":1,"tool":"farlink_screenshot","args":{"max_width":1440,"max_height":900}}
{"id":1,"ok":true,"data":{"frame_id":"frame-1","width":1280,"height":720}}
{"id":2,"tool":"farlink_action","args":{"frame_id":"frame-1","operation_id":"example_01","type":"click","x":40,"y":60,"wait_ms":220}}
{"id":2,"ok":false,"error":"paused"}
```

成功回包的 `data` 是 JSON 对象。截图和操作成功时，另在顶层 `image` 传完整 JPEG 的标准 base64 字符串，不含 data URL 前缀或换行。示例省略图片。请为 MCP 外层封装留出字节空间。Node 把 `data` 序列化为 MCP text，图片原样放入 `image/jpeg` 内容项。窗口应在每次截图、动作或终端成功后返回新的 `data.frame_id`。Node 收到后拒绝旧帧。Flutter 对目标窗口、暂停、帧有效性、坐标边界、授权和重复操作作最终校验。远端应用的焦点由用户在逐条确认命令时检查。回复错误仅传短代码，避免包含命令、异常详情或配对信息。

并发调用立即返回 `busy`。终端超时 70 秒，带操作 ID 的工作区请求超时 75 秒，其他远端调用 15 秒。无队列、无自动重试。取消等待状态只结束该次等待。取消已发出的操作、超时、连接异常、授权到期、释放或 stdio EOF 均关闭连接，须重新配对。Flutter 应在断线时关闭确认框，丢弃未执行的操作，并在真正发送输入前再次核验原授权仍有效。断线无法撤回已执行的输入。

从仓库根目录运行 `node --test apps/mcp/server.test.mjs`。测试为每个子进程设置独立临时用户目录，仅使用本机模拟 socket。超时测试只在测试子进程内缩短对应计时器。

在 `apps/flutter` 目录运行 `flutter test test/mcp_agent_session_test.dart test/mcp_desktop_action_test.dart test/mcp_jobs_test.dart`。安装 Node.js 22 或更高版本后会运行真实 stdio 到 Dart 的配对、暂停、降权、撤销和终端确认测试。测试不连接真实设备。

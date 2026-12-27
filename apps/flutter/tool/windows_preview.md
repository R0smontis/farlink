# Windows 独立界面调试

调试版运行真实的 Flutter 界面和 Windows 多窗口插件，使用内存中的设备、文件与连接数据。它可以和正式客户端同时打开。预览不加载远控核心，不接管系统快捷键，也不会给 MCP 授权。

## 已部署环境

1. 双击调试目录里的 `Start.cmd`，等控制台显示 `Ready`。如果已经启动，直接切回 **Farlink UI Preview**。
2. 编辑调试目录下 `workspace\apps\flutter\lib` 或 `tool` 的 Dart 文件。保存后自动热重载。修改初始化数据、入口或 Provider 后在控制台按大写 `R` 热重启。小写 `r` 手动重载，`q` 退出。
3. 选择示例设备。可以分别打开文件传输和远控窗口，试用文件夹、传输列表、控制中心、虚拟屏和快捷启动。按 `F8` 显示或隐藏模拟被控状态。在设置中可查看 MCP 指引。
4. 预览目录中的 `logs\preview.log` 记录启动和重载结果。编译错误可直接修改源码并再次保存。资源文件变化需退出再启动。修改原生代码、插件或 Flutter 版本后需重建宿主并更新相匹配的引擎。

示例路径、性能数字、HDR 与外设反馈都是模拟结果。真实连接、系统权限和实际传输性能需另行验证。不要用真实凭据调试。

## 维护预览宿主

在有 LLVM（clang-cl、llvm-rc、lld-link）和 xwin SDK 的 Mac 上，使用已执行过 `flutter pub get` 的工程。工程的 `.dart_tool/package_config.json` 提供 Windows 插件源代码路径。引擎目录使用对应版本 Flutter SDK 的 `bin/cache/artifacts/engine/windows-x64`，要包含头文件、`cpp_client_wrapper` 和 `flutter_windows.dll.lib`。

```sh
cd apps/flutter
python3 tool/preview/windows/build_host.py --engine "$ENGINE" --sdk "$XWIN_SPLAT"
```

输出为 `build/windows-preview/FarlinkHomePreview.exe`。以 Windows x64 调试目录为根，各文件的位置如下。

| 位置 | 内容 |
| --- | --- |
| `Start.cmd` | 从 `tool/preview/windows` 复制，使用当前用户的 Python 3.13 |
| `flutter\` | Windows Flutter SDK，版本和引擎匹配 |
| `preview\` | 上述 exe 与调试版 `flutter_windows.dll` |
| `preview\data\` | `icudtl.dat` 和 `mcp\server.mjs`，其余资源由启动器编译 |
| `workspace\apps\flutter\` | 独立的 Flutter 工程副本，包含 `tool` 和可选的 `.dart_tool\preview-media` |
| `cache\pub`、`tmp`、`logs` | 预览专用缓存、临时文件和日志 |

Windows 副本单独解析依赖，不从其他系统复制 `.dart_tool/package_config.json`。启动器仅在当前进程设置 SDK、缓存和临时目录。没有 Visual Studio 时，Flutter 3.50.1 的原生资源构建会对间接依赖的 Apple 插件执行工具链探测。当前预览副本通过本地 `pubspec_overrides.yaml` 引用仅保留 Windows 平台声明和依赖的 `path_provider` 2.1.6 副本，保留其库代码和许可证。请将此覆盖和对应锁文件留在预览副本，避免影响正式构建。

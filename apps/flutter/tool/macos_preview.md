# macOS 多窗口调试

在 Flutter 工程目录启动独立预览。使用安装了 Xcode 的 Mac 和项目的 Flutter SDK。

```sh
cd apps/flutter
flutter pub get
./tool/run_macos_preview.sh --no-pub
```

调试产品名为 FarlinkHomePreview，使用独立的 Bundle ID。按 `r` 热重载，按 `q` 退出。改动 Swift、模拟数据的初始值或窗口结构后，请退出再启动。⌘ 加反引号在预览窗口之间循环，按住 Shift 可反向切换。

## 可以直接尝试

- 选择 983 或 Mac mini。打开名称右侧的三点菜单，试试用方向键选中修改备注、按回车打开、按 Esc 取消。全部设备里的信息按钮可以打开详情。
- 先点文件传输，再回到主页点进入桌面。两个窗口可以并存。传输示例文件夹后，在另一侧检查目录内容。大文件可用于观察暂停、继续和取消。可切换目录、创建文件夹和调整列宽。
- 在模拟桌面双击图标或点击任务栏。打开控制中心，试试切换屏幕、创建虚拟屏、选择分辨率和刷新率、调整画质和声音。网络面板的帧率和码率会跟随选择。切到观看模式后可以缩放和批注。
- 在首页试试应用管理、快速启动、收藏、工具排序和模拟电源操作。离线设备可唤醒。开始协助支持设备 ID 或 IP，也可修改演示访问码。请使用示例值。
- 可选的本地演示素材放在 `.dart_tool/preview-media/`。背景为 `Mac.png`、`Windows.png`，应用图标可命名为 `Calculator.png`、`Notes.png`、`Maps.png`、`Preview.png`。没有素材时使用内置图标和渐变背景。

## 模拟范围

预览使用正式菜单、窗口、文件列表与远控视口。连接信息、性能数字、音视频、HDR、虚拟屏、端口和设备操作由内存模型提供。应用预览只展示图标与名称。文件传输使用内存中的样例目录和进度，不访问真实远端或写入用户文件。退出后演示数据重置。登录、系统权限、更新与真实串流性能需要用正式客户端验证。

```sh
flutter test --no-pub test/macos_button_states_test.dart test/macos_device_menu_test.dart test/macos_preview_test.dart
```

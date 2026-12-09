# Farlink Flutter 客户端

## macOS 本地构建

需要 Apple Silicon 和 macOS 14 或更新版本。从 `src` 目录运行：

```sh
xmake b -P apps/desktop -y farlink_core
cd apps/flutter
flutter build macos --release
```

Xcode 会将 `build/macosx/arm64/release/libfarlink_core.dylib` 嵌入应用并签名。产物位于 `apps/flutter/build/macos/Build/Products/Release/farlink_app.app`。

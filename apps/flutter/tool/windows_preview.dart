// Debug entry point for FarlinkHomePreview.exe. Uses the desktop window plugin
// with sample devices, mock files and in-memory session state only.
import 'dart:io';

import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:window_manager/window_manager.dart';

import 'preview/app.dart';
import 'preview/controller.dart';

Future<void> main() async {
  if (!kDebugMode || !Platform.isWindows) {
    throw UnsupportedError('Use the Windows UI preview debug host.');
  }
  WidgetsFlutterBinding.ensureInitialized();
  await windowManager.ensureInitialized();
  await windowManager.waitUntilReadyToShow(
    const WindowOptions(
      size: Size(920, 680),
      minimumSize: Size(780, 560),
      center: true,
      title: 'Farlink UI Preview',
      titleBarStyle: TitleBarStyle.hidden,
    ),
  );
  final controller = PreviewController(windows: true, toolbarDemo: true);
  HardwareKeyboard.instance.addHandler((event) {
    if (!controller.mounted || event is! KeyDownEvent) return false;
    if (event.logicalKey == LogicalKeyboardKey.f8) {
      controller.toggleDemoViewer();
      return true;
    }
    return false;
  });
  runWidget(PreviewApp(controller: controller));
  WidgetsBinding.instance.addPostFrameCallback((_) async {
    if (await windowManager.isMinimized()) await windowManager.restore();
  });
}

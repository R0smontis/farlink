// Run with tool/run_macos_preview.sh. This entry point never starts the core.
import 'dart:io';

import 'package:flutter/foundation.dart';
import 'package:flutter/widgets.dart';

import 'preview/app.dart';
import 'preview/controller.dart';

void main() {
  if (!kDebugMode || !Platform.isMacOS) {
    throw UnsupportedError('Use flutter run -d macos --debug.');
  }
  WidgetsFlutterBinding.ensureInitialized();
  runWidget(
    PreviewApp(
      controller: PreviewController(
        toolbarDemo: true,
        offlineDemo: const bool.fromEnvironment('PREVIEW_OFFLINE'),
      ),
    ),
  );
}

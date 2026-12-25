// Run with tool/run_macos_preview.sh. This entry point never starts the core.
import 'dart:io';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/main.dart' show FarlinkMultiViewRoot;
import 'package:farlink_app/ui/session/control_device_view.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

import 'preview/controller.dart';
import 'preview/desktop.dart';

void main() {
  if (!kDebugMode || !Platform.isMacOS) {
    throw UnsupportedError('Use flutter run -d macos --debug.');
  }
  WidgetsFlutterBinding.ensureInitialized();
  runWidget(const PreviewApp());
}

class PreviewApp extends StatelessWidget {
  const PreviewApp({super.key});

  @override
  Widget build(BuildContext context) {
    return ProviderScope(
      overrides: [
        farlinkControllerProvider.overrideWith((ref) => PreviewController()),
        sessionDisplayToolProvider.overrideWith(
          (ref) =>
              (id, request) =>
                  (ref.read(farlinkControllerProvider.notifier)
                          as PreviewController)
                      .tool(id, request),
        ),
        desktopFrameProvider.overrideWith(
          (ref) => PreviewDesktop(
            ref.read(farlinkControllerProvider.notifier) as PreviewController,
          ),
        ),
      ],
      child: const FarlinkMultiViewRoot(),
    );
  }
}

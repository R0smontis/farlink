import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/main.dart' show FarlinkMultiViewRoot;
import 'package:farlink_app/ui/session/control_device_view.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

import 'controller.dart';
import 'desktop.dart';

class PreviewApp extends StatelessWidget {
  const PreviewApp({super.key, this.controller});
  final PreviewController? controller;

  @override
  Widget build(BuildContext context) {
    return ProviderScope(
      overrides: [
        farlinkControllerProvider.overrideWith(
          (ref) => controller ?? PreviewController(),
        ),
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

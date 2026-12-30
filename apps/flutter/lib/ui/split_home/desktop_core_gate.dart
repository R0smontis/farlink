import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';
import 'package:window_manager/window_manager.dart';

import '../../core/farlink_controller.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/home_spinner.dart';
import 'windows_home_layout.dart';

/// A failed core start is not a signed-out account. Do not mount the home
/// screen or its settings writers until the real profile is available.
class DesktopCoreGate extends ConsumerWidget {
  const DesktopCoreGate({super.key, required this.child});

  final Widget child;

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final (message, waiting) = ref.watch(
      farlinkControllerProvider.select(
        (s) => (s.snapshot.coreError, s.snapshot.coreRetryPending),
      ),
    );
    if (message.isEmpty) return child;
    final tokens = FarlinkTokens.of(context);
    return ColoredBox(
      color: tokens.workspaceBg,
      child: Column(
        children: [
          if (WindowsHome.enabled)
            SizedBox(
              height: WindowsHome.caption,
              child: WindowCaption(
                title: const Text('Farlink'),
                backgroundColor: WindowsHome.chrome(tokens),
                brightness: ShadTheme.of(context).brightness,
              ),
            ),
          Expanded(
            child: Center(
              child: SingleChildScrollView(
                padding: const EdgeInsets.all(24),
                child: Column(
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    if (waiting)
                      HomeSpinner(size: 32, color: tokens.brandBlue)
                    else
                      Icon(
                        LucideIcons.circleAlert,
                        size: 32,
                        color: tokens.textSecondary,
                      ),
                    const SizedBox(height: 16),
                    Semantics(
                      liveRegion: true,
                      child: Text(
                        message,
                        textAlign: TextAlign.center,
                        style: TextStyle(
                          color: tokens.textPrimary,
                          fontSize: 15,
                        ),
                      ),
                    ),
                    if (!waiting) ...[
                      const SizedBox(height: 20),
                      ShadButton(
                        onPressed: ref
                            .read(farlinkControllerProvider.notifier)
                            .retryDesktopCore,
                        child: const Text('重新加载'),
                      ),
                    ],
                  ],
                ),
              ),
            ),
          ),
        ],
      ),
    );
  }
}

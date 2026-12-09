import 'dart:io';

import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';
import 'package:window_manager/window_manager.dart';

import 'core/farlink_controller.dart';
import 'theme/farlink_theme.dart';
import 'ui/session/control_device_view.dart';
import 'ui/split_home/split_home_shell.dart';

Future<void> main() async {
  WidgetsFlutterBinding.ensureInitialized();
  if (Platform.isMacOS || Platform.isWindows || Platform.isLinux) {
    await windowManager.ensureInitialized();
    final options = WindowOptions(
      size: const Size(920, 680),
      minimumSize: const Size(780, 560),
      center: true,
      title: 'Farlink',
      titleBarStyle: Platform.isMacOS
          ? TitleBarStyle.hidden
          : TitleBarStyle.normal,
    );
    await windowManager.waitUntilReadyToShow(options, () async {
      await windowManager.show();
      await windowManager.focus();
    });
  }
  runApp(const ProviderScope(child: FarlinkApp()));
}

class FarlinkApp extends ConsumerWidget {
  const FarlinkApp({super.key});

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final themeMode = ref.watch(
      farlinkControllerProvider.select((s) => s.themeMode),
    );
    final platformBrightness =
        WidgetsBinding.instance.platformDispatcher.platformBrightness;
    final resolvedBrightness = switch (themeMode) {
      FarlinkThemeMode.light => Brightness.light,
      FarlinkThemeMode.dark => Brightness.dark,
      FarlinkThemeMode.system => platformBrightness,
    };

    return ShadApp(
      title: 'Farlink',
      debugShowCheckedModeBanner: false,
      theme: buildFarlinkTheme(resolvedBrightness),
      home: const _FarlinkRootHost(),
    );
  }
}

class _FarlinkRootHost extends ConsumerStatefulWidget {
  const _FarlinkRootHost();

  @override
  ConsumerState<_FarlinkRootHost> createState() => _FarlinkRootHostState();
}

class _FarlinkRootHostState extends ConsumerState<_FarlinkRootHost> {
  int _lastToastId = 0;

  @override
  Widget build(BuildContext context) {
    final state = ref.watch(farlinkControllerProvider);
    final toast = state.latestToast;
    if (toast != null && toast.id != _lastToastId) {
      _lastToastId = toast.id;
      WidgetsBinding.instance.addPostFrameCallback((_) {
        if (!mounted) return;
        final toaster = ShadToaster.maybeOf(context);
        if (toaster == null) return;
        toaster.show(
          toast.isError
              ? ShadToast.destructive(
                  title: Text(toast.title),
                  description: toast.detail != null
                      ? Text(toast.detail!)
                      : null,
                )
              : ShadToast(
                  title: Text(toast.title),
                  description: toast.detail != null
                      ? Text(toast.detail!)
                      : null,
                ),
        );
      });
    }

    return state.activeSession != null
        ? const ControlDeviceView()
        : const SafeArea(child: SplitHomeShell());
  }
}

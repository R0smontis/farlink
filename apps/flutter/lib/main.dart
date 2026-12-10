import 'dart:async';
import 'dart:io';

import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';
import 'package:window_manager/window_manager.dart';

import 'core/farlink_controller.dart';
import 'core/farlink_models.dart';
import 'theme/farlink_theme.dart';
import 'ui/app_lock_host.dart';
import 'ui/dialogs/file_transfer_dialog.dart';
import 'ui/dialogs/session_tools_dialog.dart';
import 'ui/session/control_device_view.dart';
import 'ui/split_home/incoming_confirmation_prompt.dart';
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
      titleBarStyle: (Platform.isMacOS || Platform.isWindows)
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
    final accentColor = ref.watch(
      farlinkControllerProvider.select((s) => s.accentColor),
    );
    final resolvedBrightness = switch (themeMode) {
      FarlinkThemeMode.light => Brightness.light,
      FarlinkThemeMode.dark => Brightness.dark,
      FarlinkThemeMode.system => MediaQuery.platformBrightnessOf(context),
    };

    return ShadApp(
      title: 'Farlink',
      debugShowCheckedModeBanner: false,
      theme: buildFarlinkTheme(resolvedBrightness, accent: accentColor),
      builder: (_, child) => FarlinkThemeScope(
        tokens: FarlinkTokens.forPalette(resolvedBrightness, accentColor),
        accent: accentColor,
        child: DefaultTextStyle.merge(
          style: TextStyle(
            fontFamily: farlinkDefaultFontFamily(),
            fontFamilyFallback: farlinkFontFamilyFallback(),
          ),
          child: AppLockHost(child: child ?? const SizedBox.shrink()),
        ),
      ),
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

  void _openRequestedTool(RemoteSessionState? session) {
    final pending = ref.read(sessionToolIntentProvider.notifier);
    final tool = pending.state;
    if (tool == null) return;
    if (session == null || session.isFailed) {
      pending.state = null;
      return;
    }
    if (!session.isConnected) return;
    if (tool == SessionToolIntent.privacy &&
        !session.privacyAvailable &&
        !session.watchOnly) {
      return;
    }
    pending.state = null;
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    if (session.watchOnly || session.viewOnlyLocked) {
      ctrl.emitToast('仅观看会话不能使用此工具', isError: true);
      return;
    }
    switch (tool) {
      case SessionToolIntent.files:
        unawaited(
          showFileTransferDialog(context, controller: ctrl, session: session),
        );
      case SessionToolIntent.ports:
        unawaited(
          showSessionToolsDialog(
            context,
            remoteId: session.remoteId,
            displayModes: false,
          ),
        );
      case SessionToolIntent.privacy:
        ctrl.setPrivacyScreen(true);
    }
  }

  @override
  Widget build(BuildContext context) {
    final (hasSession, toast) = ref.watch(
      farlinkControllerProvider.select(
        (value) => (value.activeSession != null, value.latestToast),
      ),
    );
    ref.listen(
      farlinkControllerProvider.select((value) {
        final s = value.activeSession;
        return (s?.remoteId, s?.status, s?.privacyAvailable, s?.watchOnly);
      }),
      (_, _) =>
          _openRequestedTool(ref.read(farlinkControllerProvider).activeSession),
    );
    if (Platform.isWindows) {
      ref.listen(
        farlinkControllerProvider.select(
          (value) => value.activeSessionId != null && value.smallWindowMode,
        ),
        (_, useSystemTitleBar) {
          windowManager.setTitleBarStyle(
            useSystemTitleBar ? TitleBarStyle.normal : TitleBarStyle.hidden,
          );
        },
      );
    }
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

    return IncomingConfirmationPrompt(
      child: hasSession
          ? const ControlDeviceView()
          : const SafeArea(child: SplitHomeShell()),
    );
  }
}

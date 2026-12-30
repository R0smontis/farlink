import 'dart:async';
import 'dart:io';
import 'dart:ui' show FlutterView;

import 'package:flutter/foundation.dart'
    show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:cupertino_ui/cupertino_ui.dart' show GlobalCupertinoLocalizations;
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';
import 'package:window_manager/window_manager.dart';

import 'core/connection_history.dart';
import 'core/farlink_controller.dart';
import 'core/farlink_models.dart';
import 'theme/farlink_theme.dart';
import 'ui/app_lock_host.dart';
import 'ui/widgets/farlink_toast.dart';
import 'ui/widgets/desktop_control_cursor.dart';
import 'ui/dialogs/android_host_consent.dart';
import 'ui/dialogs/file_transfer_dialog.dart';
import 'ui/dialogs/session_tools_dialog.dart';
import 'ui/session/control_device_view.dart';
import 'ui/split_home/desktop_core_gate.dart';
import 'ui/split_home/incoming_confirmation_prompt.dart';
import 'ui/split_home/split_home_shell.dart';
import 'ui/split_home/about_window.dart';
import 'core/native_bridge.dart';

Future<void> main() async {
  WidgetsFlutterBinding.ensureInitialized();
  if (Platform.isAndroid || Platform.isIOS) {
    unawaited(SystemChrome.setEnabledSystemUIMode(SystemUiMode.edgeToEdge));
  }
  if (Platform.isWindows || Platform.isLinux) {
    await windowManager.ensureInitialized();
    final options = WindowOptions(
      size: const Size(920, 680),
      minimumSize: const Size(780, 560),
      center: true,
      title: 'Farlink',
      titleBarStyle: Platform.isWindows
          ? TitleBarStyle.hidden
          : TitleBarStyle.normal,
    );
    await windowManager.waitUntilReadyToShow(options, () async {
      await windowManager.show();
      await windowManager.focus();
    });
  }
  if (Platform.isMacOS || Platform.isWindows || Platform.isLinux) {
    runWidget(const ProviderScope(child: FarlinkMultiViewRoot()));
  } else {
    runApp(const ProviderScope(child: FarlinkMultiViewRoot()));
  }
}

Widget _buildThemedShadApp(
  BuildContext context,
  WidgetRef ref, {
  required Widget home,
  bool enableAppLock = true,
  bool enableToasts = true,
}) {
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

  final isDark = resolvedBrightness == Brightness.dark;
  final overlayStyle = SystemUiOverlayStyle(
    statusBarColor: const Color(0x00000000),
    systemNavigationBarColor: const Color(0x00000000),
    systemNavigationBarDividerColor: const Color(0x00000000),
    statusBarIconBrightness: isDark ? Brightness.light : Brightness.dark,
    statusBarBrightness: isDark ? Brightness.dark : Brightness.light,
    systemNavigationBarIconBrightness:
        isDark ? Brightness.light : Brightness.dark,
    systemStatusBarContrastEnforced: false,
    systemNavigationBarContrastEnforced: false,
  );
  if (Platform.isAndroid || Platform.isIOS) {
    SystemChrome.setSystemUIOverlayStyle(overlayStyle);
  }

  return AnnotatedRegion<SystemUiOverlayStyle>(
    value: overlayStyle,
    child: ShadApp(
      title: 'Farlink',
      debugShowCheckedModeBanner: false,
      locale: const Locale.fromSubtags(
        languageCode: 'zh',
        scriptCode: 'Hans',
        countryCode: 'CN',
      ),
      localizationsDelegates: const [GlobalCupertinoLocalizations.delegate],
      supportedLocales: const [
        Locale.fromSubtags(
          languageCode: 'zh',
          scriptCode: 'Hans',
          countryCode: 'CN',
        ),
        Locale('en', 'US'),
      ],
      theme: buildFarlinkTheme(resolvedBrightness, accent: accentColor),

      builder: (_, child) {
        final routes = child ?? const SizedBox.shrink();
        final navigator = Platform.isAndroid
            ? AndroidConsentTheme(child: routes)
            : routes;
        final content = !enableToasts ||
                home is StandaloneFileTransferHost ||
                home is FarlinkAboutPage
            ? navigator
            : FarlinkToastLayer(
                sessionWindow: home is _FarlinkSessionHost,
                child: navigator,
              );
        final app = enableAppLock ? AppLockHost(child: content) : content;
        return FarlinkThemeScope(
          tokens: FarlinkTokens.forPalette(resolvedBrightness, accentColor),
          accent: accentColor,
          child: DefaultTextStyle.merge(
            style: TextStyle(
              fontFamily: farlinkDefaultFontFamily(),
              fontFamilyFallback: farlinkFontFamilyFallback(),
            ),
            child: defaultTargetPlatform == TargetPlatform.macOS ||
                    defaultTargetPlatform == TargetPlatform.windows
                ? DesktopControlCursor(child: app)
                : app,
          ),
        );
      },
      home: Platform.isAndroid ? AndroidHostConsent(child: home) : home,
    ),
  );
}

void _dispatchSessionToolIntent(
  BuildContext context,
  WidgetRef ref,
  RemoteSessionState? session,
) {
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
      // Only reached where the standalone window is unsupported; supported
      // platforms open it from the home page without a control session.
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

@visibleForTesting
int? resolveMainViewId({
  required Iterable<({int viewId, bool hasSize})> views,
  required int? implicitViewId,
  required int? sessionViewId,
  int? fileTransferViewId,
  int? historyViewId,
  required bool preferExplicitView,
  int? stickyMainViewId,
}) {
  bool isSecondary(int id) =>
      id == sessionViewId || id == fileTransferViewId || id == historyViewId;
  if (stickyMainViewId != null && !isSecondary(stickyMainViewId)) {
    for (final v in views) {
      if (v.viewId == stickyMainViewId) return v.viewId;
    }
  }
  if (preferExplicitView) {
    // On macOS with FlutterEngine.enableMultiView, Shell::Setup still creates a
    // headless 0x0 implicit view (viewId == 0) with no NSWindow or compositor,
    // while MainFlutterWindow attaches the real main FlutterViewController at
    // viewId >= 1. Prefer the lowest non-implicit, non-secondary view; only fall
    // back to the implicit view if it has real metrics (single-view fallback).
    int? explicitId;
    bool implicitHasSize = false;
    for (final v in views) {
      if (isSecondary(v.viewId)) continue;
      if (v.viewId == implicitViewId) {
        implicitHasSize = v.hasSize;
        continue;
      }
      if (explicitId == null || v.viewId < explicitId) {
        explicitId = v.viewId;
      }
    }
    if (explicitId != null) return explicitId;
    if (implicitViewId != null &&
        !isSecondary(implicitViewId) &&
        implicitHasSize) {
      return implicitViewId;
    }
    return null;
  }
  if (implicitViewId != null && !isSecondary(implicitViewId)) {
    for (final v in views) {
      if (v.viewId == implicitViewId) return v.viewId;
    }
  }
  for (final v in views) {
    if (!isSecondary(v.viewId)) return v.viewId;
  }
  return null;
}

/// Shared by the desktop runner and the offline UI preview.
class FarlinkMultiViewRoot extends ConsumerStatefulWidget {
  const FarlinkMultiViewRoot({super.key});

  @override
  ConsumerState<FarlinkMultiViewRoot> createState() =>
      _FarlinkMultiViewRootState();
}

class _FarlinkMultiViewRootState extends ConsumerState<FarlinkMultiViewRoot>
    with WidgetsBindingObserver {
  static const _mainMenu = MethodChannel('cn.farlink.app/main_menu');
  int? _mainViewId;
  void _auxiliaryViewChanged() {
    if (mounted) setState(() {});
  }

  @override
  void initState() {
    super.initState();
    ConnectionHistory.attach(ref);
    if (Platform.isAndroid || Platform.isIOS) return;
    WidgetsBinding.instance.addObserver(this);
    FarlinkNativeBridge.aboutView.addListener(_auxiliaryViewChanged);
    ConnectionHistory.viewId.addListener(_auxiliaryViewChanged);
    if (Platform.isMacOS) {
      _mainMenu.setMethodCallHandler((call) async {
        if (call.method == 'openAbout') {
          if (mounted) {
            await FarlinkNativeBridge.openAboutWindow(
              ref.read(farlinkControllerProvider).snapshot.local.versionLabel,
            );
          }
          return;
        }
        if (call.method != 'openSettings') throw MissingPluginException();
        if (mounted && !ref.read(farlinkControllerProvider).appLocked) {
          ref.read(farlinkControllerProvider.notifier).openSettings();
        }
      });
    }
  }

  @override
  void dispose() {
    if (Platform.isMacOS) {
      _mainMenu.setMethodCallHandler(null);
    }
    FarlinkNativeBridge.aboutView.removeListener(_auxiliaryViewChanged);
    ConnectionHistory.viewId.removeListener(_auxiliaryViewChanged);
    ConnectionHistory.dispose();
    WidgetsBinding.instance.removeObserver(this);
    super.dispose();
  }

  @override
  void didChangeMetrics() {
    if (mounted) setState(() {});
  }

  @override
  Widget build(BuildContext context) {
    if (Platform.isAndroid || Platform.isIOS) return const FarlinkApp();
    final (sessionViewId, fileTransferViewId) = ref.watch(
      farlinkControllerProvider.select(
        (s) => (s.sessionViewId, s.fileTransferViewId),
      ),
    );
    final dispatcher = WidgetsBinding.instance.platformDispatcher;
    final views = dispatcher.views;
    final aboutId = FarlinkNativeBridge.aboutView.value;
    final aboutView = aboutId == null ? null : dispatcher.view(id: aboutId);
    final historyId = ConnectionHistory.viewId.value;
    final historyView = historyId == null ? null : dispatcher.view(id: historyId);
    final mainViewId = resolveMainViewId(
      views: views.where((v) => v.viewId != aboutId).map(
        (v) => (viewId: v.viewId, hasSize: v.physicalSize != Size.zero),
      ),
      implicitViewId: dispatcher.implicitView?.viewId,
      sessionViewId: sessionViewId,
      fileTransferViewId: fileTransferViewId,
      historyViewId: historyId,
      preferExplicitView: Platform.isMacOS,
      stickyMainViewId: _mainViewId,
    );
    FlutterView? mainView;
    if (mainViewId != null) {
      mainView = dispatcher.view(id: mainViewId);
      if (mainView != null) {
        _mainViewId = mainView.viewId;
      }
    }
    final FlutterView? sessionView = sessionViewId != null
        ? dispatcher.view(id: sessionViewId)
        : null;
    final FlutterView? fileTransferView = fileTransferViewId != null
        ? dispatcher.view(id: fileTransferViewId)
        : null;

    return ViewCollection(
      views: [
        if (mainView != null)
          View(
            key: ValueKey('main-view-${mainView.viewId}'),
            view: mainView,
            child: const FarlinkApp(popOutSessions: true),
          ),
        if (historyView != null)
          View(
            key: ValueKey('history-view-${historyView.viewId}'),
            view: historyView,
            child: Consumer(
              builder: (context, ref, _) => _buildThemedShadApp(
                context,
                ref,
                home: ConnectionHistory.window(historyView.viewId),
                enableAppLock: false,
                enableToasts: false,
              ),
            ),
          ),
        if (aboutView != null)
          View(
            key: ValueKey('about-view-${aboutView.viewId}'),
            view: aboutView,
            child: Consumer(builder: (context, ref, _) => _buildThemedShadApp(
              context, ref, home: const FarlinkAboutPage(), enableAppLock: false,
            )),
          ),
        if (sessionView != null)
          View(
            key: ValueKey('session-view-${sessionView.viewId}'),
            view: sessionView,
            child: const FarlinkSessionApp(),
          ),
        if (fileTransferView != null)
          View(
            key: ValueKey('file-transfer-view-${fileTransferView.viewId}'),
            view: fileTransferView,
            child: const FarlinkFileTransferApp(),
          ),
      ],
    );
  }
}

class FarlinkFileTransferApp extends ConsumerWidget {
  const FarlinkFileTransferApp({super.key});

  @override
  Widget build(BuildContext context, WidgetRef ref) => _buildThemedShadApp(
    context,
    ref,
    home: const StandaloneFileTransferHost(),
    enableAppLock: false,
  );
}

class FarlinkApp extends ConsumerWidget {
  const FarlinkApp({super.key, this.popOutSessions = false});

  final bool popOutSessions;

  @override
  Widget build(BuildContext context, WidgetRef ref) => _buildThemedShadApp(
    context,
    ref,
    home: _FarlinkRootHost(popOutSessions: popOutSessions),
    enableAppLock: true,
  );
}

class FarlinkSessionApp extends ConsumerWidget {
  const FarlinkSessionApp({super.key});

  @override
  Widget build(BuildContext context, WidgetRef ref) => _buildThemedShadApp(
    context,
    ref,
    home: const _FarlinkSessionHost(),
    enableAppLock: false,
  );
}

class _FarlinkRootHost extends ConsumerWidget {
  const _FarlinkRootHost({required this.popOutSessions});

  final bool popOutSessions;

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final (hasSession, sessionViewId, preparingDisplay) = ref.watch(
      farlinkControllerProvider.select(
        (value) => (value.activeSession != null, value.sessionViewId, value.preparingDisplay),
      ),
    );
    if (preparingDisplay && hasSession) {
      final controller = ref.read(farlinkControllerProvider.notifier);
      return PopScope(
        canPop: false,
        onPopInvokedWithResult: (didPop, _) {
          if (!didPop) unawaited(controller.disconnectActiveSession());
        },
        child: ColoredBox(
          color: ShadTheme.of(context).colorScheme.background,
          child: Center(
            child: Column(mainAxisSize: MainAxisSize.min, children: [
              const Icon(LucideIcons.monitorSmartphone, size: 40),
              const SizedBox(height: 18),
              const Text('正在连接无线副屏…'),
              const SizedBox(height: 16),
              ShadButton.outline(
                onPressed: () => controller.disconnectActiveSession(),
                child: const Text('取消'),
              ),
            ]),
          ),
        ),
      );
    }
    final renderInlineSession =
        hasSession && (!popOutSessions || sessionViewId == null);
    ref.listen(
      farlinkControllerProvider.select((value) {
        final s = value.activeSession;
        return (
          s?.remoteId,
          s?.status,
          s?.privacyAvailable,
          s?.watchOnly,
          value.sessionViewId,
        );
      }),
      (_, next) {
        if (!popOutSessions || next.$5 == null) {
          _dispatchSessionToolIntent(
            context,
            ref,
            ref.read(farlinkControllerProvider).activeSession,
          );
        }
      },
    );
    if (Platform.isWindows) {
      ref.listen(
        farlinkControllerProvider.select(
          (value) =>
              value.activeSessionId != null &&
              value.sessionViewId == null &&
              value.smallWindowMode,
        ),
        (_, useSystemTitleBar) {
          windowManager.setTitleBarStyle(
            useSystemTitleBar ? TitleBarStyle.normal : TitleBarStyle.hidden,
          );
        },
      );
    }
    final content = IncomingConfirmationPrompt(
      child: renderInlineSession
          ? const ControlDeviceView()
          : const SplitHomeShell(),
    );
    return FarlinkNativeBridge.isMobile ? content : DesktopCoreGate(child: content);
  }
}

class _FarlinkSessionHost extends ConsumerStatefulWidget {
  const _FarlinkSessionHost();

  @override
  ConsumerState<_FarlinkSessionHost> createState() =>
      _FarlinkSessionHostState();
}

class _FarlinkSessionHostState extends ConsumerState<_FarlinkSessionHost> {
  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (!mounted) return;
      _dispatchSessionToolIntent(
        context,
        ref,
        ref.read(farlinkControllerProvider).activeSession,
      );
    });
  }

  @override
  Widget build(BuildContext context) {
    final hasSession = ref.watch(
      farlinkControllerProvider.select((value) => value.activeSession != null),
    );
    ref.listen(
      farlinkControllerProvider.select((value) {
        final s = value.activeSession;
        return (s?.remoteId, s?.status, s?.privacyAvailable, s?.watchOnly);
      }),
      (_, _) => _dispatchSessionToolIntent(
        context,
        ref,
        ref.read(farlinkControllerProvider).activeSession,
      ),
    );
    return hasSession ? const ControlDeviceView() : const SizedBox.shrink();
  }
}

import 'dart:async';
import 'dart:io';
import 'dart:math' as math;
import 'dart:ui' show FlutterView;

import 'package:flutter/services.dart';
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
  if (Platform.isMacOS || Platform.isWindows) {
    runWidget(const ProviderScope(child: _FarlinkMultiViewRoot()));
  } else {
    runApp(const ProviderScope(child: FarlinkApp()));
  }
}

Widget _buildThemedShadApp(
  BuildContext context,
  WidgetRef ref, {
  required Widget home,
  bool enableAppLock = true,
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
      theme: buildFarlinkTheme(resolvedBrightness, accent: accentColor),
      builder: (_, child) => FarlinkThemeScope(
        tokens: FarlinkTokens.forPalette(resolvedBrightness, accentColor),
        accent: accentColor,
        child: DefaultTextStyle.merge(
          style: TextStyle(
            fontFamily: farlinkDefaultFontFamily(),
            fontFamilyFallback: farlinkFontFamilyFallback(),
          ),
          child: enableAppLock
              ? AppLockHost(child: child ?? const SizedBox.shrink())
              : (child ?? const SizedBox.shrink()),
        ),
      ),
      home: home,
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
    case SessionToolIntent.shutdown:
      unawaited(
        ctrl.sendPowerAction(
          remoteId: session.remoteId,
          op: 'shutdown_remote_bound',
          displayBinding: session.displays.binding,
        ),
      );
    case SessionToolIntent.reboot:
      unawaited(
        ctrl.sendPowerAction(
          remoteId: session.remoteId,
          op: 'reboot_remote_bound',
          displayBinding: session.displays.binding,
        ),
      );
    case SessionToolIntent.launchApp:
      final cmd = ctrl.pendingQuickLaunchCommand;
      ctrl.pendingQuickLaunchCommand = null;
      if (cmd != null && cmd.isNotEmpty) {
        ctrl.launchRemoteApp(session.remoteId, cmd);
      }
  }
}

void _scheduleToastDisplay(BuildContext context, ToastMessage toast) {
  WidgetsBinding.instance.addPostFrameCallback((_) {
    if (!context.mounted) return;
    final toaster = ShadToaster.maybeOf(context);
    if (toaster == null) return;
    final isMobile = Platform.isAndroid || Platform.isIOS;
    final viewTop = math.max(
      MediaQuery.viewPaddingOf(context).top,
      MediaQuery.paddingOf(context).top,
    );
    final view = View.maybeOf(context);
    final rawTop = view != null && view.devicePixelRatio > 0
        ? view.viewPadding.top / view.devicePixelRatio
        : 0.0;
    final topInset = math.max(viewTop, rawTop);
    final isPortrait =
        MediaQuery.orientationOf(context) == Orientation.portrait;
    // Always avoid the Android/iOS status bar even if a toast fires mid-transition
    // before viewPadding settles.
    final safeTop = isMobile
        ? (topInset > 0 ? topInset : (isPortrait ? 32.0 : 12.0))
        : 0.0;
    final verticalOffset = isMobile ? safeTop + 12.0 : 18.0;
    final horizontalOffset = isMobile ? 14.0 : 0.0;
    final duration = toast.isError
        ? const Duration(seconds: 5)
        : const Duration(milliseconds: 900);
    toaster.show(
      toast.isError
          ? ShadToast.destructive(
              title: Text(toast.title),
              description: toast.detail != null ? Text(toast.detail!) : null,
              duration: duration,
              offset: Offset(horizontalOffset, verticalOffset),
            )
          : ShadToast(
              title: Text(toast.title),
              description: toast.detail != null ? Text(toast.detail!) : null,
              duration: duration,
              offset: Offset(horizontalOffset, verticalOffset),
            ),
    );
  });
}

@visibleForTesting
int? resolveMainViewId({
  required Iterable<({int viewId, bool hasSize})> views,
  required int? implicitViewId,
  required int? sessionViewId,
  int? fileTransferViewId,
  required bool preferExplicitView,
  int? stickyMainViewId,
}) {
  bool isSecondary(int id) => id == sessionViewId || id == fileTransferViewId;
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

class _FarlinkMultiViewRoot extends ConsumerStatefulWidget {
  const _FarlinkMultiViewRoot();

  @override
  ConsumerState<_FarlinkMultiViewRoot> createState() =>
      _FarlinkMultiViewRootState();
}

class _FarlinkMultiViewRootState extends ConsumerState<_FarlinkMultiViewRoot>
    with WidgetsBindingObserver {
  int? _mainViewId;

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    super.dispose();
  }

  @override
  void didChangeMetrics() {
    if (mounted) setState(() {});
  }

  @override
  Widget build(BuildContext context) {
    final (sessionViewId, fileTransferViewId) = ref.watch(
      farlinkControllerProvider.select(
        (s) => (s.sessionViewId, s.fileTransferViewId),
      ),
    );
    final dispatcher = WidgetsBinding.instance.platformDispatcher;
    final views = dispatcher.views;
    final mainViewId = resolveMainViewId(
      views: views.map(
        (v) => (viewId: v.viewId, hasSize: v.physicalSize != Size.zero),
      ),
      implicitViewId: dispatcher.implicitView?.viewId,
      sessionViewId: sessionViewId,
      fileTransferViewId: fileTransferViewId,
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

class _FarlinkRootHost extends ConsumerStatefulWidget {
  const _FarlinkRootHost({required this.popOutSessions});

  final bool popOutSessions;

  @override
  ConsumerState<_FarlinkRootHost> createState() => _FarlinkRootHostState();
}

class _FarlinkRootHostState extends ConsumerState<_FarlinkRootHost> {
  int _lastToastId = 0;
  ToastMessage? _mobileActiveToast;
  Timer? _mobileToastTimer;

  @override
  void dispose() {
    _mobileToastTimer?.cancel();
    super.dispose();
  }

  void _showReactiveMobileToast(ToastMessage toast) {
    _mobileToastTimer?.cancel();
    setState(() => _mobileActiveToast = toast);
    final duration = toast.isError
        ? const Duration(seconds: 5)
        : const Duration(milliseconds: 1000);
    _mobileToastTimer = Timer(duration, () {
      if (mounted && _mobileActiveToast?.id == toast.id) {
        setState(() => _mobileActiveToast = null);
      }
    });
  }

  @override
  Widget build(BuildContext context) {
    final (hasSession, sessionViewId, toast) = ref.watch(
      farlinkControllerProvider.select(
        (value) => (
          value.activeSession != null,
          value.sessionViewId,
          value.latestToast,
        ),
      ),
    );
    final renderInlineSession =
        hasSession && (!widget.popOutSessions || sessionViewId == null);
    final isMobile = Platform.isAndroid || Platform.isIOS;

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
        if (!widget.popOutSessions || next.$5 == null) {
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
    if (toast != null && toast.id != _lastToastId) {
      _lastToastId = toast.id;
      if (isMobile) {
        WidgetsBinding.instance.addPostFrameCallback((_) {
          if (mounted) _showReactiveMobileToast(toast);
        });
      } else {
        _scheduleToastDisplay(context, toast);
      }
    }

    final body = IncomingConfirmationPrompt(
      child: renderInlineSession
          ? const ControlDeviceView()
          : const SplitHomeShell(),
    );

    if (!isMobile) return body;

    return Stack(
      fit: StackFit.expand,
      children: [
        body,
        if (_mobileActiveToast case final activeToast?)
          _ReactiveMobileToastBanner(
            key: ValueKey(activeToast.id),
            toast: activeToast,
            inRemoteSession: renderInlineSession,
            onDismiss: () {
              _mobileToastTimer?.cancel();
              if (mounted) setState(() => _mobileActiveToast = null);
            },
          ),
      ],
    );
  }
}

/// Mobile toast banner that reactively follows `MediaQuery.viewPadding` and
/// orientation transitions (e.g. exiting landscape immersive remote control
/// back into portrait edge-to-edge home) so it NEVER overlaps the status bar.
class _ReactiveMobileToastBanner extends StatelessWidget {
  const _ReactiveMobileToastBanner({
    super.key,
    required this.toast,
    required this.inRemoteSession,
    required this.onDismiss,
  });

  final ToastMessage toast;
  final bool inRemoteSession;
  final VoidCallback onDismiss;

  @override
  Widget build(BuildContext context) {
    final viewTop = math.max(
      MediaQuery.viewPaddingOf(context).top,
      MediaQuery.paddingOf(context).top,
    );
    final view = View.maybeOf(context);
    final rawTop = view != null && view.devicePixelRatio > 0
        ? view.viewPadding.top / view.devicePixelRatio
        : 0.0;
    final topInset = math.max(viewTop, rawTop);
    final isPortrait =
        MediaQuery.orientationOf(context) == Orientation.portrait;
    // In portrait or once returning home from landscape remote control, enforce
    // a safe minimum top inset even during the intermediate rotation frames
    // before Android delivers the restored portrait viewPadding.
    final safeTop = topInset > 0
        ? topInset
        : (isPortrait || !inRemoteSession ? 34.0 : 12.0);
    final theme = ShadTheme.of(context);
    final isDark = theme.brightness == Brightness.dark;
    final bgColor = toast.isError
        ? const Color(0xFFDC2626)
        : (isDark ? const Color(0xFF1F242D) : const Color(0xFFFFFFFF));
    final borderColor = toast.isError
        ? const Color(0xFFEF4444)
        : (isDark ? const Color(0xFF333B48) : const Color(0xFFE4E7EC));
    final titleColor = toast.isError
        ? const Color(0xFFFFFFFF)
        : (isDark ? const Color(0xFFF3F4F6) : const Color(0xFF111827));
    final detailColor = toast.isError
        ? const Color(0xFFFEE2E2)
        : (isDark ? const Color(0xFF9CA3AF) : const Color(0xFF4B5563));

    return Positioned(
      top: 0,
      left: 0,
      right: 0,
      child: IgnorePointer(
        ignoring: false,
        child: AnimatedPadding(
          duration: const Duration(milliseconds: 140),
          curve: Curves.easeOutCubic,
          padding: EdgeInsets.fromLTRB(14, safeTop + 10, 14, 0),
          child: Align(
            alignment: Alignment.topCenter,
            child: ConstrainedBox(
              constraints: const BoxConstraints(maxWidth: 420),
              child: GestureDetector(
                onTap: onDismiss,
                child: DecoratedBox(
                  decoration: BoxDecoration(
                    color: bgColor,
                    borderRadius: BorderRadius.circular(12),
                    border: Border.all(color: borderColor),
                    boxShadow: const [
                      BoxShadow(
                        color: Color(0x24000000),
                        blurRadius: 18,
                        offset: Offset(0, 6),
                      ),
                    ],
                  ),
                  child: Padding(
                    padding: const EdgeInsets.symmetric(
                      horizontal: 14,
                      vertical: 11,
                    ),
                    child: Column(
                      mainAxisSize: MainAxisSize.min,
                      crossAxisAlignment: CrossAxisAlignment.start,
                      children: [
                        Text(
                          toast.title,
                          style: TextStyle(
                            fontSize: 13.5,
                            fontWeight: FontWeight.w600,
                            color: titleColor,
                            decoration: TextDecoration.none,
                          ),
                        ),
                        if (toast.detail != null &&
                            toast.detail!.trim().isNotEmpty) ...[
                          const SizedBox(height: 3),
                          Text(
                            toast.detail!,
                            maxLines: 2,
                            overflow: TextOverflow.ellipsis,
                            style: TextStyle(
                              fontSize: 12,
                              fontWeight: FontWeight.w400,
                              color: detailColor,
                              decoration: TextDecoration.none,
                            ),
                          ),
                        ],
                      ],
                    ),
                  ),
                ),
              ),
            ),
          ),
        ),
      ),
    );
  }
}

class _FarlinkSessionHost extends ConsumerStatefulWidget {
  const _FarlinkSessionHost();

  @override
  ConsumerState<_FarlinkSessionHost> createState() =>
      _FarlinkSessionHostState();
}

class _FarlinkSessionHostState extends ConsumerState<_FarlinkSessionHost> {
  late int _lastToastId;

  @override
  void initState() {
    super.initState();
    _lastToastId = ref.read(farlinkControllerProvider).latestToast?.id ?? 0;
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
      (_, _) => _dispatchSessionToolIntent(
        context,
        ref,
        ref.read(farlinkControllerProvider).activeSession,
      ),
    );
    if (toast != null && toast.id != _lastToastId) {
      _lastToastId = toast.id;
      _scheduleToastDisplay(context, toast);
    }
    return hasSession ? const ControlDeviceView() : const SizedBox.shrink();
  }
}

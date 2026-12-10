import 'package:flutter/gestures.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../core/app_access_lock.dart';
import '../core/farlink_controller.dart';
import '../theme/farlink_theme.dart';

/// Replace the Navigator on lock so existing routes, focus and dialogs are
/// disposed before the lock screen can receive input.
class AppLockHost extends ConsumerStatefulWidget {
  const AppLockHost({super.key, required this.child});

  final Widget child;

  @override
  ConsumerState<AppLockHost> createState() => _AppLockHostState();
}

class _AppLockHostState extends ConsumerState<AppLockHost> {
  bool _tracking = false;

  @override
  void initState() {
    super.initState();
    ref.listenManual(
      farlinkControllerProvider.select(
        (state) => state.appLock?.enabled == true && !state.appLocked,
      ),
      (_, tracking) => _setTracking(tracking),
      fireImmediately: true,
    );
  }

  void _setTracking(bool enabled) {
    if (_tracking == enabled) return;
    _tracking = enabled;
    final router = GestureBinding.instance.pointerRouter;
    final keyboard = HardwareKeyboard.instance;
    if (enabled) {
      router.addGlobalRoute(_onPointer);
      keyboard.addHandler(_onKey);
    } else {
      router.removeGlobalRoute(_onPointer);
      keyboard.removeHandler(_onKey);
    }
  }

  @override
  void dispose() {
    _setTracking(false);
    super.dispose();
  }

  void _onPointer(PointerEvent event) {
    if (event is PointerDownEvent ||
        event is PointerSignalEvent ||
        event is PointerPanZoomUpdateEvent ||
        ((event is PointerMoveEvent || event is PointerHoverEvent) &&
            event.delta != Offset.zero)) {
      ref.read(farlinkControllerProvider.notifier).recordAppActivity();
    }
  }

  bool _onKey(KeyEvent event) {
    if (!event.synthesized && (event is KeyDownEvent || event is KeyRepeatEvent)) {
      ref.read(farlinkControllerProvider.notifier).recordAppActivity();
    }
    return false;
  }

  @override
  Widget build(BuildContext context) {
    final locked = ref.watch(farlinkControllerProvider.select((s) => s.appLocked));
    return locked
        ? HeroControllerScope.none(
            child: Navigator(
              key: const ValueKey('app-lock-navigator'),
              onGenerateRoute: (settings) => PageRouteBuilder<void>(
                settings: settings,
                pageBuilder: (_, _, _) => const _AppLockScreen(),
              ),
            ),
          )
        : widget.child;
  }
}

class _AppLockScreen extends ConsumerStatefulWidget {
  const _AppLockScreen();

  @override
  ConsumerState<_AppLockScreen> createState() => _AppLockScreenState();
}

class _AppLockScreenState extends ConsumerState<_AppLockScreen> {
  final _password = TextEditingController();
  String? _error;
  String? _disconnectError;

  @override
  void dispose() {
    _password.dispose();
    super.dispose();
  }

  void _unlock() {
    if (_password.text.isEmpty) {
      setState(() => _error = '请输入本机应用口令。');
      return;
    }
    final result = ref.read(farlinkControllerProvider.notifier).changeAppLock(
      AppLockAction.unlock,
      currentPassword: _password.text,
    );
    _password.clear();
    if (result != AppLockResult.ok) setState(() => _error = result.errorMessage);
  }

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final controller = ref.read(farlinkControllerProvider.notifier);
    final storageError = ref.watch(
      farlinkControllerProvider.select((s) => s.appLock?.storageError == true),
    );
    final incoming = ref.watch(
      farlinkControllerProvider.select((s) => s.snapshot.incomingSessions),
    );
    final canUnlock = controller.supportsAppLock && !storageError;
    final status = storageError
        ? '无法读取本机锁定状态。请检查本机配置是否可用。'
        : !controller.supportsAppLock
        ? AppLockResult.unavailable.errorMessage
        : _error;

    return ColoredBox(
      color: tokens.workspaceBg,
      child: SafeArea(
        child: Center(
          child: SingleChildScrollView(
            padding: const EdgeInsets.all(24),
            child: ConstrainedBox(
              constraints: const BoxConstraints(maxWidth: 420),
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.stretch,
                mainAxisSize: MainAxisSize.min,
                children: [
                  Row(
                    children: [
                      Icon(LucideIcons.lock, size: 24, color: tokens.textPrimary),
                      const SizedBox(width: 12),
                      Expanded(
                        child: Semantics(
                          header: true,
                          child: Text(
                            'Farlink 已锁定',
                            style: TextStyle(
                              color: tokens.textPrimary,
                              fontSize: 24,
                              fontWeight: FontWeight.w600,
                            ),
                          ),
                        ),
                      ),
                    ],
                  ),
                  if (canUnlock) ...[
                    const SizedBox(height: 20),
                    const Text('本机应用口令'),
                    const SizedBox(height: 6),
                    Semantics(
                      label: '本机应用口令',
                      child: ShadInput(
                        controller: _password,
                        autofocus: true,
                        obscureText: true,
                        autocorrect: false,
                        enableSuggestions: false,
                        onSubmitted: (_) => _unlock(),
                      ),
                    ),
                  ],
                  if (status != null) ...[
                    const SizedBox(height: 8),
                    Semantics(
                      liveRegion: true,
                      child: Text(status, style: TextStyle(color: tokens.danger)),
                    ),
                  ],
                  if (canUnlock) ...[
                    const SizedBox(height: 12),
                    Align(
                      alignment: Alignment.centerRight,
                      child: ShadButton(onPressed: _unlock, child: const Text('解锁')),
                    ),
                  ],
                  if (incoming.isNotEmpty) ...[
                    const SizedBox(height: 24),
                    const Text('已获准的入站连接仍在运行'),
                    const SizedBox(height: 8),
                    for (final session in incoming)
                      Row(
                        key: ValueKey((session.remoteId, session.ticket)),
                        children: [
                          Expanded(
                            child: Text(
                              session.displayName,
                              maxLines: 1,
                              overflow: TextOverflow.ellipsis,
                            ),
                          ),
                          if (session.canDisconnect)
                            ShadButton.outline(
                              onPressed: () {
                                final disconnected = controller.disconnectIncoming(
                                  session.remoteId,
                                  session.ticket,
                                );
                                setState(() => _disconnectError = disconnected
                                    ? null
                                    : '无法断开连接，连接可能已变更。');
                              },
                              child: const Text('断开'),
                            ),
                        ],
                      ),
                    if (_disconnectError case final message?)
                      Semantics(
                        liveRegion: true,
                        child: Text(message, style: TextStyle(color: tokens.danger)),
                      ),
                  ],
                ],
              ),
            ),
          ),
        ),
      ),
    );
  }
}

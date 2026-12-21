import 'dart:async';
import 'dart:math' as math;

import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../theme/farlink_theme.dart';

/// One transient message per window, above its navigator but inside the app lock.
class FarlinkToastLayer extends ConsumerStatefulWidget {
  const FarlinkToastLayer({
    super.key,
    required this.child,
    this.sessionWindow = false,
  });

  final Widget child;
  final bool sessionWindow;

  // Capture changes belong to this viewport, never to other open windows.
  static void pointerLock(BuildContext context, bool locked) {
    final layer = context.findAncestorStateOfType<_FarlinkToastLayerState>();
    if (layer == null) return;
    if (!locked) {
      if (layer._active?.symbol == ToastSymbol.pointerLock) layer._dismiss();
    } else if (layer._active == null) {
      layer._show(
        const ToastMessage(
          id: -1,
          title: '游戏鼠标已吸附',
          symbol: ToastSymbol.pointerLock,
        ),
      );
    }
  }

  @override
  ConsumerState<FarlinkToastLayer> createState() => _FarlinkToastLayerState();
}

class _FarlinkToastLayerState extends ConsumerState<FarlinkToastLayer> {
  ToastMessage? _active;
  Timer? _timer;

  @override
  void initState() {
    super.initState();
    // A newly opened window must not replay a notification from another view.
    ref.listenManual(
      farlinkControllerProvider.select((state) => state.latestToast),
      (_, message) {
        if (message == null) {
          _dismiss();
          return;
        }
        final state = ref.read(farlinkControllerProvider);
        final modeChange =
            message.symbol == ToastSymbol.watch ||
            message.symbol == ToastSymbol.control;
        if (modeChange && !widget.sessionWindow && state.sessionViewId != null) {
          return;
        }
        _show(message);
      },
    );
  }

  void _show(ToastMessage message) {
    _timer?.cancel();
    final theme = ShadTheme.of(context);
    final style = message.isError
        ? theme.destructiveToastTheme
        : theme.primaryToastTheme;
    setState(() => _active = message);
    _timer = Timer(style.duration!, _dismiss);
  }

  void _dismiss() {
    _timer?.cancel();
    if (_active != null) setState(() => _active = null);
  }

  @override
  void dispose() {
    _timer?.cancel();
    super.dispose();
  }

  static Widget _transition(Widget child, Animation<double> animation) =>
      FadeTransition(
        opacity: animation,
        child: SlideTransition(
          position: Tween(
            begin: const Offset(0, -.15),
            end: Offset.zero,
          ).animate(animation),
          child: child,
        ),
      );

  @override
  Widget build(BuildContext context) {
    final (inline, mobile, fullscreen, locked) = ref.watch(
      farlinkControllerProvider.select(
        (s) => (
          s.activeSession != null && s.sessionViewId == null,
          s.mobileViewer,
          s.fullscreen,
          s.appLocked,
        ),
      ),
    );
    final remote = widget.sessionWindow || inline;
    final media = MediaQuery.of(context);
    final view = View.of(context);
    final top = math.max(
      math.max(media.viewPadding.top, media.padding.top),
      view.viewPadding.top / view.devicePixelRatio,
    );
    // Rotation may publish one frame of zero padding before the OS restores
    // the status bar after leaving an immersive session.
    final safeTop = mobile && top == 0
        ? (media.orientation == Orientation.portrait || !remote ? 34.0 : 12.0)
        : top;
    final inset = mobile
        ? 10.0
        : remote
        ? (fullscreen ? 14.0 : 44.0)
        : 16.0;
    final message = _active;
    return Stack(
      fit: StackFit.expand,
      children: [
        widget.child,
        if (!locked)
          Align(
            alignment: Alignment.topCenter,
            child: Padding(
              padding: EdgeInsets.fromLTRB(
                14 + media.viewPadding.left,
                safeTop + inset,
                14 + media.viewPadding.right,
                8,
              ),
              child: AnimatedSwitcher(
                duration: media.disableAnimations
                    ? Duration.zero
                    : const Duration(milliseconds: 180),
                reverseDuration: media.disableAnimations
                    ? Duration.zero
                    : const Duration(milliseconds: 125),
                switchInCurve: Curves.easeOutCubic,
                switchOutCurve: Curves.easeInCubic,
                transitionBuilder: _transition,
                // Never paint two lines of unrelated feedback over each other.
                layoutBuilder: (current, outgoing) =>
                    current ?? outgoing.lastOrNull ?? const SizedBox.shrink(),
                child: message == null
                    ? null
                    : _ToastCard(
                        key: ValueKey(message.id),
                        message: message,
                        onDismiss: _dismiss,
                        passThrough: remote && !mobile && !message.isError,
                      ),
              ),
            ),
          ),
      ],
    );
  }
}

class _ToastCard extends StatelessWidget {
  const _ToastCard({
    super.key,
    required this.message,
    required this.onDismiss,
    required this.passThrough,
  });

  final ToastMessage message;
  final VoidCallback onDismiss;
  final bool passThrough;

  @override
  Widget build(BuildContext context) {
    final theme = ShadTheme.of(context);
    final style = message.isError
        ? theme.destructiveToastTheme
        : theme.primaryToastTheme;
    final tokens = FarlinkTokens.of(context);
    final accent = message.isError
        ? (theme.brightness == Brightness.dark
              ? const Color(0xFFFF858A)
              : tokens.danger)
        : tokens.brandBlue;
    final icon = message.isError
        ? LucideIcons.circleAlert
        : switch (message.symbol) {
            ToastSymbol.watch => LucideIcons.eye,
            ToastSymbol.control => LucideIcons.mousePointerClick,
            ToastSymbol.pointerLock => LucideIcons.mouse,
            ToastSymbol.info => LucideIcons.info,
          };
    final detail = message.detail?.trim() ?? '';
    return Semantics(
      liveRegion: true,
      container: true,
      child: IgnorePointer(
        ignoring: passThrough,
        child: GestureDetector(
          onTap: passThrough ? null : onDismiss,
          behavior: HitTestBehavior.opaque,
          child: Container(
            key: const ValueKey('farlink-toast'),
            constraints: style.constraints,
            padding: style.padding,
            decoration: BoxDecoration(
              color: style.backgroundColor,
              border: style.border?.toBorder(),
              borderRadius: style.radius,
              boxShadow: style.shadows,
            ),
            child: Row(
              mainAxisSize: MainAxisSize.min,
              crossAxisAlignment: detail.isEmpty
                  ? CrossAxisAlignment.center
                  : CrossAxisAlignment.start,
              children: [
                DecoratedBox(
                  decoration: BoxDecoration(
                    color: accent.withValues(alpha: .11),
                    borderRadius: farlinkFieldRadius,
                  ),
                  child: SizedBox.square(
                    dimension: 24,
                    child: Icon(icon, color: accent, size: 16),
                  ),
                ),
                const SizedBox(width: 10),
                Flexible(
                  child: SingleChildScrollView(
                    primary: false,
                    child: Column(
                      mainAxisSize: MainAxisSize.min,
                      crossAxisAlignment: CrossAxisAlignment.start,
                      children: [
                        Text(message.title, style: style.titleStyle),
                        if (detail.isNotEmpty) ...[
                          const SizedBox(height: 3),
                          Text(detail, style: style.descriptionStyle),
                        ],
                      ],
                    ),
                  ),
                ),
                if (message.isError) ...[
                  const SizedBox(width: 12),
                  Icon(
                    LucideIcons.x,
                    color: tokens.textMuted,
                    size: 15,
                    semanticLabel: '关闭提示',
                  ),
                ],
              ],
            ),
          ),
        ),
      ),
    );
  }
}

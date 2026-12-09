import 'dart:async';

import 'package:flutter/gestures.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';
import '../dialogs/connect_dialogs.dart';
import 'control_center_menu.dart';
import 'floating_ball.dart';
import 'remote_key_code.dart';
import 'view_mode_toolbar.dart';

/// ② 会话窗口 (`ControlDeviceWindowController` + `RemoteFrameViewController`
/// + `HotZoneOverlay` + SmallWindow top bar/error view in 05-界面结构.md).
class ControlDeviceView extends ConsumerStatefulWidget {
  const ControlDeviceView({super.key});

  @override
  ConsumerState<ControlDeviceView> createState() => _ControlDeviceViewState();
}

class _ControlDeviceViewState extends ConsumerState<ControlDeviceView> {
  final _transformCtrl = TransformationController();
  final _focusNode = FocusNode();
  double _zoomScale = 1.0;
  bool _hotZoneVisible = false;
  Timer? _hotZoneHideTimer;
  final _surfaceKey = GlobalKey();
  Rect? _menuAnchor;
  bool _menuFromBall = false;

  void _openControlCenter(BuildContext anchor, {bool fromBall = false}) {
    final surface =
        _surfaceKey.currentContext!.findRenderObject()! as RenderBox;
    final button = anchor.findRenderObject()! as RenderBox;
    ref.read(farlinkControllerProvider.notifier).releaseSessionInput();
    setState(() {
      _menuAnchor =
          button.localToGlobal(Offset.zero, ancestor: surface) & button.size;
      _menuFromBall = fromBall;
    });
  }

  void _closeControlCenter() {
    setState(() => _menuAnchor = null);
    _focusNode.requestFocus();
  }

  Future<void> _enterRemoteText(FarlinkController ctrl) async {
    ctrl.releaseSessionInput();
    final text = await showShadDialog<String>(
      context: context,
      builder: (_) => const _SendTextDialog(),
    );
    if (mounted && text != null && text.isNotEmpty) ctrl.sendText(text);
  }

  @override
  void dispose() {
    _hotZoneHideTimer?.cancel();
    _transformCtrl.dispose();
    _focusNode.dispose();
    super.dispose();
  }

  void _setZoom(double scale) {
    final clamped = scale.clamp(0.5, 4.0);
    setState(() => _zoomScale = clamped);
    _transformCtrl.value = Matrix4.diagonal3Values(clamped, clamped, 1.0);
  }

  void _showHotZone() {
    _hotZoneHideTimer?.cancel();
    if (!_hotZoneVisible) {
      setState(() => _hotZoneVisible = true);
    }
  }

  void _scheduleHideHotZone() {
    _hotZoneHideTimer?.cancel();
    _hotZoneHideTimer = Timer(const Duration(milliseconds: 900), () {
      if (mounted) setState(() => _hotZoneVisible = false);
    });
  }

  Future<void> _reconnect(
    FarlinkController ctrl,
    RemoteSessionState session,
  ) async {
    if (session.lanAddress.isEmpty) {
      final result =
          await showShadDialog<
            ({String password, bool remember, bool viewOnly})
          >(
            context: context,
            builder: (_) => ConnectPasswordDialog(
              targetLabel: session.displayName,
              initialViewOnly: session.watchOnly,
              viewOnlyLocked: session.viewOnlyLocked,
            ),
          );
      if (!mounted || result == null) return;
      await ctrl.disconnectActiveSession();
      await ctrl.connectById(
        remoteId: session.remoteId,
        password: result.password,
        rememberPassword: result.remember,
        viewOnly: result.viewOnly,
      );
      return;
    }
    final credentials =
        await showShadDialog<({String password, bool remember, bool viewOnly})>(
          context: context,
          builder: (_) => ConnectPasswordDialog(
            targetLabel: session.displayName,
            initialViewOnly: session.watchOnly,
            viewOnlyLocked: session.viewOnlyLocked,
          ),
        );
    if (!mounted || credentials == null) return;
    await ctrl.disconnectActiveSession();
    await ctrl.connectLan(
      address: session.lanAddress,
      port: session.lanPort,
      savedDeviceId: session.lanDeviceId,
      password: credentials.password,
      rememberPassword: credentials.remember,
      viewOnly: credentials.viewOnly,
    );
  }

  @override
  Widget build(BuildContext context) {
    final state = ref.watch(farlinkControllerProvider);
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final session = state.activeSession;
    final tokens = FarlinkTokens.of(context);
    if (session == null) return const SizedBox.shrink();

    final showTopBar = !state.fullscreen || _hotZoneVisible;
    final barHeight = state.smallWindowMode
        ? 32.0
        : state.mobileViewer
        ? 48.0
        : 38.0;

    return Focus(
      focusNode: _focusNode,
      autofocus: true,
      onFocusChange: (focused) {
        if (!focused) ctrl.releaseSessionInput();
      },
      onKeyEvent: (_, event) {
        if (_menuAnchor != null &&
            event is KeyDownEvent &&
            event.logicalKey == LogicalKeyboardKey.escape) {
          _closeControlCenter();
          return KeyEventResult.handled;
        }
        if (_menuAnchor != null ||
            session.watchOnly ||
            session.viewOnlyLocked) {
          return KeyEventResult.ignored;
        }
        if (event is KeyDownEvent || event is KeyUpEvent) {
          final code = remoteKeyCode(event.physicalKey);
          if (code == null) return KeyEventResult.ignored;
          ctrl.sendKey(keyCode: code, isDown: event is KeyDownEvent);
          return KeyEventResult.handled;
        }
        return KeyEventResult.ignored;
      },
      child: ColoredBox(
        color: const Color(0xFF0A0B0E),
        child: SafeArea(
          child: Stack(
            key: _surfaceKey,
            fit: StackFit.expand,
            children: [
              // Video surface with zoom/pan & pointer dispatch
              Positioned.fill(
                child: Padding(
                  padding: EdgeInsets.only(
                    top: state.fullscreen ? 0 : barHeight,
                  ),
                  child: _VideoViewport(
                    textureId: state.activeTextureId,
                    status: session.status,
                    sourceWidth: session.width,
                    sourceHeight: session.height,
                    credentialRejected: session.credentialRejected,
                    displayName: session.displayName,
                    watchOnly: session.watchOnly,
                    smallWindowMode: state.smallWindowMode,
                    transformController: _transformCtrl,
                    onScaleChanged: (s) => setState(() => _zoomScale = s),
                    onPointerEvent: (flag, nx, ny, wheel) => ctrl.sendMouse(
                      actionFlag: flag,
                      normX: nx,
                      normY: ny,
                      wheelY: wheel,
                    ),
                    onReconnect: () => _reconnect(ctrl, session),
                    onDisconnect: ctrl.disconnectActiveSession,
                  ),
                ),
              ),

              // Top HotZone trigger strip for fullscreen mode (`HotZoneOverlay`)
              if (state.fullscreen)
                Positioned(
                  top: 0,
                  left: 0,
                  right: 0,
                  height: 12,
                  child: MouseRegion(
                    onEnter: (_) => _showHotZone(),
                    child: const SizedBox.expand(),
                  ),
                ),

              // Top bar: Small-window top bar OR ControlDeviceTitleBar / HotZone bar
              AnimatedPositioned(
                duration: const Duration(milliseconds: 160),
                curve: Curves.easeOut,
                top: showTopBar ? 0 : -44,
                left: 0,
                right: 0,
                child: MouseRegion(
                  onEnter: (_) => _showHotZone(),
                  onExit: (_) {
                    if (state.fullscreen) _scheduleHideHotZone();
                  },
                  child: state.smallWindowMode
                      ? _SmallWindowTopBar(
                          title: session.displayName,
                          opacity: state.smallWindowOpacity,
                          onOpacityChanged: ctrl.setSmallWindowOpacity,
                          onRestore: () => ctrl.setSmallWindowMode(false),
                          onDisconnect: ctrl.disconnectActiveSession,
                        )
                      : _SessionTopBar(
                          title: session.displayName,
                          status: session.status,
                          traversal: session.traversal,
                          watchOnly: session.watchOnly,
                          viewOnlyLocked: session.viewOnlyLocked,
                          height: barHeight,
                          mobile: state.mobileViewer,
                          onOpenMenu: (anchor) => _openControlCenter(anchor),
                          onSendText: session.isConnected && !session.watchOnly
                              ? () => _enterRemoteText(ctrl)
                              : null,
                          fullscreen: state.fullscreen,
                          onToggleWatch: () =>
                              ctrl.setWatchOnly(!session.watchOnly),
                          onToggleFullscreen: () =>
                              ctrl.setFullscreen(!state.fullscreen),
                          onDisconnect: ctrl.disconnectActiveSession,
                        ),
                ),
              ),

              // Network stats HUD overlay (optional)
              if (state.showStatsOverlay && !state.smallWindowMode)
                Positioned(
                  left: 14,
                  bottom: 14,
                  child: Container(
                    padding: const EdgeInsets.symmetric(
                      horizontal: 10,
                      vertical: 7,
                    ),
                    decoration: BoxDecoration(
                      color: const Color(0xCC111318),
                      borderRadius: BorderRadius.circular(8),
                      border: Border.all(color: const Color(0x33FFFFFF)),
                    ),
                    child: Text(
                      ctrl.sessionNetworkSummary(),
                      style: const TextStyle(
                        fontSize: 11.5,
                        color: Color(0xFFF3F4F6),
                        fontFeatures: [FontFeature.tabularFigures()],
                      ),
                    ),
                  ),
                ),

              // View-mode dedicated bottom toolbar (`ViewModeToolbarView`)
              if (session.watchOnly && !state.smallWindowMode)
                Positioned(
                  bottom: 18,
                  left: 0,
                  right: 0,
                  child: Center(
                    child: ViewModeToolbar(
                      zoomScale: _zoomScale,
                      viewOnlyLocked: session.viewOnlyLocked,
                      showSmallWindow: !state.mobileViewer,
                      smallWindowMode: state.smallWindowMode,
                      onZoomOut: () => _setZoom(_zoomScale - 0.25),
                      onZoomReset: () => _setZoom(1.0),
                      onZoomIn: () => _setZoom(_zoomScale + 0.25),
                      onToggleSmallWindow: () =>
                          ctrl.setSmallWindowMode(!state.smallWindowMode),
                      onReturnToControl: () => ctrl.setWatchOnly(false),
                    ),
                  ),
                ),

              if (!state.smallWindowMode && state.fullscreen)
                FloatingBallOverlay(
                  onOpen: (anchor) =>
                      _openControlCenter(anchor, fromBall: true),
                ),

              // Small-window corner opacity badge when dimmed
              if (state.smallWindowMode && state.smallWindowOpacity < 0.99)
                Positioned(
                  right: 8,
                  bottom: 8,
                  child: Container(
                    padding: const EdgeInsets.symmetric(
                      horizontal: 6,
                      vertical: 2,
                    ),
                    decoration: BoxDecoration(
                      color: tokens.cardBg.withValues(alpha: 0.8),
                      borderRadius: BorderRadius.circular(5),
                    ),
                    child: Text(
                      '${(state.smallWindowOpacity * 100).round()}%',
                      style: TextStyle(fontSize: 10, color: tokens.textPrimary),
                    ),
                  ),
                ),
              if (_menuAnchor case final anchor?)
                Positioned.fill(
                  child: ControlCenterMenu(
                    anchor: anchor,
                    fromBall: _menuFromBall,
                    onClose: _closeControlCenter,
                    onZoom: (factor) =>
                        _setZoom(factor == 0 ? 1 : _zoomScale * factor),
                  ),
                ),
            ],
          ),
        ),
      ),
    );
  }
}

class _VideoViewport extends StatelessWidget {
  const _VideoViewport({
    required this.textureId,
    required this.status,
    required this.sourceWidth,
    required this.sourceHeight,
    required this.credentialRejected,
    required this.displayName,
    required this.watchOnly,
    required this.smallWindowMode,
    required this.transformController,
    required this.onScaleChanged,
    required this.onPointerEvent,
    required this.onReconnect,
    required this.onDisconnect,
  });

  final int? textureId;
  final String status;
  final int sourceWidth;
  final int sourceHeight;
  final bool credentialRejected;
  final String displayName;
  final bool watchOnly;
  final bool smallWindowMode;
  final TransformationController transformController;
  final ValueChanged<double> onScaleChanged;
  final void Function(int flag, double nx, double ny, double wheel)
  onPointerEvent;
  final VoidCallback onReconnect;
  final VoidCallback onDisconnect;

  @override
  Widget build(BuildContext context) {
    // Independent small-window error view (`ControlDeviceSmallWindowErrorView`)
    if (credentialRejected ||
        status == 'failed' ||
        status == 'disconnected' ||
        status == 'closed') {
      return Center(
        child: Padding(
          padding: const EdgeInsets.all(16),
          child: Column(
            mainAxisSize: MainAxisSize.min,
            children: [
              const Icon(
                LucideIcons.wifiOff,
                size: 28,
                color: Color(0xFFEF4444),
              ),
              const SizedBox(height: 10),
              Text(
                credentialRejected
                    ? '身份验证失败'
                    : smallWindowMode
                    ? '画面已断开'
                    : '与 $displayName 的连接已中断',
                style: const TextStyle(
                  fontSize: 13,
                  fontWeight: FontWeight.w600,
                  color: Color(0xFFF3F4F6),
                ),
              ),
              const SizedBox(height: 12),
              Row(
                mainAxisSize: MainAxisSize.min,
                children: [
                  ShadButton(
                    size: ShadButtonSize.sm,
                    onPressed: onReconnect,
                    child: const Text('重新连接'),
                  ),
                  const SizedBox(width: 8),
                  ShadButton.outline(
                    size: ShadButtonSize.sm,
                    onPressed: onDisconnect,
                    child: const Text('返回列表'),
                  ),
                ],
              ),
            ],
          ),
        ),
      );
    }

    if (textureId == null ||
        status != 'connected' ||
        sourceWidth <= 0 ||
        sourceHeight <= 0) {
      return Center(
        child: Column(
          mainAxisSize: MainAxisSize.min,
          children: [
            const Icon(
              LucideIcons.loaderCircle,
              size: 26,
              color: Color(0xFF9CA3AF),
            ),
            const SizedBox(height: 10),
            Text(
              status == 'connected' ? '等待远端视频帧…' : '正在建立连接…',
              style: const TextStyle(fontSize: 13, color: Color(0xFFD1D5DB)),
            ),
          ],
        ),
      );
    }

    return LayoutBuilder(
      builder: (context, constraints) {
        final fitted = applyBoxFit(
          BoxFit.contain,
          Size(sourceWidth.toDouble(), sourceHeight.toDouble()),
          constraints.biggest,
        ).destination;
        if (fitted.isEmpty) return const SizedBox.shrink();
        final picture = Center(
          child: SizedBox.fromSize(
            size: fitted,
            child: watchOnly
                ? Texture(
                    textureId: textureId!,
                    filterQuality: FilterQuality.medium,
                  )
                : _RemotePointerSurface(
                    textureId: textureId!,
                    size: fitted,
                    send: onPointerEvent,
                  ),
          ),
        );
        if (!watchOnly) return picture;
        return InteractiveViewer(
          transformationController: transformController,
          minScale: 0.5,
          maxScale: 4.0,
          onInteractionUpdate: (_) =>
              onScaleChanged(transformController.value.getMaxScaleOnAxis()),
          child: picture,
        );
      },
    );
  }
}

class _RemotePointerSurface extends StatefulWidget {
  const _RemotePointerSurface({
    required this.textureId,
    required this.size,
    required this.send,
  });
  final int textureId;
  final Size size;
  final void Function(int, double, double, double) send;

  @override
  State<_RemotePointerSurface> createState() => _RemotePointerSurfaceState();
}

class _RemotePointerSurfaceState extends State<_RemotePointerSurface> {
  int? _pointer;
  int _buttons = 0;

  void _send(int flag, Offset location, [double wheel = 0]) => widget.send(
    flag,
    (location.dx / widget.size.width).clamp(0, 1),
    (location.dy / widget.size.height).clamp(0, 1),
    wheel,
  );

  void _buttonsChanged(int next, Offset location) {
    for (final (mask, down) in const [
      (kPrimaryButton, 1),
      (kSecondaryButton, 3),
      (kTertiaryButton, 5),
    ]) {
      if (((_buttons ^ next) & mask) != 0) {
        _send((next & mask) != 0 ? down : down + 1, location);
      }
    }
    _buttons = next;
  }

  void _finish(PointerEvent event) {
    if (_pointer != event.pointer) return;
    _buttonsChanged(0, event.localPosition);
    _pointer = null;
  }

  @override
  Widget build(BuildContext context) => Listener(
    behavior: HitTestBehavior.opaque,
    onPointerHover: (event) => _send(0, event.localPosition),
    onPointerDown: (event) {
      if (_pointer != null) return;
      _pointer = event.pointer;
      _buttonsChanged(event.buttons, event.localPosition);
    },
    onPointerMove: (event) {
      if (_pointer != event.pointer) return;
      _buttonsChanged(event.buttons, event.localPosition);
      _send(0, event.localPosition);
    },
    onPointerUp: _finish,
    onPointerCancel: _finish,
    onPointerSignal: (event) {
      if (event is PointerScrollEvent) {
        if (event.scrollDelta.dy != 0) {
          _send(7, event.localPosition, -event.scrollDelta.dy);
        }
        if (event.scrollDelta.dx != 0) {
          _send(8, event.localPosition, -event.scrollDelta.dx);
        }
      }
    },
    child: Texture(
      textureId: widget.textureId,
      filterQuality: FilterQuality.medium,
    ),
  );
}

class _SendTextDialog extends StatefulWidget {
  const _SendTextDialog();
  @override
  State<_SendTextDialog> createState() => _SendTextDialogState();
}

class _SendTextDialogState extends State<_SendTextDialog> {
  final _input = TextEditingController();
  @override
  void dispose() {
    _input.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) => ShadDialog(
    title: const Text('发送文字'),
    actions: [
      ShadButton.outline(
        onPressed: () => Navigator.of(context).pop(),
        child: const Text('取消'),
      ),
      ShadButton(
        onPressed: () => Navigator.of(context).pop(_input.text),
        child: const Text('发送'),
      ),
    ],
    child: ShadInput(
      controller: _input,
      autofocus: true,
      onSubmitted: (value) => Navigator.of(context).pop(value),
    ),
  );
}

class _SessionTopBar extends StatelessWidget {
  const _SessionTopBar({
    required this.title,
    required this.status,
    required this.traversal,
    required this.watchOnly,
    required this.viewOnlyLocked,
    required this.height,
    required this.mobile,
    required this.onOpenMenu,
    required this.onSendText,
    required this.fullscreen,
    required this.onToggleWatch,
    required this.onToggleFullscreen,
    required this.onDisconnect,
  });

  final String title;
  final String status;
  final String traversal;
  final bool watchOnly;
  final bool viewOnlyLocked;
  final double height;
  final bool mobile;
  final void Function(BuildContext) onOpenMenu;
  final VoidCallback? onSendText;
  final bool fullscreen;
  final VoidCallback onToggleWatch;
  final VoidCallback onToggleFullscreen;
  final VoidCallback onDisconnect;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return Container(
      height: height,
      padding: EdgeInsets.only(
        left: defaultTargetPlatform == TargetPlatform.macOS && !fullscreen
            ? 84
            : 12,
        right: 12,
      ),
      decoration: BoxDecoration(
        color: tokens.workspaceBg.withValues(alpha: 0.94),
        border: Border(bottom: BorderSide(color: tokens.border)),
      ),
      child: Row(
        children: [
          Container(
            width: 7,
            height: 7,
            decoration: BoxDecoration(
              shape: BoxShape.circle,
              color: status == 'connected'
                  ? tokens.onlineGreen
                  : tokens.warning,
            ),
          ),
          const SizedBox(width: 8),
          Flexible(
            child: Text(
              title,
              maxLines: 1,
              overflow: TextOverflow.ellipsis,
              style: TextStyle(
                fontSize: 12.5,
                fontWeight: FontWeight.w600,
                color: tokens.textPrimary,
              ),
            ),
          ),
          const SizedBox(width: 8),
          ShadBadge.secondary(
            child: Text(switch (status) {
              'connected' when traversal == 'direct' => '直连',
              'connected' when traversal == 'relay' => '中转',
              'connected' => '已连接',
              'connecting' => '连接中',
              _ => '已断开',
            }, style: const TextStyle(fontSize: 10)),
          ),
          const Spacer(),
          ShadButton.ghost(
            size: ShadButtonSize.sm,
            height: mobile ? 48 : 26,
            padding: const EdgeInsets.symmetric(horizontal: 8),
            onPressed: viewOnlyLocked ? null : onToggleWatch,
            child: Text(
              watchOnly ? '返回控制' : '观看模式',
              style: const TextStyle(fontSize: 11.5),
            ),
          ),
          if (onSendText != null && mobile)
            ShadTooltip(
              builder: (_) => const Text('发送文字'),
              child: ShadButton.ghost(
                width: 44,
                height: 44,
                padding: EdgeInsets.zero,
                onPressed: onSendText,
                child: const Icon(LucideIcons.keyboard, size: 16),
              ),
            ),
          if (!fullscreen)
            Builder(
              builder: (anchor) => ShadTooltip(
                builder: (_) => const Text('控制中心'),
                child: ShadButton.ghost(
                  width: mobile ? 48 : 30,
                  height: mobile ? 48 : 28,
                  padding: EdgeInsets.zero,
                  onPressed: () => onOpenMenu(anchor),
                  child: const Icon(LucideIcons.slidersHorizontal, size: 16),
                ),
              ),
            ),
          if (!mobile && fullscreen)
            ShadButton.ghost(
              width: 28,
              height: 26,
              padding: EdgeInsets.zero,
              onPressed: onToggleFullscreen,
              child: const Icon(LucideIcons.minimize2, size: 14),
            ),
          const SizedBox(width: 4),
          ShadButton.destructive(
            size: ShadButtonSize.sm,
            height: mobile ? 48 : 26,
            padding: const EdgeInsets.symmetric(horizontal: 10),
            onPressed: onDisconnect,
            child: const Text('断开', style: TextStyle(fontSize: 11.5)),
          ),
        ],
      ),
    );
  }
}

/// ⑦ 小窗顶部条 (`ControlDeviceSmallWindowTopBar` in 05-界面结构.md).
class _SmallWindowTopBar extends StatelessWidget {
  const _SmallWindowTopBar({
    required this.title,
    required this.opacity,
    required this.onOpacityChanged,
    required this.onRestore,
    required this.onDisconnect,
  });

  final String title;
  final double opacity;
  final ValueChanged<double> onOpacityChanged;
  final VoidCallback onRestore;
  final VoidCallback onDisconnect;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return Container(
      height: 32,
      padding: const EdgeInsets.symmetric(horizontal: 8),
      decoration: BoxDecoration(
        color: tokens.workspaceBg.withValues(alpha: 0.94),
        border: Border(bottom: BorderSide(color: tokens.border)),
      ),
      child: Row(
        children: [
          Expanded(
            child: Text(
              title,
              overflow: TextOverflow.ellipsis,
              style: TextStyle(
                fontSize: 11.5,
                fontWeight: FontWeight.w600,
                color: tokens.textPrimary,
              ),
            ),
          ),
          SizedBox(
            width: 72,
            child: ShadSlider(
              initialValue: opacity,
              min: 0.35,
              max: 1.0,
              onChanged: onOpacityChanged,
            ),
          ),
          const SizedBox(width: 4),
          ShadButton.ghost(
            size: ShadButtonSize.sm,
            width: 24,
            height: 24,
            padding: EdgeInsets.zero,
            onPressed: onRestore,
            child: Icon(
              LucideIcons.maximize2,
              size: 13,
              color: tokens.textPrimary,
            ),
          ),
          ShadButton.ghost(
            size: ShadButtonSize.sm,
            width: 24,
            height: 24,
            padding: EdgeInsets.zero,
            onPressed: onDisconnect,
            child: Icon(LucideIcons.x, size: 13, color: tokens.danger),
          ),
        ],
      ),
    );
  }
}

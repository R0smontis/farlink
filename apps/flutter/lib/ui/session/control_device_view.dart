import 'dart:async';
import 'dart:math' as math;

import 'package:flutter/gestures.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';
import 'package:window_manager/window_manager.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../core/native_bridge.dart';
import '../../theme/farlink_theme.dart';
import '../dialogs/connect_dialogs.dart';
import 'control_center_menu.dart';
import 'floating_ball.dart';
import 'remote_key_code.dart';
import 'session_network_panel.dart';
import 'session_privacy_presentation.dart';
import 'session_safety_popover.dart';
import 'view_mode_toolbar.dart';
import 'view_annotations.dart';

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
  final _zoomPercent = ValueNotifier(100);
  bool _hotZoneVisible = false;
  Timer? _hotZoneHideTimer;
  final _surfaceKey = GlobalKey();
  Rect? _menuAnchor;
  Rect? _safetyAnchor;
  bool _menuFromBall = false;
  double _trafficLightCenter = 16;
  final _annotations = ViewAnnotations();
  bool _actualSize = false;
  bool _annotating = false;
  bool _pinToolbar = false;
  bool _hideFullscreenBall = false;
  bool _swapCtrlCommand = false;
  final _localShortcutKeys = <PhysicalKeyboardKey>{};
  final _pinnedToolbarKeys = <PhysicalKeyboardKey>{};
  bool _smallWindowShortcutPending = false;
  int _pointerEpoch = 0;

  KeyEventResult _handleLocalShortcut(
    KeyEvent event,
    FarlinkController ctrl, {
    required bool mobileViewer,
    required bool fullscreen,
    required bool connected,
    required int displayCount,
    required int selectedDisplay,
    required bool watchOnly,
    required bool viewOnlyLocked,
  }) {
    if (_localShortcutKeys.contains(event.physicalKey)) {
      if (event is KeyUpEvent) _localShortcutKeys.remove(event.physicalKey);
      return KeyEventResult.handled;
    }
    if (event is! KeyDownEvent || mobileViewer) {
      return KeyEventResult.ignored;
    }
    final keys = HardwareKeyboard.instance;
    final key = event.logicalKey;
    if (key == LogicalKeyboardKey.backslash &&
        keys.isControlPressed &&
        !keys.isAltPressed &&
        !keys.isPhysicalKeyPressed(PhysicalKeyboardKey.altLeft) &&
        !keys.isPhysicalKeyPressed(PhysicalKeyboardKey.altRight) &&
        !keys.isLogicalKeyPressed(LogicalKeyboardKey.altGraph) &&
        !keys.isMetaPressed &&
        !keys.isShiftPressed) {
      final current = ref.read(farlinkControllerProvider);
      final shortcut = fullscreenToolbarShortcut(
        defaultTargetPlatform,
        current.fullscreen,
      );
      if (!current.mobileViewer && shortcut != null) {
        _pinnedToolbarKeys.add(event.physicalKey);
        if (!event.synthesized) _togglePinnedToolbar();
        return KeyEventResult.handled;
      }
    }
    if (!keys.isControlPressed ||
        !keys.isAltPressed ||
        keys.isMetaPressed ||
        keys.isShiftPressed) {
      return KeyEventResult.ignored;
    }
    if (key == LogicalKeyboardKey.enter) {
      unawaited(ctrl.setFullscreen(!fullscreen));
    } else if (key == LogicalKeyboardKey.keyN &&
        connected &&
        displayCount > 1) {
      ctrl.selectSessionDisplay((selectedDisplay + 1) % displayCount);
    } else if (key == LogicalKeyboardKey.keyV && !viewOnlyLocked) {
      ctrl.setWatchOnly(!watchOnly);
    } else if (key == LogicalKeyboardKey.keyU) {
      // Read live window state; two physical presses can arrive before paint.
      final current = ref.read(farlinkControllerProvider);
      final shortcut = windowedSmallWindowShortcut(
        defaultTargetPlatform,
        current.fullscreen,
      );
      if (current.mobileViewer || shortcut == null) {
        return KeyEventResult.ignored;
      }
      // Windows layouts can report AltGr as Ctrl + right Alt. That remains
      // ordinary remote input, not the local Ctrl + left Alt shortcut.
      if (defaultTargetPlatform == TargetPlatform.windows &&
          (!keys.isPhysicalKeyPressed(PhysicalKeyboardKey.altLeft) ||
              keys.isPhysicalKeyPressed(PhysicalKeyboardKey.altRight))) {
        return KeyEventResult.ignored;
      }
      if (!event.synthesized) {
        unawaited(
          _toggleSmallWindowFromKeyboard(ctrl, !current.smallWindowMode),
        );
      }
    } else {
      return KeyEventResult.ignored;
    }
    _localShortcutKeys.add(event.physicalKey);
    return KeyEventResult.handled;
  }

  void _togglePinnedToolbar() => setState(() => _pinToolbar = !_pinToolbar);

  bool _consumePinnedToolbarKey(KeyEvent event) {
    if (!_pinnedToolbarKeys.contains(event.physicalKey)) return false;
    // Fullscreen/focus/overlay changes can happen while the local key is held.
    // A fresh HardwareKeyboard down also retires an old up missed while away.
    if (event is KeyDownEvent || event is KeyUpEvent) {
      _pinnedToolbarKeys.remove(event.physicalKey);
    }
    return event is! KeyDownEvent;
  }

  Future<void> _toggleSmallWindowFromKeyboard(
    FarlinkController ctrl,
    bool enabled,
  ) async {
    if (_smallWindowShortcutPending) return;
    _smallWindowShortcutPending = true;
    try {
      await ctrl.setSmallWindowMode(enabled);
    } catch (_) {
      if (mounted) ctrl.emitToast('无法切换小窗模式', isError: true);
    } finally {
      _smallWindowShortcutPending = false;
    }
  }

  final _elapsed = ValueNotifier(Duration.zero);
  final _connectedClock = Stopwatch();
  Timer? _clockTick;

  void _setClockRunning(bool connected) {
    _clockTick?.cancel();
    _clockTick = null;
    _connectedClock.stop();
    _connectedClock.reset();
    _elapsed.value = Duration.zero;
    if (connected && !ref.read(farlinkControllerProvider).mobileViewer) {
      _connectedClock.start();
      _clockTick = Timer.periodic(const Duration(seconds: 1), (_) {
        _elapsed.value = _connectedClock.elapsed;
      });
    }
  }

  void _setActualSize(bool enabled) {
    _setZoom(1);
    setState(() => _actualSize = enabled);
  }

  @override
  void initState() {
    super.initState();
    _setClockRunning(
      ref.read(farlinkControllerProvider).activeSession?.isConnected == true,
    );
    if (defaultTargetPlatform == TargetPlatform.macOS) {
      unawaited(_alignWithTrafficLights());
    }
  }

  Future<void> _alignWithTrafficLights() async {
    final center = await FarlinkNativeBridge.trafficLightCenter();
    if (mounted && center != null && center != _trafficLightCenter) {
      setState(() => _trafficLightCenter = center);
    }
  }

  void _openControlCenter(BuildContext anchor, {bool fromBall = false}) {
    final surface =
        _surfaceKey.currentContext!.findRenderObject()! as RenderBox;
    final button = anchor.findRenderObject()! as RenderBox;
    ref.read(farlinkControllerProvider.notifier).releaseSessionInput();
    setState(() {
      _safetyAnchor = null;
      _menuAnchor =
          button.localToGlobal(Offset.zero, ancestor: surface) & button.size;
      _menuFromBall = fromBall;
    });
  }

  void _closeControlCenter() {
    setState(() => _menuAnchor = null);
    _focusNode.requestFocus();
  }

  void _openSafetyPopover(BuildContext anchor) {
    final surface =
        _surfaceKey.currentContext!.findRenderObject()! as RenderBox;
    final button = anchor.findRenderObject()! as RenderBox;
    ref.read(farlinkControllerProvider.notifier).releaseSessionInput();
    setState(() {
      _menuAnchor = null;
      _safetyAnchor =
          button.localToGlobal(Offset.zero, ancestor: surface) & button.size;
    });
  }

  void _closeSafetyPopover() {
    setState(() => _safetyAnchor = null);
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
    _clockTick?.cancel();
    _elapsed.dispose();
    _transformCtrl.dispose();
    _zoomPercent.dispose();
    _annotations.dispose();
    _focusNode.dispose();
    super.dispose();
  }

  void _updateZoomScale(double scale) {
    if (_zoomScale == scale) return;
    // Gesture geometry already comes from _transformCtrl. Only the
    // integer percentage in the watching toolbar needs a widget update.
    _zoomScale = scale;
    _zoomPercent.value = (scale * 100).round();
  }

  void _setZoom(double scale) {
    final clamped = scale.clamp(0.5, 4.0);
    _updateZoomScale(clamped);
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
    // Keep sample-only updates out of the video/toolbar subtree. The visible
    // network panel independently watches the fields it shows.
    final state = ref.watch(
      farlinkControllerProvider.select((value) {
        final s = value.activeSession;
        return (
          activeSessionId: value.activeSessionId,
          activeTextureId: value.activeTextureId,
          fullscreen: value.fullscreen,
          mobileViewer: value.mobileViewer,
          smallWindowMode: value.smallWindowMode,
          smallWindowOpacity: value.smallWindowOpacity,
          showStatsOverlay: value.showStatsOverlay,
          session: s == null
              ? null
              : (
                  remoteId: s.remoteId,
                  displayName: s.displayName,
                  status: s.status,
                  isConnected: s.isConnected,
                  traversal: s.traversal,
                  width: s.width,
                  height: s.height,
                  credentialRejected: s.credentialRejected,
                  selectedDisplay: s.selectedDisplay,
                  displayCount: s.displayCount,
                  watchOnly: s.watchOnly,
                  viewOnlyLocked: s.viewOnlyLocked,
                  privacyBadge: s.privacyStatusBadge(
                    coreLoaded: value.snapshot.coreLoaded,
                  ),
                  microphoneEnabled: s.microphoneEnabled,
                ),
        );
      }),
    );
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final session = state.session;
    final tokens = FarlinkTokens.of(context);
    if (session == null) return const SizedBox.shrink();
    ref.listen(
      farlinkControllerProvider.select((value) {
        final current = value.activeSession;
        return (
          selectedId: value.activeSessionId,
          routedId: current?.remoteId,
          connected: current?.isConnected,
          watchOnly: current?.watchOnly,
        );
      }),
      (previous, next) {
        // Watch ownership, not texture or error metadata. Invalidate the
        // surface immediately even if a reconnect reuses both IDs before paint.
        _pointerEpoch++;
        if (previous?.connected != next.connected) {
          _setClockRunning(next.connected == true);
        }
        if (previous?.watchOnly != next.watchOnly &&
            next.watchOnly != true &&
            _annotating) {
          setState(() => _annotating = false);
        }
      },
    );
    final pointerEpoch = _pointerEpoch;

    final showTopBar = !state.fullscreen || _hotZoneVisible || _pinToolbar;
    final macTitleBar =
        defaultTargetPlatform == TargetPlatform.macOS && !state.fullscreen;
    final windowsTitleBar =
        defaultTargetPlatform == TargetPlatform.windows && !state.fullscreen;
    final barHeight = macTitleBar
        ? 2 * _trafficLightCenter + 1
        : state.smallWindowMode
        ? 32.0
        : state.mobileViewer
        ? 48.0
        : windowsTitleBar
        ? kWindowCaptionHeight
        : 38.0;
    // Read outside SafeArea: opposite gutters can move the picture without
    // changing its fitted size or the viewport constraints.
    final mobileInsets = state.mobileViewer
        ? MediaQuery.paddingOf(context)
        : null;

    return Focus(
      focusNode: _focusNode,
      autofocus: true,
      onFocusChange: (focused) {
        if (!focused) {
          ctrl.releaseSessionInput();
          _localShortcutKeys.clear();
        }
      },
      onKeyEvent: (_, event) {
        if (_consumePinnedToolbarKey(event)) return KeyEventResult.handled;
        if ((_menuAnchor != null || _safetyAnchor != null) &&
            event is KeyDownEvent &&
            event.logicalKey == LogicalKeyboardKey.escape) {
          if (_menuAnchor != null) _closeControlCenter();
          if (_safetyAnchor != null) _closeSafetyPopover();
          return KeyEventResult.handled;
        }
        if (_menuAnchor == null &&
            _safetyAnchor == null &&
            _handleLocalShortcut(
                  event,
                  ctrl,
                  mobileViewer: state.mobileViewer,
                  fullscreen: state.fullscreen,
                  connected: session.isConnected,
                  displayCount: session.displayCount,
                  selectedDisplay: session.selectedDisplay,
                  watchOnly: session.watchOnly,
                  viewOnlyLocked: session.viewOnlyLocked,
                ) ==
                KeyEventResult.handled) {
          return KeyEventResult.handled;
        }
        if (_menuAnchor != null ||
            _safetyAnchor != null ||
            session.watchOnly ||
            session.viewOnlyLocked) {
          return KeyEventResult.ignored;
        }
        if (event is KeyDownEvent || event is KeyUpEvent) {
          var code = remoteKeyCode(event.physicalKey);
          if (_swapCtrlCommand) {
            code = switch (code) {
              0xa2 => 0x5b,
              0xa3 => 0x5c,
              0x5b => 0xa2,
              0x5c => 0xa3,
              _ => code,
            };
          }
          if (code == null) return KeyEventResult.ignored;
          ctrl.sendKey(keyCode: code, isDown: event is KeyDownEvent);
          return KeyEventResult.handled;
        }
        return KeyEventResult.ignored;
      },
      child: ColoredBox(
        color: const Color(0xFF0A0B0E),
        child: SafeArea(
          child: LayoutBuilder(
            builder: (context, constraints) => Stack(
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
                      actualSize: _actualSize,
                      annotating: _annotating,
                      annotations: _annotations,
                      smallWindowMode: state.smallWindowMode,
                      mobileInsets: mobileInsets,
                      pointerEpoch: pointerEpoch,
                      transformController: _transformCtrl,
                      onScaleChanged: _updateZoomScale,
                      onPointerEvent: (flag, nx, ny, wheel) {
                        if (!mounted || pointerEpoch != _pointerEpoch) return;
                        ctrl.sendMouse(
                          actionFlag: flag,
                          normX: nx,
                          normY: ny,
                          wheelY: wheel,
                        );
                      },
                      onReconnect: () async {
                        final active = ref
                            .read(farlinkControllerProvider)
                            .activeSession;
                        if (active != null &&
                            active.remoteId == session.remoteId) {
                          await _reconnect(ctrl, active);
                        }
                      },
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
                  top: showTopBar ? 0 : -barHeight,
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
                            height: barHeight,
                            leadingInset: macTitleBar ? 84 : 12,
                            opacity: state.smallWindowOpacity,
                            onOpacityChanged: ctrl.setSmallWindowOpacity,
                            onRestore: () => ctrl.setSmallWindowMode(false),
                            onOpenMenu: (anchor) => _openControlCenter(anchor),
                          )
                        : _SessionTopBar(
                            title: session.displayName,
                            status: session.status,
                            traversal: session.traversal,
                            onOpenNetwork: ctrl.toggleStatsOverlay,
                            displayNumber: session.selectedDisplay + 1,
                            privacyBadge: session.privacyBadge,
                            microphoneEnabled: session.microphoneEnabled,
                            onOpenSafety: _openSafetyPopover,
                            onToggleMicrophone: () {
                              final next = !session.microphoneEnabled;
                              ctrl.updateSessionUiStub(microphoneEnabled: next);
                              ctrl.emitToast(
                                next ? '已开启麦克风（UI 预览，后端待接入）' : '已关闭麦克风',
                              );
                            },
                            onSwitchDisplay:
                                session.displayCount > 1 && session.isConnected
                                ? () => ctrl.selectSessionDisplay(
                                    (session.selectedDisplay + 1) %
                                        session.displayCount,
                                  )
                                : null,
                            windowsTitleBar: windowsTitleBar,
                            duration: _elapsed,
                            onWindowsClose: ctrl.disconnectActiveSession,
                            watchOnly: session.watchOnly,
                            viewOnlyLocked: session.viewOnlyLocked,
                            height: barHeight,
                            leadingInset: macTitleBar ? 84 : 12,
                            mobile: state.mobileViewer,
                            onOpenMenu: (anchor) => _openControlCenter(anchor),
                            onSendText:
                                session.isConnected && !session.watchOnly
                                ? () => _enterRemoteText(ctrl)
                                : null,
                            fullscreen: state.fullscreen,
                            showMenuButton:
                                !state.fullscreen || _hideFullscreenBall,
                            onToggleWatch: () =>
                                ctrl.setWatchOnly(!session.watchOnly),
                            onToggleFullscreen: () =>
                                ctrl.setFullscreen(!state.fullscreen),
                          ),
                  ),
                ),

                SessionNetworkPanel(
                  viewport: constraints.biggest,
                  visible: state.showStatsOverlay && !state.smallWindowMode,
                  onClose: ctrl.toggleStatsOverlay,
                  onCopyAll: () {
                    final s = _elapsed.value.inSeconds;
                    final clock = [
                      s ~/ 3600,
                      s ~/ 60 % 60,
                      s % 60,
                    ].map((n) => n.toString().padLeft(2, '0')).join(':');
                    Clipboard.setData(
                      ClipboardData(
                        text: ctrl.sessionNetworkSummary(durationText: clock),
                      ),
                    );
                    ctrl.emitToast('已复制全部网络信息');
                  },
                ),

                // View-mode dedicated bottom toolbar (`ViewModeToolbarView`)
                if (session.watchOnly && !state.smallWindowMode)
                  Positioned(
                    bottom: 18,
                    left: 0,
                    right: 0,
                    child: Center(
                      child: ViewModeToolbar(
                        zoomPercent: _zoomPercent,
                        viewOnlyLocked: session.viewOnlyLocked,
                        showSmallWindow: !state.mobileViewer,
                        smallWindowMode: state.smallWindowMode,
                        annotating: _annotating,
                        onToggleAnnotation: session.isConnected
                            ? () => setState(() => _annotating = !_annotating)
                            : null,
                        onClearAnnotations: _annotations.clear,
                        onZoomOut: () => _setZoom(_zoomScale - 0.25),
                        onZoomReset: () => _setActualSize(false),
                        onZoomIn: () => _setZoom(_zoomScale + 0.25),
                        onToggleSmallWindow: () =>
                            ctrl.setSmallWindowMode(!state.smallWindowMode),
                        onReturnToControl: () => ctrl.setWatchOnly(false),
                      ),
                    ),
                  ),

                if (!state.smallWindowMode &&
                    state.fullscreen &&
                    !_hideFullscreenBall)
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
                        style: TextStyle(
                          fontSize: 10,
                          color: tokens.textPrimary,
                        ),
                      ),
                    ),
                  ),
                if (_safetyAnchor case final anchor?)
                  Positioned.fill(
                    child: SessionSafetyPopover(
                      anchor: anchor,
                      onClose: _closeSafetyPopover,
                    ),
                  ),
                if (_menuAnchor case final anchor?)
                  Positioned.fill(
                    child: ControlCenterMenu(
                      anchor: anchor,
                      fromBall: _menuFromBall,
                      onClose: _closeControlCenter,
                      onZoom: (factor) => _setZoom(_zoomScale * factor),
                      actualSize: _actualSize,
                      onActualSize: _setActualSize,
                      pinnedToolbar: _pinToolbar,
                      onTogglePinnedToolbar: _togglePinnedToolbar,
                      fullscreenBallHidden: _hideFullscreenBall,
                      onToggleFullscreenBall: () => setState(
                        () => _hideFullscreenBall = !_hideFullscreenBall,
                      ),
                      swapCtrlCommand: _swapCtrlCommand,
                      onToggleCtrlCommand: () {
                        ctrl.releaseSessionInput();
                        setState(() => _swapCtrlCommand = !_swapCtrlCommand);
                      },
                    ),
                  ),
              ],
            ),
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
    required this.actualSize,
    required this.annotating,
    required this.annotations,
    required this.smallWindowMode,
    required this.mobileInsets,
    required this.pointerEpoch,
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
  final bool actualSize;
  final bool annotating;
  final ViewAnnotations annotations;
  final bool smallWindowMode;
  final EdgeInsets? mobileInsets;
  final int pointerEpoch;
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
        final source = Size(sourceWidth.toDouble(), sourceHeight.toDouble());
        final fitted = applyBoxFit(
          BoxFit.contain,
          source,
          constraints.biggest,
        ).destination;
        if (fitted.isEmpty) return const SizedBox.shrink();
        final dpr = MediaQuery.devicePixelRatioOf(context);
        final pixelScale = actualSize
            ? source.width / (dpr * fitted.width)
            : 1.0;
        final insets = mobileInsets;
        final picture = Center(
          child: SizedBox.fromSize(
            size: fitted,
            child: watchOnly
                ? Stack(
                    fit: StackFit.expand,
                    children: [
                      Texture(
                        textureId: textureId!,
                        filterQuality: FilterQuality.medium,
                      ),
                      ViewAnnotationSurface(
                        model: annotations,
                        enabled: annotating,
                      ),
                    ],
                  )
                : _RemotePointerSurface(
                    key: ValueKey(pointerEpoch),
                    textureId: textureId!,
                    size: fitted,
                    mobileLayout: insets == null
                        ? null
                        : (
                            viewport: constraints.biggest,
                            insets: insets,
                            scale: pixelScale,
                          ),
                    send: onPointerEvent,
                  ),
          ),
        );
        final scaled = pixelScale == 1
            ? picture
            : Transform.scale(scale: pixelScale, child: picture);
        if (!watchOnly) return ClipRect(child: scaled);
        final margin = pixelScale > 1
            ? EdgeInsets.symmetric(
                horizontal:
                    math.max(
                      0,
                      fitted.width * pixelScale - constraints.maxWidth,
                    ) /
                    2,
                vertical:
                    math.max(
                      0,
                      fitted.height * pixelScale - constraints.maxHeight,
                    ) /
                    2,
              )
            : EdgeInsets.zero;
        return InteractiveViewer(
          transformationController: transformController,
          minScale: 0.5,
          maxScale: 4.0,
          boundaryMargin: margin,
          panEnabled: !annotating,
          scaleEnabled: !annotating,
          onInteractionUpdate: (_) =>
              onScaleChanged(transformController.value.getMaxScaleOnAxis()),
          child: scaled,
        );
      },
    );
  }
}

typedef _MobilePictureLayout = ({
  Size viewport,
  EdgeInsets insets,
  double scale,
});

class _RemotePointerSurface extends StatefulWidget {
  const _RemotePointerSurface({
    super.key,
    required this.textureId,
    required this.size,
    required this.mobileLayout,
    required this.send,
  });
  final int textureId;
  final Size size;
  final _MobilePictureLayout? mobileLayout;
  final void Function(int, double, double, double) send;

  @override
  State<_RemotePointerSurface> createState() => _RemotePointerSurfaceState();
}

class _RemotePointerSurfaceState extends State<_RemotePointerSurface> {
  int? _pointer;
  int _buttons = 0;
  bool _useCurrentTouchTransform = false;
  Offset? _lastTouchPoint;
  Size? _lastTouchSize;

  @override
  void didUpdateWidget(covariant _RemotePointerSurface oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (_pointer != null &&
        widget.mobileLayout != null &&
        (widget.size != oldWidget.size ||
            widget.mobileLayout != oldWidget.mobileLayout)) {
      _useCurrentTouchTransform = true;
    }
  }

  Offset? _capturedLocation(PointerEvent event) {
    if (!mounted) return null;
    if (event.kind != PointerDeviceKind.touch || widget.mobileLayout == null) {
      return event.localPosition;
    }
    // Flutter keeps the hit-test transform from Down for a captured gesture.
    // Only remap mobile touch events if the picture moved during this gesture.
    final Offset point;
    if (_useCurrentTouchTransform) {
      final box = context.findRenderObject();
      if (box is! RenderBox ||
          !box.attached ||
          !box.hasSize ||
          box.size.isEmpty) {
        return null;
      }
      // globalToLocal returns zero when its transform cannot be inverted.
      // Don't turn that failure into an actual command at the picture corner.
      final determinant = box.getTransformTo(null).determinant();
      if (!determinant.isFinite || determinant == 0) return null;
      point = box.globalToLocal(event.position);
    } else {
      point = event.localPosition;
    }
    if (!point.isFinite) return null;
    _lastTouchPoint = point;
    _lastTouchSize = widget.size;
    return point;
  }

  void _send(int flag, Offset location, [double wheel = 0, Size? size]) {
    final picture = size ?? widget.size;
    widget.send(
      flag,
      (location.dx / picture.width).clamp(0, 1),
      (location.dy / picture.height).clamp(0, 1),
      wheel,
    );
  }

  void _buttonsChanged(int next, Offset location, [Size? lastSafeSize]) {
    for (final (mask, down) in const [
      (kPrimaryButton, 1),
      (kSecondaryButton, 3),
      (kTertiaryButton, 5),
    ]) {
      if (((_buttons ^ next) & mask) != 0) {
        _send((next & mask) != 0 ? down : down + 1, location, 0, lastSafeSize);
      }
    }
    _buttons = next;
  }

  void _finish(PointerEvent event) {
    if (_pointer != event.pointer) return;
    if (mounted) {
      final location = _capturedLocation(event);
      if (location != null) {
        _buttonsChanged(0, location);
      } else if (_lastTouchPoint case final last?) {
        // Release at the last dispatched position, not a stale transform.
        _buttonsChanged(0, last, _lastTouchSize);
      }
    }
    _pointer = null;
    _buttons = 0;
    _useCurrentTouchTransform = false;
    _lastTouchPoint = null;
    _lastTouchSize = null;
  }

  @override
  Widget build(BuildContext context) => Listener(
    behavior: HitTestBehavior.opaque,
    onPointerHover: (event) => _send(0, event.localPosition),
    onPointerDown: (event) {
      if (_pointer != null) return;
      final location = _capturedLocation(event);
      if (location == null) return;
      _pointer = event.pointer;
      _buttonsChanged(event.buttons, location);
    },
    onPointerMove: (event) {
      if (_pointer != event.pointer) return;
      final location = _capturedLocation(event);
      if (location == null) return;
      _buttonsChanged(event.buttons, location);
      _send(0, location);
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
    required this.leadingInset,
    required this.mobile,
    required this.onOpenMenu,
    required this.onOpenNetwork,
    required this.displayNumber,
    required this.privacyBadge,
    required this.microphoneEnabled,
    required this.onOpenSafety,
    required this.onToggleMicrophone,
    required this.onSwitchDisplay,
    required this.windowsTitleBar,
    required this.duration,
    required this.onWindowsClose,
    required this.onSendText,
    required this.fullscreen,
    required this.showMenuButton,
    required this.onToggleWatch,
    required this.onToggleFullscreen,
  });

  final String title;
  final String status;
  final String traversal;
  final bool watchOnly;
  final bool viewOnlyLocked;
  final double height;
  final double leadingInset;
  final bool mobile;
  final void Function(BuildContext) onOpenMenu;
  final VoidCallback onOpenNetwork;
  final int displayNumber;
  final PrivacyStatusBadge privacyBadge;
  final bool microphoneEnabled;
  final void Function(BuildContext) onOpenSafety;
  final VoidCallback onToggleMicrophone;
  final VoidCallback? onSwitchDisplay;
  final bool windowsTitleBar;
  final ValueListenable<Duration> duration;
  final VoidCallback onWindowsClose;
  final VoidCallback? onSendText;
  final bool fullscreen;
  final bool showMenuButton;
  final VoidCallback onToggleWatch;
  final VoidCallback onToggleFullscreen;

  @override
  Widget build(BuildContext context) => LayoutBuilder(builder: _buildBar);

  Widget _buildBar(BuildContext context, BoxConstraints constraints) {
    final tokens = FarlinkTokens.of(context);
    final rightInset = windowsTitleBar ? 0.0 : 12.0;
    // An asynchronous window restore can briefly put the normal bar at 440 px.
    // Larger type also needs more height than the fixed title bar provides.
    final scaledText = MediaQuery.textScalerOf(context).scale(12);
    final labelBudget =
        (windowsTitleBar ? 700.0 : 550.0) + 16 * math.max(0.0, scaledText - 12);
    final compact =
        !mobile &&
        (constraints.maxWidth - leadingInset - rightInset < labelBudget ||
            scaledText > 15);
    final displayLabel = '显示屏 $displayNumber';
    final watchLabel = watchOnly ? '返回控制' : '观看模式';
    final networkStatus = switch (status) {
      'connected' when traversal == 'direct' => '直连',
      'connected' when traversal == 'relay' => '中转',
      'connected' => '已连接',
      'connecting' => '连接中',
      _ => '已断开',
    };
    final watchColor = viewOnlyLocked
        ? tokens.textSecondary
        : tokens.textPrimary;
    final networkButton = Semantics(
      label: '网络状态',
      button: true,
      child: ShadButton.ghost(
        key: const ValueKey('session-network-toggle'),
        size: ShadButtonSize.sm,
        width: compact ? 28 : null,
        height: mobile ? 48 : 24,
        padding: compact
            ? const EdgeInsets.symmetric(horizontal: 3)
            : const EdgeInsets.symmetric(horizontal: 6),
        onPressed: onOpenNetwork,
        child: compact
            ? _topBarTooltip(
                '网络状态：$networkStatus',
                Icon(
                  LucideIcons.network,
                  size: 14,
                  color: tokens.textPrimary,
                  semanticLabel: '网络状态：$networkStatus',
                ),
              )
            : Row(
                mainAxisSize: MainAxisSize.min,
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
                  if (!mobile) ...[
                    const SizedBox(width: 6),
                    ValueListenableBuilder<Duration>(
                      valueListenable: duration,
                      builder: (_, value, _) {
                        final s = value.inSeconds;
                        final clock = [
                          s ~/ 3600,
                          s ~/ 60 % 60,
                          s % 60,
                        ].map((n) => n.toString().padLeft(2, '0')).join(':');
                        return Text(
                          clock,
                          style: TextStyle(
                            fontSize: 12,
                            color: tokens.textSecondary,
                            fontFeatures: const [FontFeature.tabularFigures()],
                          ),
                        );
                      },
                    ),
                  ],
                ],
              ),
      ),
    );
    final watchButton = ShadButton.ghost(
      size: ShadButtonSize.sm,
      width: compact ? 28 : null,
      height: mobile ? 48 : 26,
      padding: compact
          ? EdgeInsets.zero
          : const EdgeInsets.symmetric(horizontal: 8),
      onPressed: viewOnlyLocked ? null : onToggleWatch,
      child: compact
          ? _topBarTooltip(
              watchLabel,
              Icon(
                watchOnly ? LucideIcons.mousePointerClick : LucideIcons.eye,
                size: 14,
                color: watchColor,
                semanticLabel: watchLabel,
              ),
            )
          : Text(
              watchLabel,
              style: TextStyle(fontSize: 11.5, color: watchColor),
            ),
    );
    return Container(
      height: height,
      padding: EdgeInsets.only(left: leadingInset, right: rightInset),
      decoration: BoxDecoration(
        color: tokens.workspaceBg.withValues(alpha: 0.94),
        border: Border(bottom: BorderSide(color: tokens.border)),
      ),
      child: Row(
        children: [
          Expanded(
            child: Stack(
              alignment: Alignment.centerLeft,
              children: [
                if (windowsTitleBar)
                  const Positioned.fill(
                    child: DragToMoveArea(child: SizedBox.expand()),
                  ),
                Row(
                  children: [
                    Flexible(
                      child: windowsTitleBar
                          ? DragToMoveArea(child: _title(tokens))
                          : _title(tokens),
                    ),
                    if (!mobile) ...[
                      const SizedBox(width: 6),
                      Builder(
                        builder: (btnCtx) => Semantics(
                          label: '安全状态',
                          button: true,
                          child: ShadButton.ghost(
                            size: ShadButtonSize.sm,
                            width: 24,
                            height: 24,
                            padding: EdgeInsets.zero,
                            onPressed: () => onOpenSafety(btnCtx),
                            child: Icon(
                              switch (privacyBadge) {
                                PrivacyStatusBadge.legacyReportedOn =>
                                  LucideIcons.shieldCheck,
                                PrivacyStatusBadge.recentReport =>
                                  LucideIcons.shield,
                                PrivacyStatusBadge.unconfirmed =>
                                  LucideIcons.shieldAlert,
                              },
                              size: 14,
                              color: switch (privacyBadge) {
                                PrivacyStatusBadge.legacyReportedOn =>
                                  tokens.onlineGreen,
                                PrivacyStatusBadge.recentReport =>
                                  tokens.textMuted,
                                PrivacyStatusBadge.unconfirmed =>
                                  tokens.warning,
                              },
                            ),
                          ),
                        ),
                      ),
                      const SizedBox(width: 6),
                      Container(
                        height: 26,
                        padding: EdgeInsets.symmetric(
                          horizontal: compact ? 2 : 6,
                        ),
                        decoration: BoxDecoration(
                          color: tokens.cardBg,
                          borderRadius: BorderRadius.circular(7),
                          border: Border.all(color: tokens.border),
                        ),
                        child: ShadButton.ghost(
                          size: ShadButtonSize.sm,
                          width: compact ? 24 : null,
                          height: 22,
                          padding: const EdgeInsets.symmetric(horizontal: 4),
                          onPressed: onSwitchDisplay,
                          child: Row(
                            mainAxisSize: MainAxisSize.min,
                            children: [
                              if (compact)
                                _topBarTooltip(
                                  displayLabel,
                                  Icon(
                                    LucideIcons.monitor,
                                    size: 13,
                                    color: tokens.textPrimary,
                                    semanticLabel: displayLabel,
                                  ),
                                )
                              else ...[
                                Icon(
                                  LucideIcons.monitor,
                                  size: 13,
                                  color: tokens.textPrimary,
                                ),
                                const SizedBox(width: 5),
                                Text(
                                  displayLabel,
                                  style: TextStyle(
                                    color: tokens.textPrimary,
                                    fontSize: 12,
                                  ),
                                ),
                              ],
                            ],
                          ),
                        ),
                      ),
                      const SizedBox(width: 2),
                      ShadTooltip(
                        builder: (_) => const Text('创建虚拟屏幕（暂不支持）'),
                        child: const ShadButton.ghost(
                          key: ValueKey('virtual-display-unavailable'),
                          size: ShadButtonSize.sm,
                          width: 24,
                          height: 24,
                          padding: EdgeInsets.zero,
                          child: Icon(LucideIcons.plus, size: 14),
                        ),
                      ),
                    ],
                    const SizedBox(width: 6),
                    networkButton,
                  ],
                ),
              ],
            ),
          ),
          watchButton,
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
          if (!mobile)
            Semantics(
              label: microphoneEnabled ? '关闭麦克风' : '开启麦克风',
              button: true,
              child: ShadButton.ghost(
                size: ShadButtonSize.sm,
                width: 26,
                height: 26,
                padding: EdgeInsets.zero,
                onPressed: onToggleMicrophone,
                child: Icon(
                  microphoneEnabled ? LucideIcons.mic : LucideIcons.micOff,
                  size: 14,
                  color: microphoneEnabled
                      ? tokens.brandBlue
                      : tokens.textSecondary,
                ),
              ),
            ),
          if (showMenuButton)
            _ControlCenterButton(
              mobile: mobile,
              compact: compact,
              onOpen: onOpenMenu,
            ),
          if (!mobile && fullscreen)
            ShadButton.ghost(
              width: 28,
              height: 26,
              padding: EdgeInsets.zero,
              onPressed: onToggleFullscreen,
              child: const Icon(LucideIcons.minimize2, size: 14),
            ),
          if (windowsTitleBar)
            _WindowsCaptionControls(
              brightness: ShadTheme.of(context).brightness,
              onClose: onWindowsClose,
            ),
        ],
      ),
    );
  }

  Widget _title(FarlinkTokens tokens) => Text(
    title,
    maxLines: 1,
    overflow: TextOverflow.ellipsis,
    style: TextStyle(
      fontSize: 12.5,
      fontWeight: FontWeight.w600,
      color: tokens.textPrimary,
    ),
  );
}

class _WindowsCaptionControls extends StatefulWidget {
  const _WindowsCaptionControls({
    required this.brightness,
    required this.onClose,
  });

  final Brightness brightness;
  final VoidCallback onClose;

  @override
  State<_WindowsCaptionControls> createState() =>
      _WindowsCaptionControlsState();
}

class _WindowsCaptionControlsState extends State<_WindowsCaptionControls>
    with WindowListener {
  bool _maximized = false;

  @override
  void initState() {
    super.initState();
    windowManager.addListener(this);
    windowManager.isMaximized().then((value) {
      if (mounted) setState(() => _maximized = value);
    });
  }

  @override
  void dispose() {
    windowManager.removeListener(this);
    super.dispose();
  }

  @override
  void onWindowMaximize() => setState(() => _maximized = true);

  @override
  void onWindowUnmaximize() => setState(() => _maximized = false);

  @override
  Widget build(BuildContext context) => Row(
    mainAxisSize: MainAxisSize.min,
    children: [
      Semantics(
        label: '最小化',
        child: WindowCaptionButton.minimize(
          brightness: widget.brightness,
          onPressed: windowManager.minimize,
        ),
      ),
      Semantics(
        label: _maximized ? '还原窗口' : '最大化',
        child: _maximized
            ? WindowCaptionButton.unmaximize(
                brightness: widget.brightness,
                onPressed: windowManager.unmaximize,
              )
            : WindowCaptionButton.maximize(
                brightness: widget.brightness,
                onPressed: windowManager.maximize,
              ),
      ),
      Semantics(
        label: '关闭远控窗口',
        child: WindowCaptionButton.close(
          brightness: widget.brightness,
          onPressed: widget.onClose,
        ),
      ),
    ],
  );
}

Widget _topBarTooltip(String label, Widget child) =>
    ShadTooltip(builder: (_) => Text(label), child: child);

class _ControlCenterButton extends StatelessWidget {
  const _ControlCenterButton({
    this.mobile = false,
    this.compact = false,
    required this.onOpen,
  });

  final bool mobile;
  final bool compact;
  final void Function(BuildContext) onOpen;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final glyph = CustomPaint(
      size: const Size.square(16),
      painter: _ControlCenterGlyph(tokens.textPrimary),
    );
    return ShadButton.ghost(
      size: ShadButtonSize.sm,
      width: compact ? 28 : null,
      height: mobile ? 48 : 26,
      padding: compact
          ? EdgeInsets.zero
          : const EdgeInsets.symmetric(horizontal: 8),
      foregroundColor: tokens.textPrimary,
      hoverForegroundColor: tokens.textPrimary,
      pressedForegroundColor: tokens.textPrimary,
      onPressed: () => onOpen(context),
      child: Row(
        mainAxisSize: MainAxisSize.min,
        children: [
          if (compact)
            _topBarTooltip('控制中心', Semantics(label: '控制中心', child: glyph))
          else
            glyph,
          if (!compact) ...[
            const SizedBox(width: 5),
            const Text('控制中心', style: TextStyle(fontSize: 12)),
          ],
        ],
      ),
    );
  }
}

class _ControlCenterGlyph extends CustomPainter {
  const _ControlCenterGlyph(this.color);

  final Color color;

  @override
  void paint(Canvas canvas, Size size) {
    final outline = Paint()
      ..color = color
      ..style = PaintingStyle.stroke
      ..strokeWidth = 1.25;
    final knob = Paint()..color = color;
    const radius = Radius.circular(2.75);
    for (var index = 0; index < 2; index++) {
      final y = (index + 1) * size.height / 3;
      canvas.drawRRect(
        RRect.fromRectAndRadius(
          Rect.fromCenter(
            center: Offset(size.width / 2, y),
            width: size.width - 2,
            height: math.min(5, size.height / 3),
          ),
          radius,
        ),
        outline,
      );
      canvas.drawCircle(
        Offset(size.width * (index == 0 ? 0.29 : 0.71), y),
        1.15,
        knob,
      );
    }
  }

  @override
  bool shouldRepaint(_ControlCenterGlyph oldDelegate) =>
      oldDelegate.color != color;
}

/// ⑦ 小窗顶部条 (`ControlDeviceSmallWindowTopBar` in 05-界面结构.md).
class _SmallWindowTopBar extends StatelessWidget {
  const _SmallWindowTopBar({
    required this.title,
    required this.height,
    required this.leadingInset,
    required this.opacity,
    required this.onOpacityChanged,
    required this.onRestore,
    required this.onOpenMenu,
  });

  final String title;
  final double height;
  final double leadingInset;
  final double opacity;
  final ValueChanged<double> onOpacityChanged;
  final VoidCallback onRestore;
  final void Function(BuildContext) onOpenMenu;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return Container(
      height: height,
      padding: EdgeInsets.only(left: leadingInset, right: 12),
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
          _ControlCenterButton(onOpen: onOpenMenu),
        ],
      ),
    );
  }
}

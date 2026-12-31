import 'dart:async';
import 'dart:math' as math;

import 'package:flutter/foundation.dart';
import 'package:flutter/gestures.dart' show DragStartBehavior;
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../core/route_preferences.dart';
import '../../core/session_displays.dart';
import '../../core/display_panel.dart';
import '../../core/session_media.dart';
import '../../core/session_safety_capabilities.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/android_icon.dart';
import '../dialogs/video_size_dialog.dart';
import 'mobile_uu_keyboard.dart';
import 'mobile_virtual_mouse.dart';
import 'network_warnings.dart';

part 'android_control_panel.dart';

enum _MobilePanelPage { root, display, network, more }

/// Mobile (Android/iOS) landscape remote control overlay modeled after UU Remote:
/// - Compact vertical translucent dark toolbar docked to the right edge
/// - Slide-over dark translucent control drawer beside the toolbar
/// - Optional bottom quick-key / modifier strip for keyboard input
/// - Compact left-side live network HUD when enabled
class MobileRemoteControlOverlay extends ConsumerStatefulWidget {
  const MobileRemoteControlOverlay({
    super.key,
    this.pictureRect,
    this.availableRect,
    this.onOcclusionChanged,
    this.picturePanned = false,
    this.onDrawerPan,
    required this.duration,
    required this.zoomScale,
    required this.touchTrackpadMode,
    required this.onToggleTouchTrackpadMode,
    this.virtualCursorNorm = const Offset(0.5, 0.5),
    this.onVirtualCursorChanged,
    this.virtualMouseVisible = false,
    this.onVirtualMouseVisibleChanged,
    required this.onResetZoom,
    required this.onOpenTextInput,
    required this.onDisconnect,
  });

  /// Android coordinates in the overlay Stack, after horizontal SafeArea.
  /// The full scaled picture may extend beyond the unobstructed region.
  final Rect? pictureRect;
  final Rect? availableRect;
  final ValueChanged<EdgeInsets>? onOcclusionChanged;
  final bool picturePanned;
  final ValueChanged<Offset>? onDrawerPan;

  final ValueListenable<Duration> duration;
  final double zoomScale;
  final bool touchTrackpadMode;
  final ValueChanged<bool> onToggleTouchTrackpadMode;
  final Offset virtualCursorNorm;
  final ValueChanged<Offset>? onVirtualCursorChanged;
  final bool virtualMouseVisible;
  final ValueChanged<bool>? onVirtualMouseVisibleChanged;
  final VoidCallback onResetZoom;
  final VoidCallback onOpenTextInput;
  final VoidCallback onDisconnect;

  @override
  ConsumerState<MobileRemoteControlOverlay> createState() =>
      MobileRemoteControlOverlayState();
}

class MobileRemoteControlOverlayState
    extends ConsumerState<MobileRemoteControlOverlay> {
  static const _resetTop = 10.0;
  final _resetBounds = GlobalKey();
  final _keyboardBounds = GlobalKey();
  final _rail = GlobalKey();
  final _drawerBounds = GlobalKey();
  EdgeInsets? _lastOcclusion;
  bool _observingLayout = false;

  // The keyboard changes tabs and the rail collapses without rebuilding this
  // overlay. Sample their actual layout on existing frames only. In particular
  // the panel height excludes the system IME, which the viewport reads directly.
  void _observeLayout() {
    if (_observingLayout || widget.onOcclusionChanged == null) return;
    _observingLayout = true;
    WidgetsBinding.instance.addPostFrameCallback((_) {
      _observingLayout = false;
      if (!mounted || widget.onOcclusionChanged == null) return;
      final keyboard = _keyboardBounds.currentContext?.size;
      var expanded = false;
      _rail.currentContext?.visitChildElements((child) {
        if (child case StatefulElement(state: _AndroidRailState rail)) {
          expanded = !rail._quiet;
        }
      });
      final reset = _resetBounds.currentContext?.size;
      final occlusion = EdgeInsets.only(
        top: reset == null ? 0 : _resetTop + reset.height,
        right: (expanded ? _androidRailWidth : 0) +
            (_drawerBounds.currentContext?.size?.width ?? 0),
        bottom: keyboard?.height ?? 0,
      );
      if (_lastOcclusion != occlusion) {
        _lastOcclusion = occlusion;
        widget.onOcclusionChanged!(occlusion);
      }
      if (keyboard != null || expanded) _observeLayout();
    });
  }

  bool _showMouseButtons = false;
  bool get _androidMouseVisible => widget.touchTrackpadMode
      ? _showMouseButtons
      : widget.virtualMouseVisible;

  bool _toolbarCollapsed = false;
  bool _drawerOpen = false;
  bool _keyboardBarOpen = false;

  void _openAndroidKeyboard() => setState(() {
    _drawerOpen = false;
    _keyboardBarOpen = true;
  });

  // System Back closes the innermost transient Android control before offering
  // to disconnect the session. The explicit disconnect action bypasses it.
  bool dismissAndroidControl() {
    if (ref.read(farlinkControllerProvider).snapshot.local.platform !=
        'android') {
      return false;
    }
    if (!_keyboardBarOpen && !_drawerOpen) return false;
    setState(() {
      if (_keyboardBarOpen) {
        _keyboardBarOpen = false;
      } else if (_page != _MobilePanelPage.root) {
        _page = _MobilePanelPage.root;
      } else {
        _drawerOpen = false;
      }
    });
    return true;
  }

  SessionVirtualMode? _virtualMode;
  _MobilePanelPage _page = _MobilePanelPage.root;
  final Set<int> _stickyModifiers = <int>{};

  static const _barBg = Color(0xCC12151C);
  static const _drawerBg = Color(0xE6181C24);
  static const _cardBg = Color(0xFF252A35);
  static const _dividerColor = Color(0x26FFFFFF);
  static const _textPrimary = Color(0xFFF3F4F6);
  static const _textSecondary = Color(0xFFB4BAC6);

  @override
  void dispose() {
    _releaseStickyModifiers();
    super.dispose();
  }

  void _releaseStickyModifiers() {
    if (_stickyModifiers.isEmpty) return;
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    for (final code in _stickyModifiers.toList()) {
      ctrl.sendKey(keyCode: code, isDown: false);
    }
    _stickyModifiers.clear();
  }

  void _sendChord(FarlinkController ctrl, List<int> keys) {
    for (final code in keys) {
      ctrl.sendKey(keyCode: code, isDown: true);
    }
    for (final code in keys.reversed) {
      ctrl.sendKey(keyCode: code, isDown: false);
    }
  }

  bool _isMacRemote(RemoteSessionState session) =>
      session.platform.toLowerCase().contains('mac');

  void _showDesktop(FarlinkController ctrl, RemoteSessionState session) {
    if (_isMacRemote(session)) {
      // macOS: Fn+F11 / F11 shows desktop; Command+F3 on older layouts.
      _sendChord(ctrl, const [91, 114]); // Meta + F3
    } else {
      _sendChord(ctrl, const [91, 68]); // Win + D
    }
  }

  void _showAllWindows(FarlinkController ctrl, RemoteSessionState session) {
    if (_isMacRemote(session)) {
      _sendChord(ctrl, const [17, 38]); // Ctrl + Up (Mission Control)
    } else {
      _sendChord(ctrl, const [91, 9]); // Win + Tab
    }
  }

  String _formatClock(Duration d) {
    final s = d.inSeconds;
    return [
      s ~/ 3600,
      s ~/ 60 % 60,
      s % 60,
    ].map((n) => n.toString().padLeft(2, '0')).join(':');
  }

  String _formatBitrate(int? bps) {
    if (bps == null || bps <= 0) return '—';
    if (bps >= 1000000) {
      return '${(bps / 1000000).toStringAsFixed(1)} Mbps';
    }
    return '${(bps / 1000).toStringAsFixed(0)} Kbps';
  }

  @override
  Widget build(BuildContext context) {
    final needsLiveMetrics =
        _drawerOpen ||
        ref.watch(farlinkControllerProvider.select((v) => v.showStatsOverlay));
    if (needsLiveMetrics) {
      ref.watch(farlinkControllerProvider);
    } else {
      ref.watch(
        farlinkControllerProvider.select(
          (v) => (
            activeSessionId: v.activeSessionId,
            showStatsOverlay: v.showStatsOverlay,
            status: v.activeSession?.status,
            watchOnly: v.activeSession?.watchOnly,
            viewOnlyLocked: v.activeSession?.viewOnlyLocked,
            audioMuted: v.activeSession?.audioMuted,
            platform: v.activeSession?.platform,
            traversal: v.activeSession?.traversal,
          ),
        ),
      );
    }
    final state = ref.read(farlinkControllerProvider);
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final session = state.activeSession;
    if (session == null) return const SizedBox.shrink();
    final tokens = FarlinkTokens.of(context);
    final android = state.snapshot.local.platform == 'android';
    if (android) _observeLayout();
    final readOnly = session.watchOnly || session.viewOnlyLocked;
    final accent = android && tokens.brandBlue == const Color(0xff2563eb)
        ? const Color(0xff3a78ff)
        : tokens.brandBlue;
    final safePadding = MediaQuery.paddingOf(context);
    final rightInset = safePadding.right;
    final leftInset = safePadding.left;
    final androidPanelWidth = math.min(
      _androidPanelWidth,
      math.max(
        0.0,
        MediaQuery.sizeOf(context).width -
            leftInset -
            rightInset -
            _androidRailWidth,
      ),
    );

    final routeText = sessionRouteLabel(
      traversal: session.traversal,
      lan: session.lanAddress.isNotEmpty,
      encrypted: session.media.audioDataEncrypted ?? session.network.encrypted,
    );

    return Stack(
      fit: StackFit.expand,
      children: [
        // Tap outside drawer to dismiss it cleanly.
        if (_drawerOpen)
          Positioned.fill(
            child: GestureDetector(
              behavior: android
                  ? HitTestBehavior.opaque
                  : HitTestBehavior.translucent,
              dragStartBehavior: DragStartBehavior.down,
              onPanUpdate: widget.onDrawerPan == null
                  ? null
                  : (details) => widget.onDrawerPan!(details.delta),
              onTap: () => setState(() {
                _drawerOpen = false;
                _page = _MobilePanelPage.root;
              }),
              child: const SizedBox.expand(),
            ),
          ),

        // Top-left compact translucent network HUD (UU Remote click-through style).
        if (state.showStatsOverlay)
          Positioned(
            left: leftInset + 8,
            top: android ? safePadding.top + 8 : 8,
            child: IgnorePointer(
              child: Container(
                key: const ValueKey('session-network-hud'),
                padding: const EdgeInsets.symmetric(horizontal: 7, vertical: 5),
                decoration: BoxDecoration(
                  color: const Color(0x8812161E),
                  borderRadius: farlinkFieldRadius,
                ),
                child: ValueListenableBuilder<Duration>(
                  valueListenable: widget.duration,
                  builder: (_, d, __) {
                    final net = session.network;
                    final rtt = net.rttMs == null
                        ? '—'
                        : '${net.rttMs!.round()}ms';
                    final frm = net.frameLatencyMs == null
                        ? null
                        : '${net.frameLatencyMs!.round()}ms frm.';
                    final loss = net.videoLoss == null
                        ? '0.0%'
                        : '${(net.videoLoss! * 100).toStringAsFixed(1)}%';
                    final shortRes = session.width > 0 && session.height > 0
                        ? (session.height >= 2100
                            ? '4K'
                            : session.height >= 1400
                            ? '2K'
                            : session.height >= 1000
                            ? '1080P'
                            : '${session.height}P')
                        : '—';
                    final chan = session.lanAddress.isNotEmpty ||
                            session.traversal == 'lan'
                        ? 'UDP LAN'
                        : session.traversal == 'direct'
                        ? 'UDP P2P'
                        : session.traversal == 'relay'
                        ? 'RELAY'
                        : routeText;
                    return DefaultTextStyle.merge(
                      style: const TextStyle(
                        fontSize: 10.5,
                        height: 1.32,
                        color: Color(0xFFECEFF4),
                        fontFeatures: [FontFeature.tabularFigures()],
                      ),
                      child: Column(
                        crossAxisAlignment: CrossAxisAlignment.start,
                        mainAxisSize: MainAxisSize.min,
                        children: [
                          Text(_formatClock(d)),
                          Text(chan),
                          Text('${session.fps}fps'),
                          Text(_formatBitrate(net.videoBitrateBps),
                            style: TextStyle(color: bitrateWarning(net.videoBitrateBps,
                                session.fps, session.qualityPreset, session.bitrateCapBps))),
                          Text(rtt, style: TextStyle(color: latencyWarning(net.rttMs))),
                          if (frm != null) Text(frm,
                              style: TextStyle(color: latencyWarning(net.frameLatencyMs))),
                          Text('$loss loss', style: TextStyle(color: lossWarning(net.videoLoss))),
                          if (shortRes != '—') Text(shortRes),
                        ],
                      ),
                    );
                  },
                ),
              ),
            ),
          ),

        if (android &&
            !readOnly &&
            widget.pictureRect != null &&
            widget.availableRect != null &&
            (widget.touchTrackpadMode || widget.virtualMouseVisible))
          AndroidVirtualMouse(
            key: ValueKey((session.remoteId, widget.touchTrackpadMode)),
            trackpadMode: widget.touchTrackpadMode,
            showButtons: _showMouseButtons,
            availableRect: widget.availableRect!,
            pictureRect: widget.pictureRect!,
            cursorNorm: widget.virtualCursorNorm,
            onCursorChanged: (norm) => widget.onVirtualCursorChanged?.call(norm),
            sendMouse: (flag, norm, wheel) => ctrl.sendMouse(
              actionFlag: flag,
              normX: norm.dx,
              normY: norm.dy,
              wheelY: wheel,
            ),
          )
        else if (!android && widget.virtualMouseVisible && !readOnly)
          MobileFloatingVirtualMouse(
            viewport: MediaQuery.sizeOf(context),
            accent: accent,
            onMoveDelta: (dx, dy) {
              final next = Offset(
                (widget.virtualCursorNorm.dx + dx / widget.zoomScale).clamp(0.0, 1.0),
                (widget.virtualCursorNorm.dy + dy / widget.zoomScale).clamp(0.0, 1.0),
              );
              widget.onVirtualCursorChanged?.call(next);
              ctrl.sendMouse(
                actionFlag: 0,
                normX: next.dx,
                normY: next.dy,
              );
            },
            onLeftClick: () {
              final cur = widget.virtualCursorNorm;
              ctrl.sendMouse(actionFlag: 0, normX: cur.dx, normY: cur.dy);
              ctrl.sendMouse(actionFlag: 1, normX: cur.dx, normY: cur.dy);
              ctrl.sendMouse(actionFlag: 2, normX: cur.dx, normY: cur.dy);
            },
            onLeftDown: () {
              final cur = widget.virtualCursorNorm;
              ctrl.sendMouse(actionFlag: 0, normX: cur.dx, normY: cur.dy);
              ctrl.sendMouse(actionFlag: 1, normX: cur.dx, normY: cur.dy);
            },
            onLeftUp: () {
              final cur = widget.virtualCursorNorm;
              ctrl.sendMouse(actionFlag: 2, normX: cur.dx, normY: cur.dy);
            },
            onRightClick: () {
              final cur = widget.virtualCursorNorm;
              ctrl.sendMouse(actionFlag: 0, normX: cur.dx, normY: cur.dy);
              ctrl.sendMouse(actionFlag: 3, normX: cur.dx, normY: cur.dy);
              ctrl.sendMouse(actionFlag: 4, normX: cur.dx, normY: cur.dy);
            },
            onWheel: (deltaY) {
              final cur = widget.virtualCursorNorm;
              ctrl.sendMouse(
                actionFlag: 7,
                normX: cur.dx,
                normY: cur.dy,
                wheelY: deltaY,
              );
            },
          ),

        // Android can shrink the picture below 100% too.
        if (android
            ? (widget.zoomScale != 1 || widget.picturePanned) &&
                (widget.availableRect?.bottom ?? double.infinity) - safePadding.top > 80
            : widget.zoomScale > 1.02)
          Positioned(
            key: android ? _resetBounds : null,
            top: android ? safePadding.top + _resetTop : _resetTop,
            left: 0,
            right: _toolbarCollapsed ? 28 : 68,
            child: Center(
              child: GestureDetector(
                onTap: widget.onResetZoom,
                child: Container(
                  padding: const EdgeInsets.symmetric(
                    horizontal: 10,
                    vertical: 4,
                  ),
                  decoration: BoxDecoration(
                    color: const Color(0xB814171F),
                    borderRadius: farlinkDialogRadius,
                    border: Border.all(color: _dividerColor),
                  ),
                  child: Row(
                    mainAxisSize: MainAxisSize.min,
                    children: [
                      Text(
                        '${(widget.zoomScale * 100).round()}%',
                        style: const TextStyle(
                          fontSize: 11.5,
                          fontWeight: FontWeight.w600,
                          color: _textPrimary,
                          fontFeatures: [FontFeature.tabularFigures()],
                        ),
                      ),
                      const SizedBox(width: 6),
                      const Text(
                        '点击复位',
                        style: TextStyle(fontSize: 11, color: _textSecondary),
                      ),
                    ],
                  ),
                ),
              ),
            ),
          ),

        // Bottom UU Remote-style 3-tab keyboard panel when keyboard is open.
        if (_keyboardBarOpen && (!android || !readOnly))
          MobileUuKeyboardPanel(
            key: android ? _keyboardBounds : null,
            android: android,
            isMacHost: session.platform == 'macos',
            accent: accent,
            onSendKey: (vk, down) => ctrl.sendKey(keyCode: vk, isDown: down),
            onSendText: (text) => ctrl.sendText(text),
            onClose: () => setState(() => _keyboardBarOpen = false),
          ),

        // Right-side slide-over translucent control panel.
        if (android && _drawerOpen)
          Positioned(
            top: 0,
            bottom: 0,
            right: rightInset + _androidRailWidth,
            width: androidPanelWidth,
            child: ColoredBox(
              key: _drawerBounds,
              color: _androidPanelBg,
              child: SafeArea(
                left: false,
                right: false,
                child: _buildDrawerContent(
                  state,
                  ctrl,
                  session,
                  accent,
                  routeText,
                ),
              ),
            ),
          )
        else if (_drawerOpen)
          Positioned(
            top: 8,
            bottom: 8,
            right: rightInset + (_toolbarCollapsed ? 28 : 62),
            width: 288,
            child: Container(
              decoration: BoxDecoration(
                color: _drawerBg,
                borderRadius: farlinkDialogRadius,
                border: Border.all(color: _dividerColor),
              ),
              clipBehavior: Clip.antiAlias,
              child: _buildDrawerContent(
                state,
                ctrl,
                session,
                accent,
                routeText,
              ),
            ),
          ),

        if (android && (!_keyboardBarOpen || readOnly))
          Positioned(
            key: _rail,
            top: safePadding.top,
            bottom: safePadding.bottom,
            right: rightInset,
            width: _androidRailWidth,
            child: _AndroidRail(
              open: _drawerOpen,
              onResetZoom: widget.zoomScale != 1 ? widget.onResetZoom : null,
              onOpen: () => setState(() {
                _page = _MobilePanelPage.root;
                _drawerOpen = !_drawerOpen;
              }),
              onKeyboard: readOnly ? null : _openAndroidKeyboard,
              onDesktop: readOnly ? null : () => _showDesktop(ctrl, session),
              onWindows: readOnly ? null : () => _showAllWindows(ctrl, session),
            ),
          )
        else if (!android)
          Positioned(
            top: 0,
            bottom: 0,
            right: rightInset,
            child: Center(
              child: _toolbarCollapsed
                  ? GestureDetector(
                      onTap: () => setState(() => _toolbarCollapsed = false),
                      child: Container(
                        width: 24,
                        height: 64,
                        decoration: BoxDecoration(
                          color: _barBg,
                          borderRadius: BorderRadius.horizontal(
                            left: farlinkPanelRadius.topLeft,
                          ),
                          border: Border.all(color: _dividerColor),
                        ),
                        child: const Icon(
                          LucideIcons.chevronLeft,
                          size: 16,
                          color: _textPrimary,
                        ),
                      ),
                    )
                  : Container(
                      width: 56,
                      margin: const EdgeInsets.symmetric(vertical: 8),
                      padding: const EdgeInsets.symmetric(
                        vertical: 8,
                        horizontal: 4,
                      ),
                      decoration: BoxDecoration(
                        color: _barBg,
                        borderRadius: BorderRadius.horizontal(
                          left: farlinkDialogRadius.topLeft,
                        ),
                        border: Border.all(color: _dividerColor),
                      ),
                      child: SingleChildScrollView(
                        child: Column(
                          mainAxisSize: MainAxisSize.min,
                          children: [
                            GestureDetector(
                              onTap: () => setState(() {
                                _toolbarCollapsed = true;
                                _drawerOpen = false;
                              }),
                              behavior: HitTestBehavior.opaque,
                              child: const Padding(
                                padding: EdgeInsets.symmetric(vertical: 4),
                                child: Icon(
                                  LucideIcons.chevronRight,
                                  size: 15,
                                  color: _textSecondary,
                                ),
                              ),
                            ),
                            const SizedBox(height: 4),
                            _ToolbarItem(
                              icon: LucideIcons.slidersHorizontal,
                              label: '操作',
                              active: _drawerOpen,
                              accent: accent,
                              onTap: () => setState(() {
                                _drawerOpen = !_drawerOpen;
                                if (_drawerOpen) _page = _MobilePanelPage.root;
                              }),
                            ),
                            const SizedBox(height: 10),
                            _ToolbarItem(
                              icon: LucideIcons.keyboard,
                              label: '键盘',
                              active: _keyboardBarOpen,
                              accent: accent,
                              onTap: () {
                                if (session.watchOnly ||
                                    session.viewOnlyLocked) {
                                  ctrl.emitToast('观看模式下无法输入键盘');
                                  return;
                                }
                                setState(
                                  () => _keyboardBarOpen = !_keyboardBarOpen,
                                );
                              },
                            ),
                            const SizedBox(height: 10),
                            _ToolbarItem(
                              icon: LucideIcons.monitor,
                              label: '显示桌面',
                              active: false,
                              accent: accent,
                              onTap: () => _showDesktop(ctrl, session),
                            ),
                            const SizedBox(height: 10),
                            if (widget.zoomScale > 1.02)
                              _ToolbarItem(
                                icon: LucideIcons.minimize2,
                                label: '重置缩放',
                                active: true,
                                accent: accent,
                                onTap: widget.onResetZoom,
                              )
                            else
                              _ToolbarItem(
                                icon: LucideIcons.layoutGrid,
                                label: '所有窗口',
                                active: false,
                                accent: accent,
                                onTap: () => _showAllWindows(ctrl, session),
                              ),
                          ],
                        ),
                      ),
                    ),
            ),
          ),
      ],
    );
  }

  Widget _buildDrawerContent(
    FarlinkAppState state,
    FarlinkController ctrl,
    RemoteSessionState session,
    Color accent,
    String routeText,
  ) {
    return switch (_page) {
      _MobilePanelPage.root => _buildRootDrawer(
        state,
        ctrl,
        session,
        accent,
        routeText,
      ),
      _MobilePanelPage.display => _buildDisplaySubPage(ctrl, session, accent),
      _MobilePanelPage.network => _buildNetworkSubPage(
        state,
        ctrl,
        session,
        accent,
        routeText,
      ),
      _MobilePanelPage.more => _buildMoreSubPage(ctrl, session),
    };
  }

  Widget _buildRootDrawer(
    FarlinkAppState state,
    FarlinkController ctrl,
    RemoteSessionState session,
    Color accent,
    String routeText,
  ) {
    final audioOn = !session.audioMuted;
    final canPrivacy = session.canRequestPrivacy(
      coreLoaded: state.snapshot.coreLoaded,
    );
    final rttLabel = session.network.rttMs == null
        ? routeText
        : '${session.network.rttMs!.round()} ms';

    if (state.snapshot.local.platform == 'android') {
      return _AndroidOperations(
        session: session,
        accent: accent,
        ctrl: ctrl,
        canPrivacy: canPrivacy,
        network: rttLabel,
        quality: session.customBitrateEnabled
            ? '${session.customBitrateMbps} Mbps'
            : session.displayCount > 1
            ? '显示屏 ${session.selectedDisplay + 1}'
            : _qualityPresetLabel(session.qualityPreset),
        trackpad: widget.touchTrackpadMode,
        changeTrackpad: widget.onToggleTouchTrackpadMode,
        virtualMouse: _androidMouseVisible,
        changeMouse: widget.onVirtualMouseVisibleChanged == null
            ? null
            : (visible) {
                if (!widget.touchTrackpadMode) {
                  widget.onVirtualMouseVisibleChanged!(visible);
                }
                setState(() {
                  if (widget.touchTrackpadMode) _showMouseButtons = visible;
                  if (visible) _drawerOpen = false;
                });
              },
        onDisconnect: () {
          setState(() => _drawerOpen = false);
          widget.onDisconnect();
        },
        onPage: (value) => setState(() => _page = value),
      );
    }

    return SingleChildScrollView(
      padding: const EdgeInsets.all(12),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Row(
            children: [
              Expanded(
                child: Text(
                  session.displayName,
                  overflow: TextOverflow.ellipsis,
                  style: const TextStyle(
                    fontSize: 13.5,
                    fontWeight: FontWeight.w600,
                    color: _textPrimary,
                  ),
                ),
              ),
              Container(
                padding: const EdgeInsets.symmetric(horizontal: 7, vertical: 2),
                decoration: BoxDecoration(
                  color: _cardBg,
                  borderRadius: farlinkPanelRadius,
                ),
                child: Text(
                  routeText,
                  style: const TextStyle(fontSize: 10.5, color: _textSecondary),
                ),
              ),
            ],
          ),
          const SizedBox(height: 12),
          // Top 4 quick action tiles (matches UU Remote)
          Row(
            children: [
              Expanded(
                child: _QuickActionTile(
                  icon: LucideIcons.logOut,
                  label: '退出远控',
                  active: false,
                  accent: accent,
                  onTap: () {
                    setState(() => _drawerOpen = false);
                    widget.onDisconnect();
                  },
                ),
              ),
              const SizedBox(width: 8),
              Expanded(
                child: _QuickActionTile(
                  icon: canPrivacy ? LucideIcons.eyeOff : LucideIcons.clipboard,
                  label: canPrivacy ? '隐私屏' : '剪贴板',
                  active: canPrivacy && session.privacyActive,
                  accent: accent,
                  onTap: () {
                    if (canPrivacy) {
                      ctrl.setPrivacyScreen(!session.privacyActive);
                    } else {
                      unawaited(_sendLocalClipboard(ctrl));
                    }
                  },
                ),
              ),
              const SizedBox(width: 8),
              Expanded(
                child: _QuickActionTile(
                  icon: audioOn ? LucideIcons.volume2 : LucideIcons.volumeX,
                  label: '声音',
                  active: audioOn,
                  accent: accent,
                  onTap: () => ctrl.setAudioMuted(audioOn),
                ),
              ),
              const SizedBox(width: 8),
              Expanded(
                child: _QuickActionTile(
                  icon: LucideIcons.eye,
                  label: '仅观看',
                  active: session.watchOnly,
                  accent: accent,
                  onTap: session.viewOnlyLocked
                      ? null
                      : () => ctrl.setWatchOnly(!session.watchOnly),
                ),
              ),
            ],
          ),
          const SizedBox(height: 14),
          const Text(
            '操作方式',
            style: TextStyle(fontSize: 11.5, color: _textSecondary),
          ),
          const SizedBox(height: 6),
          // Direct touch vs virtual cursor trackpad switch
          Container(
            padding: const EdgeInsets.all(3),
            decoration: BoxDecoration(
              color: _cardBg,
              borderRadius: farlinkPanelRadius,
            ),
            child: Row(
              children: [
                Expanded(
                  child: _SegmentPill(
                    label: '屏幕触控',
                    selected: !widget.touchTrackpadMode,
                    accent: accent,
                    onTap: () => widget.onToggleTouchTrackpadMode(false),
                  ),
                ),
                const SizedBox(width: 4),
                Expanded(
                  child: _SegmentPill(
                    label: '鼠标指针',
                    selected: widget.touchTrackpadMode,
                    accent: accent,
                    onTap: () => widget.onToggleTouchTrackpadMode(true),
                  ),
                ),
              ],
            ),
          ),
          const SizedBox(height: 6),
          Text(
            widget.touchTrackpadMode
                ? '单指拖动移动虚拟鼠标，轻点左键，双指单击右键，双指滑动滚轮，双指捏合缩放'
                : '单指点按屏幕，双指单击右键，双指滑动滚轮，放大后单指平移/长按拖动',
            style: const TextStyle(fontSize: 10.5, color: _textSecondary),
          ),
          const SizedBox(height: 10),
          Container(
            padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 8),
            decoration: BoxDecoration(
              color: _cardBg,
              borderRadius: farlinkPanelRadius,
            ),
            child: Row(
              children: [
                const Icon(LucideIcons.mouse, size: 15, color: _textPrimary),
                const SizedBox(width: 8),
                const Expanded(
                  child: Text(
                    '悬浮虚拟鼠标（与触屏共存）',
                    style: TextStyle(fontSize: 12, color: _textPrimary),
                  ),
                ),
                ShadSwitch(
                  value: widget.virtualMouseVisible,
                  onChanged: (v) {
                    widget.onVirtualMouseVisibleChanged?.call(v);
                    if (v) {
                      setState(() {
                        _drawerOpen = false;
                        _page = _MobilePanelPage.root;
                      });
                    }
                  },
                ),

              ],
            ),
          ),
          const SizedBox(height: 10),
          _DrawerNavRow(
            icon: LucideIcons.monitor,
            title: '显示与画质',
            trailing: session.displayCount > 1
                ? '显示屏 ${session.selectedDisplay + 1}'
                : _qualityPresetLabel(session.qualityPreset),
            onTap: () => setState(() => _page = _MobilePanelPage.display),
          ),
          const SizedBox(height: 8),
          _DrawerNavRow(
            icon: LucideIcons.activity,
            title: '网络状态',
            trailing: rttLabel,
            onTap: () => setState(() => _page = _MobilePanelPage.network),
          ),
          const SizedBox(height: 8),
          _DrawerNavRow(
            icon: LucideIcons.ellipsis,
            title: '更多工具',
            trailing: '',
            onTap: () => setState(() => _page = _MobilePanelPage.more),
          ),
        ],
      ),
    );
  }

  Widget _buildSubHeader(String title) {
    if (ref.read(farlinkControllerProvider).snapshot.local.platform ==
        'android') {
      return SizedBox(
        height: 40,
        child: Stack(
          alignment: Alignment.center,
          children: [
            Align(
              alignment: Alignment.centerLeft,
              child: Semantics(
                label: '返回',
                button: true,
                child: GestureDetector(
                  behavior: HitTestBehavior.opaque,
                  onTap: () => setState(() => _page = _MobilePanelPage.root),
                  child: const SizedBox(
                    width: 40,
                    height: 40,
                    child: Icon(
                      LucideIcons.chevronLeft,
                      size: 18,
                      color: _textPrimary,
                    ),
                  ),
                ),
              ),
            ),
            Text(
              title,
              style: const TextStyle(
                fontSize: 13,
                fontWeight: FontWeight.w600,
                color: _textPrimary,
              ),
            ),
          ],
        ),
      );
    }
    return Container(
      height: 40,
      padding: const EdgeInsets.symmetric(horizontal: 10),
      decoration: const BoxDecoration(
        border: Border(bottom: BorderSide(color: _dividerColor)),
      ),
      child: Row(
        children: [
          GestureDetector(
            onTap: () => setState(() => _page = _MobilePanelPage.root),
            behavior: HitTestBehavior.opaque,
            child: const Padding(
              padding: EdgeInsets.all(4),
              child: Icon(
                LucideIcons.chevronLeft,
                size: 18,
                color: _textPrimary,
              ),
            ),
          ),
          const SizedBox(width: 6),
          Text(
            title,
            style: const TextStyle(
              fontSize: 13.5,
              fontWeight: FontWeight.w600,
              color: _textPrimary,
            ),
          ),
        ],
      ),
    );
  }

  Widget _buildDisplaySubPage(
    FarlinkController ctrl,
    RemoteSessionState session,
    Color accent,
  ) {
    final displays = session.displays;
    final panel = DisplayPanel.of(View.of(context)).size;
    final native = displays.panelMode(
        panel.width, panel.height, session.targetFps, session.platform);
    final modes = [
      if (native != null) native,
      ...displays.virtualModes.where((m) => m != native),
    ];
    final mode = modes.contains(_virtualMode)
        ? _virtualMode
        : modes.firstOrNull;
    final canManageVirtual =
        session.isConnected &&
        !displays.virtualPending &&
        !session.watchOnly &&
        !session.viewOnlyLocked;
    final slots = displays.sources.isNotEmpty
        ? displays.sources.map((source) => source.id)
        : Iterable<int>.generate(session.displayCount);
    final android =
        ref.read(farlinkControllerProvider).snapshot.local.platform ==
        'android';
    final presets = presetNames.indexed.toList().reversed;
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        _buildSubHeader('显示与画质'),
        Expanded(
          child: SingleChildScrollView(
            padding: android
                ? const EdgeInsets.fromLTRB(16, 0, 16, 16)
                : const EdgeInsets.all(12),
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                if (android || session.supportsResolutionCap)
                  _MobileQuality(
                    key: ValueKey((
                      session.remoteId,
                      session.traversal,
                      session.maxCustomBitrateMbps,
                    )),
                    session: session,
                    ctrl: ctrl,
                    accent: accent,
                  )
                else ...[
                  const Text(
                    '画质模式',
                    style: TextStyle(fontSize: 11.5, color: _textSecondary),
                  ),
                  const SizedBox(height: 6),
                  Container(
                    padding: const EdgeInsets.all(3),
                    decoration: BoxDecoration(
                      color: _cardBg,
                      borderRadius: farlinkPanelRadius,
                    ),
                    child: Row(
                      children: [
                        for (final (preset, label) in presets)
                          Expanded(
                            child: _SegmentPill(
                              label: label,
                              selected: session.qualityPreset == preset,
                              accent: accent,
                              onTap: () =>
                                  ctrl.setSessionQuality(qualityPreset: preset),
                            ),
                          ),
                      ],
                    ),
                  ),
                  const SizedBox(height: 12),
                  const Text(
                    '帧率上限',
                    style: TextStyle(fontSize: 11.5, color: _textSecondary),
                  ),
                  const SizedBox(height: 6),
                  Container(
                    padding: const EdgeInsets.all(3),
                    decoration: BoxDecoration(
                      color: _cardBg,
                      borderRadius: farlinkPanelRadius,
                    ),
                    child: Wrap(
                      spacing: 4,
                      runSpacing: 4,
                      children: [
                        for (final fps
                            in (session.supportsHighFps || session.maxFps > 60
                                    ? const [30, 60, 90, 120, 144]
                                    : const [30, 60])
                                .where(
                                  (tier) =>
                                      tier <= 60 || tier <= session.maxFps,
                                ))
                          SizedBox(
                            width:
                                (session.supportsHighFps || session.maxFps > 60)
                                ? 52
                                : 108,
                            child: _SegmentPill(
                              label:
                                  (session.supportsHighFps ||
                                      session.maxFps > 60)
                                  ? '$fps'
                                  : '$fps FPS',
                              selected: session.targetFps == fps,
                              accent: accent,
                              onTap: () =>
                                  ctrl.setSessionQuality(targetFps: fps),
                            ),
                          ),
                      ],
                    ),
                  ),
                  const SizedBox(height: 12),
                ],
                if (android) ...[
                  Row(
                    children: [
                      Expanded(
                        child: Column(
                          crossAxisAlignment: CrossAxisAlignment.start,
                          children: [
                            const Text(
                              'HDR 画质',
                              style: TextStyle(
                                fontSize: 12,
                                color: _textPrimary,
                              ),
                            ),
                            Text(
                              session.media.hdrActive
                                  ? 'HDR10 · HEVC 4:2:0'
                                  : session.media.hdrRequested
                                  ? '等待 10 位 PQ 画面…'
                                  : (session.media.hdrUnavailable ?? '')
                                        .isNotEmpty
                                  ? sessionMediaReason(
                                      session.media.hdrUnavailable,
                                    )
                                  : 'HEVC Main10 · 4:2:0',
                              style: const TextStyle(
                                fontSize: 11.5,
                                color: _textSecondary,
                              ),
                            ),
                          ],
                        ),
                      ),
                      ShadSwitch(
                        key: const ValueKey('mobile-hdr'),
                        width: 32,
                        height: 20,
                        margin: 2,
                        checkedTrackColor: accent,
                        thumbColor: _androidWhite,
                        uncheckedTrackColor: const Color(0xff494b52),
                        value: session.media.hdrRequested,
                        enabled:
                            session.media.hdrRequested ||
                            session.media.hdrUnavailable == '',
                        onChanged: (on) => ctrl.setSessionHdr(session, on),
                      ),
                    ],
                  ),
                  const SizedBox(height: 12),
                ],
                const Text(
                  '超级屏与虚拟显示器',
                  style: TextStyle(fontSize: 11.5, color: _textSecondary),
                ),
                const SizedBox(height: 6),
                Builder(
                  builder: (btnCtx) {
                    final ss = session.superScreen;
                    final view = View.of(btnCtx);
                    final panel = DisplayPanel.of(view).size;
                    final pw = panel.width & ~1;
                    final ph = panel.height & ~1;
                    final reqW = pw >= ph ? pw : ph;
                    final reqH = pw >= ph ? ph : pw;
                    final reqFps =
                        session.targetFps > 0 ? session.targetFps : 60;
                    final canToggle = (ss.supported || ss.enabled) &&
                        !ss.pending &&
                        !session.watchOnly &&
                        !session.viewOnlyLocked;
                    return _QuickActionTile(
                      icon: LucideIcons.sparkles,
                      label: ss.pending
                          ? '超级屏切换中…'
                          : ss.enabled
                          ? '关闭超级屏（${ss.width > 0 ? ss.width : reqW}×${ss.height > 0 ? ss.height : reqH}@${ss.fps > 0 ? ss.fps : reqFps}）'
                          : ss.supported
                          ? '开启超级屏（$reqW×$reqH@${reqFps}Hz）'
                          : '超级屏（当前被控端暂不支持）',
                      active: ss.enabled,
                      accent: accent,
                      onTap: canToggle
                          ? () => ctrl.setSuperScreen(
                              enabled: !ss.enabled,
                              width: reqW,
                              height: reqH,
                              fps: reqFps,
                            )
                          : null,
                    );
                  },
                ),
                if (displays.canCreateMoreVirtual) ...[
                  if (mode != null) ...[
                    const SizedBox(height: 8),
                    Row(children: [
                      for (final size in modes.map((m) => (m.width, m.height)).toSet())
                        Expanded(child: _SegmentPill(
                          label: native != null && size == (native.width, native.height)
                              ? '本机' : '${size.$2}p',
                          selected: (mode.width, mode.height) == size,
                          accent: accent,
                          onTap: () {
                            final available = modes.where((m) => (m.width, m.height) == size);
                            setState(() => _virtualMode = available.firstWhere(
                                (m) => m.hz == mode.hz, orElse: () => available.first));
                          },
                        )),
                    ]),
                    Row(children: [
                      for (final m in modes.where((m) => m.width == mode.width && m.height == mode.height))
                        Expanded(child: _SegmentPill(
                          label: '${m.hz} Hz',
                          selected: m == mode,
                          accent: accent,
                          onTap: () => setState(() => _virtualMode = m),
                        )),
                    ]),
                  ],
                  const SizedBox(height: 6),
                  _QuickActionTile(
                    icon: LucideIcons.squarePlus,
                    label: displays.virtualPending ? '虚拟屏幕操作中…' : displays.createVirtualLabel,
                    active: false,
                    accent: accent,
                    onTap: canManageVirtual
                        ? () => ctrl.changeSessionVirtualDisplay(
                              session, ref.read(sessionDisplayToolProvider), create: true, mode: mode)
                        : null,
                  ),
                ],
                for (final (index, key) in displays.ownedVirtualKeys.indexed) ...[
                  const SizedBox(height: 6),
                  _QuickActionTile(
                    icon: LucideIcons.minus,
                    label: displays.removeVirtualLabel(index),
                    active: false,
                    accent: accent,
                    onTap: canManageVirtual
                        ? () => ctrl.changeSessionVirtualDisplay(
                              session, ref.read(sessionDisplayToolProvider), create: false, displayKey: key)
                        : null,
                  ),
                ],
                if (sessionSuperScreenError(session.superScreen.error)
                    case final err when err.isNotEmpty)
                  Padding(
                    padding: const EdgeInsets.only(top: 4),
                    child: Text(
                      err,
                      style: const TextStyle(
                        fontSize: 11,
                        color: Color(0xFFFF8A80),
                      ),
                    ),
                  ),
                if (session.displays.virtualError.isNotEmpty)
                  Padding(
                    padding: const EdgeInsets.only(top: 4),
                    child: Text(
                      sessionDisplayActionError(session.displays.virtualError),
                      style: const TextStyle(
                        fontSize: 11,
                        color: Color(0xFFFF8A80),
                      ),
                    ),
                  ),
                if (slots.length > 1) ...[
                  const SizedBox(height: 12),
                  const Text(
                    '多显示屏切换',
                    style: TextStyle(fontSize: 11.5, color: _textSecondary),
                  ),
                  const SizedBox(height: 6),
                  for (final i in slots)
                    Padding(
                      padding: const EdgeInsets.only(bottom: 6),
                      child: GestureDetector(
                        onTap: () => ctrl.selectMobileSessionDisplay(i),
                        child: Container(
                          padding: const EdgeInsets.symmetric(
                            horizontal: 10,
                            vertical: 9,
                          ),
                          decoration: BoxDecoration(
                            color: session.selectedDisplay == i
                                ? accent.withValues(alpha: 0.25)
                                : _cardBg,
                            borderRadius: farlinkFieldRadius,
                            border: Border.all(
                              color: session.selectedDisplay == i
                                  ? accent
                                  : const Color(0x00000000),
                            ),
                          ),
                          child: Row(
                            children: [
                              Icon(
                                displays.byId(i)?.isVirtual == true
                                    ? LucideIcons.sparkles
                                    : LucideIcons.monitor,
                                size: 15,
                                color: session.selectedDisplay == i
                                    ? accent
                                    : _textSecondary,
                              ),
                              const SizedBox(width: 8),
                              Expanded(
                                child: Text(
                                  displays.byId(i)?.displayTitle ?? '显示屏 ${i + 1}',
                                  overflow: TextOverflow.ellipsis,
                                  style: const TextStyle(
                                    fontSize: 12.5,
                                    color: _textPrimary,
                                  ),
                                ),
                              ),
                            ],
                          ),
                        ),
                      ),
                    ),
                ],
                const SizedBox(height: 10),
                _DrawerNavRow(
                  icon: LucideIcons.maximize2,
                  title: '画面缩放',
                  trailing: '${(widget.zoomScale * 100).round()}% · 点击重置',
                  onTap: widget.onResetZoom,
                ),
              ],
            ),
          ),
        ),
      ],
    );
  }

  Widget _buildNetworkSubPage(
    FarlinkAppState state,
    FarlinkController ctrl,
    RemoteSessionState session,
    Color accent,
    String routeText,
  ) {
    final net = session.network;
    final codecText = [
      if (net.codecName != null && net.codecName!.isNotEmpty) net.codecName!,
      if (net.hardwareEncoder != null || net.hardwareDecoder != null)
        '${net.hardwareEncoder == true ? "硬编" : "软编"}/${net.hardwareDecoder == true ? "硬解" : "软解"}',
    ].join(' · ');

    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        _buildSubHeader('网络状态'),
        Expanded(
          child: SingleChildScrollView(
            padding: const EdgeInsets.all(12),
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                Container(
                  padding: const EdgeInsets.all(10),
                  decoration: BoxDecoration(
                    color: _cardBg,
                    borderRadius: farlinkPanelRadius,
                  ),
                  child: ValueListenableBuilder<Duration>(
                    valueListenable: widget.duration,
                    builder: (_, d, __) => Column(
                      children: [
                        _MetricLine('连接时间', _formatClock(d)),
                        _MetricLine('传输通道', routeText),
                        _MetricLine(
                          '网络延迟',
                          net.rttMs == null
                              ? '—'
                              : '${net.rttMs!.toStringAsFixed(1)} ms',
                        ),
                        _MetricLine(
                          '视频帧率',
                          '${session.fps} fps',
                        ),
                        _MetricLine(
                          '实时码率',
                          _formatBitrate(net.videoBitrateBps),
                        ),
                        _MetricLine(
                          '视频丢包',
                          net.videoLoss == null
                              ? '—'
                              : '${(net.videoLoss! * 100).toStringAsFixed(1)}%',
                        ),
                        _MetricLine(
                          '分辨率',
                          session.width > 0 && session.height > 0
                              ? '${session.width}×${session.height}'
                              : '—',
                        ),
                        if (codecText.isNotEmpty)                         _MetricLine('编解码', codecText),
                        if (session.privacyAvailable)
                          _MetricLine('防窥模式', session.privacyActive ? '开启' : '关闭'),
                        if (net.remoteIp != null && net.remoteIp!.isNotEmpty)
                          _MetricLine('远端地址', net.remoteIp!),
                        _MetricLine('控制端版本', state.snapshot.local.versionLabel, wrap: true),
                        _MetricLine('被控端版本', net.remoteVersion ?? '未知', wrap: true),
                      ],
                    ),
                  ),
                ),
                const SizedBox(height: 10),
                Container(
                  padding: const EdgeInsets.symmetric(
                    horizontal: 10,
                    vertical: 8,
                  ),
                  decoration: BoxDecoration(
                    color: _cardBg,
                    borderRadius: farlinkPanelRadius,
                  ),
                  child: Row(
                    children: [
                      const Icon(
                        LucideIcons.gauge,
                        size: 15,
                        color: _textSecondary,
                      ),
                      const SizedBox(width: 8),
                      const Expanded(
                        child: Text(
                          '常驻显示网络状态',
                          style: TextStyle(fontSize: 12.5, color: _textPrimary),
                        ),
                      ),
                      ShadSwitch(
                        value: state.showStatsOverlay,
                        onChanged: (_) => ctrl.toggleStatsOverlay(),
                      ),
                    ],
                  ),
                ),
              ],
            ),
          ),
        ),
      ],
    );
  }

  Widget _buildMoreSubPage(
    FarlinkController ctrl,
    RemoteSessionState session,
  ) {
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        _buildSubHeader('更多工具'),
        Expanded(
          child: SingleChildScrollView(
            padding: const EdgeInsets.all(12),
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                _DrawerNavRow(
                  icon: LucideIcons.type,
                  title: '发送文字到远端',
                  trailing: '',
                  onTap: () {
                    final local = ref.read(farlinkControllerProvider).snapshot.local;
                    if (local.platform == 'android') {
                      if (!session.watchOnly && !session.viewOnlyLocked) {
                        _openAndroidKeyboard();
                      }
                      return;
                    }
                    setState(() => _drawerOpen = false);
                    widget.onOpenTextInput();
                  },
                ),
                const SizedBox(height: 8),
                _DrawerNavRow(
                  icon: LucideIcons.clipboardPaste,
                  title: '发送本机剪贴板',
                  trailing: '',
                  onTap: () => unawaited(_sendLocalClipboard(ctrl)),
                ),
                const SizedBox(height: 8),
                _DrawerNavRow(
                  icon: LucideIcons.lock,
                  title: '锁定远端屏幕',
                  trailing: '',
                  onTap: () {
                    if (_isMacRemote(session)) {
                      _sendChord(ctrl, const [17, 91, 81]); // Ctrl+Cmd+Q
                    } else {
                      _sendChord(ctrl, const [91, 76]); // Win+L
                    }
                    ctrl.emitToast('已发送锁屏快捷键');
                  },
                ),
                const SizedBox(height: 8),
                _DrawerNavRow(
                  icon: LucideIcons.shieldAlert,
                  title: '发送 Ctrl+Alt+Del',
                  trailing: '',
                  onTap: () {
                    _sendChord(ctrl, const [17, 18, 46]);
                    ctrl.emitToast('已发送 Ctrl+Alt+Del');
                  },
                ),
                if (!session.watchOnly && !session.viewOnlyLocked) ...[
                  const SizedBox(height: 8),
                  _DrawerNavRow(
                    icon: LucideIcons.rotateCw,
                    title: '重启被控端',
                    trailing: '',
                    onTap: () => unawaited(
                      _confirmMobilePowerAction(
                        ctrl,
                        session,
                        op: 'reboot_remote_bound',
                        title: '重启被控端？',
                        description: '远端设备将立即重启，未保存的数据可能会丢失。',
                        confirmLabel: '重启',
                      ),
                    ),
                  ),
                  const SizedBox(height: 8),
                  _DrawerNavRow(
                    icon: LucideIcons.power,
                    title: '关闭被控端',
                    trailing: '',
                    onTap: () => unawaited(
                      _confirmMobilePowerAction(
                        ctrl,
                        session,
                        op: 'shutdown_remote_bound',
                        title: '关闭被控端？',
                        description: '远端设备将立即关机，未保存的数据可能会丢失。',
                        confirmLabel: '关机',
                      ),
                    ),
                  ),
                ],
              ],
            ),
          ),
        ),
      ],
    );
  }

  Future<void> _confirmMobilePowerAction(
    FarlinkController ctrl,
    RemoteSessionState session, {
    required String op,
    required String title,
    required String description,
    required String confirmLabel,
  }) async {
    final confirmed = await showShadDialog<bool>(
      context: context,
      builder: (dialog) => ShadDialog.alert(
        title: Text(title),
        description: Text(description),
        actions: [
          ShadButton.outline(
            onPressed: () => Navigator.of(dialog).pop(false),
            child: const Text('取消'),
          ),
          ShadButton.destructive(
            onPressed: () => Navigator.of(dialog).pop(true),
            child: Text(confirmLabel),
          ),
        ],
      ),
    );
    if (confirmed != true || !mounted) return;
    await ctrl.sendPowerAction(
      remoteId: session.remoteId,
      op: op,
      displayBinding: session.displays.binding,
    );
  }

  Future<void> _sendLocalClipboard(FarlinkController ctrl) async {
    final data = await Clipboard.getData(Clipboard.kTextPlain);
    final text = data?.text ?? '';
    if (text.isEmpty) {
      ctrl.emitToast('本机剪贴板为空');
      return;
    }
    ctrl.sendText(text);
    ctrl.emitToast('已发送剪贴板内容');
  }

  String _qualityPresetLabel(int preset) => presetLabel(preset);
}

class _ToolbarItem extends StatelessWidget {
  const _ToolbarItem({
    required this.icon,
    required this.label,
    required this.active,
    required this.accent,
    required this.onTap,
  });

  final IconData icon;
  final String label;
  final bool active;
  final Color accent;
  final VoidCallback onTap;

  @override
  Widget build(BuildContext context) {
    return GestureDetector(
      onTap: onTap,
      behavior: HitTestBehavior.opaque,
      child: Container(
        width: 48,
        padding: const EdgeInsets.symmetric(vertical: 6, horizontal: 2),
        decoration: BoxDecoration(
          color: active ? accent.withValues(alpha: 0.25) : accent.withValues(alpha: 0),
          borderRadius: farlinkFieldRadius,
        ),
        child: Column(
          mainAxisSize: MainAxisSize.min,
          children: [
            Icon(
              icon,
              size: 18,
              color: active ? accent : const Color(0xFFF3F4F6),
            ),
            const SizedBox(height: 3),
            Text(
              label,
              textAlign: TextAlign.center,
              maxLines: 2,
              overflow: TextOverflow.ellipsis,
              style: TextStyle(
                fontSize: 9.5,
                height: 1.15,
                color: active ? accent : const Color(0xFFD1D5DB),
              ),
            ),
          ],
        ),
      ),
    );
  }
}

class _QuickActionTile extends StatelessWidget {
  const _QuickActionTile({
    required this.icon,
    required this.label,
    required this.active,
    required this.accent,
    required this.onTap,
  });

  final IconData icon;
  final String label;
  final bool active;
  final Color accent;
  final VoidCallback? onTap;

  @override
  Widget build(BuildContext context) {
    return GestureDetector(
      onTap: onTap,
      behavior: HitTestBehavior.opaque,
      child: Opacity(
        opacity: onTap == null ? 0.45 : 1,
        child: Container(
          padding: const EdgeInsets.symmetric(vertical: 9, horizontal: 4),
          decoration: BoxDecoration(
            color: active ? accent : const Color(0xFF252A35),
            borderRadius: farlinkPanelRadius,
          ),
          child: Column(
            mainAxisSize: MainAxisSize.min,
            children: [
              Icon(icon, size: 17, color: const Color(0xFFFFFFFF)),
              const SizedBox(height: 4),
              Text(
                label,
                maxLines: 1,
                overflow: TextOverflow.ellipsis,
                style: const TextStyle(
                  fontSize: 10.5,
                  color: Color(0xFFFFFFFF),
                ),
              ),
            ],
          ),
        ),
      ),
    );
  }
}

class _SegmentPill extends StatelessWidget {
  const _SegmentPill({
    required this.label,
    required this.selected,
    required this.accent,
    required this.onTap,
  });

  final String label;
  final bool selected;
  final Color accent;
  final VoidCallback onTap;

  @override
  Widget build(BuildContext context) {
    return GestureDetector(
      onTap: onTap,
      behavior: HitTestBehavior.opaque,
      child: Container(
        height: 30,
        alignment: Alignment.center,
        decoration: BoxDecoration(
          color: selected ? accent : accent.withValues(alpha: 0),
          borderRadius: farlinkButtonRadius,
        ),
        child: Text(
          label,
          style: TextStyle(
            fontSize: 12,
            fontWeight: selected ? FontWeight.w600 : FontWeight.w500,
            color: selected ? const Color(0xFFFFFFFF) : const Color(0xFFD1D5DB),
          ),
        ),
      ),
    );
  }
}

class _DrawerNavRow extends StatelessWidget {
  const _DrawerNavRow({
    required this.icon,
    required this.title,
    required this.trailing,
    required this.onTap,
  });

  final IconData icon;
  final String title;
  final String trailing;
  final VoidCallback onTap;

  @override
  Widget build(BuildContext context) {
    return GestureDetector(
      onTap: onTap,
      behavior: HitTestBehavior.opaque,
      child: Container(
        padding: const EdgeInsets.symmetric(horizontal: 11, vertical: 10),
        decoration: BoxDecoration(
          color: const Color(0xFF252A35),
          borderRadius: farlinkPanelRadius,
        ),
        child: Row(
          children: [
            Icon(icon, size: 15, color: const Color(0xFFD1D5DB)),
            const SizedBox(width: 9),
            Expanded(
              child: Text(
                title,
                style: const TextStyle(
                  fontSize: 12.5,
                  fontWeight: FontWeight.w500,
                  color: Color(0xFFF3F4F6),
                ),
              ),
            ),
            if (trailing.isNotEmpty) ...[
              Text(
                trailing,
                style: const TextStyle(
                  fontSize: 11.5,
                  color: Color(0xFF9CA3AF),
                ),
              ),
              const SizedBox(width: 4),
            ],
            const Icon(
              LucideIcons.chevronRight,
              size: 14,
              color: Color(0xFF9CA3AF),
            ),
          ],
        ),
      ),
    );
  }
}

class _MetricLine extends StatelessWidget {
  const _MetricLine(this.label, this.value, {this.wrap = false});
  final bool wrap;
  final String label;
  final String value;

  @override
  Widget build(BuildContext context) {
    return Padding(
      padding: const EdgeInsets.symmetric(vertical: 3),
      child: Row(
        children: [
          Text(
            label,
            style: const TextStyle(fontSize: 11.5, color: Color(0xFF9CA3AF)),
          ),
          const SizedBox(width: 10),
          Expanded(
            child: Text(
              value,
              textAlign: TextAlign.right,
              softWrap: wrap,
              overflow: wrap ? TextOverflow.clip : TextOverflow.ellipsis,
              style: const TextStyle(
                fontSize: 11.5,
                color: Color(0xFFF3F4F6),
                fontFeatures: [FontFeature.tabularFigures()],
              ),
            ),
          ),
        ],
      ),
    );
  }
}


import 'dart:async';
import 'dart:math' as math;
import 'dart:ui';

import 'package:fluent_ui/fluent_ui.dart' as fluent;
import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../core/route_preferences.dart';
import '../../core/foreground_shortcuts.dart';
import '../../core/local_preferences.dart';
import '../../core/session_displays.dart';
import '../../core/session_media.dart';
import '../../core/session_safety_capabilities.dart';
import '../../core/native_bridge.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/home_icon.dart';
import '../widgets/windows_fluent.dart';
import '../widgets/macos_surface.dart';
import '../dialogs/device_confirmation.dart';
import '../dialogs/file_transfer_dialog.dart';
import '../dialogs/session_tools_dialog.dart';
import '../dialogs/video_size_dialog.dart';
import 'keyboard_shortcut_settings.dart';
import 'windows_hdr_panels.dart';

part 'macos_control_menu.dart';

enum _Group {
  display,
  quality,
  connection,
  window,
  audio,
  security,
  peripherals,
  tools,
  more,
}

enum _SubGroup {
  displayResolution,
  displayRefreshRate,
  displayScale,
  virtualDisplay,
  customBitrate,
  customFps,
  hdrLevels,
  opacity,
  privacyMode,
  mouseMode,
}

enum _MenuPanel { main, submenu, subSubmenu }

const _choiceStyle = fluent.ButtonStyle(
  textStyle: WidgetStatePropertyAll(TextStyle(fontSize: 12)),
  padding: WidgetStatePropertyAll(EdgeInsets.symmetric(horizontal: 4)),
);

const _menuMargin = 8.0;
const _menuGap = 4.0;
const _panelPadding = 6.0;
const _mainWidth = 236.0;
const _narrowWidth = 276.0;

bool _useMacMenuStyle(bool mobile) =>
    !mobile && defaultTargetPlatform == TargetPlatform.macOS;

double _submenuWidth(_Group group) => switch (group) {
  _Group.display => 256,
  _Group.quality => 248,
  _Group.connection => 256,
  _Group.window => 210,
  _Group.audio => 224,
  _Group.security => 316,
  _Group.peripherals => 292,
  _Group.tools => 236,
  _Group.more => 272,
};

double _subSubmenuWidth(_SubGroup subGroup) => switch (subGroup) {
  _SubGroup.displayResolution => 244,
  _SubGroup.displayRefreshRate => 204,
  _SubGroup.displayScale => 204,
  _SubGroup.virtualDisplay => 232,
  _SubGroup.customBitrate => 268,
  _SubGroup.customFps => 244,
  _SubGroup.hdrLevels => 256,
  _SubGroup.opacity => 218,
  _SubGroup.privacyMode => 196,
  _SubGroup.mouseMode => 286,
};

class _ControlMenuLayout extends MultiChildLayoutDelegate {
  _ControlMenuLayout(
    this.anchor,
    this.fromBall,
    this.mainWidth,
    this.subWidth,
    this.subSubWidth,
    this.groupRowTop,
    this.subGroupRowTop,
  );

  final Rect anchor;
  final bool fromBall;
  final double mainWidth;
  final double subWidth;
  final double subSubWidth;
  final double? groupRowTop;
  final double? subGroupRowTop;

  @override
  void performLayout(Size size) {
    const margin = _menuMargin;
    const gap = _menuGap;
    final maxHeight = (size.height - 2 * margin).clamp(80.0, double.infinity);

    final main = layoutChild(
      _MenuPanel.main,
      BoxConstraints.tightFor(width: mainWidth).copyWith(maxHeight: maxHeight),
    );

    final anchorSpaceRight = size.width - margin - anchor.right;
    final anchorSpaceLeft = anchor.left - margin;
    final preferRight = fromBall
        ? anchorSpaceRight >= anchorSpaceLeft
        : anchor.center.dx < size.width / 2;
    final preferredMainLeft = fromBall
        ? (preferRight
            ? anchor.right + margin
            : anchor.left - main.width - margin)
        : (preferRight ? anchor.left : anchor.right - main.width);
    var mainLeft = preferredMainLeft
        .clamp(margin, math.max<double>(margin, size.width - main.width - margin))
        .toDouble();
    final preferredTop = fromBall ? anchor.top : anchor.bottom + gap;
    final mainTop = preferredTop
        .clamp(
          margin,
          math.max<double>(margin, size.height - main.height - margin),
        )
        .toDouble();

    if (hasChild(_MenuPanel.submenu)) {
      final sub = layoutChild(
        _MenuPanel.submenu,
        BoxConstraints.tightFor(width: subWidth).copyWith(maxHeight: maxHeight),
      );
      final subSub = hasChild(_MenuPanel.subSubmenu)
          ? layoutChild(
              _MenuPanel.subSubmenu,
              BoxConstraints.tightFor(
                width: subSubWidth,
              ).copyWith(maxHeight: maxHeight),
            )
          : null;

      final spaceRight = size.width - margin - (mainLeft + main.width + gap);
      final spaceLeft = mainLeft - gap - margin;
      final canSubRight = spaceRight >= sub.width;
      final canSubLeft = spaceLeft >= sub.width;

      final bool placeRight;
      if (canSubRight && canSubLeft) {
        if (subSub != null) {
          final bothRight = spaceRight >= sub.width + gap + subSub.width;
          final bothLeft = spaceLeft >= sub.width + gap + subSub.width;
          placeRight = bothRight != bothLeft ? bothRight : preferRight;
        } else {
          final chainTarget = sub.width + gap + 220.0;
          final rightHasChain = spaceRight >= chainTarget;
          final leftHasChain = spaceLeft >= chainTarget;
          placeRight = rightHasChain != leftHasChain
              ? rightHasChain
              : preferRight;
        }
      } else if (canSubRight) {
        placeRight = true;
      } else if (canSubLeft) {
        placeRight = false;
      } else {
        placeRight = spaceRight >= spaceLeft;
        if (placeRight) {
          mainLeft = math.min<double>(
            mainLeft,
            math.max<double>(
              margin,
              size.width - main.width - sub.width - gap - margin,
            ),
          );
        } else {
          mainLeft = math.max<double>(mainLeft, margin + sub.width + gap);
        }
      }

      var subLeft = placeRight
          ? mainLeft + main.width + gap
          : mainLeft - sub.width - gap;
      final preferredSubTop =
          groupRowTop != null ? groupRowTop! - _panelPadding : mainTop;
      final subTop = preferredSubTop
          .clamp(
            margin,
            math.max<double>(margin, size.height - sub.height - margin),
          )
          .toDouble();

      if (subSub != null) {
        final preferredSubSubTop =
            subGroupRowTop != null ? subGroupRowTop! - _panelPadding : subTop;
        final subSubTop = preferredSubSubTop
            .clamp(
              margin,
              math.max<double>(margin, size.height - subSub.height - margin),
            )
            .toDouble();
        final totalThreeWidth =
            main.width + sub.width + subSub.width + 2 * gap + 2 * margin;
        final double subSubLeft;
        if (placeRight) {
          final remRight = size.width - margin - (subLeft + sub.width + gap);
          if (remRight >= subSub.width) {
            subSubLeft = subLeft + sub.width + gap;
          } else if (totalThreeWidth <= size.width) {
            final shift = subSub.width - remRight;
            mainLeft = math.max<double>(margin, mainLeft - shift);
            subLeft = mainLeft + main.width + gap;
            subSubLeft = subLeft + sub.width + gap;
          } else {
            subSubLeft = (subLeft - gap - subSub.width)
                .clamp(
                  margin,
                  math.max<double>(margin, size.width - subSub.width - margin),
                )
                .toDouble();
          }
        } else {
          final remLeft = subLeft - gap - margin;
          if (remLeft >= subSub.width) {
            subSubLeft = subLeft - gap - subSub.width;
          } else if (totalThreeWidth <= size.width) {
            final shift = subSub.width - remLeft;
            mainLeft = math.min<double>(
              size.width - main.width - margin,
              mainLeft + shift,
            );
            subLeft = mainLeft - sub.width - gap;
            subSubLeft = subLeft - gap - subSub.width;
          } else {
            subSubLeft = (subLeft + sub.width + gap)
                .clamp(
                  margin,
                  math.max<double>(margin, size.width - subSub.width - margin),
                )
                .toDouble();
          }
        }
        positionChild(_MenuPanel.subSubmenu, Offset(subSubLeft, subSubTop));
      }

      positionChild(_MenuPanel.submenu, Offset(subLeft, subTop));
    }

    positionChild(_MenuPanel.main, Offset(mainLeft, mainTop));
  }

  @override
  bool shouldRelayout(_ControlMenuLayout oldDelegate) =>
      anchor != oldDelegate.anchor ||
      fromBall != oldDelegate.fromBall ||
      mainWidth != oldDelegate.mainWidth ||
      subWidth != oldDelegate.subWidth ||
      subSubWidth != oldDelegate.subSubWidth ||
      groupRowTop != oldDelegate.groupRowTop ||
      subGroupRowTop != oldDelegate.subGroupRowTop;
}

class ControlCenterMenu extends ConsumerStatefulWidget {
  const ControlCenterMenu({
    super.key,
    required this.anchor,
    required this.onClose,
    required this.onZoom,
    required this.actualSize,
    required this.onActualSize,
    required this.pinnedToolbar,
    required this.onTogglePinnedToolbar,
    required this.fullscreenBallHidden,
    required this.onToggleFullscreenBall,
    this.onRequestDisconnect,
    this.onToggleAspect,
    this.onNativeSize,
    this.invertGameY = false,
    this.onToggleGameY,
    this.hdrPanels,
    this.hdrHighlights = 100,
    this.onHdrHighlights,
    this.fromBall = false,
    this.dragBarHeight = 0,
  });

  final Rect anchor;
  final VoidCallback onClose;
  final ValueChanged<double> onZoom;
  final bool actualSize;
  final ValueChanged<bool> onActualSize;
  final bool pinnedToolbar;
  final VoidCallback onTogglePinnedToolbar;
  final bool fullscreenBallHidden;
  final VoidCallback onToggleFullscreenBall;
  final VoidCallback? onRequestDisconnect;
  final VoidCallback? onToggleAspect;
  final VoidCallback? onNativeSize;
  final bool invertGameY;
  final VoidCallback? onToggleGameY;
  final WindowsHdrPanels? hdrPanels;
  final int hdrHighlights;
  final ValueChanged<int>? onHdrHighlights;
  final bool fromBall;
  final double dragBarHeight;

  @override
  ConsumerState<ControlCenterMenu> createState() => _ControlCenterMenuState();
}

class _ControlCenterMenuState extends ConsumerState<ControlCenterMenu> {
  _Group? _group;
  _SubGroup? _subGroup;
  final _menuFocus = FocusNode();
  final _layoutKey = GlobalKey();
  double? _groupRowTop;
  double? _subGroupRowTop;
  ({int width, int height, int? refreshHz})? _localDisplayMetrics;
  Map<String, dynamic>? _inlineDisplayModes;
  String? _inlineDisplayModesKey;
  String? _inlineDisplayError;
  Timer? _inlineDisplayPollTimer;
  // ShadSlider reads initialValue only when mounted. Replace it on reset.
  int _highlightReset = 0;
  bool _nativeUnavailable = false;
  bool _closing = false;

  void _closeOnce() {
    if (!mounted || _closing) return;
    _closing = true;
    widget.onClose();
  }

  void _scheduleInlineDisplayPoll(
    RemoteSessionState session,
    SessionDisplaySource target,
  ) {
    _inlineDisplayPollTimer?.cancel();
    _inlineDisplayPollTimer = Timer.periodic(
      const Duration(milliseconds: 220),
      (timer) {
        if (!mounted) {
          timer.cancel();
          return;
        }
        final latestSession = ref.read(farlinkControllerProvider).activeSession;
        if (latestSession == null || latestSession.remoteId != session.remoteId) {
          timer.cancel();
          return;
        }
        final latestTarget = latestSession.displays.sources
            .where((s) => s.id == target.id)
            .firstOrNull;
        if (latestTarget == null) {
          timer.cancel();
          return;
        }
        final fresh = _ensureInlineDisplayModes(
          latestSession,
          latestTarget,
          force: true,
        );
        setState(() {});
        if (fresh == null || fresh['pending'] != true) {
          timer.cancel();
          _inlineDisplayPollTimer = null;
        }
      },
    );
  }

  Map<String, dynamic>? _ensureInlineDisplayModes(
    RemoteSessionState session,
    SessionDisplaySource? activeDisplay, {
    bool force = false,
  }) {
    final displays = session.displays;
    final key = activeDisplay?.modeKey;
    if (!displays.available || activeDisplay == null || key == null) {
      return null;
    }
    final cacheKey =
        '${session.remoteId}:${displays.binding}:${displays.revision}:${activeDisplay.id}:$key:${activeDisplay.scalePercent}:${activeDisplay.refreshHz}:${displays.modePending}';
    if (!force && _inlineDisplayModesKey == cacheKey && _inlineDisplayModes != null) {
      return _inlineDisplayModes;
    }
    final tool = ref.read(sessionDisplayToolProvider);
    final resp = displays.readModes(activeDisplay, (req) => tool(session.remoteId, req));
    _inlineDisplayModesKey = cacheKey;
    _inlineDisplayModes = resp;
    if (resp?['pending'] == true && _inlineDisplayPollTimer == null) {
      _scheduleInlineDisplayPoll(session, activeDisplay);
    }
    return resp;
  }

  void _applyInlineDisplayOp(
    RemoteSessionState session,
    SessionDisplaySource target,
    String op,
    Map<String, dynamic> fields,
  ) {
    final key = target.modeKey;
    if (key == null || !session.displays.available) return;
    final tool = ref.read(sessionDisplayToolProvider);
    final resp = tool(session.remoteId, {
      'op': op,
      ...fields,
      ...session.displays.target(target, key),
    });
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    if (resp?['ok'] != true) {
      final msg = sessionDisplayActionError(resp?['error']);
      setState(() => _inlineDisplayError = msg);
      ctrl.emitToast(msg, isError: true);
      return;
    }
    setState(() {
      _inlineDisplayError = null;
      _inlineDisplayModes = null;
      _inlineDisplayModesKey = null;
    });
    final fresh = _ensureInlineDisplayModes(session, target, force: true);
    if (fresh?['pending'] == true) {
      _scheduleInlineDisplayPoll(session, target);
    }
  }

  @override
  void initState() {
    super.initState();
    unawaited(
      FarlinkNativeBridge.windowDisplayMetrics().then((metrics) {
        if (mounted && metrics != null) {
          setState(() => _localDisplayMetrics = metrics);
        }
      }),
    );
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (mounted) _menuFocus.requestFocus();
    });
  }

  @override
  void dispose() {
    _inlineDisplayPollTimer?.cancel();
    _menuFocus.dispose();
    super.dispose();
  }

  double? _rowTopInLayout(BuildContext? rowCtx) {
    if (rowCtx == null) return null;
    final rowBox = rowCtx.findRenderObject() as RenderBox?;
    final layoutBox =
        _layoutKey.currentContext?.findRenderObject() as RenderBox?;
    if (rowBox == null ||
        layoutBox == null ||
        !rowBox.attached ||
        !layoutBox.attached) {
      return null;
    }
    return rowBox.localToGlobal(Offset.zero, ancestor: layoutBox).dy;
  }

  void _openGroup(_Group group, [BuildContext? rowCtx]) {
    final rowTop = _rowTopInLayout(rowCtx);
    if (_group != group ||
        _subGroup != null ||
        (rowTop != null && rowTop != _groupRowTop)) {
      setState(() {
        _group = group;
        _subGroup = null;
        _groupRowTop = rowTop ?? _groupRowTop;
        _subGroupRowTop = null;
      });
    }
  }

  void _openSubGroup(_SubGroup subGroup, [BuildContext? rowCtx]) {
    final rowTop = _rowTopInLayout(rowCtx);
    if (_subGroup != subGroup ||
        (rowTop != null && rowTop != _subGroupRowTop)) {
      setState(() {
        _subGroup = subGroup;
        _subGroupRowTop = rowTop ?? _subGroupRowTop;
      });
    }
  }

  void _dismissGroup() {
    if (_group != null || _subGroup != null) {
      setState(() {
        _group = null;
        _subGroup = null;
        _groupRowTop = null;
        _subGroupRowTop = null;
      });
    }
  }

  void _dismissSubGroup() {
    if (_subGroup != null) {
      setState(() {
        _subGroup = null;
        _subGroupRowTop = null;
      });
    }
  }

  @override
  Widget build(BuildContext context) {
    final state = ref.watch(farlinkControllerProvider);
    final session = state.activeSession;
    if (session == null) return const SizedBox.shrink();
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final tokens = FarlinkTokens.of(context);
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    final mobile = state.mobileViewer;
    final macMenu = _useMacMenuStyle(mobile);
    final windowsMenu = !mobile && defaultTargetPlatform == TargetPlatform.windows;
    final support = macMenu && !_nativeUnavailable ? ref.watch(macControlMenuAvailable) : null;
    final native = support?.asData?.value == true;
    final platform = defaultTargetPlatform;
    final savedShortcuts = state.snapshot.local.foregroundShortcuts;
    final shortcuts = savedShortcuts ?? ForegroundShortcuts.defaults;
    String? hint(SessionShortcut action) => mobile ? null : shortcuts.hint(action, platform);
    final coreLoaded = state.snapshot.coreLoaded;
    final desktopCoreLoaded = coreLoaded && !mobile;
    final hasPrivacyReport = session.hasPrivacyReport(coreLoaded: coreLoaded);
    final canRequestPrivacy = session.canRequestPrivacy(coreLoaded: coreLoaded);
    final hasHostMuteChannel = session.hasHostMuteRequestChannel(
      desktopCoreLoaded: desktopCoreLoaded,
    );
    final canRequestHostMute = session.canRequestHostMute(
      desktopCoreLoaded: desktopCoreLoaded,
    );
    final watch = session.watchOnly;
    final interactive =
        !mobile && session.isConnected && !watch && !session.viewOnlyLocked;
    final media = session.media;
    final mediaBound = desktopCoreLoaded && media.hasControls;

    final displays = session.displays;
    final activeDisplay = displays.active;
    final canChangeDisplay = interactive && coreLoaded && !displays.busy;
    final nextDisplay = canChangeDisplay ? displays.next : null;
    final mobileSwitch = mobile && session.isConnected && !watch &&
        !session.viewOnlyLocked && session.displayCount > 1;
    final canManageModes = interactive && coreLoaded &&
        displays.sources.any((source) => source.modeKey != null);
    final canManageScale = canManageModes &&
        displays.sources.any((source) => source.scalePercent != null);
    final fullscreenLabel = state.fullscreen ? '退出全屏幕' : '进入全屏幕';
    final navigatorContext = Navigator.of(context).context;
    final container = ProviderScope.containerOf(context, listen: false);

    void openShortcutSettings() {
      // Keep the remote surface blocked while the local dialog is open.
      showShadDialog<void>(
        context: navigatorContext,
        builder: (_) => const ShadDialog(
          title: Text('配置快捷键'),
          scrollable: true,
          child: KeyboardShortcutSettings(),
        ),
      );
    }

    void openSessionTool(bool displayModes, {bool scale = false}) {
      _closeOnce();
      showSessionToolsDialog(
        navigatorContext,
        remoteId: session.remoteId,
        displayModes: displayModes,
        displays: displayModes ? displays : null,
        scale: scale,
      );
    }

    Future<void> runPowerAction({
      required String op,
      required String title,
      required String description,
      required String confirmLabel,
      bool destructive = false,
    }) async {
      _closeOnce();
      final confirmed = await confirmRemotePower(
        context: navigatorContext,
        action: confirmLabel,
        fallback: (dialog) => ShadDialog.alert(
          title: Text(title),
          description: Text(description),
          actions: [
            ShadButton.outline(
              onPressed: () => Navigator.of(dialog).pop(false),
              child: const Text('取消'),
            ),
            if (destructive)
              ShadButton.destructive(
                onPressed: () => Navigator.of(dialog).pop(true),
                child: Text(confirmLabel),
              )
            else
              ShadButton(
                onPressed: () => Navigator.of(dialog).pop(true),
                child: Text(confirmLabel),
              ),
          ],
        ),
      );
      if (!confirmed || !navigatorContext.mounted) return;
      final current = container.read(farlinkControllerProvider).activeSession;
      if (current == null || !current.isConnected || current.watchOnly || current.viewOnlyLocked ||
          current.remoteId != session.remoteId || current.displays.binding != session.displays.binding) {
        return;
      }
      await ctrl.sendPowerAction(
        remoteId: session.remoteId,
        op: op,
        displayBinding: session.displays.binding,
      );
    }

    Future<void> lockWindows() => runPowerAction(
      op: 'lock_windows_bound',
      title: '锁定被控端？',
      description: '将立即锁定远端电脑屏幕。',
      confirmLabel: '锁定',
    );

    Future<void> rebootRemote() => runPowerAction(
      op: 'reboot_remote_bound',
      title: '重启被控端？',
      description: '远端设备将立即重启，未保存的数据可能会丢失。',
      confirmLabel: '重启',
      destructive: true,
    );

    Future<void> shutdownRemote() => runPowerAction(
      op: 'shutdown_remote_bound',
      title: '关闭被控端？',
      description: '远端设备将立即关机，未保存的数据可能会丢失。',
      confirmLabel: '关机',
      destructive: true,
    );

    void fullscreen() {
      _closeOnce();
      ctrl.setFullscreen(!state.fullscreen);
    }

    void selectDisplay(SessionDisplaySource source) {
      ctrl.selectSessionDisplay(session, source, ref.read(sessionDisplayToolProvider));
    }

    void selectMobileDisplay(int index) {
      _closeOnce();
      ctrl.selectMobileSessionDisplay(index);
    }

    void copyStats() {
      Clipboard.setData(ClipboardData(text: ctrl.sessionNetworkSummary()));
      _closeOnce();
      ctrl.emitToast('已复制网络信息');
    }

    final screenLabel = mobile ? '显示屏 ${session.selectedDisplay + 1}' : displays.activeLabel;
    final displayLabel = session.width > 0 && session.height > 0
        ? '$screenLabel (${session.width}×${session.height})' : screenLabel;

    final groups = <_Group, (String, IconData)>{
      _Group.display: (displayLabel, LucideIcons.monitor),
      _Group.quality: ('画质', LucideIcons.image),
      if (!mobile) _Group.connection: ('连接方式', LucideIcons.route),
      _Group.window: ('窗口', LucideIcons.appWindow),
      _Group.audio: ('声音', LucideIcons.volume2),
      _Group.security: ('安全', LucideIcons.shield),
      if (!mobile) _Group.peripherals: ('外设', macMenu ? LucideIcons.usb : LucideIcons.mouse),
      _Group.tools: ('工具', LucideIcons.box),
      _Group.more: ('更多', LucideIcons.layoutGrid),
    };

    // One set of capabilities and callbacks drives both renderers.
    const divider = _Separator.new;
    const section = _Heading.new;
    const row = _Command.new;
    const choices = _Choices.new;
    const slider = _Range.new;

    List<_MenuItem> subItems(_SubGroup subGroup, bool sideBySide) =>
        switch (subGroup) {
          _SubGroup.virtualDisplay => [
            section('选择分辨率和刷新率'),
            for (final mode in displays.virtualModes)
              row(
                mode.label,
                canChangeDisplay && displays.canCreateMoreVirtual
                    ? () {
                        _dismissSubGroup();
                        ctrl.changeSessionVirtualDisplay(
                          session, ref.read(sessionDisplayToolProvider), create: true, mode: mode,
                        );
                      }
                    : null,
                inlineTag: mode == displays.virtualModes.first ? '默认' : null,
              ),
          ],
          _SubGroup.displayResolution => () {
            final target = activeDisplay;
            final data = _ensureInlineDisplayModes(session, target);
            if (target == null || data == null || data['ok'] != true) {
              return <_MenuItem>[
                section(sessionDisplayActionError(data?['error'] ?? 'display_unavailable')),
              ];
            }
            final cur = parseSessionDisplaySize(data['current']);
            final rawModes = data['modes'] is List ? data['modes'] as List : const [];
            final modes = <SessionDisplaySize>[];
            for (final m in rawModes) {
              final parsed = parseSessionDisplaySize(m);
              if (parsed != null && !modes.contains(parsed)) modes.add(parsed);
            }
            final pending = data['pending'] == true || displays.modePending;
            final following = data['following'] == true;
            final canFollow = data['can_follow'] == true;
            final followingHost = data['following_host'] == true;
            final canRestore = data['can_restore'] == true;
            final list = <_MenuItem>[
              section('${target.displayTitle}${pending ? ' · 应用中…' : ''}'),
              if (canFollow || following)
                row(
                  '跟随主控屏幕分辨率',
                  pending
                      ? null
                      : () {
                          if (following) {
                            _applyInlineDisplayOp(session, target, 'stop_display_follow', const {});
                          } else {
                            final view = View.of(context);
                            final physW = _localDisplayMetrics?.width ?? view.display.size.width.round();
                            final physH = _localDisplayMetrics?.height ?? view.display.size.height.round();
                            if (physW > 0 && physH > 0) {
                              _applyInlineDisplayOp(session, target, 'follow_display_mode', {
                                'local_width': physW,
                                'local_height': physH,
                              });
                            }
                          }
                        },
                  checked: following,
                ),
              if (canRestore)
                row(
                  '恢复主机原分辨率',
                  pending || followingHost
                      ? null
                      : () => _applyInlineDisplayOp(session, target, 'follow_host_mode', const {}),
                  checked: followingHost,
                ),
              if (canFollow || following || canRestore) divider(),
              for (final mode in modes)
                row(
                  '${mode.width} × ${mode.height}',
                  pending
                      ? null
                      : () => _applyInlineDisplayOp(session, target, 'set_display_mode', {
                            'width': mode.width,
                            'height': mode.height,
                          }),
                  checked: cur == mode && !following,
                ),
              if (_inlineDisplayError != null) section(_inlineDisplayError!),
            ];
            return list;
          }(),
          _SubGroup.displayRefreshRate => () {
            final target = activeDisplay;
            final data = _ensureInlineDisplayModes(session, target);
            if (target == null || data == null || data['ok'] != true) {
              return <_MenuItem>[
                section(sessionDisplayActionError(data?['error'] ?? 'display_unavailable')),
              ];
            }
            final curHz = data['refresh_hz'] is int
                ? data['refresh_hz'] as int
                : target.refreshHz;
            final rawRates =
                data['refresh_rates'] is List ? data['refresh_rates'] as List : const [];
            final rates = <int>[
              for (final item in rawRates)
                if (item is int && item >= 24 && item <= 1000) item,
            ];
            final pending = data['pending'] == true;
            if (rates.isEmpty) {
              return <_MenuItem>[
                section('当前显示屏未报告可选刷新率'),
              ];
            }
            return <_MenuItem>[
              section('${target.displayTitle}${pending ? ' · 应用中…' : ''}'),
              for (final hz in rates)
                row(
                  '${hz}Hz',
                  pending || curHz == hz
                      ? null
                      : () => _applyInlineDisplayOp(session, target, 'set_display_refresh', {
                            'refresh_hz': hz,
                          }),
                  checked: curHz == hz,
                ),
              if (_inlineDisplayError != null) section(_inlineDisplayError!),
            ];
          }(),
          _SubGroup.displayScale => () {
            final target = activeDisplay;
            final data = _ensureInlineDisplayModes(session, target);
            if (target == null || data == null || data['ok'] != true) {
              return <_MenuItem>[
                section(sessionDisplayActionError(data?['error'] ?? 'display_unavailable')),
              ];
            }
            final curScale = data['scale_percent'] is int
                ? data['scale_percent'] as int
                : target.scalePercent;
            final rawScales = data['scales'] is List ? data['scales'] as List : const [];
            final scales = <int>[
              for (final item in rawScales)
                if (item is int && item >= 25 && item <= 500) item,
            ];
            final pending = data['pending'] == true;
            if (scales.isEmpty) {
              return <_MenuItem>[
                section('当前显示屏未报告可选缩放比例'),
              ];
            }
            return <_MenuItem>[
              section('${target.displayTitle}${pending ? ' · 应用中…' : ''}'),
              for (final pct in scales)
                row(
                  '$pct%',
                  pending || curScale == pct
                      ? null
                      : () => _applyInlineDisplayOp(session, target, 'set_display_scale', {
                            'scale_percent': pct,
                          }),
                  checked: curScale == pct,
                ),

              if (_inlineDisplayError != null) section(_inlineDisplayError!),
            ];
          }(),
          _SubGroup.hdrLevels => [
            if (widget.hdrPanels != null && state.activeTextureId != null && media.hdrInput) ...[
              _FlutterOnly(WindowsHdrMeter(key: ValueKey(state.activeTextureId), texture: state.activeTextureId!)),
              divider(),
              slider('高光补偿', widget.hdrHighlights.toDouble(), 100, 150,
                (v) => widget.onHdrHighlights?.call(v.round()), '%', key: ValueKey(_highlightReset)),
              section('仅本次连接生效。超过屏幕峰值可能丢失高光细节。'),
              row('恢复标准亮度', () {
                setState(() => _highlightReset++);
                widget.onHdrHighlights?.call(100);
              }, checked: widget.hdrHighlights == 100),
            ],
          ],
          _SubGroup.customFps => [
            slider(
              '自定义帧率',
              session.targetFps.clamp(15, 240).toDouble(),
              15,
              240,
              (v) => ctrl.setSessionQuality(targetFps: v.round()),
              ' fps',
              commitOnRelease: true,
            ),
            choices([
              for (final fps in const [24, 45, 75, 100, 165, 240])
                (
                  '$fps',
                  session.targetFps == fps,
                  () => ctrl.setSessionQuality(targetFps: fps),
                ),
            ], 44),
          ],
          _SubGroup.customBitrate => [
            row(
              '启用自定义码率',
              () {
                if (session.customBitrateEnabled && session.bitrateCapBps > 0) {
                  ctrl.setSessionBitrate(0);
                } else {
                  final mbps = session.customBitrateMbps > 0
                      ? session.customBitrateMbps
                      : 30;
                  ctrl.setSessionBitrate(mbps, custom: true);
                }
              },
              checked:
                  session.customBitrateEnabled && session.bitrateCapBps > 0,
              subtitle: '高码率画质更优，推荐稳定高速网络下使用。码率过高可能因网络/设备限制导致卡顿。',
            ),
            divider(),
            slider(
              '码率',
              (session.customBitrateEnabled && session.bitrateCapBps > 0
                      ? (session.bitrateCapBps / 1000000).round()
                      : session.customBitrateMbps)
                  .clamp(1, 500)
                  .toDouble(),
              1,
              500,
              (v) => ctrl.setSessionBitrate(v.round(), custom: true),
              ' Mbps',
              commitOnRelease: true,
            ),
            divider(),
            section(session.supportsResolutionCap ? '分辨率上限 · 保持屏幕比例' : '对端暂不支持自定义分辨率'),
            if (session.supportsResolutionCap) ...[
              for (final size in customVideoSizes.keys)
                row(videoSizeLabel(size), () => ctrl.setSessionResolution(size),
                    checked: session.customBitrateEnabled &&
                        (session.customWidth, session.customHeight) == size),
              row('自定义分辨率…', () async {
                final epoch = ctrl.sessionEpoch;
                _closeOnce();
                final size = await chooseVideoSize(navigatorContext,
                    (session.customWidth, session.customHeight));
                if (size == null || !ctrl.mounted || !navigatorContext.mounted ||
                    ctrl.sessionEpoch != epoch) {
                  return;
                }
                final current = container.read(farlinkControllerProvider).activeSession;
                if (current == null || current.remoteId != session.remoteId ||
                    current.media.binding != session.media.binding || !current.isConnected) {
                  return;
                }
                ctrl.setSessionResolution(size);
              }, inlineTag: customVideoSizes.containsKey((session.customWidth, session.customHeight))
                  ? null : videoSizeLabel((session.customWidth, session.customHeight))),
            ],
          ],
          _SubGroup.opacity => [
            slider(
              '小窗不透明度',
              state.smallWindowOpacity * 100,
              35,
              100,
              (v) => ctrl.setSmallWindowOpacity(v / 100),
              '%',
            ),
            choices([
              for (final pct in const [100, 85, 70, 50])
                (
                  '$pct%',
                  (state.smallWindowOpacity * 100).round() == pct,
                  () => ctrl.setSmallWindowOpacity(pct / 100),
                ),
            ], 44),
          ],
          _SubGroup.privacyMode => [
            row(
              '不启用',
              canRequestPrivacy ? () => ctrl.setPrivacyScreen(false) : null,
              checked: hasPrivacyReport && !session.privacyActive,
            ),
            row(
              '启用防窥屏',
              canRequestPrivacy ? () => ctrl.setPrivacyScreen(true) : null,
              checked: hasPrivacyReport && session.privacyActive,
              subtitle: hasPrivacyReport ? '状态以被控端报告为准。' : '未收到可用的防窥状态。',
            ),
          ],
          _SubGroup.mouseMode => [
            row(
              '智能鼠标',
              watch ? null : () => ctrl.setCursorMode(0),
              checked: session.cursorMode == 0,
              subtitle: '优先在主控端绘制，画面已包含鼠标时不重复显示。',
            ),
            row(
              '使用被控端鼠标',
              watch ? null : () => ctrl.setCursorMode(2),
              checked: session.cursorMode == 2,
              subtitle: '有更好的兼容性，但鼠标显示受网络延迟影响。',
            ),
            row(
              '使用主控端鼠标',
              watch ? null : () => ctrl.setCursorMode(1),
              checked: session.cursorMode == 1,
              subtitle: '有更好的跟手性，部分软件或游戏不兼容。',
            ),
          ],
        };

    List<_MenuItem> items(_Group group, bool sideBySide) {
      _MenuItem subGroupRow(
        String label,
        _SubGroup target, {
        IconData? icon,
        String? macSymbol,
        bool? checked,
        String? inlineTag,
        String? subtitle,
      }) => row(
        label, null,
        icon: icon,
        macSymbol: macSymbol,
        checked: checked,
        inlineTag: inlineTag,
        subtitle: subtitle,
        detail: target,
      );

      return switch (group) {
        _Group.display => [
          if (mobile && session.displayCount > 1) ...[
            section('多显示屏'),
            for (var index = 0; index < session.displayCount; index++)
              row(
                '显示屏 ${index + 1}',
                mobileSwitch ? () => selectMobileDisplay(index) : null,
                checked: session.selectedDisplay == index,
                onHover: sideBySide ? _dismissSubGroup : null,
              ),
            divider(),
          ],
          if (!mobile && displays.sources.isNotEmpty) ...[
            section('显示源'),
            for (final source in displays.sources)
              row(
                source.displayTitle,
                canChangeDisplay && source.key != null && source.id != displays.received
                    ? () => selectDisplay(source) : null,
                checked: displays.received == source.id,
                subtitle: source.friendlyName.isNotEmpty ? source.label : null,
                inlineTag: displays.pending == source.id ? '切换中' :
                    source.isVirtual == true ? '虚拟' : null,
                onHover: sideBySide ? _dismissSubGroup : null,
              ),
            if (displays.error.isNotEmpty) section(sessionDisplayActionError(displays.error)),
            divider(),
          ],
          section(
            session.width > 0 && session.height > 0
                ? '当前画面：${session.width} × ${session.height}'
                : '当前画面尺寸未知',
          ),
          if (canManageModes)
            subGroupRow(
              '系统分辨率',
              _SubGroup.displayResolution,
              icon: LucideIcons.monitor,
              inlineTag: session.width > 0 && session.height > 0
                  ? '${session.width}×${session.height}'
                  : null,
            )
          else
            row(
              '系统分辨率',
              null,
              inlineTag: '不可用',
              icon: LucideIcons.monitor,
              onHover: sideBySide ? _dismissSubGroup : null,
            ),
          if (canManageModes)
            subGroupRow(
              '显示器刷新率',
              _SubGroup.displayRefreshRate,
              macSymbol: 'arrow.clockwise',
              inlineTag: switch (activeDisplay?.refreshHz) {
                final int hz when hz > 0 => '${hz}Hz',
                _ => null,
              },
            )
          else
            row(
              '显示器刷新率',
              null,
              macSymbol: 'arrow.clockwise',
              inlineTag: switch (activeDisplay?.refreshHz) {
                final int hz when hz > 0 => '${hz}Hz',
                _ => '不可用',
              },
              onHover: sideBySide ? _dismissSubGroup : null,
            ),
          if (canManageScale)
            subGroupRow(
              '主机显示缩放',
              _SubGroup.displayScale,
              macSymbol: 'arrow.up.left.and.arrow.down.right',
              inlineTag: switch (activeDisplay?.scalePercent) {
                final int percent => '$percent%',
                null => null,
              },
            )
          else
            row(
              '主机显示缩放',
              null,
              macSymbol: 'arrow.up.left.and.arrow.down.right',
              inlineTag: switch (activeDisplay?.scalePercent) {
                final int percent => '$percent%',
                null => '不可用',
              },
              onHover: sideBySide ? _dismissSubGroup : null,
            ),
          if (!mobile) ...[
            divider(),
            () {
              final ss = session.superScreen;
              final canToggleSuperScreen =
                  interactive &&
                  coreLoaded &&
                  !ss.pending &&
                  (ss.supported || ss.enabled);
              final view = View.of(context);
              final displaySize = view.display.size;
              final fallbackW = displaySize.width > 0
                  ? displaySize.width.round()
                  : view.physicalSize.width.round();
              final fallbackH = displaySize.height > 0
                  ? displaySize.height.round()
                  : view.physicalSize.height.round();
              final physW = _localDisplayMetrics?.width ?? fallbackW;
              final physH = _localDisplayMetrics?.height ?? fallbackH;
              final targetFps = session.targetFps > 0
                  ? session.targetFps
                  : (_localDisplayMetrics?.refreshHz ?? 60);
              final superSubtitle = ss.error.isNotEmpty
                  ? sessionSuperScreenError(ss.error)
                  : ss.pending
                  ? '正在切换虚拟显示器并调整显示拓扑…'
                  : ss.enabled
                  ? '已禁用物理屏，当前虚拟屏 ${ss.width > 0 ? ss.width : physW}×${ss.height > 0 ? ss.height : physH} @ ${ss.fps > 0 ? ss.fps : targetFps}Hz${ss.driver.isNotEmpty ? '（${ss.driver}）' : ''}，断开时可选择恢复物理屏或保持虚拟屏'
                  : ss.supported
                  ? '禁用物理显示器并启用虚拟屏，默认匹配本机去刘海物理分辨率（$physW×$physH @ ${targetFps}Hz）'
                  : '当前被控端暂不支持超级屏';
              return row(
                ss.enabled ? '关闭超级屏' : '超级屏',
                canToggleSuperScreen
                    ? () => ctrl.setSuperScreen(
                        enabled: !ss.enabled,
                        width: physW,
                        height: physH,
                        fps: targetFps,
                      )
                    : null,
                icon: LucideIcons.sparkles,
                checked: ss.enabled,
                inlineTag: ss.pending
                    ? '切换中'
                    : ss.enabled && ss.width > 0 && ss.height > 0
                    ? '${ss.width}×${ss.height}@${ss.fps > 0 ? ss.fps : targetFps}'
                    : ss.supported
                    ? '虚拟屏'
                    : '暂不支持',
                subtitle: superSubtitle,
                onHover: sideBySide ? _dismissSubGroup : null,
              );
            }(),
            if (canChangeDisplay && displays.canCreateMoreVirtual && displays.virtualModes.isNotEmpty)
              subGroupRow(
                displays.createVirtualLabel,
                _SubGroup.virtualDisplay,
                icon: LucideIcons.squarePlus,
                subtitle: '选择分辨率和刷新率',
              )
            else if (displays.virtualLimit > 1 || !displays.hasOwnedVirtual)
              row(
                displays.createVirtualLabel,
                canChangeDisplay && displays.canCreateMoreVirtual
                    ? () => ctrl.changeSessionVirtualDisplay(
                          session,
                          ref.read(sessionDisplayToolProvider),
                          create: true,
                        )
                    : null,
                icon: LucideIcons.squarePlus,
                subtitle: session.platform == 'macos' && displays.canCreateVirtual && displays.virtualModes.isEmpty
                    ? '扩展 Mac 桌面 · 1920 × 1080 · 60 Hz'
                    : null,
                inlineTag: displays.virtualPending
                    ? '等待确认'
                    : displays.canCreateMoreVirtual
                    ? null
                    : (displays.ownedVirtualKeys.length >=
                              displays.virtualLimit
                          ? '已达上限'
                          : '暂不支持'),
                onHover: sideBySide ? _dismissSubGroup : null,
              ),
            for (var vIdx = 0; vIdx < displays.ownedVirtualKeys.length; vIdx++)
              row(
                displays.removeVirtualLabel(vIdx),
                canChangeDisplay
                    ? () => ctrl.changeSessionVirtualDisplay(
                          session,
                          ref.read(sessionDisplayToolProvider),
                          create: false,
                          displayKey: displays.ownedVirtualKeys[vIdx],
                        )
                    : null,
                icon: LucideIcons.minus,
                onHover: sideBySide ? _dismissSubGroup : null,
              ),
            if (displays.virtualError.isNotEmpty)
              section(sessionDisplayActionError(displays.virtualError)),

          ],
        ],
        _Group.quality => [
          if (!mobile && (platform == TargetPlatform.macOS || platform == TargetPlatform.windows)) ...[
            row('锁定窗口比例', widget.onToggleAspect, checked: ctrl.lockWindowAspect,
                macSymbol: 'aspectratio'),
            row('恢复原生大小', widget.onNativeSize, icon: LucideIcons.scan),
            divider(),
          ],
          if (session.traversal == 'relay' && session.connectionMode == 'auto')
            section('当前使用中继画质，后台持续尝试打洞。直连成功后切换到对应线路的画质。'),
          for (final (index, label) in presetNames.indexed)
            row(
              label,
              () => ctrl.setSessionQuality(
                qualityPreset: index,
                bitrateCapBps: presetBitrates[index],
                customBitrate: false,
              ),
              inlineTag: '${presetBitrates[index] ~/ 1000000}M',
              checked:
                  !session.customBitrateEnabled &&
                  session.qualityPreset == index,
              onHover: sideBySide ? _dismissSubGroup : null,
            ),
          if (!mobile) ...[
            divider(),
            subGroupRow(
              '自定义码率',
              _SubGroup.customBitrate,
              checked:
                  session.customBitrateEnabled && session.bitrateCapBps > 0
                  ? true
                  : null,
              inlineTag:
                  session.customBitrateEnabled && session.bitrateCapBps > 0
                  ? '${(session.bitrateCapBps / 1000000).round()}M'
                  : null,
            ),
          ],
          divider(),
          for (final fps in session.platform == 'android'
              ? const [120, 90, 60, 30].where((v) => v <= session.maxFps)
              : mobile ? const [30, 60] : const [144, 120, 90, 60, 30])
            row(
              '$fps 帧',
              () => ctrl.setSessionQuality(targetFps: fps),
              checked: session.targetFps == fps,
              onHover: sideBySide ? _dismissSubGroup : null,
            ),
          if (!mobile && session.platform != 'android')
            subGroupRow(
              '自定义帧率',
              _SubGroup.customFps,
              checked:
                  !const [30, 60, 90, 120, 144].contains(session.targetFps)
                  ? true
                  : null,
              inlineTag:
                  !const [30, 60, 90, 120, 144].contains(session.targetFps)
                  ? '${session.targetFps} fps'
                  : '15–240',
            ),
          if (mediaBound) ...[
            divider(),
            row(
              '真彩',
              session.isConnected && media.canSelectTrueColor
                  ? () => ctrl.setSessionTrueColor(session, true)
                  : null,
              inlineTag: '4:4:4',
              checked: media.chroma == '444',
              subtitle: media.trueColorDetail,
              onHover: sideBySide ? _dismissSubGroup : null,
            ),
            row(
              '常规色彩',
              session.isConnected && media.canSelectStandardColor
                  ? () => ctrl.setSessionTrueColor(session, false)
                  : null,
              inlineTag: '4:2:0',
              checked: media.chroma == '420',
              subtitle: media.standardColorDetail,
              onHover: sideBySide ? _dismissSubGroup : null,
            ),
          ],
          if (!mobile) ...[
            divider(),
            row(
              'HDR',
              media.hasControls
                  ? () => ctrl.setSessionHdr(session, !media.hdrRequested)
                  : null,
              checked: media.hdrActive,
              inlineTag: media.hdrActive ? '10-bit' : media.hdrRequested ? '确认中' : null,
              subtitle: media.hdrActive
                  ? '已启用 HDR 输出 · BT.2020 / PQ'
                  : media.hdrRequested
                  ? (media.hdrInput ? '已收到 HDR，正在确认本机输出' : '等待被控端返回 10 位 PQ 视频')
                  : media.hdrUnavailable != null
                  ? sessionMediaReason(media.hdrUnavailable)
                  : '启用 HDR 采集与输出。切换到 HEVC 4:4:4 时会重新连接。',
              onHover: sideBySide ? _dismissSubGroup : null,
            ),
            if (widget.hdrPanels != null && media.hdrInput && widget.onHdrHighlights != null)
              subGroupRow('HDR 亮度', _SubGroup.hdrLevels,
                inlineTag: widget.hdrHighlights == 100 ? '标准' : '${widget.hdrHighlights}%'),
          ],
        ],
        _Group.connection => [
          section(
            session.lanAddress.isNotEmpty || session.traversal == 'lan'
                ? '当前通道：局域网直连（选择后重新连接）'
                : session.traversal == 'relay'
                ? '当前通道：中继转发（选择后重新连接）'
                : session.traversal == 'direct'
                ? '当前通道：P2P 打洞（选择后重新连接）'
                : '选择后将重新建立连接',
          ),
          for (final (mode, label, desc) in const [
            ('auto', '自动（推荐）', '局域网优先直连，跨网先中继并持续尝试打洞'),
            ('direct', '直连', '使用局域网地址直接建立连接'),
            ('p2p', '打洞（P2P）', '仅使用 P2P 打洞连接，不走中继服务器'),
            ('relay', '中继', '强制通过安全中继服务器转发连接'),
          ])
            row(
              label,
              () {
                _closeOnce();
                ctrl.switchSessionConnectionMode(session.remoteId, mode);
              },
              checked: session.connectionMode == mode,
              subtitle: desc,
              onHover: sideBySide ? _dismissSubGroup : null,
            ),
          divider(),
          section('IP 版本 · 选择后重新连接'),
          for (final e in ipFamilyLabels.entries)
            row(e.value, () {
              _closeOnce();
              ctrl.setSessionIpFamily(session, e.key);
            }, checked: session.ipFamily == e.key),
        ],
        _Group.window => [
          row(
            '自适应',
            () => widget.onActualSize(false),
            checked: !widget.actualSize,
            onHover: sideBySide ? _dismissSubGroup : null,
          ),
          row(
            '实际大小 1:1',
            () => widget.onActualSize(true),
            checked: widget.actualSize,
            onHover: sideBySide ? _dismissSubGroup : null,
          ),
          if (watch) ...[
            row(
              '放大',
              () => widget.onZoom(1.25),
              onHover: sideBySide ? _dismissSubGroup : null,
            ),
            row(
              '缩小',
              () => widget.onZoom(0.8),
              onHover: sideBySide ? _dismissSubGroup : null,
            ),
          ],
          if (!mobile) ...[
            divider(),
            row(
              state.smallWindowMode ? '恢复常规窗口' : '小窗模式',
              () {
                _closeOnce();
                ctrl.setSmallWindowMode(!state.smallWindowMode);
              },
              icon: LucideIcons.pictureInPicture2,
              shortcut: state.fullscreen ? null : hint(SessionShortcut.smallWindow),
              onHover: sideBySide ? _dismissSubGroup : null,
            ),
            subGroupRow(
              macMenu ? '小窗不透明度' : '不透明度',
              _SubGroup.opacity,
              icon: LucideIcons.blend,
              inlineTag: '${(state.smallWindowOpacity * 100).round()}%',
            ),
          ],
        ],
        _Group.audio => [
          if (!mobile)
            slider(
              '音量',
              session.volumePercent.toDouble(),
              0,
              100,
              (v) => ctrl.setVolumePercent(v.round()),
              '%',
            ),
          divider(),
          row(
            '播放被控端声音',
            () => ctrl.setAudioMuted(!session.audioMuted),
            checked: !session.audioMuted,
          ),
        ],
        _Group.security => [
          row(
            '请求被控端静音',
            canRequestHostMute
                ? () => ctrl.setHostMute(!session.hostMute)
                : null,
            checked: hasHostMuteChannel && session.hostMute,
            subtitle: hasHostMuteChannel ? session.hostMuteStatusLabel : '当前会话不支持此请求',
            onHover: sideBySide ? _dismissSubGroup : null,
          ),
          if (hasHostMuteChannel)
            row(
              '结束后恢复原静音状态',
              null,
              subtitle: '最后一个静音请求结束后，被控端会尝试恢复。此行为不可单独设置。',
              onHover: sideBySide ? _dismissSubGroup : null,
            ),
          divider(),
          subGroupRow(
            '被控端防窥模式',
            _SubGroup.privacyMode,
            icon: LucideIcons.eyeOff,
          ),
          if (interactive && session.displays.binding != null) ...[
            if (session.platform == 'windows') ...[
              divider(),
              row(
                '立即锁定被控端',
                lockWindows,
                icon: LucideIcons.lock,
                onHover: sideBySide ? _dismissSubGroup : null,
              ),
            ],
            if (session.supportsPowerActions ||
                session.platform == 'windows' ||
                session.platform == 'macos' ||
                session.platform == 'linux') ...[
              if (session.platform != 'windows') divider(),
              row(
                '重启被控端',
                rebootRemote,
                icon: LucideIcons.rotateCw,
                onHover: sideBySide ? _dismissSubGroup : null,
              ),
              row(
                '关闭被控端',
                shutdownRemote,
                icon: LucideIcons.power,
                onHover: sideBySide ? _dismissSubGroup : null,
              ),
            ],
          ],
        ],
        _Group.peripherals => [
          section('键盘'),
          if (session.ctrlCommandSwap case final swap?)
            row(
              '交换 Ctrl 与 Command',
              interactive ? () => ctrl.setCtrlCommandSwap(session.remoteId, !swap) : null,
              icon: LucideIcons.arrowLeftRight,
              checked: swap,
              subtitle: '按被控设备保存。左右键保持对应。',
              onHover: sideBySide ? _dismissSubGroup : null,
            ),
          row(
            '配置快捷键',
            savedShortcuts != null && desktopShortcutsAvailable(platform)
                ? openShortcutSettings
                : null,
            icon: LucideIcons.keyboard,
            subtitle: savedShortcuts == null ? '当前桌面核心不支持保存快捷键设置。' : null,
            onHover: sideBySide ? _dismissSubGroup : null,
          ),
          row(
            '系统快捷键',
            null,
            macSymbol: 'command',
            subtitle: switch ((
              FarlinkNativeBridge.lastSystemKeyCaptureGranted,
              platform == TargetPlatform.macOS,
            )) {
              (false, true) =>
                '未能接管 ⌥Tab：请在「系统设置 › 隐私与安全性 › 辅助功能」中允许 FarLink 后重新聚焦远控画面。',
              (false, false) => '当前系统未能接管系统组合键，仅转发系统交给远控画面的按键。',
              (_, true) => '远控画面获焦时接管 ⌥Tab 并转发至被控端（需辅助功能权限）；⌘ 组合键仍由本机处理。',
              (_, false) =>
                '远控画面获焦时接管 Alt+Tab、Alt+Esc、Ctrl+Esc、Win 键及其组合、PrintScreen 并转发至被控端。',
            },
            onHover: sideBySide ? _dismissSubGroup : null,
          ),
          divider(),
          section('鼠标'),
          subGroupRow('鼠标模式', _SubGroup.mouseMode, icon: LucideIcons.mouse),
          if (platform == TargetPlatform.macOS && session.platform == 'windows' &&
              session.supportsRelativeMouse && widget.onToggleGameY != null)
            row(
              '反转游戏视角 Y 轴',
              watch ? null : widget.onToggleGameY,
              macSymbol: 'arrow.up.arrow.down',
              checked: widget.invertGameY,
              subtitle: '仅在本次连接的鼠标吸附期间生效。',
              onHover: sideBySide ? _dismissSubGroup : null,
            ),
          if (platform == TargetPlatform.macOS && session.platform == 'windows')
            row(
              switch (session.trackpadBackend) {
                1 => '触控板 · Windows 原生手势',
                2 => '触控板 · 精确式 HID',
                _ => '触控板 · 兼容模式',
              },
              null,
              macSymbol: 'rectangle.and.hand.point.up.left',
              subtitle: session.trackpadBackend == 0
                  ? '当前使用滚轮和缩放模拟。请确认被控端版本和触控板驱动。'
                  : '单指单击为左键，双指单击为右键。多指手势使用被控端设置。',
              onHover: sideBySide ? _dismissSubGroup : null,
            ),
          divider(),
          if (media.gamepad != null) ...[
            section('手柄'),
            row(
              switch (media.gamepad) {
                'connected' => '已识别本机手柄',
                'available' => '自动识别手柄',
                _ => '虚拟手柄不可用',
              },
              null,
              macSymbol: 'gamecontroller',
              subtitle: media.gamepad == 'windows_unavailable'
                  ? '请确认被控端已更新并安装 ViGEmBus，然后重新连接。'
                  : '远控画面获得焦点时自动转发，支持最多四只手柄。',
              onHover: sideBySide ? _dismissSubGroup : null,
            ),
            divider(),
          ],
          section('麦克风'),
          row(
            media.microphoneRequested ? '关闭麦克风' : '开启麦克风',
            mediaBound && media.canToggleMicrophone
                ? () => ctrl.toggleSessionMicrophone(session.remoteId, media.binding)
                : null,
            icon: LucideIcons.mic,
            checked: media.microphoneActive,
            subtitle: media.microphoneDetail ?? '声音将发送到被控端扬声器。',
            onHover: sideBySide ? _dismissSubGroup : null,
          ),
        ],
        _Group.tools => [
          if (interactive) ...[
            row(
              '文件传输',
              () {
                _closeOnce();
                // Unavailable states (no core, watch-only, Linux) keep the
                // in-session dialog, which explains why transfer is blocked.
                if (!ctrl.canOpenStandaloneFileTransfer(session)) {
                  unawaited(
                    showFileTransferDialog(
                      navigatorContext,
                      controller: ctrl,
                      session: session,
                    ),
                  );
                  return;
                }
                unawaited(
                  ctrl
                      .openStandaloneFileTransferWindow(
                        remoteId: session.remoteId,
                        displayName: session.displayName.isEmpty
                            ? session.remoteId
                            : session.displayName,
                      )
                      .then((opened) {
                        if (!opened && navigatorContext.mounted) {
                          unawaited(
                            showFileTransferDialog(
                              navigatorContext,
                              controller: ctrl,
                              session: session,
                            ),
                          );
                        }
                      }),
                );
              },
              icon: LucideIcons.folderSync,
            ),
            row(
              '端口映射',
              () => openSessionTool(false),
              icon: LucideIcons.cable,
            ),
          ],
          row(
            '显示工具栏',
            state.fullscreen ? widget.onTogglePinnedToolbar : null,
            macSymbol: 'menubar.rectangle',
            checked: widget.pinnedToolbar,
            shortcut: state.fullscreen ? hint(SessionShortcut.toolbar) : null,
          ),
        ],
        _Group.more => [
          row(
            '显示网络状态',
            ctrl.toggleStatsOverlay,
            checked: state.showStatsOverlay,
          ),
          row(
            '常驻显示网络状态',
            state.snapshot.local.preferences.showNetworkOverlay == null
                ? null
                : ctrl.togglePersistStatsOverlay,
            checked: state.persistStatsOverlay,
          ),
          row(
            '网络状态显示字段名',
            () => ctrl.setStatsOverlayShowLabels(!state.statsOverlayShowLabels),
            checked: state.statsOverlayShowLabels,
          ),
          if (state.skipCloseSessionConfirm)
            row(
              '断开会话时二次确认',
              () => ctrl.setSkipCloseSessionConfirm(false),
              checked: false,
            ),
          if (!mobile)
            row(
              '全屏状态隐藏悬浮球',
              widget.onToggleFullscreenBall,
              checked: widget.fullscreenBallHidden,
            ),
          divider(),
          row('复制全部网络信息', copyStats, icon: LucideIcons.copy, macSymbol: 'doc.on.doc'),
          row(
            '复制会话诊断信息',
            () {
              Clipboard.setData(
                ClipboardData(
                  text: '${session.displayName}\n${ctrl.sessionNetworkSummary()}',
                ),
              );
              _closeOnce();
              ctrl.emitToast('已复制会话诊断信息');
            },
            icon: LucideIcons.clipboardList,
            macSymbol: 'doc.on.clipboard',
          ),
        ],
      };
    }

    List<_MenuItem> mainEntries(bool sideBySide) {
      _Command groupRow(_Group group) {
        final (label, icon) = groups[group]!;
        return row(label, null, group: group, icon: icon);
      }

      return [
        groupRow(_Group.display),
        row(
          '切换下一个屏幕',
          nextDisplay != null ? () => selectDisplay(nextDisplay) :
          mobileSwitch ? () => selectMobileDisplay(
              (session.selectedDisplay + 1) % session.displayCount) : null,
          icon: LucideIcons.repeat,
          shortcut: nextDisplay != null || mobileSwitch
              ? hint(SessionShortcut.nextDisplay) : null,
          onHover: sideBySide ? _dismissGroup : null,
        ),
        divider(),
        row(
          '观看模式',
          session.isConnected && !session.viewOnlyLocked
              ? () {
                  _closeOnce();
                  ctrl.setWatchOnly(!watch);
                }
              : null,
          icon: LucideIcons.eye,
          checked: watch,
          onHover: sideBySide ? _dismissGroup : null,
        ),
        divider(),
        for (final group in groups.keys.skip(1))
          groupRow(group),
        if (!mobile) ...[
          divider(),
          row(
            fullscreenLabel,
            fullscreen,
            icon: state.fullscreen
                ? LucideIcons.minimize2
                : LucideIcons.maximize2,
            shortcut: hint(SessionShortcut.fullscreen),
            onHover: sideBySide ? _dismissGroup : null,
          ),
        ],
        divider(),
        row(
          '退出远控',
          () {
            _closeOnce();
            final onDisconnect = widget.onRequestDisconnect;
            if (onDisconnect != null) {
              onDisconnect();
            } else {
              ctrl.disconnectActiveSession();
            }
          },
          icon: LucideIcons.logOut,
          danger: true,
          onHover: sideBySide ? _dismissGroup : null,
        ),
      ];
    }

    if (native) {
      return _MacControlPopup(
        anchor: widget.anchor,
        fromBall: widget.fromBall,
        dark: isDark,
        viewId: View.of(context).viewId,
        session: session,
        tree: _MacControlTree(
          mainEntries(false),
          (group) => items(group, false),
          (detail) => subItems(detail, false),
        ),
        onDismiss: _closeOnce,
        onUnavailable: () => setState(() => _nativeUnavailable = true),
      );
    }

    Widget renderDivider() => Container(
      height: 1,
      // Align the macOS divider with the label after the icon and gap.
      margin: macMenu
          ? const EdgeInsets.fromLTRB(28, 5, 10, 5)
          : const EdgeInsets.symmetric(vertical: 4, horizontal: 10),
      color: isDark ? const Color(0x22FFFFFF) : const Color(0x1C000000),
    );

    Widget renderSection(String label) => Padding(
      padding: const EdgeInsets.fromLTRB(12, 6, 12, 4),
      child: Text(
        label,
        style: TextStyle(
          fontSize: 11.5,
          fontWeight: FontWeight.w600,
          color: tokens.textSecondary,
        ),
      ),
    );

    Widget renderChoices(
      List<(String, bool, VoidCallback)> options,
      double minWidth,
    ) {
      return Padding(
        padding: const EdgeInsets.fromLTRB(8, 2, 8, 6),
        child: LayoutBuilder(
          builder: (context, constraints) {
            const gap = 4.0;
            final columns = ((constraints.maxWidth + gap) / (minWidth + gap))
                .floor()
                .clamp(1, options.length);
            final width =
                (constraints.maxWidth - (columns - 1) * gap) / columns;
            return Wrap(
              spacing: gap,
              runSpacing: gap,
              children: [
                for (final (label, selected, action) in options)
                  if (windowsMenu)
                    SizedBox(
                      width: width,
                      height: 28,
                      child: Semantics(
                        selected: selected,
                        child: selected
                            ? fluent.FilledButton(
                                style: _choiceStyle, onPressed: action,
                                child: Text(label, maxLines: 1, overflow: TextOverflow.ellipsis))
                            : fluent.Button(
                                style: _choiceStyle, onPressed: action,
                                child: Text(label, maxLines: 1, overflow: TextOverflow.ellipsis)),
                      ),
                    )
                  else Semantics(
                    selected: selected,
                    child: ShadButton.ghost(
                      width: width,
                      height: mobile ? 44 : 26,
                      padding: const EdgeInsets.symmetric(horizontal: 4),
                      backgroundColor: selected
                          ? tokens.brandBlue
                          : (isDark
                                ? const Color(0x18FFFFFF)
                                : const Color(0x12000000)),
                      hoverBackgroundColor: selected
                          ? tokens.brandBlue
                          : (isDark
                                ? const Color(0x28FFFFFF)
                                : const Color(0x1E000000)),
                      pressedBackgroundColor: tokens.brandBlue,
                      foregroundColor: selected
                          ? tokens.onBrand
                          : tokens.textPrimary,
                      onPressed: action,
                      child: Flexible(
                        child: Text(
                          label,
                          maxLines: 1,
                          overflow: TextOverflow.ellipsis,
                          style: TextStyle(
                            fontSize: 12,
                            fontWeight:
                                selected ? FontWeight.w500 : FontWeight.w400,
                            color: selected
                                ? tokens.onBrand
                                : tokens.textPrimary,
                          ),
                        ),
                      ),
                    ),
                  ),
              ],
            );
          },
        ),
      );
    }

    return LayoutBuilder(
      builder: (context, constraints) {
        final width = constraints.maxWidth;
        final height = constraints.maxHeight;
        if (width <= 2 * _menuMargin || height <= 2 * _menuMargin) {
          return const SizedBox.shrink();
        }
        final sideBySide =
            !mobile &&
            width >= _mainWidth + _submenuWidth(_Group.quality) + _menuGap + 2 * _menuMargin;
        final active = _group;
        final activeSub = sideBySide ? _subGroup : _subGroup;
        final mainWidth = math.min(
          mobile || !sideBySide ? _narrowWidth : _mainWidth,
          width - 2 * _menuMargin,
        );

        final panelRadius = macMenu
            ? const BorderRadius.all(Radius.circular(12))
            : farlinkPanelRadius;
        final panelColor = isDark
            ? const Color(0xE622252C)
            : (macMenu ? const Color(0xF0E8EDF4) : const Color(0xEAF2F3F5));

        Widget surface(List<Widget> children, {Key? scrollKey, Key? panelKey}) {
          final content = Listener(
            behavior: HitTestBehavior.opaque,
            child: SingleChildScrollView(
              key: scrollKey,
              primary: false,
              padding: const EdgeInsets.all(_panelPadding),
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.stretch,
                mainAxisSize: MainAxisSize.min,
                children: children,
              ),
            ),
          );
          if (windowsMenu) {
            // Keep the actual panel in the session's layout (including its
            // HDR exclusion rectangle) rather than pushing an overlay route.
            return WindowsFluent(
              child: fluent.FlyoutContent(
                key: panelKey,
                padding: EdgeInsets.zero,
                constraints: const BoxConstraints(),
                shape: RoundedRectangleBorder(
                  borderRadius: panelRadius,
                  side: BorderSide(color: tokens.border),
                ),
                child: content,
              ),
            );
          }
          if (macMenu) {
            return MacGlassSurface(
              key: panelKey,
              radius: 12,
              color: panelColor,
              opacity: 1,
              child: ClipRRect(borderRadius: panelRadius, child: content),
            );
          }
          return ClipRRect(
            key: panelKey,
            borderRadius: panelRadius,
            child: BackdropFilter(
              filter: ImageFilter.blur(sigmaX: 22, sigmaY: 22),
              child: DecoratedBox(
                decoration: BoxDecoration(
                  color: panelColor,
                  borderRadius: panelRadius,
                  border: Border.all(
                    color: isDark
                        ? const Color(0x2EFFFFFF)
                        : const Color(0xAAFFFFFF),
                  ),
                  boxShadow: const [
                    BoxShadow(
                      color: Color(0x33000000),
                      blurRadius: 24,
                      offset: Offset(0, 10),
                    ),
                  ],
                ),
                child: content,
              ),
            ),
          );
        }

        Widget render(_MenuItem item) {
          switch (item) {
            case _Separator():
              return renderDivider();
            case _Heading():
              return renderSection(item.label);
            case _Choices():
              return renderChoices(item.options, item.minWidth);
            case _Range():
              return _MenuSlider(
                key: ValueKey((session.remoteId, media.binding, item.label, item.key)),
                item: item, windows: windowsMenu,
              );
            case _FlutterOnly():
              return item.child;
            case _Command():
              final group = item.group;
              final detail = item.detail;
              return Builder(builder: (rowContext) {
                final open = group != null
                    ? () => _openGroup(group, rowContext)
                    : detail != null
                    ? () => _openSubGroup(detail, rowContext)
                    : null;
                return _MenuActionRow(
                  label: item.label,
                  action: open ?? item.action,
                  mobile: mobile,
                  icon: item.icon,
                  checked: item.checked,
                  inlineTag: item.inlineTag,
                  shortcut: item.shortcut,
                  subtitle: item.subtitle,
                  danger: item.danger,
                  submenu: open != null,
                  selected: (group != null && group == _group) ||
                      (detail != null && detail == _subGroup),
                  onHover: open != null && sideBySide ? open : item.onHover,
                );
              });
          }
        }

        Widget backRow(VoidCallback back) => _MenuActionRow(
          mobile: mobile,
          label: '返回',
          action: back,
          icon: LucideIcons.chevronLeft,
          onKeyboardActivate: mobile
              ? null
              : () {
                  back();
                  // The new page replaces the subtree and this focused row.
                  _menuFocus.requestFocus();
                },
        );

        return Focus(
          focusNode: _menuFocus,
          onKeyEvent: (_, event) {
            if (event is KeyDownEvent &&
                event.logicalKey == LogicalKeyboardKey.escape) {
              widget.onClose();
              return KeyEventResult.handled;
            }
            return KeyEventResult.ignored;
          },
          child: Stack(
            children: [
              if (widget.dragBarHeight > 0)
                Positioned(
                  top: 0, left: 0, right: 0, height: widget.dragBarHeight,
                  // Observe the press without claiming its gesture. The same
                  // pointer sequence must reach the native title-bar drag.
                  child: Listener(
                    behavior: HitTestBehavior.translucent,
                    onPointerDown: (event) {
                      if (!widget.anchor.contains(event.localPosition)) widget.onClose();
                    },
                  ),
                ),
              Positioned.fill(
                top: widget.dragBarHeight,
                child: GestureDetector(
                  behavior: HitTestBehavior.opaque,
                  onTap: widget.onClose,
                  excludeFromSemantics: true,
                ),
              ),
              CustomMultiChildLayout(
                key: _layoutKey,
                delegate: _ControlMenuLayout(
                  widget.anchor,
                  widget.fromBall,
                  mainWidth,
                  active == null ? 0 : _submenuWidth(active),
                  activeSub == null ? 0 : _subSubmenuWidth(activeSub),
                  _groupRowTop,
                  _subGroupRowTop,
                ),
                children: [
                  LayoutId(
                    id: _MenuPanel.main,
                    child: surface(
                      [
                        if (active != null &&
                            activeSub != null &&
                            !sideBySide) ...[
                          backRow(_dismissSubGroup),
                          renderDivider(),
                          ...subItems(activeSub, false).map(render),
                        ] else if (active != null && !sideBySide) ...[
                          backRow(_dismissGroup),
                          renderDivider(),
                          ...items(active, false).map(render),
                        ] else ...[
                          ...mainEntries(sideBySide).map(render),
                        ],
                      ],
                      panelKey: widget.hdrPanels?.main,
                      scrollKey: ValueKey(
                        !sideBySide ? (active, activeSub) : null,
                      ),
                    ),
                  ),
                  if (active != null && sideBySide)
                    LayoutId(
                      id: _MenuPanel.submenu,
                      child: KeyedSubtree(
                        key: ValueKey(active),
                        child: surface(items(active, true).map(render).toList(), panelKey: widget.hdrPanels?.submenu),
                      ),
                    ),
                  if (active != null && activeSub != null && sideBySide)
                    LayoutId(
                      id: _MenuPanel.subSubmenu,
                      child: KeyedSubtree(
                        key: ValueKey(activeSub),
                        child: surface(subItems(activeSub, true).map(render).toList(), panelKey: widget.hdrPanels?.detail),
                      ),
                    ),
                ],
              ),
            ],
          ),
        );
      },
    );
  }
}


// The native presenter consumes these entries directly. Never infer a command
// from its translated title, icon, or a descendant of the Flutter layout.
sealed class _MenuItem {
  const _MenuItem();
}

final class _Separator extends _MenuItem {
  const _Separator();
}

final class _Heading extends _MenuItem {
  const _Heading(this.label);
  final String label;
}

final class _FlutterOnly extends _MenuItem {
  const _FlutterOnly(this.child);
  final Widget child;
}

final class _Command extends _MenuItem {
  const _Command(this.label, this.action, {
    this.group, this.detail, this.icon, this.macSymbol, this.checked, this.inlineTag,
    this.shortcut, this.subtitle, this.danger = false, this.onHover,
  });
  final String label;
  final VoidCallback? action;
  final _Group? group;
  final _SubGroup? detail;
  final IconData? icon;
  final String? macSymbol;
  final bool? checked;
  final String? inlineTag;
  final String? shortcut;
  final String? subtitle;
  final bool danger;
  final VoidCallback? onHover;
}

final class _Range extends _MenuItem {
  const _Range(this.label, this.value, this.min, this.max, this.change, this.unit,
      {this.key, this.commitOnRelease = false});
  final bool commitOnRelease;
  final String label;
  final double value;
  final double min;
  final double max;
  final ValueChanged<double> change;
  final String unit;
  final Key? key;
}

class _MenuSlider extends StatefulWidget {
  const _MenuSlider({super.key, required this.item, required this.windows});
  final _Range item;
  final bool windows;

  @override
  State<_MenuSlider> createState() => _MenuSliderState();
}

class _MenuSliderState extends State<_MenuSlider> {
  // Sending every intermediate bitrate/fps synchronously writes preferences
  // and reconfigures the remote encoder. Keep the drag local until release.
  double? _draft;
  int? _pointer;

  void _preview(double v) {
    if (_pointer == null) {
      widget.item.change(v);
    } else {
      setState(() => _draft = v);
    }
  }

  void _finish(int pointer, {bool cancelled = false}) {
    if (_pointer != pointer) return;
    _pointer = null;
    final value = _draft;
    if (value == null) return;
    setState(() => _draft = null);
    if (!cancelled) widget.item.change(value);
  }

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final item = widget.item;
    final value = _draft ?? item.value;
    final label = item.label;
    final unit = item.unit;
    final min = item.min;
    final max = item.max;
    final slider = widget.windows
        ? fluent.Slider(value: value.clamp(min, max), min: min, max: max, onChanged: _preview)
        : ShadSlider(initialValue: value.clamp(min, max), min: min, max: max, onChanged: _preview);
    return Padding(
      padding: const EdgeInsets.fromLTRB(12, 6, 12, 8),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Row(
            children: [
              Text(
                label,
                style: TextStyle(
                  fontSize: 12.5,
                  fontWeight: FontWeight.w500,
                  color: tokens.textPrimary,
                ),
              ),
              const Spacer(),
              Text(
                '${value.round()}$unit',
                style: TextStyle(
                  fontSize: 12,
                  color: tokens.textSecondary,
                  fontFeatures: const [FontFeature.tabularFigures()],
                ),
              ),
            ],
          ),
          const SizedBox(height: 6),
          // ShadSlider reports a track tap before onChangeStart, so cover the
          // whole pointer gesture. Keyboard changes bypass this listener.
          if (item.commitOnRelease)
            Listener(
              onPointerDown: (event) => _pointer ??= event.pointer,
              onPointerUp: (event) => _finish(event.pointer),
              onPointerCancel: (event) => _finish(event.pointer, cancelled: true),
              child: slider,
            )
          else
            slider,
        ],
      ),
    );
  }
}

final class _Choices extends _MenuItem {
  const _Choices(this.options, this.minWidth);
  final List<(String, bool, VoidCallback)> options;
  final double minWidth;
}

// Retain the platform-neutral IconData for other platforms and unmapped items.
final _macMenuIcons = <IconData, HomeGlyph>{
  LucideIcons.appWindow: HomeGlyph.menuWindow,
  LucideIcons.volume2: HomeGlyph.menuSound,
  LucideIcons.mouse: HomeGlyph.menuMouse,
  LucideIcons.usb: HomeGlyph.menuDevice,
  LucideIcons.box: HomeGlyph.menuTool,
  LucideIcons.layoutGrid: HomeGlyph.menuMore,
  LucideIcons.maximize2: HomeGlyph.menuFullScreen,
  LucideIcons.logOut: HomeGlyph.menuExit,
  LucideIcons.repeat: HomeGlyph.menuSwitch,
  LucideIcons.squarePlus: HomeGlyph.menuVirtual,
  LucideIcons.sparkles: HomeGlyph.menuSuper,
  LucideIcons.minus: HomeGlyph.menuRemove,
  LucideIcons.blend: HomeGlyph.smallWindowOpacity,
  LucideIcons.folderSync: HomeGlyph.menuFiles,
  LucideIcons.monitor: HomeGlyph.display,
  LucideIcons.image: HomeGlyph.preview,
  LucideIcons.route: HomeGlyph.network,
  LucideIcons.shield: HomeGlyph.security,
  LucideIcons.eye: HomeGlyph.viewMode,
  LucideIcons.minimize2: HomeGlyph.menuFullScreen,
  LucideIcons.eyeOff: HomeGlyph.privacy,
  LucideIcons.lock: HomeGlyph.lock,
  LucideIcons.rotateCw: HomeGlyph.reboot,
  LucideIcons.power: HomeGlyph.shutdown,
  LucideIcons.arrowLeftRight: HomeGlyph.menuSwitch,
  LucideIcons.keyboard: HomeGlyph.shortcuts,
  LucideIcons.mic: HomeGlyph.mic,
  LucideIcons.cable: HomeGlyph.portMapping,
  LucideIcons.copy: HomeGlyph.copy,
  LucideIcons.clipboardList: HomeGlyph.clipboard,
  LucideIcons.pictureInPicture2: HomeGlyph.smallWindow,
  LucideIcons.scan: HomeGlyph.display,
};

class _MenuActionRow extends StatefulWidget {
  const _MenuActionRow({
    required this.label,
    required this.action,
    required this.mobile,
    this.icon,
    this.checked,
    this.inlineTag,
    this.shortcut,
    this.subtitle,
    this.danger = false,
    this.submenu = false,
    this.selected = false,
    this.onHover,
    this.onKeyboardActivate,
  });

  final String label;
  final VoidCallback? action;
  final bool mobile;
  final IconData? icon;
  final bool? checked;
  final String? inlineTag;
  final String? shortcut;
  final String? subtitle;
  final bool danger;
  final bool submenu;
  final bool selected;
  final VoidCallback? onHover;
  final VoidCallback? onKeyboardActivate;

  @override
  State<_MenuActionRow> createState() => _MenuActionRowState();
}

class _MenuActionRowState extends State<_MenuActionRow> {
  bool _hovered = false;
  bool _focusHighlighted = false;

  Widget _windowsRow(FarlinkTokens tokens) {
    final enabled = widget.action != null;
    final color = !enabled ? tokens.textMuted
        : widget.danger ? tokens.danger : tokens.textPrimary;
    final secondary = enabled ? tokens.textSecondary : tokens.textMuted;
    final glyph = widget.checked == true ? fluent.WindowsIcons.check_mark : widget.icon;
    return MouseRegion(
      onEnter: (_) => widget.onHover?.call(),
      child: Semantics(
        checked: widget.checked,
        child: fluent.FlyoutListTile(
          margin: EdgeInsets.zero,
          selected: widget.selected,
          showSelectedIndicator: false,
          onPressed: widget.action,
          icon: SizedBox.square(
            dimension: 16,
            child: glyph != null ? Icon(glyph, size: 15, color: color) : null,
          ),
          text: ConstrainedBox(
            constraints: const BoxConstraints(minHeight: 24),
            child: Column(
              mainAxisAlignment: MainAxisAlignment.center,
              crossAxisAlignment: CrossAxisAlignment.start,
              mainAxisSize: MainAxisSize.min,
              children: [
                Row(children: [
                  Flexible(child: Text(widget.label, maxLines: 1, overflow: TextOverflow.ellipsis,
                      style: TextStyle(fontSize: 13, color: color))),
                  if (widget.inlineTag != null) ...[
                    const SizedBox(width: 5),
                    Text(widget.inlineTag!, style: TextStyle(fontSize: 11.5, color: secondary)),
                  ],
                ]),
                if (widget.subtitle?.isNotEmpty == true)
                  Text(widget.subtitle!, style: TextStyle(fontSize: 11.5, height: 1.4, color: secondary)),
              ],
            ),
          ),
          trailing: Row(mainAxisSize: MainAxisSize.min, children: [
            if (widget.shortcut != null)
              Text(widget.shortcut!, style: TextStyle(fontSize: 11, color: secondary, height: 1.25)),
            if (widget.submenu)
              Icon(fluent.WindowsIcons.chevron_right, size: 10, color: secondary),
          ]),
        ),
      ),
    );
  }

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    final enabled = widget.action != null;
    if (!widget.mobile && defaultTargetPlatform == TargetPlatform.windows) {
      return _windowsRow(tokens);
    }

    final hoverBase = isDark ? const Color(0x18FFFFFF) : const Color(0x12000000);
    final Color bgColor;
    if (widget.selected) {
      bgColor = tokens.brandBlue;
    } else if (_hovered && enabled) {
      bgColor = hoverBase;
    } else {
      bgColor = hoverBase.withValues(alpha: 0);
    }

    final Color fgColor;
    if (widget.selected) {
      fgColor = tokens.onBrand;
    } else if (!enabled) {
      fgColor = tokens.textMuted;
    } else if (widget.danger) {
      fgColor = tokens.danger;
    } else {
      fgColor = tokens.textPrimary;
    }

    final Color mutedFg = widget.selected
        ? tokens.onBrand.withValues(alpha: 0.85)
        : tokens.textMuted;

    final hasSubtitle = widget.subtitle != null && widget.subtitle!.isNotEmpty;
    final macMenu = _useMacMenuStyle(widget.mobile);
    final glyph = macMenu ? _macMenuIcons[widget.icon] : null;
    final rowRadius = macMenu
        ? const BorderRadius.all(Radius.circular(6))
        : farlinkCompactButtonRadius;
    final singleLineHeight = macMenu ? 24.0 : 28.0;
    final verticalPadding = hasSubtitle ? 6.0 : (macMenu ? 3.0 : 4.0);

    final pointerRow = MouseRegion(
      cursor: enabled ? SystemMouseCursors.click : SystemMouseCursors.basic,
      onEnter: (_) {
        if (!_hovered) setState(() => _hovered = true);
        widget.onHover?.call();
      },
      onExit: (_) {
        if (_hovered) setState(() => _hovered = false);
      },
      child: GestureDetector(
        behavior: HitTestBehavior.opaque,
        onTap: widget.action,
        child: Container(
          constraints: BoxConstraints(
            minHeight: widget.mobile ? 46 : (hasSubtitle ? 44 : singleLineHeight),
          ),
          padding: macMenu
              ? EdgeInsets.fromLTRB(6, verticalPadding, 10, verticalPadding)
              : EdgeInsets.symmetric(horizontal: 8, vertical: verticalPadding),
          decoration: BoxDecoration(
            color: bgColor,
            borderRadius: rowRadius,
          ),
          foregroundDecoration: _focusHighlighted
              ? BoxDecoration(
                  border: Border.all(color: tokens.brandBlue),
                  borderRadius: rowRadius,
                )
              : null,
          child: Row(
            crossAxisAlignment: hasSubtitle
                ? CrossAxisAlignment.start
                : CrossAxisAlignment.center,
            children: [
              Padding(
                padding: EdgeInsets.only(top: hasSubtitle ? 2 : 0),
                child: SizedBox(
                  width: macMenu ? 16 : 18,
                  child: widget.checked == true
                      ? Icon(LucideIcons.check, size: 14, color: fgColor)
                      : glyph != null
                      ? HomeIcon(glyph, size: 16, color: fgColor)
                      : widget.icon != null
                      ? Icon(widget.icon, size: 14.5, color: fgColor)
                      : null,
                ),
              ),
              const SizedBox(width: 6),
              Expanded(
                child: Column(
                  mainAxisSize: MainAxisSize.min,
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    Row(
                      children: [
                        Flexible(
                          child: Text(
                            widget.label,
                            maxLines: 1,
                            overflow: TextOverflow.ellipsis,
                            style: TextStyle(
                              fontSize: 13,
                              height: macMenu ? 1.25 : null,
                              fontWeight: widget.selected
                                  ? FontWeight.w500
                                  : FontWeight.w400,
                              color: fgColor,
                            ),
                          ),
                        ),
                        if (widget.inlineTag != null) ...[
                          const SizedBox(width: 6),
                          Text(
                            widget.inlineTag!,
                            style: TextStyle(
                              fontSize: 12,
                              color: mutedFg,
                              fontFeatures: const [
                                FontFeature.tabularFigures(),
                              ],
                            ),
                          ),
                        ],
                      ],
                    ),
                    if (hasSubtitle) ...[
                      const SizedBox(height: 2),
                      Text(
                        widget.subtitle!,
                        style: TextStyle(
                          fontSize: 11,
                          height: 1.35,
                          color: mutedFg,
                        ),
                      ),
                    ],
                  ],
                ),
              ),
              if (widget.shortcut != null) ...[
                const SizedBox(width: 10),
                Text(
                  widget.shortcut!,
                  style: TextStyle(
                    fontSize: macMenu ? 12.5 : 11.5,
                    height: macMenu ? 1.25 : null,
                    color: mutedFg,
                  ),
                ),
              ],
              if (widget.submenu) ...[
                const SizedBox(width: 6),
                Icon(
                  LucideIcons.chevronRight,
                  size: 14,
                  color: macMenu || widget.selected ? fgColor : tokens.textMuted,
                ),
              ],
            ],
          ),
        ),
      ),
    );
    final onKeyboardActivate = widget.onKeyboardActivate;
    if (onKeyboardActivate == null) return pointerRow;
    return Semantics(
      button: true,
      child: CallbackShortcuts(
        bindings: {
          const SingleActivator(LogicalKeyboardKey.enter, includeRepeats: false):
              onKeyboardActivate,
          const SingleActivator(
            LogicalKeyboardKey.numpadEnter,
            includeRepeats: false,
          ): onKeyboardActivate,
          const SingleActivator(LogicalKeyboardKey.space, includeRepeats: false):
              onKeyboardActivate,
        },
        child: FocusableActionDetector(
          enabled: enabled,
          onShowFocusHighlight: (value) {
            if (_focusHighlighted != value) {
              setState(() => _focusHighlighted = value);
            }
          },
          child: pointerRow,
        ),
      ),
    );
  }
}

class _QualityTierBitratesDialog extends StatefulWidget {
  const _QualityTierBitratesDialog({required this.initial, required this.onSave});
  final List<BitrateTier> initial;
  final bool Function(List<BitrateTier>) onSave;

  @override
  State<_QualityTierBitratesDialog> createState() => _QualityTierBitratesDialogState();
}

class _BitrateTierDraft {
  _BitrateTierDraft(BitrateTier tier)
      : name = TextEditingController(text: tier.name),
        mbps = TextEditingController(text: '${tier.mbps}');

  final TextEditingController name;
  final TextEditingController mbps;

  void dispose() {
    name.dispose();
    mbps.dispose();
  }
}

class _QualityTierBitratesDialogState extends State<_QualityTierBitratesDialog> {
  late String _autoName = widget.initial.first.name;
  late final _tiers = widget.initial.skip(1).map(_BitrateTierDraft.new).toList();
  String? _error;

  void _resetDefaults() {
    setState(() {
      _error = null;
      _autoName = defaultBitrateTiers.first.name;
      for (final tier in _tiers) {
        tier.dispose();
      }
      _tiers
        ..clear()
        ..addAll(defaultBitrateTiers.skip(1).map(_BitrateTierDraft.new));
    });
  }

  void _submit() {
    final result = [BitrateTier(_autoName, 0)];
    for (final tier in _tiers) {
      final name = tier.name.text.trim();
      final mbps = int.tryParse(tier.mbps.text);
      if (name.isEmpty || mbps == null || mbps < 1 || mbps > 500) {
        setState(() => _error = '请填写档位名称与 1–500 Mbps 的整数码率。');
        return;
      }
      result.add(BitrateTier(name, mbps));
    }
    if (widget.onSave(result)) {
      Navigator.of(context).pop();
    } else {
      setState(() => _error = '码率档位未保存。');
    }
  }

  @override
  void dispose() {
    for (final tier in _tiers) {
      tier.dispose();
    }
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return ShadDialog(
      title: const Text('编辑档位码率（Mbps）'),
      actions: [
        ShadButton.ghost(onPressed: _resetDefaults, child: const Text('恢复默认')),
        ShadButton.outline(
          onPressed: () => Navigator.of(context).pop(),
          child: const Text('取消'),
        ),
        ShadButton(onPressed: _submit, child: const Text('保存')),
      ],
      child: SizedBox(
        width: 320,
        child: Column(
          mainAxisSize: MainAxisSize.min,
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            Text('$_autoName · 无上限', style: TextStyle(color: tokens.textMuted)),
            const SizedBox(height: 12),
            ConstrainedBox(
              constraints: const BoxConstraints(maxHeight: 300),
              child: ListView(
                shrinkWrap: true,
                children: [
                  for (final tier in _tiers)
                    Padding(
                      key: ObjectKey(tier),
                      padding: const EdgeInsets.only(bottom: 8),
                      child: Row(
                        children: [
                          Expanded(child: ShadInput(controller: tier.name)),
                          const SizedBox(width: 8),
                          SizedBox(
                            width: 80,
                            child: ShadInput(
                              controller: tier.mbps,
                              keyboardType: TextInputType.number,
                              inputFormatters: [FilteringTextInputFormatter.digitsOnly],
                              onSubmitted: (_) => _submit(),
                            ),
                          ),
                          ShadButton.ghost(
                            size: ShadButtonSize.sm,
                            onPressed: () => setState(() {
                              _tiers.remove(tier);
                              tier.dispose();
                            }),
                            child: const Icon(LucideIcons.x, semanticLabel: '删除档位'),
                          ),
                        ],
                      ),
                    ),
                ],
              ),
            ),
            Align(
              alignment: Alignment.centerLeft,
              child: ShadButton.outline(
                size: ShadButtonSize.sm,
                onPressed: _tiers.length >= 11
                    ? null
                    : () => setState(() => _tiers.add(_BitrateTierDraft(const BitrateTier('', 30)))),
                child: const Text('添加档位'),
              ),
            ),
            if (_error case final error?)
              Padding(
                padding: const EdgeInsets.only(top: 4),
                child: Text(error, style: TextStyle(fontSize: 12, color: tokens.danger)),
              ),
          ],
        ),
      ),
    );
  }
}

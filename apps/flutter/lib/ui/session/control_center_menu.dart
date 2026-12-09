import 'dart:math' as math;
import 'dart:ui';

import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/session_safety_capabilities.dart';
import '../../core/farlink_ffi.dart';
import '../../theme/farlink_theme.dart';
import '../dialogs/file_transfer_dialog.dart';
import '../dialogs/session_tools_dialog.dart';

enum _Group {
  display,
  quality,
  window,
  audio,
  security,
  peripherals,
  tools,
  more,
}

enum _SubGroup {
  customBitrate,
  opacity,
  privacyMode,
  mouseMode,
}

enum _MenuPanel { main, submenu, subSubmenu }

const _menuMargin = 8.0;
const _menuGap = 4.0;
const _panelPadding = 6.0;
const _mainWidth = 236.0;
const _narrowWidth = 276.0;

String? windowedSmallWindowShortcut(TargetPlatform platform, bool fullscreen) {
  if (fullscreen) return null;
  return switch (platform) {
    TargetPlatform.macOS => '⌃⌥U',
    TargetPlatform.windows => 'Ctrl+Alt+U',
    _ => null,
  };
}

String? fullscreenToolbarShortcut(TargetPlatform platform, bool fullscreen) {
  if (!fullscreen) return null;
  return switch (platform) {
    TargetPlatform.macOS => '⌃\\',
    TargetPlatform.windows => 'Ctrl+\\',
    _ => null,
  };
}

double _submenuWidth(_Group group) => switch (group) {
  _Group.display => 256,
  _Group.quality => 248,
  _Group.window => 210,
  _Group.audio => 224,
  _Group.security => 316,
  _Group.peripherals => 292,
  _Group.tools => 236,
  _Group.more => 272,
};

double _subSubmenuWidth(_SubGroup subGroup) => switch (subGroup) {
  _SubGroup.customBitrate => 268,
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
    required this.swapCtrlCommand,
    required this.onToggleCtrlCommand,
    this.fromBall = false,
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
  final bool swapCtrlCommand;
  final VoidCallback onToggleCtrlCommand;
  final bool fromBall;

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

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (mounted) _menuFocus.requestFocus();
    });
  }

  @override
  void dispose() {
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
    final isMacHost = defaultTargetPlatform == TargetPlatform.macOS;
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
    final fullscreenLabel = state.fullscreen ? '退出全屏幕' : '进入全屏幕';
    final navigatorContext = Navigator.of(context).context;
    final container = ProviderScope.containerOf(context, listen: false);

    void openSessionTool(bool displayModes) {
      widget.onClose();
      showSessionToolsDialog(
        navigatorContext,
        remoteId: session.remoteId,
        displayModes: displayModes,
        selectedDisplay: displayModes ? session.selectedDisplay : null,
      );
    }

    Future<void> lockWindows() async {
      widget.onClose();
      final confirmed = await showShadDialog<bool>(
        context: navigatorContext,
        builder: (dialog) => ShadDialog.alert(
          title: const Text('锁定被控端？'),
          actions: [
            ShadButton.outline(
              onPressed: () => Navigator.of(dialog).pop(false),
              child: const Text('取消'),
            ),
            ShadButton(
              onPressed: () => Navigator.of(dialog).pop(true),
              child: const Text('锁定'),
            ),
          ],
        ),
      );
      if (confirmed != true || !navigatorContext.mounted) return;
      if (container.read(farlinkControllerProvider).activeSessionId !=
          session.remoteId) {
        return;
      }
      final result = FarlinkCoreFfi.activeInstance?.sessionTool(
        session.remoteId,
        {'op': 'lock_windows'},
      );
      ctrl.emitToast(
        result?['ok'] == true ? '已发送锁屏请求' : '无法锁定被控端',
        isError: result?['ok'] != true,
      );
    }

    void fullscreen() {
      widget.onClose();
      ctrl.setFullscreen(!state.fullscreen);
    }

    void display(int index) {
      widget.onClose();
      ctrl.selectSessionDisplay(index);
    }

    void copyStats() {
      Clipboard.setData(ClipboardData(text: ctrl.sessionNetworkSummary()));
      widget.onClose();
      ctrl.emitToast('已复制网络信息');
    }

    final displayLabel = session.width > 0 && session.height > 0
        ? '显示屏 ${session.selectedDisplay + 1} (${session.width}×${session.height})'
        : '显示屏 ${session.selectedDisplay + 1}';

    final groups = <_Group, (String, IconData)>{
      _Group.display: (displayLabel, LucideIcons.monitor),
      _Group.quality: ('画质', LucideIcons.image),
      _Group.window: ('窗口', LucideIcons.appWindow),
      _Group.audio: ('声音', LucideIcons.volume2),
      _Group.security: ('安全', LucideIcons.shield),
      if (!mobile) _Group.peripherals: ('外设', LucideIcons.mouse),
      _Group.tools: ('工具', LucideIcons.box),
      _Group.more: ('更多', LucideIcons.layoutGrid),
    };

    Widget divider() => Container(
      height: 1,
      margin: const EdgeInsets.symmetric(vertical: 4, horizontal: 10),
      color: isDark ? const Color(0x22FFFFFF) : const Color(0x1C000000),
    );

    Widget section(String label) => Padding(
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

    Widget row(
      String label,
      VoidCallback? action, {
      IconData? icon,
      bool? checked,
      String? inlineTag,
      String? shortcut,
      String? subtitle,
      bool danger = false,
      bool submenu = false,
      bool selected = false,
      VoidCallback? onHover,
      VoidCallback? onKeyboardActivate,
    }) {
      return _MenuActionRow(
        label: label,
        action: action,
        icon: icon,
        checked: checked,
        inlineTag: inlineTag,
        shortcut: shortcut,
        subtitle: subtitle,
        danger: danger,
        submenu: submenu,
        selected: selected,
        mobile: mobile,
        onHover: onHover,
        onKeyboardActivate: onKeyboardActivate,
      );
    }

    Widget choices(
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
                  Semantics(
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

    Widget slider(
      String label,
      double value,
      double min,
      double max,
      ValueChanged<double> change,
      String unit,
    ) => Padding(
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
          ShadSlider(
            initialValue: value.clamp(min, max),
            min: min,
            max: max,
            onChanged: change,
          ),
        ],
      ),
    );

    List<Widget> subItems(_SubGroup subGroup, bool sideBySide) =>
        switch (subGroup) {
          _SubGroup.customBitrate => [
            row(
              '启用自定义码率',
              () {
                if (session.customBitrateEnabled && session.bitrateCapBps > 0) {
                  ctrl.setSessionQuality(
                    qualityPreset: session.qualityPreset,
                    bitrateCapBps: 0,
                    customBitrate: false,
                  );
                } else {
                  final mbps = session.customBitrateMbps > 0
                      ? session.customBitrateMbps
                      : 30;
                  ctrl.setSessionQuality(
                    bitrateCapBps: mbps * 1000000,
                    customBitrate: true,
                  );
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
              (v) => ctrl.setSessionQuality(
                bitrateCapBps: v.round() * 1000000,
                customBitrate: true,
              ),
              ' Mbps',
            ),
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
              subtitle: '自适应软件使用场景，特定游戏下可关闭此功能。',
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

    List<Widget> items(_Group group, bool sideBySide) {
      Widget subGroupRow(
        String label,
        _SubGroup target, {
        IconData? icon,
        bool? checked,
        String? inlineTag,
      }) => Builder(
        builder: (rowCtx) => row(
          label,
          () => _openSubGroup(target, rowCtx),
          icon: icon,
          checked: checked,
          inlineTag: inlineTag,
          submenu: true,
          selected: _subGroup == target,
          onHover: sideBySide ? () => _openSubGroup(target, rowCtx) : null,
        ),
      );

      return switch (group) {
        _Group.display => [
          if (session.displayCount > 1) ...[
            section('多显示屏'),
            for (var index = 0; index < session.displayCount; index++)
              row(
                '显示屏 ${index + 1}',
                () => display(index),
                checked: session.selectedDisplay == index,
                onHover: sideBySide ? _dismissSubGroup : null,
              ),
            divider(),
          ],
          section(
            session.width > 0 && session.height > 0
                ? '当前画面：${session.width} × ${session.height}'
                : '当前画面尺寸未知',
          ),
          row(
            '系统分辨率管理…',
            interactive && coreLoaded ? () => openSessionTool(true) : null,
            inlineTag: interactive && coreLoaded ? null : '不可用',
            icon: LucideIcons.monitor,
            onHover: sideBySide ? _dismissSubGroup : null,
          ),
          divider(),
          row(
            '主机显示缩放',
            null,
            inlineTag: '未接入',
            onHover: sideBySide ? _dismissSubGroup : null,
          ),
          divider(),
          row(
            '切换使用超级屏',
            null,
            icon: LucideIcons.sparkles,
            inlineTag: '暂不支持',
            onHover: sideBySide ? _dismissSubGroup : null,
          ),
          row(
            '创建虚拟屏幕',
            null,
            icon: LucideIcons.squarePlus,
            inlineTag: '暂不支持',
            onHover: sideBySide ? _dismissSubGroup : null,
          ),
        ],
        _Group.quality => [
          row(
            '自动（高清）',
            () => ctrl.setSessionQuality(
              qualityPreset: 2,
              bitrateCapBps: 0,
              customBitrate: false,
            ),
            checked:
                !session.customBitrateEnabled && session.bitrateCapBps == 0,
            onHover: sideBySide ? _dismissSubGroup : null,
          ),
          for (final (index, label) in const [
            (0, '原画'),
            (1, '超清'),
            (2, '高清'),
            (3, '标清'),
            (4, '省流'),
          ])
            if (!mobile || index >= 2) ...[
              row(
                label,
                () {
                  final mbps =
                      state.qualityTierBitratesMbps[index] ??
                      kDefaultQualityTierBitratesMbps[index]!;
                  ctrl.setSessionQuality(
                    qualityPreset: index,
                    bitrateCapBps: mbps * 1000000,
                    customBitrate: false,
                  );
                },
                inlineTag:
                    '${state.qualityTierBitratesMbps[index] ?? kDefaultQualityTierBitratesMbps[index]}M',
                checked:
                    !session.customBitrateEnabled &&
                    session.bitrateCapBps > 0 &&
                    session.qualityPreset == index,
                onHover: sideBySide ? _dismissSubGroup : null,
              ),
            ],
          if (!mobile) ...[
            subGroupRow(
              '自定义',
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
            row(
              '编辑档位码率',
              () async {
                widget.onClose();
                final updated = await showShadDialog<Map<int, int>>(
                  context: navigatorContext,
                  builder: (_) => _QualityTierBitratesDialog(
                    initial: state.qualityTierBitratesMbps,
                  ),
                );
                if (updated != null &&
                    navigatorContext.mounted &&
                    container.read(farlinkControllerProvider).activeSessionId ==
                        session.remoteId) {
                  ctrl.setQualityTierBitrates(updated);
                }
              },
              icon: LucideIcons.pencil,
              onHover: sideBySide ? _dismissSubGroup : null,
            ),
          ],
          divider(),
          for (final fps
              in mobile ? const [30, 60] : const [144, 120, 90, 60, 30])
            row(
              '$fps 帧',
              () => ctrl.setSessionQuality(targetFps: fps),
              checked: session.targetFps == fps,
              onHover: sideBySide ? _dismissSubGroup : null,
            ),
          if (!mobile) ...[
            divider(),
            row(
              '真彩',
              () => ctrl.setSessionQuality(trueColor: true),
              inlineTag: '4:4:4',
              subtitle: '勾选状态仅表示连接配置，未验证实际输出。',
              checked: session.trueColor,
              onHover: sideBySide ? _dismissSubGroup : null,
            ),
            row(
              '常规色彩',
              () => ctrl.setSessionQuality(trueColor: false),
              checked: !session.trueColor,
              onHover: sideBySide ? _dismissSubGroup : null,
            ),
            divider(),
            row(
              'HDR',
              null,
              inlineTag: '未接入',
              onHover: sideBySide ? _dismissSubGroup : null,
            ),
            divider(),
            row(
              '使用安全中转连接',
              null,
              inlineTag: '不可切换',
              subtitle: '当前会话不能切换中转；实际连接方式见网络状态。',
              onHover: sideBySide ? _dismissSubGroup : null,
            ),
          ],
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
                widget.onClose();
                ctrl.setSmallWindowMode(!state.smallWindowMode);
              },
              icon: LucideIcons.pictureInPicture2,
              shortcut: windowedSmallWindowShortcut(
                defaultTargetPlatform,
                state.fullscreen,
              ),
              onHover: sideBySide ? _dismissSubGroup : null,
            ),
            subGroupRow(
              '不透明度',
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
            '自动解锁被控端',
            () {
              final next = !session.autoUnlockHost;
              ctrl.updateSessionUiStub(
                autoUnlockHost: next,
                twoFactorUnlock: next ? session.twoFactorUnlock : false,
              );
            },
            checked: session.autoUnlockHost,
            subtitle: '记住被控 Windows 开机密码，连接后自动登录系统。',
            onHover: sideBySide ? _dismissSubGroup : null,
          ),
          row(
            '双重验证',
            session.autoUnlockHost
                ? () => ctrl.updateSessionUiStub(
                    twoFactorUnlock: !session.twoFactorUnlock,
                  )
                : null,
            checked: session.twoFactorUnlock,
            subtitle: '可通过本机登录密码、触控 ID 或生物识别确认身份，解锁更安全。',
            onHover: sideBySide ? _dismissSubGroup : null,
          ),
          divider(),
          row(
            '远程结束后，被控端自动锁屏',
            () => ctrl.setAutoLockScreen(!session.autoLockScreen),
            checked: session.autoLockScreen,
            onHover: sideBySide ? _dismissSubGroup : null,
          ),
          row(
            '请求被控端静音',
            canRequestHostMute
                ? () => ctrl.setHostMute(!session.hostMute)
                : null,
            checked: hasHostMuteChannel && session.hostMute,
            subtitle: hasHostMuteChannel ? '实际静音状态未回传。' : '当前会话不支持此请求。',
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
          if (interactive && session.platform == 'windows') ...[
            divider(),
            row(
              '立即锁定被控端',
              lockWindows,
              icon: LucideIcons.lock,
              onHover: sideBySide ? _dismissSubGroup : null,
            ),
          ],
        ],
        _Group.peripherals => [
          section('键盘'),
          row(
            '使用 macOS 快捷键',
            widget.onToggleCtrlCommand,
            checked: widget.swapCtrlCommand,
            subtitle: '使用 Command+C/V/A/F/X/Z 快捷键',
            onHover: sideBySide ? _dismissSubGroup : null,
          ),
          row(
            '发送系统快捷键到被控端',
            null,
            inlineTag: '未接入',
            subtitle: '系统保留的组合键由本机处理，不能在此配置转发。',
            onHover: sideBySide ? _dismissSubGroup : null,
          ),
          divider(),
          row(
            '配置快捷键',
            null,
            icon: LucideIcons.keyboard,
            inlineTag: '未接入',
            subtitle: '暂不支持自定义会话快捷键。',
            onHover: sideBySide ? _dismissSubGroup : null,
          ),
          row(
            '配置 Windows 按键映射',
            null,
            icon: LucideIcons.arrowLeftRight,
            inlineTag: '未接入',
            subtitle: '暂不支持自定义 Windows 按键映射。',
            onHover: sideBySide ? _dismissSubGroup : null,
          ),
          divider(),
          section('鼠标'),
          subGroupRow('鼠标模式', _SubGroup.mouseMode, icon: LucideIcons.mouse),
          divider(),
          section('麦克风'),
          row(
            '开启麦克风',
            () {
              final next = !session.microphoneEnabled;
              ctrl.updateSessionUiStub(microphoneEnabled: next);
              ctrl.emitToast(next ? '已开启麦克风（UI 预览，后端待接入）' : '已关闭麦克风');
            },
            icon: LucideIcons.mic,
            checked: session.microphoneEnabled,
            onHover: sideBySide ? _dismissSubGroup : null,
          ),
        ],
        _Group.tools => [
          if (interactive) ...[
            row(
              '文件传输',
              () {
                widget.onClose();
                showFileTransferDialog(
                  navigatorContext,
                  controller: ctrl,
                  session: session,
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
            '启用观看模式',
            session.viewOnlyLocked
                ? null
                : () {
                    widget.onClose();
                    ctrl.setWatchOnly(!watch);
                  },
            checked: watch,
            shortcut: isMacHost ? '⌥⇧V' : 'Ctrl+Alt+V',
          ),
          row(
            '显示工具栏',
            state.fullscreen ? widget.onTogglePinnedToolbar : null,
            checked: widget.pinnedToolbar,
            shortcut: mobile
                ? null
                : fullscreenToolbarShortcut(
                    defaultTargetPlatform,
                    state.fullscreen,
                  ),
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
            ctrl.togglePersistStatsOverlay,
            checked: state.persistStatsOverlay,
          ),
          if (!mobile)
            row(
              '全屏状态隐藏悬浮球',
              widget.onToggleFullscreenBall,
              checked: widget.fullscreenBallHidden,
              shortcut: isMacHost ? '⌃⌥G' : 'Ctrl+Alt+G',
            ),
          divider(),
          row('复制全部网络信息', copyStats, icon: LucideIcons.copy),
          row(
            '复制会话诊断信息',
            () {
              Clipboard.setData(
                ClipboardData(
                  text: '${session.displayName}\n${ctrl.sessionNetworkSummary()}',
                ),
              );
              widget.onClose();
              ctrl.emitToast('已复制会话诊断信息');
            },
            icon: LucideIcons.clipboardList,
          ),
        ],
      };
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

        Widget surface(List<Widget> children, {Key? scrollKey}) => ClipRRect(
          borderRadius: BorderRadius.circular(12),
          child: BackdropFilter(
            filter: ImageFilter.blur(sigmaX: 22, sigmaY: 22),
            child: DecoratedBox(
              decoration: BoxDecoration(
                color: isDark
                    ? const Color(0xE622252C)
                    : const Color(0xEAF2F3F5),
                borderRadius: BorderRadius.circular(12),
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
              child: Listener(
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
              ),
            ),
          ),
        );

        Widget groupRow(_Group group) {
          final (label, icon) = groups[group]!;
          return Builder(
            builder: (rowCtx) => row(
              label,
              () => _openGroup(group, rowCtx),
              icon: icon,
              submenu: true,
              selected: _group == group,
              onHover: sideBySide ? () => _openGroup(group, rowCtx) : null,
            ),
          );
        }

        Widget backRow(VoidCallback back) => row(
          '返回',
          back,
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
              Positioned.fill(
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
                          divider(),
                          ...subItems(activeSub, false),
                        ] else if (active != null && !sideBySide) ...[
                          backRow(_dismissGroup),
                          divider(),
                          ...items(active, false),
                        ] else ...[
                          groupRow(_Group.display),
                          row(
                            '切换下一个屏幕',
                            session.displayCount > 1
                                ? () => display(
                                    (session.selectedDisplay + 1) %
                                        session.displayCount,
                                  )
                                : null,
                            icon: LucideIcons.repeat,
                            shortcut: isMacHost ? '⌥⌘N' : 'Ctrl+Alt+N',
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
                              shortcut: isMacHost ? '⌃⌘F' : 'Ctrl+Alt+Enter',
                              onHover: sideBySide ? _dismissGroup : null,
                            ),
                          ],
                          divider(),
                          row(
                            '退出远控',
                            () {
                              widget.onClose();
                              ctrl.disconnectActiveSession();
                            },
                            icon: LucideIcons.logOut,
                            danger: true,
                            onHover: sideBySide ? _dismissGroup : null,
                          ),
                        ],
                      ],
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
                        child: surface(items(active, true)),
                      ),
                    ),
                  if (active != null && activeSub != null && sideBySide)
                    LayoutId(
                      id: _MenuPanel.subSubmenu,
                      child: KeyedSubtree(
                        key: ValueKey(activeSub),
                        child: surface(subItems(activeSub, true)),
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

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    final enabled = widget.action != null;

    final Color bgColor;
    if (widget.selected) {
      bgColor = tokens.brandBlue;
    } else if (_hovered && enabled) {
      bgColor = isDark ? const Color(0x18FFFFFF) : const Color(0x12000000);
    } else {
      bgColor = const Color(0x00000000);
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
            minHeight: widget.mobile ? 46 : (hasSubtitle ? 44 : 28),
          ),
          padding: EdgeInsets.symmetric(
            horizontal: 8,
            vertical: hasSubtitle ? 6 : 4,
          ),
          decoration: BoxDecoration(
            color: bgColor,
            borderRadius: BorderRadius.circular(6),
          ),
          foregroundDecoration: _focusHighlighted
              ? BoxDecoration(
                  border: Border.all(color: tokens.brandBlue),
                  borderRadius: BorderRadius.circular(6),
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
                  width: 18,
                  child: widget.checked == true
                      ? Icon(LucideIcons.check, size: 14, color: fgColor)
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
                    fontSize: 11.5,
                    color: mutedFg,
                  ),
                ),
              ],
              if (widget.submenu) ...[
                const SizedBox(width: 6),
                Icon(
                  LucideIcons.chevronRight,
                  size: 14,
                  color: widget.selected ? tokens.onBrand : tokens.textMuted,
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
  const _QualityTierBitratesDialog({required this.initial});
  final Map<int, int> initial;

  @override
  State<_QualityTierBitratesDialog> createState() =>
      _QualityTierBitratesDialogState();
}

class _QualityTierBitratesDialogState
    extends State<_QualityTierBitratesDialog> {
  static const _tiers = [
    (0, '原画'),
    (1, '超清'),
    (2, '高清'),
    (3, '标清'),
    (4, '省流'),
  ];

  late final Map<int, TextEditingController> _controllers = {
    for (final (id, _) in _tiers)
      id: TextEditingController(
        text: '${widget.initial[id] ?? kDefaultQualityTierBitratesMbps[id]}',
      ),
  };
  bool _invalid = false;

  void _resetDefaults() {
    setState(() {
      _invalid = false;
      for (final (id, _) in _tiers) {
        _controllers[id]!.text = '${kDefaultQualityTierBitratesMbps[id]}';
      }
    });
  }

  void _submit() {
    final result = <int, int>{};
    for (final (id, _) in _tiers) {
      final value = int.tryParse(_controllers[id]!.text.trim());
      if (value == null || value < 1 || value > 500) {
        setState(() => _invalid = true);
        return;
      }
      result[id] = value;
    }
    Navigator.of(context).pop(result);
  }

  @override
  void dispose() {
    for (final c in _controllers.values) {
      c.dispose();
    }
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return ShadDialog(
      title: const Text('编辑画质档位码率（Mbps）'),
      actions: [
        ShadButton.ghost(
          onPressed: _resetDefaults,
          child: const Text('恢复默认'),
        ),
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
            Text(
              '为画质子菜单中的各档位设置参考码率上限（1–500 Mbps）。',
              style: TextStyle(fontSize: 12, color: tokens.textMuted),
            ),
            const SizedBox(height: 12),
            for (final (id, label) in _tiers)
              Padding(
                padding: const EdgeInsets.only(bottom: 8),
                child: Row(
                  children: [
                    SizedBox(
                      width: 64,
                      child: Text(
                        label,
                        style: TextStyle(
                          fontSize: 13,
                          fontWeight: FontWeight.w500,
                          color: tokens.textPrimary,
                        ),
                      ),
                    ),
                    Expanded(
                      child: ShadInput(
                        controller: _controllers[id],
                        keyboardType: TextInputType.number,
                        inputFormatters: [
                          FilteringTextInputFormatter.digitsOnly,
                        ],
                        onSubmitted: (_) => _submit(),
                      ),
                    ),
                    const SizedBox(width: 8),
                    Text(
                      'Mbps',
                      style: TextStyle(fontSize: 12, color: tokens.textMuted),
                    ),
                  ],
                ),
              ),
            if (_invalid)
              Padding(
                padding: const EdgeInsets.only(top: 4),
                child: Text(
                  '每个档位请输入 1–500 的整数',
                  style: TextStyle(fontSize: 12, color: tokens.danger),
                ),
              ),
          ],
        ),
      ),
    );
  }
}

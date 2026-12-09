import 'dart:math' as math;

import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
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

enum _MenuPanel { main, submenu }

const _menuMargin = 8.0;
const _menuGap = 4.0;
const _mainWidth = 198.0;
const _qualityWidth = 248.0;

double _submenuWidth(_Group group) => switch (group) {
  _Group.display || _Group.peripherals => 164,
  _Group.window => 176,
  _Group.audio || _Group.security || _Group.tools || _Group.more => 190,
  _Group.quality => _qualityWidth,
};

class _ControlMenuLayout extends MultiChildLayoutDelegate {
  _ControlMenuLayout(this.anchor, this.fromBall, this.mainWidth, this.subWidth);

  final Rect anchor;
  final bool fromBall;
  final double mainWidth;
  final double subWidth;

  @override
  void performLayout(Size size) {
    const margin = _menuMargin;
    const gap = _menuGap;
    final maxHeight = size.height - 2 * margin;
    final main = layoutChild(
      _MenuPanel.main,
      BoxConstraints.tightFor(width: mainWidth).copyWith(maxHeight: maxHeight),
    );
    final fromLeft = fromBall && anchor.center.dx < size.width / 2;
    final preferredLeft = fromLeft
        ? anchor.right + margin
        : fromBall
        ? anchor.left - main.width - margin
        : anchor.right - main.width;
    var left = preferredLeft.clamp(margin, size.width - main.width - margin);
    final preferredTop = fromBall ? anchor.top : anchor.bottom + gap;
    final top = preferredTop.clamp(margin, size.height - main.height - margin);

    if (hasChild(_MenuPanel.submenu)) {
      final sub = layoutChild(
        _MenuPanel.submenu,
        BoxConstraints.tightFor(width: subWidth).copyWith(maxHeight: maxHeight),
      );
      final placeRight =
          left + main.width + gap + sub.width + margin <= size.width ||
          left - gap - sub.width < margin &&
              left < (size.width - main.width) / 2;
      left = placeRight
          ? math.min(left, size.width - main.width - sub.width - gap - margin)
          : math.max(left, margin + sub.width + gap);
      positionChild(
        _MenuPanel.submenu,
        Offset(
          placeRight ? left + main.width + gap : left - sub.width - gap,
          math.min(top, size.height - sub.height - margin),
        ),
      );
    }
    positionChild(_MenuPanel.main, Offset(left, top));
  }

  @override
  bool shouldRelayout(_ControlMenuLayout oldDelegate) =>
      anchor != oldDelegate.anchor ||
      fromBall != oldDelegate.fromBall ||
      mainWidth != oldDelegate.mainWidth ||
      subWidth != oldDelegate.subWidth;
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
  final _menuFocus = FocusNode();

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

  @override
  Widget build(BuildContext context) {
    final state = ref.watch(farlinkControllerProvider);
    final session = state.activeSession;
    if (session == null) return const SizedBox.shrink();
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final tokens = FarlinkTokens.of(context);
    final mobile = state.mobileViewer;
    final fullscreenLabel = state.fullscreen ? '退出全屏' : '全屏';
    final watch = session.watchOnly;
    final interactive =
        !mobile && session.isConnected && !watch && !session.viewOnlyLocked;
    final crossPlatformKeys =
        interactive &&
        (defaultTargetPlatform == TargetPlatform.macOS &&
                session.platform == 'windows' ||
            defaultTargetPlatform == TargetPlatform.windows &&
                session.platform == 'macos');
    final navigatorContext = Navigator.of(context).context;
    final container = ProviderScope.containerOf(context, listen: false);

    void openSessionTool(bool displayModes) {
      widget.onClose();
      showSessionToolsDialog(
        navigatorContext,
        remoteId: session.remoteId,
        displayModes: displayModes,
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

    final groups = {
      _Group.display: (
        '显示屏 ${session.selectedDisplay + 1}',
        LucideIcons.monitor,
      ),
      _Group.quality: ('画质', LucideIcons.image),
      _Group.window: ('窗口', LucideIcons.appWindow),
      _Group.audio: ('声音', LucideIcons.volume2),
      _Group.security: ('安全', LucideIcons.shield),
      if (!mobile) _Group.peripherals: ('外设', LucideIcons.mouse),
      _Group.tools: ('工具', LucideIcons.wrench),
      _Group.more: ('更多', LucideIcons.ellipsis),
    };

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
    }

    Widget row(
      String label,
      VoidCallback? action, {
      IconData? icon,
      bool? checked,
      bool danger = false,
      bool submenu = false,
      bool selected = false,
      VoidCallback? onHover,
    }) {
      return MouseRegion(
        onEnter: onHover == null ? null : (_) => onHover(),
        child: ShadButton.ghost(
          height: mobile ? 48 : 28,
          expands: true,
          enabled: action != null,
          padding: const EdgeInsets.symmetric(horizontal: 10),
          backgroundColor: selected ? tokens.sidebarHoverBg : null,
          onPressed: action,
          child: Row(
            children: [
              SizedBox(
                width: 20,
                child: Icon(
                  checked == true ? LucideIcons.check : icon,
                  size: 14,
                  color: action == null
                      ? tokens.textMuted
                      : danger
                      ? tokens.danger
                      : tokens.textPrimary,
                ),
              ),
              const SizedBox(width: 6),
              Expanded(
                child: Text(
                  label,
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(
                    fontSize: 13,
                    color: action == null
                        ? tokens.textMuted
                        : danger
                        ? tokens.danger
                        : tokens.textPrimary,
                  ),
                ),
              ),
              if (submenu)
                Icon(
                  LucideIcons.chevronRight,
                  size: 14,
                  color: tokens.textMuted,
                ),
            ],
          ),
        ),
      );
    }

    Widget divider() => Container(
      height: 1,
      margin: const EdgeInsets.symmetric(vertical: 4, horizontal: 8),
      color: tokens.separator,
    );
    Widget section(String label) => Padding(
      padding: const EdgeInsets.fromLTRB(10, 6, 10, 4),
      child: Text(
        label,
        style: TextStyle(fontSize: 11, color: tokens.textMuted),
      ),
    );

    Widget choices(
      List<(String, bool, VoidCallback)> options,
      double minWidth,
    ) {
      return Padding(
        padding: const EdgeInsets.fromLTRB(6, 0, 6, 4),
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
                      height: mobile ? 48 : 27,
                      padding: const EdgeInsets.symmetric(horizontal: 3),
                      backgroundColor: selected
                          ? tokens.sidebarSelectedBg
                          : tokens.cardBg,
                      hoverBackgroundColor: tokens.sidebarHoverBg,
                      pressedBackgroundColor: tokens.sidebarSelectedBg,
                      foregroundColor: tokens.textPrimary,
                      onPressed: action,
                      child: Flexible(
                        child: Text(
                          label,
                          maxLines: 1,
                          overflow: TextOverflow.ellipsis,
                          style: const TextStyle(fontSize: 12),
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
      padding: const EdgeInsets.fromLTRB(10, 4, 10, 8),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Text(
            '$label · ${value.round()}$unit',
            style: TextStyle(fontSize: 13, color: tokens.textPrimary),
          ),
          const SizedBox(height: 4),
          ShadSlider(
            initialValue: value.clamp(min, max),
            min: min,
            max: max,
            onChanged: change,
          ),
        ],
      ),
    );

    List<Widget> items(_Group group) => switch (group) {
      _Group.display => [
        section('显示屏'),
        for (var index = 0; index < session.displayCount; index++)
          row(
            '显示屏 ${index + 1}',
            () => display(index),
            checked: session.selectedDisplay == index,
          ),
        if (interactive) ...[
          divider(),
          row('显示分辨率', () => openSessionTool(true), icon: LucideIcons.monitor),
        ],
      ],
      _Group.quality => [
        section('清晰度'),
        choices([
          for (final (index, label) in const [
            (0, '原画'),
            (1, '超清'),
            (2, '高清'),
            (3, '标清'),
            (4, '省流'),
          ])
            if (!mobile || index >= 2)
              (
                label,
                session.qualityPreset == index,
                () => ctrl.setSessionQuality(qualityPreset: index),
              ),
        ], 40),
        divider(),
        section('帧率'),
        choices([
          for (final fps
              in mobile ? const [30, 60] : const [30, 60, 90, 120, 144])
            (
              '$fps 帧',
              session.targetFps == fps,
              () => ctrl.setSessionQuality(targetFps: fps),
            ),
        ], 54),
        if (!mobile) ...[
          divider(),
          section('码率上限'),
          choices([
            for (final mbps in const [0, 10, 20, 50, 100])
              (
                mbps == 0 ? '自动' : '$mbps Mbps',
                session.bitrateCapBps == mbps * 1000000,
                () => ctrl.setSessionQuality(bitrateCapBps: mbps * 1000000),
              ),
          ], 76),
          slider(
            '自定义码率',
            session.bitrateCapBps / 1000000,
            0,
            120,
            (v) => ctrl.setSessionQuality(bitrateCapBps: v.round() * 1000000),
            ' Mbps',
          ),
          row('输入码率上限', () async {
            final initial = (session.bitrateCapBps / 1000000).round();
            widget.onClose();
            final result = await showShadDialog<int>(
              context: navigatorContext,
              builder: (_) => _BitrateInput(initial: initial),
            );
            if (result != null &&
                navigatorContext.mounted &&
                container.read(farlinkControllerProvider).activeSessionId ==
                    session.remoteId) {
              ctrl.setSessionQuality(bitrateCapBps: result * 1000000);
            }
          }, icon: LucideIcons.pencil),
          row('真彩模式 4:4:4', null, checked: session.trueColor),
        ],
      ],
      _Group.window => [
        row(
          '观看模式',
          session.viewOnlyLocked ? null : () => ctrl.setWatchOnly(!watch),
          checked: watch,
        ),
        row(
          '自适应',
          () => widget.onActualSize(false),
          checked: !widget.actualSize,
        ),
        row(
          '实际大小 1:1',
          () => widget.onActualSize(true),
          checked: widget.actualSize,
        ),
        if (watch) ...[
          row('放大', () => widget.onZoom(1.25)),
          row('缩小', () => widget.onZoom(0.8)),
        ],
        if (!mobile) ...[
          divider(),
          row(fullscreenLabel, fullscreen),
          row(state.smallWindowMode ? '恢复常规窗口' : '小窗模式', () {
            widget.onClose();
            ctrl.setSmallWindowMode(!state.smallWindowMode);
          }),
          if (state.smallWindowMode)
            slider(
              '小窗不透明度',
              state.smallWindowOpacity * 100,
              35,
              100,
              (v) => ctrl.setSmallWindowOpacity(v / 100),
              '%',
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
        row(
          '播放被控端声音',
          () => ctrl.setAudioMuted(!session.audioMuted),
          checked: !session.audioMuted,
        ),
      ],
      _Group.security => [
        if (!mobile)
          row(
            '被控端静音运行',
            session.hostMuteSupported && !watch
                ? () => ctrl.setHostMute(!session.hostMute)
                : null,
            checked: session.hostMute,
          ),
        row(
          '被控端防窥模式',
          session.privacyAvailable && !watch
              ? () => ctrl.setPrivacyScreen(!session.privacyActive)
              : null,
          checked: session.privacyActive,
        ),
        if (interactive && session.platform == 'windows')
          row('锁定被控端', lockWindows, icon: LucideIcons.lock),
      ],
      _Group.peripherals => [
        if (crossPlatformKeys) ...[
          section('键盘'),
          row(
            '交换 Ctrl 和 Command',
            widget.onToggleCtrlCommand,
            checked: widget.swapCtrlCommand,
          ),
          divider(),
        ],
        section('鼠标类型'),
        for (final (index, label) in const [
          (0, '智能鼠标'),
          (1, '主控端鼠标'),
          (2, '被控端鼠标'),
        ])
          row(
            label,
            watch ? null : () => ctrl.setCursorMode(index),
            checked: session.cursorMode == index,
          ),
      ],
      _Group.tools => [
        if (interactive) ...[
          row('文件传输', () {
            widget.onClose();
            showFileTransferDialog(
              navigatorContext,
              controller: ctrl,
              session: session,
            );
          }, icon: LucideIcons.folderSync),
          row('端口映射', () => openSessionTool(false), icon: LucideIcons.cable),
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
        ),
        if (state.fullscreen)
          row(
            '固定工具栏',
            widget.onTogglePinnedToolbar,
            checked: widget.pinnedToolbar,
          ),
        row('显示网络状态', ctrl.toggleStatsOverlay, checked: state.showStatsOverlay),
        row('复制全部网络信息', copyStats, icon: LucideIcons.copy),
      ],
      _Group.more => [
        if (!mobile)
          row(
            '全屏时隐藏悬浮球',
            widget.onToggleFullscreenBall,
            checked: widget.fullscreenBallHidden,
          ),
        row('复制会话诊断信息', () {
          Clipboard.setData(
            ClipboardData(
              text: '${session.displayName}\n${ctrl.sessionNetworkSummary()}',
            ),
          );
          widget.onClose();
        }, icon: LucideIcons.copy),
      ],
    };

    return LayoutBuilder(
      builder: (context, constraints) {
        final width = constraints.maxWidth;
        final height = constraints.maxHeight;
        if (width <= 2 * _menuMargin || height <= 2 * _menuMargin) {
          return const SizedBox.shrink();
        }
        final sideBySide =
            !mobile &&
            width >= _mainWidth + _qualityWidth + _menuGap + 2 * _menuMargin;
        final active = _group;
        final mainWidth = math.min(
          mobile || !sideBySide ? _qualityWidth : _mainWidth,
          width - 2 * _menuMargin,
        );
        Widget surface(List<Widget> children) => DecoratedBox(
          decoration: BoxDecoration(
            color: tokens.workspaceBg,
            borderRadius: BorderRadius.circular(10),
            border: Border.all(color: tokens.border),
            boxShadow: const [
              BoxShadow(
                color: Color(0x28000000),
                blurRadius: 18,
                offset: Offset(0, 6),
              ),
            ],
          ),
          child: Listener(
            behavior: HitTestBehavior.opaque,
            child: SingleChildScrollView(
              key: ValueKey(!sideBySide ? active : null),
              primary: false,
              padding: const EdgeInsets.all(6),
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.stretch,
                mainAxisSize: MainAxisSize.min,
                children: children,
              ),
            ),
          ),
        );
        Widget groupRow(_Group group) {
          void open() {
            if (_group != group) setState(() => _group = group);
          }

          final (label, icon) = groups[group]!;
          return row(
            label,
            open,
            icon: icon,
            submenu: true,
            selected: _group == group,
            onHover: sideBySide ? open : null,
          );
        }

        void dismissGroup() {
          if (_group != null) setState(() => _group = null);
        }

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
                delegate: _ControlMenuLayout(
                  widget.anchor,
                  widget.fromBall,
                  mainWidth,
                  active == null ? 0 : _submenuWidth(active),
                ),
                children: [
                  LayoutId(
                    id: _MenuPanel.main,
                    child: surface([
                      if (active != null && !sideBySide) ...[
                        row('返回', dismissGroup, icon: LucideIcons.chevronLeft),
                        divider(),
                        ...items(active),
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
                          onHover: sideBySide ? dismissGroup : null,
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
                            onHover: sideBySide ? dismissGroup : null,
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
                          onHover: sideBySide ? dismissGroup : null,
                        ),
                      ],
                    ]),
                  ),
                  if (active != null && sideBySide)
                    LayoutId(
                      id: _MenuPanel.submenu,
                      child: KeyedSubtree(
                        key: ValueKey(active),
                        child: surface(items(active)),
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

class _BitrateInput extends StatefulWidget {
  const _BitrateInput({required this.initial});
  final int initial;

  @override
  State<_BitrateInput> createState() => _BitrateInputState();
}

class _BitrateInputState extends State<_BitrateInput> {
  late final _value = TextEditingController(text: '${widget.initial}');
  bool _invalid = false;

  void _submit() {
    final value = int.tryParse(_value.text.trim());
    if (value == null || value < 0 || value > 120) {
      setState(() => _invalid = true);
      return;
    }
    Navigator.of(context).pop(value);
  }

  @override
  void dispose() {
    _value.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) => ShadDialog(
    title: const Text('码率上限（Mbps）'),
    actions: [
      ShadButton.outline(
        onPressed: () => Navigator.of(context).pop(),
        child: const Text('取消'),
      ),
      ShadButton(onPressed: _submit, child: const Text('应用')),
    ],
    child: Column(
      mainAxisSize: MainAxisSize.min,
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        ShadInput(
          controller: _value,
          autofocus: true,
          keyboardType: TextInputType.number,
          inputFormatters: [FilteringTextInputFormatter.digitsOnly],
          onSubmitted: (_) => _submit(),
        ),
        if (_invalid)
          Text(
            '请输入 0–120 的整数（0 为自动）',
            style: TextStyle(color: FarlinkTokens.of(context).danger),
          ),
      ],
    ),
  );
}

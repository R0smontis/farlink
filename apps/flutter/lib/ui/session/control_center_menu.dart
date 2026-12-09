import 'dart:math' as math;

import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../theme/farlink_theme.dart';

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

class ControlCenterMenu extends ConsumerStatefulWidget {
  const ControlCenterMenu({
    super.key,
    required this.anchor,
    required this.onClose,
    required this.onZoom,
    this.fromBall = false,
  });

  final Rect anchor;
  final VoidCallback onClose;
  final ValueChanged<double> onZoom;
  final bool fromBall;

  @override
  ConsumerState<ControlCenterMenu> createState() => _ControlCenterMenuState();
}

class _ControlCenterMenuState extends ConsumerState<ControlCenterMenu> {
  _Group? _group;
  double _rowOffset = 0;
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
      ],
      _Group.quality => [
        section('清晰度'),
        for (final (index, label) in const [
          (0, '原画'),
          (1, '超清'),
          (2, '高清'),
          (3, '标清'),
          (4, '省流'),
        ])
          if (!mobile || index >= 2)
            row(
              label,
              () => ctrl.setSessionQuality(qualityPreset: index),
              checked: session.qualityPreset == index,
            ),
        divider(),
        section('帧率'),
        for (final fps
            in mobile ? const [30, 60] : const [30, 60, 90, 120, 144])
          row(
            '$fps 帧',
            () => ctrl.setSessionQuality(targetFps: fps),
            checked: session.targetFps == fps,
          ),
        if (!mobile) ...[
          divider(),
          section('码率上限'),
          for (final mbps in [0, 10, 20, 50, 100])
            row(
              mbps == 0 ? '自动' : '$mbps Mbps',
              () => ctrl.setSessionQuality(bitrateCapBps: mbps * 1000000),
              checked: session.bitrateCapBps == mbps * 1000000,
            ),
          slider(
            '自定义码率',
            session.bitrateCapBps / 1000000,
            0,
            120,
            (v) => ctrl.setSessionQuality(bitrateCapBps: v.round() * 1000000),
            ' Mbps',
          ),
          row('真彩模式 4:4:4', null, checked: session.trueColor),
        ],
      ],
      _Group.window => [
        row(
          '观看模式',
          session.viewOnlyLocked ? null : () => ctrl.setWatchOnly(!watch),
          checked: watch,
        ),
        if (watch) ...[
          row('放大', () => widget.onZoom(1.25)),
          row('缩小', () => widget.onZoom(0.8)),
          row('自适应', () => widget.onZoom(0)),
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
      ],
      _Group.peripherals => [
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
        row('显示网络状态', ctrl.toggleStatsOverlay, checked: state.showStatsOverlay),
        row('复制全部网络信息', copyStats, icon: LucideIcons.copy),
      ],
      _Group.more => [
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
        const margin = 8.0;
        const gap = 4.0;
        final width = math.min(286.0, constraints.maxWidth - 2 * margin);
        final subWidth = math.min(272.0, constraints.maxWidth - 2 * margin);
        final sideBySide =
            !mobile &&
            constraints.maxWidth >= width + subWidth + gap + 2 * margin;
        if (width <= 0 || constraints.maxHeight <= 2 * margin) {
          return const SizedBox.shrink();
        }
        final anchor = widget.anchor;
        var left =
            (widget.fromBall && anchor.center.dx < constraints.maxWidth / 2
                    ? anchor.right + margin
                    : widget.fromBall
                    ? anchor.left - width - margin
                    : anchor.right - width)
                .clamp(margin, constraints.maxWidth - width - margin)
                .toDouble();
        final top = (widget.fromBall ? anchor.top : anchor.bottom + gap)
            .clamp(
              margin,
              math.max(
                margin,
                constraints.maxHeight - (mobile ? 500 : 347) - margin,
              ),
            )
            .toDouble();
        if (sideBySide &&
            left < subWidth + gap + margin &&
            left + width + gap + subWidth + margin > constraints.maxWidth) {
          left = margin;
        }
        final flyLeft =
            left + width + gap + subWidth + margin <= constraints.maxWidth
            ? left + width + gap
            : left - gap - subWidth;
        Widget surface(List<Widget> children, double maxHeight) => DecoratedBox(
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
            child: ConstrainedBox(
              constraints: BoxConstraints(maxHeight: maxHeight),
              child: SingleChildScrollView(
                padding: const EdgeInsets.all(6),
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.stretch,
                  mainAxisSize: MainAxisSize.min,
                  children: children,
                ),
              ),
            ),
          ),
        );
        Widget groupRow(_Group group, double offset) {
          void open() => setState(() {
            _group = group;
            _rowOffset = offset;
          });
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

        final active = _group;
        final subTop = math.max(
          margin,
          math.min(top + _rowOffset, constraints.maxHeight - 320 - margin),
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
              Positioned(
                left: left,
                top: top,
                width: width,
                child: surface([
                  if (active != null && !sideBySide) ...[
                    row('返回', dismissGroup, icon: LucideIcons.chevronLeft),
                    divider(),
                    ...items(active),
                  ] else ...[
                    groupRow(_Group.display, 0),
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
                      groupRow(
                        group,
                        65.0 + (groups.keys.toList().indexOf(group) - 1) * 28,
                      ),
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
                ], constraints.maxHeight - top - margin),
              ),
              if (active != null && sideBySide)
                Positioned(
                  left: flyLeft,
                  top: subTop,
                  width: subWidth,
                  child: surface(
                    items(active),
                    constraints.maxHeight - subTop - margin,
                  ),
                ),
            ],
          ),
        );
      },
    );
  }
}

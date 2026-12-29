import 'package:flutter/foundation.dart'
    show defaultTargetPlatform, TargetPlatform;
import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';
import '../split_home/device_tools.dart';
import '../widgets/macos_dialog_button.dart';
import '../widgets/home_icon.dart';
import 'windows_tool_panel.dart';

/// Device tools available for the selected device.
class MoreToolsDialog extends StatelessWidget {
  const MoreToolsDialog({
    super.key,
    required this.device,
    this.canWakeOverride,
    this.online,
    this.order,
    this.onSaveOrder,
    this.powerSupported = false,
    this.onShutdown,
    this.onReboot,
    required this.onFileTransfer,
    required this.onPortForward,
    required this.onWatchMode,
    required this.onWake,
    required this.onCopyEndpoint,
  });

  final DeviceEntry device;
  final bool? canWakeOverride;
  final bool? online;
  final bool powerSupported;
  final List<DeviceTool>? order;
  final ValueChanged<List<DeviceTool>>? onSaveOrder;
  final VoidCallback? onShutdown;
  final VoidCallback? onReboot;
  final VoidCallback onFileTransfer;
  final VoidCallback onPortForward;
  final VoidCallback onWatchMode;
  final VoidCallback onWake;
  final VoidCallback onCopyEndpoint;

  @override
  Widget build(BuildContext context) {
    final isMacOS = defaultTargetPlatform == TargetPlatform.macOS;
    final canWake = canWakeOverride ?? device.wakeMac.isNotEmpty;
    final isOnline =
        device.online ||
        device.connected ||
        (device.lan && !device.presenceKnown);

    if (isMacOS || defaultTargetPlatform == TargetPlatform.windows) {
      final active = online ?? isOnline;
      final tools = order ?? DeviceTool.defaults(active, showPowerTools: isMacOS && canWake);
      final actions = DeviceTool.actions(
        device: device,
        online: active,
        powerSupported: powerSupported,
        canWake: canWake,
        onShutdown: onShutdown,
        onReboot: onReboot,
        onWatch: onWatchMode,
        onFiles: onFileTransfer,
        onPorts: onPortForward,
        onWake: onWake,
        onCopy: onCopyEndpoint,
      );
      if (isMacOS) {
        return _MacToolPanel(order: tools, actions: actions, onSave: onSaveOrder);
      }
      return WindowsToolPanel(
        order: tools,
        actions: actions,
        onSave: onSaveOrder,
      );
    }
    return ShadDialog(
      closeIcon: const HomeDialogClose(),
      title: const Text('更多工具'),
      actions: [
        ShadButton.outline(
          size: ShadButtonSize.sm,
          onPressed: () => Navigator.of(context).pop(),
          child: const Text('关闭'),
        ),
      ],
      child: SizedBox(
        width: 380,
        child: Padding(
          padding: const EdgeInsets.symmetric(vertical: 8),
          child: Column(
            mainAxisSize: MainAxisSize.min,
            children: [
              _MoreToolRow(
                icon: HomeGlyph.moreFileTransfer,
                label: '文件传输',
                enabled: isOnline,
                onTap: () {
                  Navigator.of(context).pop();
                  onFileTransfer();
                },
              ),
              _MoreToolRow(
                icon: HomeGlyph.moreViewMode,
                label: '观看模式',
                enabled: isOnline,
                onTap: () {
                  Navigator.of(context).pop();
                  onWatchMode();
                },
              ),
              _MoreToolRow(
                icon: HomeGlyph.morePortMapping,
                label: '端口映射',
                enabled: isOnline,
                onTap: () {
                  Navigator.of(context).pop();
                  onPortForward();
                },
              ),
              const SizedBox(height: 6),
              _MoreToolRow(
                icon: HomeGlyph.moreWake,
                label: '远程开机',
                enabled: canWake,
                onTap: () {
                  Navigator.of(context).pop();
                  onWake();
                },
              ),
              _MoreToolRow(
                icon: HomeGlyph.copy,
                label: '复制设备地址',
                enabled: (device.lan ? device.endpoint : device.id)
                    .trim()
                    .isNotEmpty,
                onTap: () {
                  Navigator.of(context).pop();
                  onCopyEndpoint();
                },
              ),
            ],
          ),
        ),
      ),
    );
  }
}

class _MacToolPanel extends StatefulWidget {
  const _MacToolPanel({
    required this.order,
    required this.actions,
    this.onSave,
  });
  final List<DeviceTool> order;
  final Map<DeviceTool, VoidCallback?> actions;
  final ValueChanged<List<DeviceTool>>? onSave;

  @override
  State<_MacToolPanel> createState() => _MacToolPanelState();
}

class _MacToolPanelState extends State<_MacToolPanel> {
  List<DeviceTool>? _draft;
  late List<DeviceTool> _order = widget.order;

  void _move(int from, int to) {
    final draft = _draft;
    if (draft == null || from == to) return;
    setState(() => draft.insert(to, draft.removeAt(from)));
  }

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final editing = _draft != null;
    final tools = _draft ?? _order;
    return ShadDialog(
      constraints: const BoxConstraints(maxWidth: 540, maxHeight: 632),
      padding: EdgeInsets.zero,
      gap: 0,
      scrollable: false,
      radius: BorderRadius.circular(16),
      removeBorderRadiusWhenTiny: false,
      border: const Border(),
      backgroundColor: tokens.workspaceBg,
      closeIcon: const SizedBox.shrink(),
      child: Column(
        children: [
          Padding(
            padding: const EdgeInsets.fromLTRB(20, 16, 20, 12),
            child: Row(
              children: [
                Expanded(
                  child: ConstrainedBox(
                    constraints: const BoxConstraints(minHeight: 36),
                    child: Align(
                      alignment: Alignment.centerLeft,
                      child: Text(
                        editing ? '调整顺序' : '更多工具',
                        style: TextStyle(
                          fontWeight: FontWeight.w600,
                          fontSize: 19,
                          color: tokens.textPrimary,
                        ),
                      ),
                    ),
                  ),
                ),
              ],
            ),
          ),
          Expanded(
            child: ReorderableList(
              padding: const EdgeInsets.symmetric(horizontal: 20),
              itemCount: tools.length,
              onReorderItem: _move,
              itemBuilder: (context, i) {
                final tool = tools[i];
                final action = widget.actions[tool];
                return Padding(
                  key: ValueKey(tool),
                  padding: const EdgeInsets.only(bottom: 9),
                  child: _MoreToolRow(
                    icon: tool.listIcon ?? tool.icon,
                    label: tool.label,
                    inToolbar: i < DeviceTool.visible,
                    enabled: action != null,
                    onTap: () {
                      Navigator.of(context).pop();
                      action?.call();
                    },
                    trailing: editing
                        ? Row(
                            mainAxisSize: MainAxisSize.min,
                            children: [
                              for (final step in [-1, 1])
                                ShadIconButton.ghost(
                                  width: 26,
                                  height: 30,
                                  padding: EdgeInsets.zero,
                                  enabled:
                                      i + step >= 0 && i + step < tools.length,
                                  onPressed:
                                      i + step < 0 || i + step >= tools.length
                                      ? null
                                      : () => _move(i, i + step),
                                  icon: Icon(
                                    step < 0
                                        ? LucideIcons.chevronUp
                                        : LucideIcons.chevronDown,
                                    size: 16,
                                    semanticLabel: step < 0
                                        ? '上移${tool.label}'
                                        : '下移${tool.label}',
                                  ),
                                ),
                              ReorderableDragStartListener(
                                index: i,
                                child: MouseRegion(
                                  cursor: SystemMouseCursors.grab,
                                  child: SizedBox(
                                    width: 32,
                                    height: 36,
                                    child: Icon(
                                      LucideIcons.gripVertical,
                                      size: 18,
                                      color: tokens.textSecondary,
                                    ),
                                  ),
                                ),
                              ),
                            ],
                          )
                        : null,
                  ),
                );
              },
            ),
          ),
          Container(
            padding: const EdgeInsets.symmetric(horizontal: 20, vertical: 11.5),
            decoration: BoxDecoration(
              border: Border(top: BorderSide(color: tokens.separator)),
            ),
            child: Row(
              children: [
                if (!editing && widget.onSave != null) ...[
                  MacDialogButton(
                    '调整顺序',
                    () => setState(() => _draft = [..._order]),
                    minWidth: 80,
                  ),
                  const SizedBox(width: 12),
                ],
                Expanded(
                  child: Text(
                    editing ? '前四项显示在主页' : '灰色背景表示已在主页显示',
                    style: TextStyle(fontSize: 12, color: tokens.textSecondary),
                  ),
                ),
                if (editing) ...[
                  MacDialogButton('取消', () => setState(() => _draft = null)),
                  const SizedBox(width: 8),
                  MacDialogButton('完成', () {
                    widget.onSave!(tools);
                    setState(() {
                      _order = tools;
                      _draft = null;
                    });
                  }, primary: true),
                ] else
                  MacDialogButton(
                    '关闭',
                    () => Navigator.of(context).pop(),
                    minWidth: 80,
                  ),
              ],
            ),
          ),
        ],
      ),
    );
  }
}

class _MoreToolRow extends StatefulWidget {
  const _MoreToolRow({
    required this.icon,
    required this.label,
    required this.onTap,
    this.enabled = true,
    this.inToolbar = false,
    this.trailing,
  });

  final HomeGlyph icon;
  final String label;
  final VoidCallback onTap;
  final bool enabled;
  final bool inToolbar;
  final Widget? trailing;

  @override
  State<_MoreToolRow> createState() => _MoreToolRowState();
}

class _MoreToolRowState extends State<_MoreToolRow> {
  bool _hovered = false;
  bool _pressed = false;

  @override
  Widget build(BuildContext context) {
    final isMacOS = defaultTargetPlatform == TargetPlatform.macOS;
    final tokens = FarlinkTokens.of(context);
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    final muted = isMacOS && !isDark
        ? const Color(0xFF95989D)
        : tokens.textMuted;
    final fg = widget.enabled ? tokens.textPrimary : muted;
    final interactive = widget.enabled && widget.trailing == null;
    final hovered = interactive && _hovered;
    final Color bg;
    if (isMacOS) {
      final fill = isDark
          ? (widget.inToolbar ? tokens.softButtonHoverBg : tokens.cardBg)
          : (widget.inToolbar
                ? const Color(0xFFE7EAF0)
                : const Color(0xFFFAFAFA));
      bg = Color.alphaBlend(
        (isDark ? const Color(0xFFFFFFFF) : const Color(0xFF000000)).withValues(
          alpha: interactive && _pressed
              ? .12
              : hovered
              ? .05
              : 0,
        ),
        fill,
      );
    } else {
      final baseBg = isDark ? tokens.cardBg : const Color(0xFFF5F6F8);
      bg = hovered ? tokens.softButtonHoverBg : baseBg;
    }
    final iconSize = isMacOS ? 32.0 : 24.0;

    return Padding(
      padding: isMacOS ? EdgeInsets.zero : const EdgeInsets.only(bottom: 8),
      child: MouseRegion(
        cursor: interactive
            ? SystemMouseCursors.click
            : SystemMouseCursors.basic,
        onEnter: interactive ? (_) => setState(() => _hovered = true) : null,
        onExit: (_) {
          if (_hovered || _pressed) setState(() => _hovered = _pressed = false);
        },
        child: GestureDetector(
          onTap: interactive ? widget.onTap : null,
          onTapDown: interactive && isMacOS
              ? (_) => setState(() => _pressed = true)
              : null,
          onTapUp: interactive && isMacOS
              ? (_) => setState(() => _pressed = false)
              : null,
          onTapCancel: interactive && isMacOS
              ? () => setState(() => _pressed = false)
              : null,
          child: Container(
            height: isMacOS ? null : 48,
            constraints: isMacOS ? const BoxConstraints(minHeight: 60) : null,
            padding: isMacOS
                ? const EdgeInsets.fromLTRB(19, 8, 18, 8)
                : const EdgeInsets.symmetric(horizontal: 14),
            decoration: BoxDecoration(
              color: bg,
              borderRadius: isMacOS
                  ? BorderRadius.circular(5)
                  : farlinkButtonRadius,
              border: isMacOS
                  ? Border.all(
                      color: isDark ? tokens.border : const Color(0x0D000000),
                    )
                  : null,
            ),
            child: Row(
              children: [
                SizedBox.square(
                  dimension: iconSize,
                  child: Center(
                    child: HomeIcon(
                      widget.icon,
                      size: widget.icon == HomeGlyph.copy
                          ? iconSize * .75
                          : iconSize,
                      color: fg,
                    ),
                  ),
                ),
                SizedBox(width: isMacOS ? 16 : 12),
                Expanded(
                  child: Text(
                    widget.label,
                    style: TextStyle(
                      fontSize: isMacOS ? 15 : 13.5,
                      fontWeight: FontWeight.w500,
                      color: fg,
                    ),
                  ),
                ),
                widget.trailing ??
                    HomeIcon(
                      HomeGlyph.right,
                      size: isMacOS ? 16 : 15,
                      color: isMacOS
                          ? tokens.textPrimary.withValues(
                              alpha: widget.enabled ? .38 : .19,
                            )
                          : tokens.textMuted,
                    ),
              ],
            ),
          ),
        ),
      ),
    );
  }
}

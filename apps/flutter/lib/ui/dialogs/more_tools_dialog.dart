import 'package:flutter/foundation.dart'
    show defaultTargetPlatform, TargetPlatform;
import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/home_icon.dart';

/// Device tools available for the selected device.
class MoreToolsDialog extends StatelessWidget {
  const MoreToolsDialog({
    super.key,
    required this.device,
    this.canWakeOverride,
    required this.onFileTransfer,
    required this.onPortForward,
    required this.onWatchMode,
    required this.onWake,
    required this.onCopyEndpoint,
  });

  final DeviceEntry device;
  final bool? canWakeOverride;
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

    return ShadDialog(
      constraints: isMacOS ? const BoxConstraints(maxWidth: 540) : null,
      padding: isMacOS ? EdgeInsets.zero : null,
      gap: isMacOS ? 0 : null,
      radius: isMacOS ? BorderRadius.circular(16) : null,
      removeBorderRadiusWhenTiny: isMacOS ? false : null,
      border: isMacOS ? const Border() : null,
      backgroundColor: isMacOS ? FarlinkTokens.of(context).workspaceBg : null,
      closeIcon: const HomeDialogClose(),
      titleTextAlign: isMacOS ? TextAlign.start : null,
      titlePinned: isMacOS ? true : null,
      title: isMacOS
          ? const Padding(
              padding: EdgeInsets.fromLTRB(18, 25, 44, 35),
              child: Text(
                '更多工具',
                style: TextStyle(
                  fontSize: 19,
                  height: 26 / 19,
                  fontWeight: FontWeight.w600,
                ),
              ),
            )
          : const Text('更多工具'),
      actionsAxis: isMacOS ? Axis.vertical : null,
      expandActionsWhenTiny: isMacOS ? false : null,
      actions: [
        if (isMacOS)
          _macFooter(context)
        else
          ShadButton.outline(
            size: ShadButtonSize.sm,
            onPressed: () => Navigator.of(context).pop(),
            child: const Text('关闭'),
          ),
      ],
      child: SizedBox(
        width: isMacOS ? 540 : 380,
        child: Padding(
          padding: isMacOS
              ? const EdgeInsets.fromLTRB(20, 0, 20, 26)
              : const EdgeInsets.symmetric(vertical: 8),
          child: Column(
            mainAxisSize: MainAxisSize.min,
            spacing: isMacOS ? 9 : 0,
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
              if (!isMacOS) const SizedBox(height: 6),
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
                enabled: (device.lan ? device.endpoint : device.id).trim().isNotEmpty,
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

  Widget _macFooter(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    return Container(
      alignment: Alignment.centerRight,
      padding: const EdgeInsets.fromLTRB(20, 14, 20, 15),
      decoration: BoxDecoration(
        border: Border(
          top: BorderSide(
            color: isDark ? tokens.border : const Color(0xFFF0F0F0),
          ),
        ),
      ),
      child: ShadButton.ghost(
        // Let the label grow, keeping a 36 pt hit area for the 24 pt fill.
        height: 0,
        padding: const EdgeInsets.symmetric(vertical: 6),
        foregroundColor: tokens.textPrimary,
        hoverForegroundColor: tokens.textPrimary,
        hoverBackgroundColor: tokens.textPrimary.withValues(alpha: .06),
        onPressed: () => Navigator.of(context).pop(),
        child: Container(
          alignment: Alignment.center,
          constraints: const BoxConstraints(minWidth: 80, minHeight: 24),
          padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 2),
          decoration: BoxDecoration(
            color: isDark ? const Color(0x18FFFFFF) : const Color(0x13000000),
            borderRadius: farlinkPanelRadius,
          ),
          child: const Text('关闭', style: TextStyle(fontSize: 13, height: 1.4)),
        ),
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
  });

  final HomeGlyph icon;
  final String label;
  final VoidCallback onTap;
  final bool enabled;

  @override
  State<_MoreToolRow> createState() => _MoreToolRowState();
}

class _MoreToolRowState extends State<_MoreToolRow> {
  bool _hovered = false;

  @override
  Widget build(BuildContext context) {
    final isMacOS = defaultTargetPlatform == TargetPlatform.macOS;
    final tokens = FarlinkTokens.of(context);
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    final muted = isMacOS && !isDark
        ? const Color(0xFF95989D)
        : tokens.textMuted;
    final fg = widget.enabled ? tokens.textPrimary : muted;
    final hovered = widget.enabled && _hovered;
    final Color bg;
    if (isMacOS && !isDark) {
      final inToolbar =
          widget.icon == HomeGlyph.moreFileTransfer ||
          widget.icon == HomeGlyph.moreWake;
      final fill = inToolbar ? const Color(0xFFE7EAF0) : const Color(0xFFFAFAFA);
      bg = hovered ? Color.alphaBlend(const Color(0x0D000000), fill) : fill;
    } else {
      final baseBg = isDark ? tokens.cardBg : const Color(0xFFF5F6F8);
      bg = hovered ? tokens.softButtonHoverBg : baseBg;
    }
    final iconSize = isMacOS ? 32.0 : 24.0;

    return Padding(
      padding: isMacOS ? EdgeInsets.zero : const EdgeInsets.only(bottom: 8),
      child: MouseRegion(
        cursor: widget.enabled ? SystemMouseCursors.click : SystemMouseCursors.basic,
        onEnter: widget.enabled ? (_) => setState(() => _hovered = true) : null,
        onExit: (_) {
          if (_hovered) setState(() => _hovered = false);
        },
        child: GestureDetector(
          onTap: widget.enabled ? widget.onTap : null,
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

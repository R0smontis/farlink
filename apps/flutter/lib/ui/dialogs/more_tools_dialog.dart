import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';

/// More Tools sheet faithfully matching `09-more-tools.png`:
/// Spacious rows with icon + title + right chevron, disabled state for
/// unavailable actions, and bottom footer action.
class MoreToolsDialog extends StatelessWidget {
  const MoreToolsDialog({
    super.key,
    required this.device,
    this.canWakeOverride,
    required this.onFileTransfer,
    required this.onPortForward,
    required this.onPrivacySession,
    required this.onWatchMode,
    required this.onWake,
    required this.onCopyEndpoint,
  });

  final DeviceEntry device;
  final bool? canWakeOverride;
  final VoidCallback onFileTransfer;
  final VoidCallback onPortForward;
  final VoidCallback onPrivacySession;
  final VoidCallback onWatchMode;
  final VoidCallback onWake;
  final VoidCallback onCopyEndpoint;

  @override
  Widget build(BuildContext context) {
    final canWake = canWakeOverride ?? device.wakeMac.isNotEmpty;
    final isOnline =
        device.online ||
        device.connected ||
        (device.lan && !device.presenceKnown);

    return ShadDialog(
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
                icon: LucideIcons.folderSync,
                label: '文件传输',
                tinted: true,
                enabled: isOnline,
                onTap: () {
                  Navigator.of(context).pop();
                  onFileTransfer();
                },
              ),
              _MoreToolRow(
                icon: LucideIcons.monitorPlay,
                label: '观看模式',
                tinted: true,
                enabled: isOnline,
                onTap: () {
                  Navigator.of(context).pop();
                  onWatchMode();
                },
              ),
              _MoreToolRow(
                icon: LucideIcons.cable,
                label: '端口映射',
                tinted: true,
                enabled: isOnline,
                onTap: () {
                  Navigator.of(context).pop();
                  onPortForward();
                },
              ),
              _MoreToolRow(
                icon: LucideIcons.eyeOff,
                label: '连接后开启防窥',
                tinted: true,
                enabled: isOnline,
                onTap: () {
                  Navigator.of(context).pop();
                  onPrivacySession();
                },
              ),
              const SizedBox(height: 6),
              _MoreToolRow(
                icon: LucideIcons.power,
                label: '远程开机',
                enabled: canWake,
                onTap: () {
                  Navigator.of(context).pop();
                  onWake();
                },
              ),
              _MoreToolRow(
                icon: LucideIcons.copy,
                label: '复制设备地址',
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

class _MoreToolRow extends StatefulWidget {
  const _MoreToolRow({
    required this.icon,
    required this.label,
    required this.onTap,
    this.tinted = false,
    this.enabled = true,
  });

  final IconData icon;
  final String label;
  final VoidCallback onTap;
  final bool tinted;
  final bool enabled;

  @override
  State<_MoreToolRow> createState() => _MoreToolRowState();
}

class _MoreToolRowState extends State<_MoreToolRow> {
  bool _hovered = false;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    final fg = widget.enabled ? tokens.textPrimary : tokens.textMuted;
    final baseBg = isDark ? tokens.cardBg : const Color(0xFFF5F6F8);
    final bg = widget.tinted
        ? (_hovered ? tokens.keycapBg : baseBg)
        : (_hovered && widget.enabled ? tokens.cardHoverBg : baseBg);

    return Padding(
      padding: const EdgeInsets.only(bottom: 8),
      child: MouseRegion(
        cursor: widget.enabled ? SystemMouseCursors.click : MouseCursor.defer,
        onEnter: (_) => setState(() => _hovered = true),
        onExit: (_) => setState(() => _hovered = false),
        child: GestureDetector(
          onTap: widget.enabled ? widget.onTap : null,
          child: Container(
            height: 48,
            padding: const EdgeInsets.symmetric(horizontal: 14),
            decoration: BoxDecoration(
              color: bg,
              borderRadius: BorderRadius.circular(10),
            ),
            child: Row(
              children: [
                Icon(widget.icon, size: 17, color: fg),
                const SizedBox(width: 12),
                Expanded(
                  child: Text(
                    widget.label,
                    style: TextStyle(
                      fontSize: 13.5,
                      fontWeight: FontWeight.w500,
                      color: fg,
                    ),
                  ),
                ),
                Icon(
                  LucideIcons.chevronRight,
                  size: 15,
                  color: tokens.textMuted,
                ),
              ],
            ),
          ),
        ),
      ),
    );
  }
}

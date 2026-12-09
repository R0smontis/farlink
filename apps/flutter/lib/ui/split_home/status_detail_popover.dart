import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../theme/farlink_theme.dart';

/// ⑩ 状态即入口 (Control.StateDetailView in 05-界面结构.md):
/// Consolidates connection health, LAN listener, permissions, local ID/password,
/// and trust fingerprint into a single top-level popover.
class StatusDetailPopover extends ConsumerWidget {
  const StatusDetailPopover({
    super.key,
    required this.onOpenTrusted,
    required this.onClose,
  });

  final VoidCallback onOpenTrusted;
  final VoidCallback onClose;

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final state = ref.watch(farlinkControllerProvider);
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final tokens = FarlinkTokens.of(context);
    final local = state.snapshot.local;
    final perms = state.snapshot.permissions;
    final lanListening = state.snapshot.coreLoaded && !state.mobileViewer
        ? local.reportedLanListening
        : null;

    return Container(
      width: 328,
      padding: const EdgeInsets.all(14),
      decoration: BoxDecoration(
        color: tokens.cardBg,
        borderRadius: BorderRadius.circular(10),
        border: Border.all(color: tokens.border),
        boxShadow: const [
          BoxShadow(
            color: Color(0x22000000),
            blurRadius: 20,
            offset: Offset(0, 8),
          ),
        ],
      ),
      child: Column(
        mainAxisSize: MainAxisSize.min,
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Row(
            children: [
              Text(
                '连接与本机状态',
                style: TextStyle(
                  fontSize: 13,
                  fontWeight: FontWeight.w600,
                  color: tokens.textPrimary,
                ),
              ),
              const Spacer(),
              ShadButton.ghost(
                size: ShadButtonSize.sm,
                padding: const EdgeInsets.symmetric(horizontal: 6),
                onPressed: onClose,
                child: Icon(LucideIcons.x, size: 14, color: tokens.textMuted),
              ),
            ],
          ),
          const SizedBox(height: 10),
          _StatusInfoRow(
            icon: LucideIcons.radio,
            label: '信令服务',
            value: local.signalConnected
                ? (local.selfHosted ? '已连接 (自建)' : '已连接')
                : '未连接',
            valueColor: local.signalConnected ? tokens.onlineGreen : tokens.danger,
            trailing: !local.signalConnected
                ? ShadButton.outline(
                    size: ShadButtonSize.sm,
                    height: 24,
                    padding: const EdgeInsets.symmetric(horizontal: 8),
                    onPressed: ctrl.reconnectSignal,
                    child: const Text('重连', style: TextStyle(fontSize: 11)),
                  )
                : null,
          ),
          _StatusInfoRow(
            icon: LucideIcons.network,
            label: '局域网监听',
            value: switch (lanListening) {
              true => '监听中',
              false => '未监听',
              null => '未报告',
            },
            valueColor: lanListening == true
                ? tokens.onlineGreen
                : tokens.textMuted,
          ),
          if (perms.platform == 'macos') ...[
            _StatusInfoRow(
              icon: LucideIcons.monitorCheck,
              label: '屏幕录制权限',
              value: perms.screenRecording ? '已授权' : '未授权',
              valueColor:
                  perms.screenRecording ? tokens.onlineGreen : tokens.warning,
              trailing: !perms.screenRecording
                  ? ShadButton.outline(
                      size: ShadButtonSize.sm,
                      height: 24,
                      padding: const EdgeInsets.symmetric(horizontal: 8),
                      onPressed: () => ctrl.openPermissionSettings(0),
                      child: const Text('授权', style: TextStyle(fontSize: 11)),
                    )
                  : null,
            ),
            _StatusInfoRow(
              icon: LucideIcons.mousePointerClick,
              label: '辅助功能权限',
              value: perms.accessibility ? '已授权' : '未授权',
              valueColor: perms.accessibility ? tokens.onlineGreen : tokens.warning,
              trailing: !perms.accessibility
                  ? ShadButton.outline(
                      size: ShadButtonSize.sm,
                      height: 24,
                      padding: const EdgeInsets.symmetric(horizontal: 8),
                      onPressed: () => ctrl.openPermissionSettings(1),
                      child: const Text('授权', style: TextStyle(fontSize: 11)),
                    )
                  : null,
            ),
          ],
          Container(
            height: 1,
            margin: const EdgeInsets.symmetric(vertical: 10),
            color: tokens.separator,
          ),
          _CopyFieldRow(
            label: '本机设备 ID',
            value: local.deviceId.isEmpty ? '—' : _formatId(local.deviceId),
            onCopy: local.deviceId.isEmpty
                ? null
                : () {
                    Clipboard.setData(ClipboardData(text: local.deviceId));
                    ctrl.emitToast('已复制设备 ID');
                  },
          ),
          const SizedBox(height: 6),
          _CopyFieldRow(
            label: '访问密码',
            value: local.password.isEmpty ? '—' : local.password,
            onCopy: local.password.isEmpty
                ? null
                : () {
                    Clipboard.setData(ClipboardData(text: local.password));
                    ctrl.emitToast('已复制访问密码');
                  },
          ),
          if (local.fingerprint.isNotEmpty) ...[
            const SizedBox(height: 6),
            _CopyFieldRow(
              label: '设备指纹',
              value: local.fingerprint.length > 18
                  ? '${local.fingerprint.substring(0, 18)}…'
                  : local.fingerprint,
              onCopy: () {
                Clipboard.setData(ClipboardData(text: local.fingerprint));
                ctrl.emitToast('已复制设备指纹');
              },
            ),
          ],
          const SizedBox(height: 10),
          ShadButton.outline(
            size: ShadButtonSize.sm,
            onPressed: () {
              onClose();
              onOpenTrusted();
            },
            leading: Icon(LucideIcons.shieldCheck, size: 14, color: tokens.brandBlue),
            child: Text(
              '受信任设备 (${state.snapshot.trustedDevices.length})',
              style: const TextStyle(fontSize: 12),
            ),
          ),
        ],
      ),
    );
  }

  String _formatId(String id) {
    if (id.length == 9) {
      return '${id.substring(0, 3)} ${id.substring(3, 6)} ${id.substring(6)}';
    }
    return id;
  }
}

class _StatusInfoRow extends StatelessWidget {
  const _StatusInfoRow({
    required this.icon,
    required this.label,
    required this.value,
    required this.valueColor,
    this.trailing,
  });

  final IconData icon;
  final String label;
  final String value;
  final Color valueColor;
  final Widget? trailing;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return Padding(
      padding: const EdgeInsets.symmetric(vertical: 4),
      child: Row(
        children: [
          Icon(icon, size: 14, color: tokens.textMuted),
          const SizedBox(width: 8),
          Text(label, style: TextStyle(fontSize: 12, color: tokens.textMuted)),
          const Spacer(),
          Flexible(
            child: Text(
              value,
              overflow: TextOverflow.ellipsis,
              style: TextStyle(
                fontSize: 12,
                fontWeight: FontWeight.w500,
                color: valueColor,
              ),
            ),
          ),
          if (trailing != null) ...[
            const SizedBox(width: 8),
            trailing!,
          ],
        ],
      ),
    );
  }
}

class _CopyFieldRow extends StatelessWidget {
  const _CopyFieldRow({
    required this.label,
    required this.value,
    required this.onCopy,
  });

  final String label;
  final String value;
  final VoidCallback? onCopy;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return Row(
      children: [
        SizedBox(
          width: 78,
          child: Text(
            label,
            style: TextStyle(fontSize: 12, color: tokens.textMuted),
          ),
        ),
        Expanded(
          child: Text(
            value,
            overflow: TextOverflow.ellipsis,
            style: TextStyle(
              fontSize: 12,
              fontWeight: FontWeight.w600,
              fontFeatures: const [FontFeature.tabularFigures()],
              color: tokens.textPrimary,
            ),
          ),
        ),
        if (onCopy != null)
          ShadButton.ghost(
            size: ShadButtonSize.sm,
            height: 24,
            padding: const EdgeInsets.symmetric(horizontal: 6),
            onPressed: onCopy,
            child: Icon(LucideIcons.copy, size: 13, color: tokens.textMuted),
          ),
      ],
    );
  }
}

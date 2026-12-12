import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../theme/farlink_theme.dart';
import '../dialogs/server_certificate_dialog.dart';

/// ⑩ 状态即入口 (Control.StateDetailView in 05-界面结构.md):
/// Consolidates connection health, LAN listener, permissions, local ID/password,
/// and trust fingerprint into a single top-level popover.
class StatusDetailPopover extends ConsumerStatefulWidget {
  const StatusDetailPopover({
    super.key,
    required this.onOpenTrusted,
    required this.onClose,
    this.onOpenNetworkSettings,
  });

  final VoidCallback onOpenTrusted;
  final VoidCallback onClose;
  final VoidCallback? onOpenNetworkSettings;

  @override
  ConsumerState<StatusDetailPopover> createState() =>
      _StatusDetailPopoverState();
}

class _StatusDetailPopoverState extends ConsumerState<StatusDetailPopover> {
  bool _showPassword = false;
  bool _showLanPassword = false;

  String _formatId(String id) {
    if (id.length == 9) {
      return '${id.substring(0, 3)} ${id.substring(3, 6)} ${id.substring(6)}';
    }
    return id;
  }

  @override
  Widget build(BuildContext context) {
    final state = ref.watch(farlinkControllerProvider);
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final tokens = FarlinkTokens.of(context);
    final local = state.snapshot.local;
    final perms = state.snapshot.permissions;
    final lanListening = state.snapshot.coreLoaded && !state.mobileViewer
        ? local.reportedLanListening
        : null;
    final unconfiguredSignal =
        !local.signalConnected && local.serverHost.isEmpty && !local.selfHosted;

    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    return Container(
      width: 320,
      padding: const EdgeInsets.fromLTRB(16, 12, 14, 14),
      decoration: BoxDecoration(
        color: isDark ? tokens.cardBg : const Color(0xFFFFFFFF),
        borderRadius: BorderRadius.circular(12),
        border: Border.all(color: tokens.border),
        boxShadow: const [
          BoxShadow(
            color: Color(0x1C000000),
            blurRadius: 18,
            offset: Offset(0, 6),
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
                onPressed: widget.onClose,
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
                : local.signalTlsError
                ? '证书未受信任'
                : (unconfiguredSignal ? '未配置' : '未连接'),
            valueColor: local.signalConnected
                ? tokens.onlineGreen
                : local.signalTlsError
                ? tokens.warning
                : tokens.danger,
            trailing: !local.signalConnected
                ? ShadButton.outline(
                    size: ShadButtonSize.sm,
                    height: 24,
                    padding: const EdgeInsets.symmetric(horizontal: 8),
                    onPressed: local.signalTlsError
                        ? () {
                            final navContext = Navigator.of(
                              context,
                              rootNavigator: true,
                            ).context;
                            widget.onClose();
                            showServerCertificateDialog(navContext);
                          }
                        : (unconfiguredSignal &&
                              widget.onOpenNetworkSettings != null
                          ? () {
                              widget.onClose();
                              widget.onOpenNetworkSettings!();
                            }
                          : ctrl.reconnectSignal),
                    child: Text(
                      local.signalTlsError
                          ? '查看证书'
                          : (unconfiguredSignal &&
                                widget.onOpenNetworkSettings != null
                            ? '配置'
                            : '重连'),
                      style: const TextStyle(fontSize: 11),
                    ),
                  )
                : (local.selfHosted
                    ? ShadButton.outline(
                        size: ShadButtonSize.sm,
                        height: 24,
                        padding: const EdgeInsets.symmetric(horizontal: 8),
                        onPressed: () {
                          final navContext = Navigator.of(
                            context,
                            rootNavigator: true,
                          ).context;
                          widget.onClose();
                          showServerCertificateDialog(navContext);
                        },
                        child: const Text('证书', style: TextStyle(fontSize: 11)),
                      )
                    : null),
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
              valueColor: perms.screenRecording
                  ? tokens.onlineGreen
                  : tokens.warning,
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
              valueColor: perms.accessibility
                  ? tokens.onlineGreen
                  : tokens.warning,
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
            value: local.password.isEmpty
                ? '—'
                : (_showPassword ? local.password : '••••••••'),
            onToggleVisible: local.password.isEmpty
                ? null
                : () => setState(() => _showPassword = !_showPassword),
            visible: _showPassword,
            onCopy: local.password.isEmpty
                ? null
                : () {
                    Clipboard.setData(ClipboardData(text: local.password));
                    ctrl.emitToast('已复制访问密码');
                  },
          ),
          if (!state.mobileViewer && local.lanPassword.isNotEmpty) ...[
            const SizedBox(height: 6),
            _CopyFieldRow(
              label: '局域网密码',
              value: _showLanPassword ? local.lanPassword : '••••••••',
              onToggleVisible: () =>
                  setState(() => _showLanPassword = !_showLanPassword),
              visible: _showLanPassword,
              onCopy: () {
                Clipboard.setData(ClipboardData(text: local.lanPassword));
                ctrl.emitToast('已复制局域网直连密码');
              },
            ),
          ],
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
              widget.onClose();
              widget.onOpenTrusted();
            },
            leading: Icon(
              LucideIcons.shieldCheck,
              size: 14,
              color: tokens.brandBlue,
            ),
            child: Text(
              '受信任设备 (${state.snapshot.trustedDevices.length})',
              style: const TextStyle(fontSize: 12),
            ),
          ),
        ],
      ),
    );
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
    this.onToggleVisible,
    this.visible = false,
  });

  final String label;
  final String value;
  final VoidCallback? onCopy;
  final VoidCallback? onToggleVisible;
  final bool visible;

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
        if (onToggleVisible != null)
          ShadButton.ghost(
            size: ShadButtonSize.sm,
            height: 24,
            padding: const EdgeInsets.symmetric(horizontal: 6),
            onPressed: onToggleVisible,
            child: Icon(
              visible ? LucideIcons.eye : LucideIcons.eyeOff,
              size: 13,
              color: tokens.textMuted,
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

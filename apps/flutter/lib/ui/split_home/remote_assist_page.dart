import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../theme/farlink_theme.dart';

/// Remote Assist page faithfully matching `07-remote-assist.png`:
/// - Upper card `本设备`: toggle + large tabular ID + verify mode dropdown +
///   large tabular code + eye/gear + `复制并分享` soft button
/// - Lower card `远控伙伴设备`: subtitle + rounded ID input with history chevron + `连接` button
class RemoteAssistPage extends ConsumerStatefulWidget {
  const RemoteAssistPage({
    super.key,
    required this.onConnectPartner,
    required this.onOpenSecuritySettings,
    required this.onOpenLanConnect,
  });

  final void Function(String partnerId) onConnectPartner;
  final VoidCallback onOpenSecuritySettings;
  final VoidCallback onOpenLanConnect;

  @override
  ConsumerState<RemoteAssistPage> createState() => _RemoteAssistPageState();
}

class _RemoteAssistPageState extends ConsumerState<RemoteAssistPage> {
  final _partnerCtrl = TextEditingController();
  final _historyPopoverCtrl = ShadPopoverController();
  final _verifyPopoverCtrl = ShadPopoverController();
  bool _showPassword = true;

  static const _verifyModes = ['仅使用临时验证码', '使用固定访问密码', '两者皆可'];

  @override
  void dispose() {
    _partnerCtrl.dispose();
    _historyPopoverCtrl.dispose();
    _verifyPopoverCtrl.dispose();
    super.dispose();
  }

  String _formatId(String id) {
    if (id.length == 9) {
      return '${id.substring(0, 3)} ${id.substring(3, 6)} ${id.substring(6)}';
    }
    return id.isEmpty ? '000 000 000' : id;
  }

  @override
  Widget build(BuildContext context) {
    final state = ref.watch(farlinkControllerProvider);
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final tokens = FarlinkTokens.of(context);
    final local = state.snapshot.local;
    final canConnect = _partnerCtrl.text.replaceAll(' ', '').trim().isNotEmpty;
    final recentIds = state.snapshot.devices
        .where((d) => !d.lan && d.id.isNotEmpty)
        .toList();

    return SingleChildScrollView(
      padding: state.mobileViewer
          ? const EdgeInsets.all(16)
          : const EdgeInsets.fromLTRB(38, 26, 38, 36),
      child: Center(
        child: ConstrainedBox(
          constraints: const BoxConstraints(maxWidth: 760),
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: [
              if (!state.mobileViewer) ...[
                // Upper Card: 本设备
                Container(
                  padding: const EdgeInsets.all(22),
                  decoration: BoxDecoration(
                    color: tokens.cardBg,
                    borderRadius: BorderRadius.circular(10),
                    border: Border.all(color: tokens.border),
                  ),
                  child: Column(
                    crossAxisAlignment: CrossAxisAlignment.stretch,
                    children: [
                      Row(
                        children: [
                          Text(
                            '本设备',
                            style: TextStyle(
                              fontSize: 16,
                              fontWeight: FontWeight.w600,
                              color: tokens.textPrimary,
                            ),
                          ),
                          const Spacer(),
                          Text(
                            '允许他人远程协助',
                            style: TextStyle(
                              fontSize: 13,
                              color: tokens.textPrimary,
                            ),
                          ),
                          const SizedBox(width: 10),
                          ShadSwitch(
                            enabled: state.snapshot.coreLoaded,
                            value: state.allowRemoteAssist,
                            onChanged: ctrl.setAllowRemoteAssist,
                          ),
                        ],
                      ),
                      Container(
                        height: 1,
                        margin: const EdgeInsets.symmetric(vertical: 16),
                        color: tokens.separator,
                      ),
                      Row(
                        crossAxisAlignment: CrossAxisAlignment.start,
                        children: [
                          // Left: 本设备 ID
                          Expanded(
                            flex: 4,
                            child: Column(
                              crossAxisAlignment: CrossAxisAlignment.start,
                              children: [
                                Text(
                                  '本设备 ID',
                                  style: TextStyle(
                                    fontSize: 12.5,
                                    color: tokens.textSecondary,
                                  ),
                                ),
                                const SizedBox(height: 10),
                                Text(
                                  _formatId(local.deviceId),
                                  style: TextStyle(
                                    fontSize: 22,
                                    fontWeight: FontWeight.w600,
                                    letterSpacing: 0.6,
                                    fontFeatures: const [
                                      FontFeature.tabularFigures(),
                                    ],
                                    color: tokens.textPrimary,
                                  ),
                                ),
                              ],
                            ),
                          ),
                          // Right: 验证方式 + 临时码 + 眼睛/齿轮 + 复制并分享
                          Expanded(
                            flex: 6,
                            child: Column(
                              crossAxisAlignment: CrossAxisAlignment.start,
                              children: [
                                Row(
                                  children: [
                                    Text(
                                      '验证方式：',
                                      style: TextStyle(
                                        fontSize: 12.5,
                                        color: tokens.textSecondary,
                                      ),
                                    ),
                                    ShadPopover(
                                      controller: _verifyPopoverCtrl,
                                      anchor: const ShadAnchorAuto(
                                        offset: Offset(0, 4),
                                      ),
                                      popover: (_) => Container(
                                        width: 170,
                                        padding: const EdgeInsets.symmetric(
                                          vertical: 4,
                                        ),
                                        decoration: BoxDecoration(
                                          color: tokens.workspaceBg,
                                          borderRadius: BorderRadius.circular(
                                            8,
                                          ),
                                          border: Border.all(
                                            color: tokens.border,
                                          ),
                                        ),
                                        child: Column(
                                          mainAxisSize: MainAxisSize.min,
                                          children: [
                                            for (
                                              var i = 0;
                                              i < _verifyModes.length;
                                              i++
                                            )
                                              GestureDetector(
                                                onTap: () {
                                                  ctrl.setVerifyMode(i);
                                                  _verifyPopoverCtrl.hide();
                                                },
                                                child: Container(
                                                  height: 30,
                                                  padding:
                                                      const EdgeInsets.symmetric(
                                                        horizontal: 10,
                                                      ),
                                                  alignment:
                                                      Alignment.centerLeft,
                                                  child: Text(
                                                    _verifyModes[i],
                                                    style: TextStyle(
                                                      fontSize: 12,
                                                      fontWeight:
                                                          state.verifyModeIndex ==
                                                              i
                                                          ? FontWeight.w600
                                                          : FontWeight.w400,
                                                      color:
                                                          state.verifyModeIndex ==
                                                              i
                                                          ? tokens.brandBlue
                                                          : tokens.textPrimary,
                                                    ),
                                                  ),
                                                ),
                                              ),
                                          ],
                                        ),
                                      ),
                                      child: GestureDetector(
                                        onTap: _verifyPopoverCtrl.toggle,
                                        child: MouseRegion(
                                          cursor: SystemMouseCursors.click,
                                          child: Row(
                                            mainAxisSize: MainAxisSize.min,
                                            children: [
                                              Text(
                                                _verifyModes[state
                                                    .verifyModeIndex],
                                                style: TextStyle(
                                                  fontSize: 12.5,
                                                  fontWeight: FontWeight.w500,
                                                  color: tokens.textPrimary,
                                                ),
                                              ),
                                              const SizedBox(width: 4),
                                              Container(
                                                width: 18,
                                                height: 18,
                                                decoration: BoxDecoration(
                                                  color: tokens.softButtonBg,
                                                  borderRadius:
                                                      BorderRadius.circular(4),
                                                ),
                                                child: Icon(
                                                  LucideIcons.chevronsUpDown,
                                                  size: 11,
                                                  color: tokens.textSecondary,
                                                ),
                                              ),
                                            ],
                                          ),
                                        ),
                                      ),
                                    ),
                                  ],
                                ),
                                const SizedBox(height: 10),
                                Row(
                                  children: [
                                    Expanded(
                                      child: Text(
                                        local.password.isEmpty
                                            ? '••••••••'
                                            : (_showPassword
                                                  ? local.password
                                                  : '••••••••'),
                                        style: TextStyle(
                                          fontSize: 22,
                                          fontWeight: FontWeight.w600,
                                          letterSpacing: 0.8,
                                          fontFeatures: const [
                                            FontFeature.tabularFigures(),
                                          ],
                                          color: tokens.textPrimary,
                                        ),
                                      ),
                                    ),
                                    _SubtleIconBtn(
                                      icon: _showPassword
                                          ? LucideIcons.eye
                                          : LucideIcons.eyeOff,
                                      onTap: () => setState(
                                        () => _showPassword = !_showPassword,
                                      ),
                                    ),
                                    const SizedBox(width: 4),
                                    _SubtleIconBtn(
                                      icon: LucideIcons.settings,
                                      onTap: widget.onOpenSecuritySettings,
                                    ),
                                    const SizedBox(width: 10),
                                    _SoftActionButton(
                                      label: '复制并分享',
                                      onTap: () {
                                        final text =
                                            '设备 ID: ${_formatId(local.deviceId)}\n访问密码: ${local.password}';
                                        Clipboard.setData(
                                          ClipboardData(text: text),
                                        );
                                        ctrl.emitToast('已复制设备 ID 与访问密码');
                                      },
                                    ),
                                  ],
                                ),
                                const SizedBox(height: 4),
                                Text(
                                  '每次远控结束刷新',
                                  style: TextStyle(
                                    fontSize: 11.5,
                                    color: tokens.textMuted,
                                  ),
                                ),
                              ],
                            ),
                          ),
                        ],
                      ),
                    ],
                  ),
                ),

                const SizedBox(height: 22),
              ],

              // Lower Card: 远控伙伴设备
              Container(
                padding: const EdgeInsets.all(22),
                decoration: BoxDecoration(
                  color: tokens.cardBg,
                  borderRadius: BorderRadius.circular(10),
                  border: Border.all(color: tokens.border),
                ),
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    Text(
                      '远控伙伴设备',
                      style: TextStyle(
                        fontSize: 16,
                        fontWeight: FontWeight.w600,
                        color: tokens.textPrimary,
                      ),
                    ),
                    const SizedBox(height: 6),
                    Text(
                      '通过其他设备的【设备 ID】及【访问密码】启动远程控制',
                      style: TextStyle(
                        fontSize: 12.5,
                        color: tokens.textSecondary,
                      ),
                    ),
                    Container(
                      height: 1,
                      margin: const EdgeInsets.symmetric(vertical: 16),
                      color: tokens.separator,
                    ),
                    Text(
                      '伙伴的设备 ID',
                      style: TextStyle(
                        fontSize: 12.5,
                        color: tokens.textSecondary,
                      ),
                    ),
                    const SizedBox(height: 10),
                    Row(
                      children: [
                        Flexible(
                          child: ConstrainedBox(
                            constraints: const BoxConstraints(maxWidth: 260),
                            child: ShadPopover(
                              controller: _historyPopoverCtrl,
                              anchor: const ShadAnchorAuto(
                                offset: Offset(0, 6),
                              ),
                              popover: (_) => Container(
                                width: 260,
                                padding: const EdgeInsets.symmetric(
                                  vertical: 4,
                                ),
                                decoration: BoxDecoration(
                                  color: tokens.workspaceBg,
                                  borderRadius: BorderRadius.circular(8),
                                  border: Border.all(color: tokens.border),
                                ),
                                child: recentIds.isEmpty
                                    ? Padding(
                                        padding: const EdgeInsets.all(10),
                                        child: Text(
                                          '暂无历史设备',
                                          style: TextStyle(
                                            fontSize: 12,
                                            color: tokens.textMuted,
                                          ),
                                        ),
                                      )
                                    : Column(
                                        mainAxisSize: MainAxisSize.min,
                                        children: [
                                          for (final d in recentIds)
                                            GestureDetector(
                                              onTap: () {
                                                _partnerCtrl.text = d.id;
                                                setState(() {});
                                                _historyPopoverCtrl.hide();
                                              },
                                              child: Container(
                                                height: 34,
                                                padding:
                                                    const EdgeInsets.symmetric(
                                                      horizontal: 10,
                                                    ),
                                                alignment: Alignment.centerLeft,
                                                child: Row(
                                                  children: [
                                                    Expanded(
                                                      child: Text(
                                                        d.displayName,
                                                        overflow: TextOverflow
                                                            .ellipsis,
                                                        style: TextStyle(
                                                          fontSize: 12.5,
                                                          color: tokens
                                                              .textPrimary,
                                                        ),
                                                      ),
                                                    ),
                                                    Text(
                                                      d.id,
                                                      style: TextStyle(
                                                        fontSize: 11.5,
                                                        color: tokens.textMuted,
                                                      ),
                                                    ),
                                                  ],
                                                ),
                                              ),
                                            ),
                                        ],
                                      ),
                              ),
                              child: ShadInput(
                                controller: _partnerCtrl,
                                placeholder: const Text('请输入设备 ID'),
                                onChanged: (_) => setState(() {}),
                                onSubmitted: (v) {
                                  final id = v.replaceAll(' ', '').trim();
                                  if (id.isNotEmpty) {
                                    widget.onConnectPartner(id);
                                  }
                                },
                                trailing: GestureDetector(
                                  onTap: _historyPopoverCtrl.toggle,
                                  child: MouseRegion(
                                    cursor: SystemMouseCursors.click,
                                    child: Container(
                                      width: 22,
                                      height: 22,
                                      decoration: BoxDecoration(
                                        color: tokens.softButtonBg,
                                        borderRadius: BorderRadius.circular(5),
                                      ),
                                      child: Icon(
                                        LucideIcons.chevronDown,
                                        size: 13,
                                        color: tokens.textSecondary,
                                      ),
                                    ),
                                  ),
                                ),
                              ),
                            ),
                          ),
                        ),
                        const SizedBox(width: 14),
                        GestureDetector(
                          onTap: canConnect
                              ? () => widget.onConnectPartner(
                                  _partnerCtrl.text.replaceAll(' ', '').trim(),
                                )
                              : null,
                          child: MouseRegion(
                            cursor: canConnect
                                ? SystemMouseCursors.click
                                : MouseCursor.defer,
                            child: Container(
                              height: 36,
                              padding: const EdgeInsets.symmetric(
                                horizontal: 26,
                              ),
                              alignment: Alignment.center,
                              decoration: BoxDecoration(
                                color: canConnect
                                    ? tokens.brandBlue
                                    : tokens.softButtonBg,
                                borderRadius: BorderRadius.circular(8),
                              ),
                              child: Text(
                                '连接',
                                style: TextStyle(
                                  fontSize: 13,
                                  fontWeight: FontWeight.w500,
                                  color: canConnect
                                      ? const Color(0xFFFFFFFF)
                                      : tokens.textMuted,
                                ),
                              ),
                            ),
                          ),
                        ),
                        const SizedBox(width: 10),
                        _SoftActionButton(
                          label: 'IP 直连',
                          onTap: widget.onOpenLanConnect,
                        ),
                      ],
                    ),
                  ],
                ),
              ),
            ],
          ),
        ),
      ),
    );
  }
}

class _SubtleIconBtn extends StatelessWidget {
  const _SubtleIconBtn({required this.icon, required this.onTap});

  final IconData icon;
  final VoidCallback onTap;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return GestureDetector(
      onTap: onTap,
      child: MouseRegion(
        cursor: SystemMouseCursors.click,
        child: Padding(
          padding: const EdgeInsets.all(5),
          child: Icon(icon, size: 15, color: tokens.textMuted),
        ),
      ),
    );
  }
}

class _SoftActionButton extends StatefulWidget {
  const _SoftActionButton({required this.label, required this.onTap});

  final String label;
  final VoidCallback onTap;

  @override
  State<_SoftActionButton> createState() => _SoftActionButtonState();
}

class _SoftActionButtonState extends State<_SoftActionButton> {
  bool _hovered = false;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return MouseRegion(
      cursor: SystemMouseCursors.click,
      onEnter: (_) => setState(() => _hovered = true),
      onExit: (_) => setState(() => _hovered = false),
      child: GestureDetector(
        onTap: widget.onTap,
        child: Container(
          height: 34,
          padding: const EdgeInsets.symmetric(horizontal: 14),
          alignment: Alignment.center,
          decoration: BoxDecoration(
            color: _hovered ? tokens.softButtonHoverBg : tokens.softButtonBg,
            borderRadius: BorderRadius.circular(8),
          ),
          child: Text(
            widget.label,
            style: TextStyle(
              fontSize: 12.5,
              fontWeight: FontWeight.w500,
              color: tokens.textPrimary,
            ),
          ),
        ),
      ),
    );
  }
}

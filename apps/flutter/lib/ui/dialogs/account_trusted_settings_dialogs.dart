import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../theme/farlink_theme.dart';

/// Account Login / Register / Auto-Mesh Sync Dialog.
class AccountDialog extends ConsumerStatefulWidget {
  const AccountDialog({super.key});

  @override
  ConsumerState<AccountDialog> createState() => _AccountDialogState();
}

class _AccountDialogState extends ConsumerState<AccountDialog> {
  bool _registerMode = false;
  final _inviteCtrl = TextEditingController();
  final _userCtrl = TextEditingController();
  final _passCtrl = TextEditingController();
  final _totpCtrl = TextEditingController();

  @override
  void dispose() {
    _inviteCtrl.dispose();
    _userCtrl.dispose();
    _passCtrl.dispose();
    _totpCtrl.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final state = ref.watch(farlinkControllerProvider);
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final acct = state.snapshot.account;
    final tokens = FarlinkTokens.of(context);

    if (acct.signedIn) {
      return ShadDialog(
        title: Text(acct.username),
        actions: [
          ShadButton.outline(
            size: ShadButtonSize.sm,
            onPressed: acct.busy ? null : ctrl.accountSync,
            child: Text(acct.busy ? '同步中…' : '立即同步'),
          ),
          ShadButton.destructive(
            size: ShadButtonSize.sm,
            onPressed: acct.busy
                ? null
                : () {
                    ctrl.accountLogout();
                    Navigator.of(context).pop();
                  },
            child: const Text('退出登录'),
          ),
          ShadButton(
            size: ShadButtonSize.sm,
            onPressed: () => Navigator.of(context).pop(),
            child: const Text('完成'),
          ),
        ],
        child: SizedBox(
          width: 420,
          child: Padding(
            padding: const EdgeInsets.symmetric(vertical: 10),
            child: Column(
              mainAxisSize: MainAxisSize.min,
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                Text(
                  '账号设备 (${acct.devices.length})',
                  style: TextStyle(
                    fontSize: 12,
                    fontWeight: FontWeight.w600,
                    color: tokens.textMuted,
                  ),
                ),
                const SizedBox(height: 8),
                if (acct.error.trim().isNotEmpty) ...[
                  Semantics(
                    liveRegion: true,
                    child: Text(
                      '账号操作出现过错误，设备列表可能未更新。',
                      style: TextStyle(fontSize: 12, color: tokens.warning),
                    ),
                  ),
                  const SizedBox(height: 8),
                ],
                if (acct.devices.isEmpty)
                  Padding(
                    padding: const EdgeInsets.symmetric(vertical: 16),
                    child: Center(
                      child: Text(
                        '暂无账号设备',
                        style: TextStyle(fontSize: 12, color: tokens.textMuted),
                      ),
                    ),
                  )
                else
                  ConstrainedBox(
                    constraints: const BoxConstraints(maxHeight: 240),
                    child: ListView.separated(
                      shrinkWrap: true,
                      itemCount: acct.devices.length,
                      separatorBuilder: (_, __) => const SizedBox(height: 6),
                      itemBuilder: (context, idx) {
                        final d = acct.devices[idx];
                        return Container(
                          padding: const EdgeInsets.symmetric(
                            horizontal: 10,
                            vertical: 8,
                          ),
                          decoration: BoxDecoration(
                            color: tokens.cardBg,
                            borderRadius: BorderRadius.circular(8),
                            border: Border.all(color: tokens.border),
                          ),
                          child: Row(
                            children: [
                              Container(
                                width: 7,
                                height: 7,
                                decoration: BoxDecoration(
                                  shape: BoxShape.circle,
                                  color: d.online
                                      ? tokens.onlineGreen
                                      : tokens.textMuted,
                                ),
                              ),
                              const SizedBox(width: 8),
                              Expanded(
                                child: Column(
                                  crossAxisAlignment: CrossAxisAlignment.start,
                                  children: [
                                    Text(
                                      d.name.isNotEmpty ? d.name : d.deviceId,
                                      style: TextStyle(
                                        fontSize: 12.5,
                                        fontWeight: FontWeight.w600,
                                        color: tokens.textPrimary,
                                      ),
                                    ),
                                    Text(
                                      '${d.deviceId} · ${d.platform}',
                                      style: TextStyle(
                                        fontSize: 11,
                                        color: tokens.textMuted,
                                      ),
                                    ),
                                  ],
                                ),
                              ),
                              ShadButton.ghost(
                                size: ShadButtonSize.sm,
                                onPressed: () =>
                                    ctrl.accountRevokeDevice(d.deviceId),
                                child: Icon(
                                  LucideIcons.trash2,
                                  size: 14,
                                  color: tokens.danger,
                                ),
                              ),
                            ],
                          ),
                        );
                      },
                    ),
                  ),
              ],
            ),
          ),
        ),
      );
    }

    return ShadDialog(
      title: Text(_registerMode ? '注册账号' : '登录账号'),
      actions: [
        ShadButton.ghost(
          size: ShadButtonSize.sm,
          onPressed: () => setState(() => _registerMode = !_registerMode),
          child: Text(_registerMode ? '返回登录' : '注册新账号'),
        ),
        const SizedBox(width: 4),
        ShadButton.outline(
          size: ShadButtonSize.sm,
          onPressed: () => Navigator.of(context).pop(),
          child: const Text('取消'),
        ),
        ShadButton(
          size: ShadButtonSize.sm,
          onPressed: acct.busy
              ? null
              : () {
                  if (_registerMode) {
                    ctrl.accountRegister(
                      _inviteCtrl.text,
                      _userCtrl.text,
                      _passCtrl.text,
                    );
                  } else {
                    ctrl.accountLogin(
                      _userCtrl.text,
                      _passCtrl.text,
                      _totpCtrl.text,
                    );
                  }
                },
          child: Text(acct.busy ? '提交中…' : (_registerMode ? '注册' : '登录')),
        ),
      ],
      child: SizedBox(
        width: 360,
        child: Padding(
          padding: const EdgeInsets.symmetric(vertical: 10),
          child: Column(
            mainAxisSize: MainAxisSize.min,
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: [
              if (_registerMode) ...[
                ShadInput(
                  controller: _inviteCtrl,
                  placeholder: const Text('邀请码'),
                ),
                const SizedBox(height: 8),
              ],
              ShadInput(
                controller: _userCtrl,
                autofocus: true,
                placeholder: const Text('用户名'),
              ),
              const SizedBox(height: 8),
              ShadInput(
                controller: _passCtrl,
                obscureText: true,
                placeholder: const Text('密码'),
              ),
              if (!_registerMode && acct.totpRequired) ...[
                const SizedBox(height: 8),
                ShadInput(
                  controller: _totpCtrl,
                  placeholder: const Text('双因素验证码 (TOTP)'),
                ),
              ],
              if (acct.error.isNotEmpty) ...[
                const SizedBox(height: 10),
                Text(
                  acct.error,
                  style: TextStyle(fontSize: 12, color: tokens.danger),
                ),
              ],
            ],
          ),
        ),
      ),
    );
  }
}

class TrustedDevicesDialog extends ConsumerWidget {
  const TrustedDevicesDialog({super.key});

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final state = ref.watch(farlinkControllerProvider);
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final tokens = FarlinkTokens.of(context);
    final list = state.snapshot.trustedDevices;

    return ShadDialog(
      title: const Text('受信任设备'),
      actions: [
        ShadButton(
          size: ShadButtonSize.sm,
          onPressed: () => Navigator.of(context).pop(),
          child: const Text('完成'),
        ),
      ],
      child: SizedBox(
        width: 440,
        child: Padding(
          padding: const EdgeInsets.symmetric(vertical: 10),
          child: Column(
            mainAxisSize: MainAxisSize.min,
            children: [
              Row(
                children: [
                  Expanded(
                    child: Text(
                      '仅允许受信任设备连接本机',
                      style: TextStyle(
                        fontSize: 13,
                        fontWeight: FontWeight.w500,
                        color: tokens.textPrimary,
                      ),
                    ),
                  ),
                  ShadSwitch(
                    value: state.snapshot.local.trustedDevicesOnly,
                    onChanged: ctrl.setTrustedOnly,
                  ),
                ],
              ),
              const SizedBox(height: 12),
              if (list.isEmpty)
                Padding(
                  padding: const EdgeInsets.symmetric(vertical: 20),
                  child: Text(
                    '暂无受信任设备',
                    style: TextStyle(fontSize: 12, color: tokens.textMuted),
                  ),
                )
              else
                ConstrainedBox(
                  constraints: const BoxConstraints(maxHeight: 260),
                  child: ListView.separated(
                    shrinkWrap: true,
                    itemCount: list.length,
                    separatorBuilder: (_, __) => const SizedBox(height: 6),
                    itemBuilder: (context, idx) {
                      final td = list[idx];
                      return Container(
                        padding: const EdgeInsets.symmetric(
                          horizontal: 10,
                          vertical: 8,
                        ),
                        decoration: BoxDecoration(
                          color: tokens.cardBg,
                          borderRadius: BorderRadius.circular(8),
                          border: Border.all(color: tokens.border),
                        ),
                        child: Row(
                          children: [
                            Expanded(
                              child: Column(
                                crossAxisAlignment: CrossAxisAlignment.start,
                                children: [
                                  Row(
                                    children: [
                                      Text(
                                        td.name.isNotEmpty
                                            ? td.name
                                            : td.deviceId,
                                        style: TextStyle(
                                          fontSize: 12.5,
                                          fontWeight: FontWeight.w600,
                                          color: tokens.textPrimary,
                                        ),
                                      ),
                                      const SizedBox(width: 6),
                                      ShadBadge.secondary(
                                        child: Text(
                                          td.source == 'account' ? '账号' : '手动',
                                          style: const TextStyle(fontSize: 10),
                                        ),
                                      ),
                                    ],
                                  ),
                                  Text(
                                    td.fingerprint,
                                    overflow: TextOverflow.ellipsis,
                                    style: TextStyle(
                                      fontSize: 11,
                                      color: tokens.textMuted,
                                    ),
                                  ),
                                ],
                              ),
                            ),
                            if (td.source != 'account')
                              ShadButton.ghost(
                                size: ShadButtonSize.sm,
                                onPressed: () =>
                                    ctrl.removeTrustedDevice(td.publicKey),
                                child: Icon(
                                  LucideIcons.trash2,
                                  size: 14,
                                  color: tokens.danger,
                                ),
                              ),
                          ],
                        ),
                      );
                    },
                  ),
                ),
            ],
          ),
        ),
      ),
    );
  }
}

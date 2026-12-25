import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../widgets/form_dialog.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../core/server_certificate.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/home_icon.dart';
import 'server_certificate_dialog.dart';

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
  String? _validationError;

  @override
  void dispose() {
    _inviteCtrl.dispose();
    _userCtrl.dispose();
    _passCtrl.dispose();
    _totpCtrl.dispose();
    super.dispose();
  }

  void _openNetworkSettings(FarlinkController ctrl) {
    Navigator.of(context).pop();
    ctrl.openSettings(tab: 3);
  }

  Future<void> _openCertDialog(
    FarlinkController ctrl,
    String host,
    int port, {
    bool retrySyncAfterTrust = false,
  }) async {
    final trusted = await showServerCertificateDialog(
      context,
      host: host,
      port: port,
    );
    if (!mounted || !trusted) return;
    setState(() => _validationError = null);
    if (retrySyncAfterTrust) {
      ctrl.accountSync();
    }
  }

  void _submit(FarlinkController ctrl, bool serverConfigured) {
    if (!serverConfigured) {
      setState(() => _validationError = '请先配置自建信令服务器后再进行账号操作。');
      return;
    }
    final user = _userCtrl.text.trim();
    final pass = _passCtrl.text;
    if (_registerMode && _inviteCtrl.text.trim().isEmpty) {
      setState(() => _validationError = '请输入管理员提供的邀请码。');
      return;
    }
    if (user.isEmpty || pass.isEmpty) {
      setState(() => _validationError = '请输入用户名和密码。');
      return;
    }
    setState(() => _validationError = null);
    if (_registerMode) {
      ctrl.accountRegister(_inviteCtrl.text, user, pass);
    } else {
      ctrl.accountLogin(user, pass, _totpCtrl.text);
    }
  }

  @override
  Widget build(BuildContext context) {
    final state = ref.watch(farlinkControllerProvider);
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final local = state.snapshot.local;
    final acct = state.snapshot.account;
    final tokens = FarlinkTokens.of(context);

    final activeHost = acct.serverHost.isNotEmpty
        ? acct.serverHost
        : local.serverHost;
    final activePort = acct.serverPort > 0
        ? acct.serverPort
        : (local.serverPort > 0 ? local.serverPort : 9099);
    final serverConfigured = activeHost.isNotEmpty;
    final needsCertTrust =
        serverConfigured &&
        (local.signalTlsError ||
            acct.tlsError ||
            acct.errorCode == 'tls_cert_error');
    final friendlyError = localizeAccountError(
      errorCode: acct.errorCode,
      rawError: acct.error,
      tlsError: acct.tlsError,
    );

    if (acct.signedIn) {
      return ShadDialog(
        closeIcon: const HomeDialogClose(),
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
          width: 440,
          child: Padding(
            padding: const EdgeInsets.symmetric(vertical: 10),
            child: Column(
              mainAxisSize: MainAxisSize.min,
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                _AccountServerBar(
                  tokens: tokens,
                  local: local,
                  host: activeHost,
                  port: activePort,
                  needsCertTrust: needsCertTrust,
                  onConfigureServer: () => _openNetworkSettings(ctrl),
                  onInspectCert: () => _openCertDialog(
                    ctrl,
                    activeHost,
                    activePort,
                    retrySyncAfterTrust: true,
                  ),
                ),
                const SizedBox(height: 12),
                Text(
                  '账号设备 (${acct.devices.length})',
                  style: TextStyle(
                    fontSize: 12,
                    fontWeight: FontWeight.w600,
                    color: tokens.textMuted,
                  ),
                ),
                const SizedBox(height: 8),
                if (friendlyError.isNotEmpty) ...[
                  Semantics(
                    liveRegion: true,
                    child: Container(
                      padding: const EdgeInsets.all(10),
                      decoration: BoxDecoration(
                        color: (needsCertTrust ? tokens.warning : tokens.danger)
                            .withValues(alpha: 0.10),
                        borderRadius: farlinkFieldRadius,
                        border: Border.all(
                          color:
                              (needsCertTrust ? tokens.warning : tokens.danger)
                                  .withValues(alpha: 0.35),
                        ),
                      ),
                      child: Row(
                        children: [
                          Expanded(
                            child: Text(
                              needsCertTrust
                                  ? friendlyError
                                  : '账号操作出现过错误，设备列表可能未更新。',
                              style: TextStyle(
                                fontSize: 12,
                                color: tokens.textPrimary,
                              ),
                            ),
                          ),
                          if (needsCertTrust) ...[
                            const SizedBox(width: 8),
                            ShadButton(
                              size: ShadButtonSize.sm,
                              onPressed: () => _openCertDialog(
                                ctrl,
                                activeHost,
                                activePort,
                                retrySyncAfterTrust: true,
                              ),
                              child: const Text('查看证书'),
                            ),
                          ],
                        ],
                      ),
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
                            borderRadius: farlinkFieldRadius,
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
                                child: HomeIcon(
                                  HomeGlyph.delete,
                                  size: 17,
                                  semanticLabel: '移除账号设备',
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

    final valid = !acct.busy && serverConfigured && !needsCertTrust &&
        _userCtrl.text.trim().isNotEmpty && _passCtrl.text.isNotEmpty &&
        (_registerMode ? _inviteCtrl.text.trim().isNotEmpty :
            !acct.totpRequired || _totpCtrl.text.trim().isNotEmpty);
    void changed(String _) => setState(() => _validationError = null);
    return FormDialog(
      title: Text(_registerMode ? '注册账号' : '登录账号'),
      actions: [
        ShadButton.ghost(
          size: ShadButtonSize.sm,
          onPressed: () => setState(() {
            _registerMode = !_registerMode;
            _validationError = null;
          }),
          child: Text(_registerMode ? '返回登录' : '注册新账号'),
        ),
        ShadButton.outline(
          size: ShadButtonSize.sm,
          onPressed: () => Navigator.of(context).pop(),
          child: const Text('取消'),
        ),
        ShadButton(
          size: ShadButtonSize.sm,
          enabled: valid,
          backgroundColor: valid ? tokens.brandBlue : tokens.textMuted,
          onPressed: !valid
              ? null
              : () => _submit(ctrl, serverConfigured),
          child: Text(acct.busy ? '提交中…' : (_registerMode ? '注册' : '登录')),
        ),
      ],
      child: SizedBox(
        width: 400,
        child: Padding(
          padding: const EdgeInsets.symmetric(vertical: 10),
          child: Column(
            mainAxisSize: MainAxisSize.min,
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: [
              _AccountServerBar(
                tokens: tokens,
                local: local,
                host: activeHost,
                port: activePort,
                needsCertTrust: needsCertTrust,
                onConfigureServer: () => _openNetworkSettings(ctrl),
                onInspectCert: () =>
                    _openCertDialog(ctrl, activeHost, activePort),
              ),
              const SizedBox(height: 12),
              if (!serverConfigured && acct.error.isEmpty) ...[
                Container(
                  padding: const EdgeInsets.all(12),
                  margin: const EdgeInsets.only(bottom: 12),
                  decoration: BoxDecoration(
                    color: tokens.cardBg,
                    borderRadius: farlinkPanelRadius,
                    border: Border.all(color: tokens.border),
                  ),
                  child: Column(
                    crossAxisAlignment: CrossAxisAlignment.start,
                    children: [
                      Text(
                        '尚未配置账号/信令服务器',
                        style: TextStyle(
                          fontSize: 13,
                          fontWeight: FontWeight.w600,
                          color: tokens.textPrimary,
                        ),
                      ),
                      const SizedBox(height: 4),
                      Text(
                        '请先在「网络设置」中填写自建服务器地址与端口并完成证书核对，随后即可登录或注册账号。',
                        style: TextStyle(
                          fontSize: 12,
                          color: tokens.textSecondary,
                          height: 1.4,
                        ),
                      ),
                      const SizedBox(height: 10),
                      ShadButton(
                        size: ShadButtonSize.sm,
                        onPressed: () => _openNetworkSettings(ctrl),
                        child: const Text('前往配置服务器'),
                      ),
                    ],
                  ),
                ),
              ],
              if (serverConfigured || acct.error.isNotEmpty) ...[
                if (needsCertTrust) ...[
                  Container(
                    padding: const EdgeInsets.all(10),
                    margin: const EdgeInsets.only(bottom: 12),
                    decoration: BoxDecoration(
                      color: tokens.warning.withValues(alpha: 0.10),
                      borderRadius: farlinkPanelRadius,
                      border: Border.all(
                        color: tokens.warning.withValues(alpha: 0.35),
                      ),
                    ),
                    child: Column(
                      crossAxisAlignment: CrossAxisAlignment.start,
                      children: [
                        Text(
                          '目标服务器 TLS 证书未受信任',
                          style: TextStyle(
                            fontSize: 12.5,
                            fontWeight: FontWeight.w600,
                            color: tokens.textPrimary,
                          ),
                        ),
                        const SizedBox(height: 4),
                        Text(
                          '请先查看 $activeHost:$activePort 的证书指纹并确认信任，之后即可正常登录与同步设备。',
                          style: TextStyle(
                            fontSize: 11.5,
                            color: tokens.textSecondary,
                            height: 1.4,
                          ),
                        ),
                        const SizedBox(height: 8),
                        ShadButton(
                          size: ShadButtonSize.sm,
                          onPressed: () =>
                              _openCertDialog(ctrl, activeHost, activePort),
                          child: const Text('查看并信任目标证书'),
                        ),
                      ],
                    ),
                  ),
                ],
                if (_registerMode) ...[
                  ShadInput(
                    controller: _inviteCtrl,
                  onChanged: changed,
                    placeholder: const Text('邀请码'),
                  ),
                  const SizedBox(height: 8),
                ],
                ShadInput(
                  controller: _userCtrl,
                  onChanged: changed,
                  autofocus: !needsCertTrust,
                  placeholder: const Text('用户名'),
                ),
                const SizedBox(height: 8),
                PasswordInput(
                  key: ValueKey(_registerMode),
                  controller: _passCtrl,
                  onChanged: changed,
                  placeholder: const Text('密码'),
                  onSubmitted: valid ? (_) => _submit(ctrl, serverConfigured) : null,
                ),
                if (!_registerMode && acct.totpRequired) ...[
                  const SizedBox(height: 8),
                  ShadInput(
                    controller: _totpCtrl,
                  onChanged: changed,
                    placeholder: const Text('双因素验证码 (TOTP)'),
                    onSubmitted: valid ? (_) => _submit(ctrl, serverConfigured) : null,
                  ),
                ],
                if (_validationError case final msg?) ...[
                  const SizedBox(height: 10),
                  Text(
                    msg,
                    style: TextStyle(fontSize: 12, color: tokens.danger),
                  ),
                ] else if (friendlyError.isNotEmpty && !needsCertTrust) ...[
                  const SizedBox(height: 10),
                  Text(
                    friendlyError,
                    style: TextStyle(fontSize: 12, color: tokens.danger),
                  ),
                ],
              ],
            ],
          ),
        ),
      ),
    );
  }
}

class _AccountServerBar extends StatelessWidget {
  const _AccountServerBar({
    required this.tokens,
    required this.local,
    required this.host,
    required this.port,
    required this.needsCertTrust,
    required this.onConfigureServer,
    required this.onInspectCert,
  });

  final FarlinkTokens tokens;
  final LocalDeviceState local;
  final String host;
  final int port;
  final bool needsCertTrust;
  final VoidCallback onConfigureServer;
  final VoidCallback onInspectCert;

  @override
  Widget build(BuildContext context) {
    final configured = host.isNotEmpty;
    final dotColor = !configured
        ? tokens.textMuted
        : needsCertTrust
        ? tokens.warning
        : local.signalConnected
        ? tokens.onlineGreen
        : tokens.danger;
    final statusLabel = !configured
        ? '未配置服务器'
        : needsCertTrust
        ? '证书未受信任'
        : local.signalConnected
        ? '已连接'
        : '未连接';

    return Container(
      padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 8),
      decoration: BoxDecoration(
        color: tokens.cardBg,
        borderRadius: farlinkFieldRadius,
        border: Border.all(color: tokens.border),
      ),
      child: Row(
        children: [
          Container(
            width: 7,
            height: 7,
            decoration: BoxDecoration(shape: BoxShape.circle, color: dotColor),
          ),
          const SizedBox(width: 8),
          Expanded(
            child: Text(
              configured ? '$host:$port · $statusLabel' : statusLabel,
              overflow: TextOverflow.ellipsis,
              style: TextStyle(fontSize: 12, color: tokens.textSecondary),
            ),
          ),
          if (configured)
            ShadButton.ghost(
              size: ShadButtonSize.sm,
              height: 24,
              padding: const EdgeInsets.symmetric(horizontal: 6),
              onPressed: onInspectCert,
              child: const Text('证书', style: TextStyle(fontSize: 11)),
            ),
          ShadButton.ghost(
            size: ShadButtonSize.sm,
            height: 24,
            padding: const EdgeInsets.symmetric(horizontal: 6),
            onPressed: onConfigureServer,
            child: const Text('切换', style: TextStyle(fontSize: 11)),
          ),
        ],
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
      closeIcon: const HomeDialogClose(),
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
                      return _TrustedDeviceTile(
                        device: td,
                        onRemove: td.source == 'account'
                            ? null
                            : () => ctrl.removeTrustedDevice(td.publicKey),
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

// Mobile viewers have no incoming connections or local host allowlist.
final _trustedPeersProvider = FutureProvider.autoDispose((ref) async {
  final (signedIn, _, _, _) = ref.watch(
    farlinkControllerProvider.select((state) {
      final account = state.snapshot.account;
      return (
        account.signedIn,
        account.username,
        account.serverHost,
        account.serverPort,
      );
    }),
  );
  if (!signedIn) return const <TrustedDeviceEntry>[];
  return ref
      .read(farlinkControllerProvider.notifier)
      .loadMobileTrustedDevices();
});

class MobileTrustedDevices extends ConsumerWidget {
  const MobileTrustedDevices({super.key});

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final tokens = FarlinkTokens.of(context);
    final signedIn = ref.watch(
      farlinkControllerProvider.select((s) => s.snapshot.account.signedIn),
    );
    final peers = signedIn ? ref.watch(_trustedPeersProvider) : null;
    Widget status(String text) => Padding(
      padding: const EdgeInsets.symmetric(vertical: 10),
      child: Text(
        text,
        style: TextStyle(fontSize: 13, color: tokens.textMuted),
      ),
    );
    return Padding(
      padding: const EdgeInsets.all(16),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Row(
            children: [
              Icon(
                LucideIcons.shieldCheck,
                size: 18,
                color: tokens.textPrimary,
              ),
              const SizedBox(width: 10),
              const Expanded(child: Text('受信任设备')),
              if (peers != null)
                ShadButton.ghost(
                  size: ShadButtonSize.sm,
                  enabled: !peers.isLoading,
                  onPressed: () => ref.invalidate(_trustedPeersProvider),
                  child: const Text('刷新'),
                ),
            ],
          ),
          const SizedBox(height: 8),
          if (peers == null)
            status('登录后查看受信任设备')
          else
            peers.when(
              skipLoadingOnRefresh: false,
              loading: () => status('正在加载…'),
              error: (_, _) => status('无法加载受信任设备'),
              data: (list) => list.isEmpty
                  ? status('暂无受信任设备')
                  : Column(
                      children: [
                        for (final device in list)
                          Padding(
                            padding: const EdgeInsets.only(bottom: 6),
                            child: _TrustedDeviceTile(device: device),
                          ),
                      ],
                    ),
            ),
        ],
      ),
    );
  }
}

class _TrustedDeviceTile extends StatelessWidget {
  const _TrustedDeviceTile({required this.device, this.onRemove});

  final TrustedDeviceEntry device;
  final VoidCallback? onRemove;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final td = device;
    return Container(
      padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 8),
      decoration: BoxDecoration(
        color: tokens.cardBg,
        borderRadius: farlinkFieldRadius,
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
                    Flexible(
                      child: Text(
                        td.name.isNotEmpty ? td.name : td.deviceId,
                        maxLines: 1,
                        overflow: TextOverflow.ellipsis,
                        style: TextStyle(
                          fontSize: 12.5,
                          fontWeight: FontWeight.w600,
                          color: tokens.textPrimary,
                        ),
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
                  td.fingerprint.isEmpty ? td.deviceId : td.fingerprint,
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(fontSize: 11, color: tokens.textMuted),
                ),
              ],
            ),
          ),
          if (onRemove != null)
            ShadButton.ghost(
              size: ShadButtonSize.sm,
              onPressed: onRemove,
              child: HomeIcon(
                HomeGlyph.delete,
                size: 17,
                color: tokens.danger,
                semanticLabel: '移除信任设备',
              ),
            ),
        ],
      ),
    );
  }
}

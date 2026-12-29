import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../core/server_certificate.dart';
import '../../theme/farlink_theme.dart';
import '../widgets/form_dialog.dart';
import '../widgets/home_icon.dart';
import '../widgets/mobile_page_route.dart';
import 'account_actions.dart';
import 'server_certificate_dialog.dart';

class AccountLoginDialog extends ConsumerStatefulWidget {
  const AccountLoginDialog({super.key, this.onConfigureServer});

  final VoidCallback? onConfigureServer;

  @override
  ConsumerState<AccountLoginDialog> createState() => _AccountLoginDialogState();
}

class _AccountLoginDialogState extends ConsumerState<AccountLoginDialog> {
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
    final local = state.snapshot.local;
    final acct = state.snapshot.account;
    if (acct.signedIn) {
      // Never pop a certificate dialog, another route or the underlying home.
      final route = ModalRoute.of(context);
      if (route != null && route.isCurrent && !route.isFirst) {
        WidgetsBinding.instance.addPostFrameCallback((_) {
          if (mounted &&
              route.isCurrent &&
              !route.isFirst &&
              ref.read(farlinkControllerProvider).snapshot.account.signedIn) {
            Navigator.of(context).pop();
          }
        });
      }
      return const SizedBox.shrink();
    }

    if (_registerMode) {
      // Mobile registration creates the account but requires a separate login.
      ref.listen(farlinkControllerProvider.select((s) => s.snapshot.account), (
        previous,
        next,
      ) {
        if (previous?.busy == true &&
            !next.busy &&
            !next.signedIn &&
            (next.totpRequired ||
                (next.error.isEmpty &&
                    next.errorCode.isEmpty &&
                    !next.tlsError))) {
          setState(() => _registerMode = false);
        }
      });
    }

    final tokens = FarlinkTokens.of(context);
    final (host: activeHost, port: activePort) = state.snapshot.accountServer;
    final serverConfigured = activeHost.isNotEmpty;
    final needsCertTrust = state.snapshot.accountNeedsTrust;
    final friendlyError = localizeAccountError(
      errorCode: acct.errorCode,
      rawError: acct.error,
      tlsError: acct.tlsError,
    );

    void configureServer() {
      Navigator.of(context).pop();
      if (widget.onConfigureServer != null) {
        widget.onConfigureServer!();
      } else {
        ctrl.openSettings(tab: 3);
      }
    }

    void inspectCertificate() {
      showServerCertificateDialog(context, host: activeHost, port: activePort);
    }

    final valid =
        !acct.busy &&
        serverConfigured &&
        !needsCertTrust &&
        _userCtrl.text.trim().isNotEmpty &&
        _passCtrl.text.isNotEmpty &&
        (_registerMode
            ? _inviteCtrl.text.trim().isNotEmpty
            : !acct.totpRequired || _totpCtrl.text.trim().isNotEmpty);
    void changed(String _) => setState(() {});
    void submit() {
      final latest = ref.read(farlinkControllerProvider);
      if (!valid ||
          latest.appLocked ||
          latest.snapshot.account.busy ||
          latest.snapshot.account.signedIn ||
          latest.snapshot.accountNeedsTrust ||
          latest.snapshot.accountServer != state.snapshot.accountServer) {
        return;
      }
      final user = _userCtrl.text.trim();
      final pass = _passCtrl.text;
      if (_registerMode) {
        ctrl.accountRegister(_inviteCtrl.text.trim(), user, pass);
      } else {
        ctrl.accountLogin(user, pass, _totpCtrl.text.trim());
      }
    }

    final title = _registerMode ? '注册账号' : '登录账号';
    final switchMode = ShadButton.ghost(
      size: ShadButtonSize.sm,
      enabled: !acct.busy,
      onPressed: () => setState(() {
        _registerMode = !_registerMode;
        _totpCtrl.clear();
      }),
      child: Text(_registerMode ? '返回登录' : '注册新账号'),
    );
    final submitButton = ShadButton(
      size: ShadButtonSize.sm,
      enabled: valid,
      backgroundColor: valid ? tokens.brandBlue : tokens.textMuted,
      onPressed: valid ? submit : null,
      child: Text(acct.busy ? '提交中…' : (_registerMode ? '注册' : '登录')),
    );
    final fields = Padding(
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
            onConfigureServer: configureServer,
            onInspectCert: inspectCertificate,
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
                    onPressed: configureServer,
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
                      onPressed: inspectCertificate,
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
              onSubmitted: valid ? (_) => submit() : null,
            ),
            if (!_registerMode && acct.totpRequired) ...[
              const SizedBox(height: 8),
              ShadInput(
                controller: _totpCtrl,
                onChanged: changed,
                placeholder: const Text('双因素验证码 (TOTP)'),
                onSubmitted: valid ? (_) => submit() : null,
              ),
            ],
            if (friendlyError.isNotEmpty && !needsCertTrust) ...[
              const SizedBox(height: 10),
              Text(
                friendlyError,
                style: TextStyle(fontSize: 12, color: tokens.danger),
              ),
            ],
          ],
        ],
      ),
    );
    if (state.mobileViewer) {
      return MobileSecondaryPageScaffold(
        title: title,
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            fields,
            submitButton,
            const SizedBox(height: 8),
            switchMode,
          ],
        ),
      );
    }
    return FormDialog(
      title: Text(title),
      actions: [
        switchMode,
        ShadButton.outline(
          size: ShadButtonSize.sm,
          onPressed: () => Navigator.of(context).pop(),
          child: const Text('取消'),
        ),
        submitButton,
      ],
      child: fields,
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

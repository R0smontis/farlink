import 'dart:async';

import 'package:flutter/material.dart' show SelectableText;
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/server_certificate.dart';
import '../../theme/farlink_theme.dart';

/// Shows the target server's TLS certificate details and lets the user decide
/// whether to trust it (or revoke an existing custom trust).
Future<bool> showServerCertificateDialog(
  BuildContext context, {
  String? host,
  int? port,
  ServerCertificateInfo? initialInfo,
}) async {
  final result = await showShadDialog<bool>(
    context: context,
    builder: (_) => ServerCertificateDialog(
      host: host,
      port: port,
      initialInfo: initialInfo,
    ),
  );
  return result == true;
}

class ServerCertificateDialog extends ConsumerStatefulWidget {
  const ServerCertificateDialog({
    super.key,
    this.host,
    this.port,
    this.initialInfo,
  });

  final String? host;
  final int? port;
  final ServerCertificateInfo? initialInfo;

  @override
  ConsumerState<ServerCertificateDialog> createState() =>
      _ServerCertificateDialogState();
}

class _ServerCertificateDialogState
    extends ConsumerState<ServerCertificateDialog> {
  ServerCertificateInfo? _info;
  bool _loading = false;
  bool _submitting = false;
  bool _showChain = false;
  String? _actionError;

  @override
  void initState() {
    super.initState();
    _info = widget.initialInfo;
    if (_info == null) {
      WidgetsBinding.instance.addPostFrameCallback((_) => _inspect());
    }
  }

  Future<void> _inspect() async {
    if (_loading || !mounted) return;
    setState(() {
      _loading = true;
      _actionError = null;
    });
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final result = await ctrl.inspectServerCertificate(
      host: widget.host,
      port: widget.port,
    );
    if (!mounted) return;
    setState(() {
      _info = result;
      _loading = false;
    });
  }

  Future<void> _trust() async {
    final info = _info;
    if (info == null || !info.canTrust || _submitting) return;
    setState(() {
      _submitting = true;
      _actionError = null;
    });
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final res = await ctrl.trustServerCertificate(info);
    if (!mounted) return;
    if (res.ok) {
      Navigator.of(context).pop(true);
      return;
    }
    setState(() {
      _submitting = false;
      _actionError = res.error.isNotEmpty ? res.error : '保存受信任证书失败';
    });
  }

  Future<void> _clearTrust() async {
    if (_submitting) return;
    setState(() {
      _submitting = true;
      _actionError = null;
    });
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final ok = await ctrl.clearTrustedServerCertificate();
    if (!mounted) return;
    setState(() => _submitting = false);
    if (ok) {
      await _inspect();
    } else {
      setState(() => _actionError = '移除证书信任失败');
    }
  }

  String _formatDate(String iso) {
    if (iso.isEmpty) return '—';
    return iso.replaceFirst('T', ' ').replaceFirst('Z', ' UTC');
  }

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final local = ref.watch(
      farlinkControllerProvider.select((s) => s.snapshot.local),
    );
    final info = _info;
    final displayHost =
        (info != null && info.host.isNotEmpty ? info.host : widget.host) ??
        local.serverHost;
    final displayPort =
        (info != null && info.port > 0 ? info.port : widget.port) ??
        (local.serverPort > 0 ? local.serverPort : 9099);

    final canRevoke =
        info != null &&
        info.ok &&
        info.trustedByCustomCa &&
        local.trustedServerCertManaged;

    return ShadDialog(
      title: const Text('服务器 TLS 证书'),
      description: Text(
        displayHost.isNotEmpty
            ? '目标服务器：$displayHost:$displayPort'
            : '查看目标服务器证书指纹并决定是否信任',
      ),
      actions: [
        if (canRevoke)
          ShadButton.destructive(
            size: ShadButtonSize.sm,
            onPressed: _loading || _submitting ? null : _clearTrust,
            child: const Text('移除信任'),
          ),
        ShadButton.outline(
          size: ShadButtonSize.sm,
          onPressed: _loading || _submitting ? null : _inspect,
          child: Text(_loading ? '检测中…' : '重新检测'),
        ),
        ShadButton.outline(
          size: ShadButtonSize.sm,
          onPressed: _submitting ? null : () => Navigator.of(context).pop(false),
          child: Text(info != null && info.trusted ? '关闭' : '取消'),
        ),
        if (info != null && info.canTrust)
          ShadButton(
            size: ShadButtonSize.sm,
            onPressed: _loading || _submitting ? null : _trust,
            child: Text(_submitting ? '正在保存…' : '信任此证书并连接'),
          ),
      ],
      child: SizedBox(
        width: 500,
        child: ConstrainedBox(
          constraints: const BoxConstraints(maxHeight: 520),
          child: SingleChildScrollView(
            padding: const EdgeInsets.symmetric(vertical: 10),
            child: Column(
              mainAxisSize: MainAxisSize.min,
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                if (_loading && info == null)
                  Padding(
                    padding: const EdgeInsets.symmetric(vertical: 28),
                    child: Column(
                      mainAxisSize: MainAxisSize.min,
                      children: [
                        Icon(
                          LucideIcons.shield,
                          size: 26,
                          color: tokens.textMuted,
                        ),
                        const SizedBox(height: 10),
                        Text(
                          '正在获取目标服务器证书…',
                          style: TextStyle(
                            fontSize: 13,
                            color: tokens.textSecondary,
                          ),
                        ),
                      ],
                    ),
                  )
                else if (info == null || !info.ok) ...[
                  _StatusBanner(
                    icon: LucideIcons.shieldAlert,
                    color: tokens.danger,
                    title: '无法获取服务器证书',
                    subtitle: info == null
                        ? '请确认服务器地址与端口后再试。'
                        : '${describeCertificateErrorCode(info.verifyErrorCode)}${info.verifyErrorDetail.isNotEmpty ? '\n${info.verifyErrorDetail}' : ''}',
                  ),
                ] else ...[
                  _buildStatusBanner(tokens, info),
                  const SizedBox(height: 12),
                  _FingerprintCard(
                    tokens: tokens,
                    fingerprint: info.sha256Fingerprint,
                    onCopy: () {
                      Clipboard.setData(
                        ClipboardData(text: info.sha256Fingerprint),
                      );
                      ctrl.emitToast('已复制证书 SHA-256 指纹');
                    },
                  ),
                  const SizedBox(height: 12),
                  Container(
                    padding: const EdgeInsets.all(12),
                    decoration: BoxDecoration(
                      color: tokens.cardBg,
                      borderRadius: BorderRadius.circular(10),
                      border: Border.all(color: tokens.border),
                    ),
                    child: Column(
                      crossAxisAlignment: CrossAxisAlignment.stretch,
                      children: [
                        _MetaRow(
                          tokens: tokens,
                          label: '颁发给',
                          value: info.subjectCn.isNotEmpty
                              ? info.subjectCn
                              : info.subject,
                          secondary: info.subject != info.subjectCn &&
                                  info.subject.isNotEmpty
                              ? info.subject
                              : null,
                        ),
                        _MetaRow(
                          tokens: tokens,
                          label: '颁发者',
                          value: info.issuerCn.isNotEmpty
                              ? info.issuerCn
                              : info.issuer,
                          secondary: info.issuer != info.issuerCn &&
                                  info.issuer.isNotEmpty
                              ? info.issuer
                              : null,
                        ),
                        _MetaRow(
                          tokens: tokens,
                          label: '有效期',
                          value:
                              '${_formatDate(info.notBefore)} 至 ${_formatDate(info.notAfter)}',
                          valueColor: (info.isExpired || info.isNotYetValid)
                              ? tokens.danger
                              : null,
                        ),
                        _MetaRow(
                          tokens: tokens,
                          label: '适用地址 (SAN)',
                          value: _formatSans(info),
                          valueColor:
                              info.hostnameMatched ? null : tokens.danger,
                        ),
                        if (info.serialNumber.isNotEmpty)
                          _MetaRow(
                            tokens: tokens,
                            label: '序列号',
                            value: info.serialNumber,
                            monospace: true,
                          ),
                      ],
                    ),
                  ),
                  if (info.chain.length > 1) ...[
                    const SizedBox(height: 10),
                    GestureDetector(
                      onTap: () => setState(() => _showChain = !_showChain),
                      child: Row(
                        children: [
                          Icon(
                            _showChain
                                ? LucideIcons.chevronDown
                                : LucideIcons.chevronRight,
                            size: 14,
                            color: tokens.textMuted,
                          ),
                          const SizedBox(width: 4),
                          Text(
                            '证书链详情（共 ${info.chain.length} 级）',
                            style: TextStyle(
                              fontSize: 12,
                              fontWeight: FontWeight.w500,
                              color: tokens.textSecondary,
                            ),
                          ),
                        ],
                      ),
                    ),
                    if (_showChain) ...[
                      const SizedBox(height: 8),
                      for (var i = 0; i < info.chain.length; i++)
                        Padding(
                          padding: EdgeInsets.only(
                            bottom: i + 1 < info.chain.length ? 6 : 0,
                          ),
                          child: _ChainEntryTile(
                            tokens: tokens,
                            index: i,
                            entry: info.chain[i],
                          ),
                        ),
                    ],
                  ],
                  if (info.canTrust) ...[
                    const SizedBox(height: 10),
                    Text(
                      '确认信任后，本机将仅为 $displayHost:$displayPort 持久化该证书，并立即重新连接信令与账号服务。请确保 SHA-256 指纹与服务器管理员提供的一致。',
                      style: TextStyle(
                        fontSize: 11.5,
                        color: tokens.textMuted,
                        height: 1.45,
                      ),
                    ),
                  ],
                ],
                if (_actionError != null) ...[
                  const SizedBox(height: 10),
                  Text(
                    _actionError!,
                    style: TextStyle(fontSize: 12, color: tokens.danger),
                  ),
                ],
              ],
            ),
          ),
        ),
      ),
    );
  }

  Widget _buildStatusBanner(FarlinkTokens tokens, ServerCertificateInfo info) {
    if (info.trustedBySystem) {
      return _StatusBanner(
        icon: LucideIcons.shieldCheck,
        color: tokens.onlineGreen,
        title: '证书已受系统信任',
        subtitle: '该服务器证书由系统受信任的证书颁发机构签发，无需额外配置。',
      );
    }
    if (info.trustedByCustomCa || info.trusted) {
      return _StatusBanner(
        icon: LucideIcons.shieldCheck,
        color: tokens.onlineGreen,
        title: '已信任此自建服务器证书',
        subtitle: '信令连接与账号登录均会使用该受信任证书进行 TLS 校验。',
      );
    }
    if (info.hasHardSecurityWarning) {
      final reason = !info.hostnameMatched
          ? '证书中的域名/IP（SAN）与目标地址 ${info.host} 不匹配。为防止中间人攻击，无法直接信任此证书，请在服务端重新签发包含正确 IP 或域名的证书。'
          : info.isExpired
          ? '该服务器证书已过期，请在服务端更新证书后再连接。'
          : '该服务器证书尚未到生效时间，请检查本机与服务器系统时间。';
      return _StatusBanner(
        icon: LucideIcons.shieldAlert,
        color: tokens.danger,
        title: describeCertificateErrorCode(info.verifyErrorCode),
        subtitle: reason,
      );
    }
    return _StatusBanner(
      icon: LucideIcons.shield,
      color: tokens.warning,
      title: describeCertificateErrorCode(info.verifyErrorCode),
      subtitle: '自建服务器常使用自签名或私有 CA 证书。请核对下方 SHA-256 指纹与服务器一致后再点击信任。',
    );
  }

  String _formatSans(ServerCertificateInfo info) {
    final items = <String>[
      ...info.sanDns.map((d) => 'DNS:$d'),
      ...info.sanIps.map((ip) => 'IP:$ip'),
    ];
    if (items.isEmpty) return '无 SAN（仅 Subject CN）';
    return items.join(', ');
  }
}

class _StatusBanner extends StatelessWidget {
  const _StatusBanner({
    required this.icon,
    required this.color,
    required this.title,
    required this.subtitle,
  });

  final IconData icon;
  final Color color;
  final String title;
  final String subtitle;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return Container(
      padding: const EdgeInsets.all(12),
      decoration: BoxDecoration(
        color: color.withValues(alpha: 0.10),
        borderRadius: BorderRadius.circular(10),
        border: Border.all(color: color.withValues(alpha: 0.35)),
      ),
      child: Row(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Padding(
            padding: const EdgeInsets.only(top: 1),
            child: Icon(icon, size: 18, color: color),
          ),
          const SizedBox(width: 10),
          Expanded(
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Text(
                  title,
                  style: TextStyle(
                    fontSize: 13,
                    fontWeight: FontWeight.w600,
                    color: tokens.textPrimary,
                  ),
                ),
                const SizedBox(height: 3),
                Text(
                  subtitle,
                  style: TextStyle(
                    fontSize: 12,
                    color: tokens.textSecondary,
                    height: 1.4,
                  ),
                ),
              ],
            ),
          ),
        ],
      ),
    );
  }
}

class _FingerprintCard extends StatelessWidget {
  const _FingerprintCard({
    required this.tokens,
    required this.fingerprint,
    required this.onCopy,
  });

  final FarlinkTokens tokens;
  final String fingerprint;
  final VoidCallback onCopy;

  @override
  Widget build(BuildContext context) {
    return Container(
      padding: const EdgeInsets.fromLTRB(12, 10, 8, 10),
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
                'SHA-256 指纹',
                style: TextStyle(
                  fontSize: 11.5,
                  fontWeight: FontWeight.w600,
                  color: tokens.textMuted,
                ),
              ),
              const Spacer(),
              ShadButton.ghost(
                size: ShadButtonSize.sm,
                height: 24,
                padding: const EdgeInsets.symmetric(horizontal: 6),
                onPressed: fingerprint.isEmpty ? null : onCopy,
                child: Row(
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    Icon(LucideIcons.copy, size: 12, color: tokens.textMuted),
                    const SizedBox(width: 4),
                    Text(
                      '复制',
                      style: TextStyle(fontSize: 11, color: tokens.textMuted),
                    ),
                  ],
                ),
              ),
            ],
          ),
          const SizedBox(height: 4),
          SelectableText(
            fingerprint.isEmpty ? '—' : fingerprint,
            style: TextStyle(
              fontSize: 11.5,
              fontFamily: 'monospace',
              height: 1.45,
              color: tokens.textPrimary,
            ),
          ),
        ],
      ),
    );
  }
}

class _MetaRow extends StatelessWidget {
  const _MetaRow({
    required this.tokens,
    required this.label,
    required this.value,
    this.secondary,
    this.valueColor,
    this.monospace = false,
  });

  final FarlinkTokens tokens;
  final String label;
  final String value;
  final String? secondary;
  final Color? valueColor;
  final bool monospace;

  @override
  Widget build(BuildContext context) {
    return Padding(
      padding: const EdgeInsets.symmetric(vertical: 4),
      child: Row(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          SizedBox(
            width: 100,
            child: Text(
              label,
              style: TextStyle(fontSize: 12, color: tokens.textMuted),
            ),
          ),
          Expanded(
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                SelectableText(
                  value.isEmpty ? '—' : value,
                  style: TextStyle(
                    fontSize: 12,
                    fontFamily: monospace ? 'monospace' : null,
                    fontWeight: FontWeight.w500,
                    color: valueColor ?? tokens.textPrimary,
                  ),
                ),
                if (secondary != null)
                  Padding(
                    padding: const EdgeInsets.only(top: 1),
                    child: SelectableText(
                      secondary!,
                      style: TextStyle(fontSize: 11, color: tokens.textMuted),
                    ),
                  ),
              ],
            ),
          ),
        ],
      ),
    );
  }
}

class _ChainEntryTile extends StatelessWidget {
  const _ChainEntryTile({
    required this.tokens,
    required this.index,
    required this.entry,
  });

  final FarlinkTokens tokens;
  final int index;
  final ServerCertificateChainEntry entry;

  @override
  Widget build(BuildContext context) {
    final role = index == 0
        ? '服务器证书'
        : entry.isCa
        ? 'CA 证书 #$index'
        : '中间证书 #$index';
    return Container(
      padding: const EdgeInsets.all(10),
      decoration: BoxDecoration(
        color: tokens.cardBg,
        borderRadius: BorderRadius.circular(8),
        border: Border.all(color: tokens.border),
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Row(
            children: [
              Text(
                '$role · ${entry.subjectCn.isNotEmpty ? entry.subjectCn : '未知主题'}',
                style: TextStyle(
                  fontSize: 12,
                  fontWeight: FontWeight.w600,
                  color: tokens.textPrimary,
                ),
              ),
            ],
          ),
          const SizedBox(height: 3),
          Text(
            '颁发者：${entry.issuerCn.isNotEmpty ? entry.issuerCn : '—'}',
            style: TextStyle(fontSize: 11, color: tokens.textSecondary),
          ),
          if (entry.sha256Fingerprint.isNotEmpty) ...[
            const SizedBox(height: 2),
            SelectableText(
              'SHA-256: ${entry.sha256Fingerprint}',
              style: TextStyle(
                fontSize: 10.5,
                fontFamily: 'monospace',
                color: tokens.textMuted,
              ),
            ),
          ],
        ],
      ),
    );
  }
}

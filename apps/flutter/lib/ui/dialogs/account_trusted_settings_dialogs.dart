import 'dart:io';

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
                  '已同步设备 (${acct.devices.length})',
                  style: TextStyle(
                    fontSize: 12,
                    fontWeight: FontWeight.w600,
                    color: tokens.textMuted,
                  ),
                ),
                const SizedBox(height: 8),
                if (acct.devices.isEmpty)
                  Padding(
                    padding: const EdgeInsets.symmetric(vertical: 16),
                    child: Center(
                      child: Text(
                        '暂无同步设备',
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

/// Settings window faithfully matching `02-settings-general.png`..`05-settings-network.png`:
/// Centered 4-icon top tab strip (`常规` / `安全` / `键盘` / `网络`), hairline divider,
/// and grouped `#F8F8F8` cards with inset separators and pale-blue keycap chips.
class SettingsDialog extends ConsumerStatefulWidget {
  const SettingsDialog({super.key, this.initialTab = 0});

  final int initialTab;

  @override
  ConsumerState<SettingsDialog> createState() => _SettingsDialogState();
}

class _SettingsDialogState extends ConsumerState<SettingsDialog> {
  late int _tab = widget.initialTab;
  late final _hostCtrl = TextEditingController(
    text: ref.read(farlinkControllerProvider).snapshot.local.serverHost,
  );
  late final _portCtrl = TextEditingController(
    text: '${ref.read(farlinkControllerProvider).snapshot.local.serverPort}',
  );
  late bool _selfHosted = ref
      .read(farlinkControllerProvider)
      .snapshot
      .local
      .selfHosted;
  late bool _trustedOnly = ref
      .read(farlinkControllerProvider)
      .snapshot
      .local
      .trustedDevicesOnly;
  late final _receivePath = TextEditingController(
    text: ref
        .read(farlinkControllerProvider)
        .snapshot
        .local
        .fileTransferSavePath,
  );
  late bool _savePreviews = ref
      .read(farlinkControllerProvider)
      .snapshot
      .local
      .saveRemotePreviews;
  late bool _privacyOnConnect = ref
      .read(farlinkControllerProvider)
      .snapshot
      .local
      .privacyOnConnect;
  String? _error;

  Future<void> _openReceiveDirectory() async {
    final path = _receivePath.text.trim();
    if (path.isEmpty || !await Directory(path).exists()) {
      if (mounted) setState(() => _error = '接收目录不存在');
      return;
    }
    final (program, args) = Platform.isWindows
        ? ('explorer.exe', [path])
        : Platform.isMacOS
        ? ('open', [path])
        : ('xdg-open', [path]);
    try {
      await Process.start(program, args, mode: ProcessStartMode.detached);
    } on ProcessException {
      if (mounted) setState(() => _error = '无法打开接收目录');
    }
  }

  @override
  void dispose() {
    _hostCtrl.dispose();
    _portCtrl.dispose();
    _receivePath.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final tokens = FarlinkTokens.of(context);
    final state = ref.watch(farlinkControllerProvider);

    const tabs = [
      (LucideIcons.settings, '常规'),
      (LucideIcons.lock, '安全'),
      (LucideIcons.keyboard, '键盘'),
      (LucideIcons.globe, '网络'),
    ];

    return ShadDialog(
      title: const Center(child: Text('设置')),
      actions: [
        ShadButton.outline(
          size: ShadButtonSize.sm,
          onPressed: () => Navigator.of(context).pop(),
          child: const Text('关闭'),
        ),
        ShadButton(
          size: ShadButtonSize.sm,
          onPressed: () async {
            final old = state.snapshot.local;
            final host = _hostCtrl.text.trim();
            final port = int.tryParse(_portCtrl.text.trim());
            if (_selfHosted &&
                (host.isEmpty || port == null || port < 1 || port > 65535)) {
              setState(() => _error = '请填写信令地址和有效端口');
              return;
            }
            final path = _receivePath.text.trim();
            if (!state.mobileViewer &&
                path.isNotEmpty &&
                !await Directory(path).exists()) {
              if (mounted) setState(() => _error = '接收目录不存在');
              return;
            }
            if (!context.mounted) return;
            final endpointChanged =
                _selfHosted != old.selfHosted ||
                _selfHosted &&
                    (host != old.serverHost || port != old.serverPort);
            final patch = <String, dynamic>{
              if (endpointChanged) ...{
                'self_hosted': _selfHosted,
                'server_host': host,
                'server_port': port ?? 9092,
              },
              if (!state.mobileViewer) ...{
                if (_trustedOnly != old.trustedDevicesOnly)
                  'trusted_devices_only': _trustedOnly,
                if (_savePreviews != old.saveRemotePreviews)
                  'save_remote_previews': _savePreviews,
                if (_privacyOnConnect != old.privacyOnConnect)
                  'privacy_on_connect': _privacyOnConnect,
                if (path != old.fileTransferSavePath)
                  'file_transfer_save_path': path,
              },
            };
            final saved = patch.isEmpty || await ctrl.updateSettings(patch);
            if (!saved && mounted) setState(() => _error = '无法保存设置');
            if (saved && context.mounted) Navigator.of(context).pop();
          },
          child: const Text('保存'),
        ),
      ],
      child: SizedBox(
        width: 560,
        child: Column(
          mainAxisSize: MainAxisSize.min,
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            if (_error case final error?)
              Text(error, style: TextStyle(color: tokens.danger)),
            // Centered 4-icon tab bar (`02-settings-general.png`)
            Row(
              mainAxisAlignment: MainAxisAlignment.center,
              children: [
                for (var i = 0; i < tabs.length; i++)
                  Padding(
                    padding: const EdgeInsets.symmetric(horizontal: 10),
                    child: GestureDetector(
                      onTap: () => setState(() => _tab = i),
                      child: MouseRegion(
                        cursor: SystemMouseCursors.click,
                        child: Container(
                          width: 72,
                          padding: const EdgeInsets.symmetric(vertical: 8),
                          decoration: BoxDecoration(
                            color: _tab == i
                                ? tokens.workspaceBg
                                : const Color(0x00000000),
                            borderRadius: BorderRadius.circular(10),
                            border: _tab == i
                                ? Border.all(color: tokens.border)
                                : null,
                            boxShadow: _tab == i
                                ? const [
                                    BoxShadow(
                                      color: Color(0x12000000),
                                      blurRadius: 6,
                                      offset: Offset(0, 2),
                                    ),
                                  ]
                                : null,
                          ),
                          child: Column(
                            mainAxisSize: MainAxisSize.min,
                            children: [
                              Icon(
                                tabs[i].$1,
                                size: 20,
                                color: _tab == i
                                    ? tokens.brandBlue
                                    : tokens.textMuted,
                              ),
                              const SizedBox(height: 4),
                              Text(
                                tabs[i].$2,
                                style: TextStyle(
                                  fontSize: 12,
                                  fontWeight: _tab == i
                                      ? FontWeight.w600
                                      : FontWeight.w400,
                                  color: _tab == i
                                      ? tokens.brandBlue
                                      : tokens.textSecondary,
                                ),
                              ),
                            ],
                          ),
                        ),
                      ),
                    ),
                  ),
              ],
            ),
            Container(
              height: 1,
              margin: const EdgeInsets.symmetric(vertical: 14),
              color: tokens.separator,
            ),
            ConstrainedBox(
              constraints: const BoxConstraints(maxHeight: 380),
              child: SingleChildScrollView(
                child: switch (_tab) {
                  0 => _buildGeneralTab(tokens),
                  1 => _buildSecurityTab(tokens, state, ctrl),
                  2 => _buildKeyboardTab(tokens),
                  _ => _buildNetworkTab(tokens),
                },
              ),
            ),
          ],
        ),
      ),
    );
  }

  Widget _buildGeneralTab(FarlinkTokens tokens) {
    final mobile = ref.watch(
      farlinkControllerProvider.select((value) => value.mobileViewer),
    );
    if (mobile) return const SizedBox.shrink();
    return Column(
      children: [
        _SettingsCard(
          children: [
            Padding(
              padding: const EdgeInsets.all(12),
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  const Text('文件接收目录'),
                  const SizedBox(height: 6),
                  Row(
                    children: [
                      Expanded(
                        child: ShadInput(
                          controller: _receivePath,
                          placeholder: const Text('默认目录'),
                        ),
                      ),
                      const SizedBox(width: 6),
                      ShadButton.ghost(
                        onPressed: _openReceiveDirectory,
                        child: const Text('打开'),
                      ),
                    ],
                  ),
                ],
              ),
            ),
            _SettingsSwitchRow(
              title: '保存远端桌面预览图',
              subtitle: '在设备首页卡片展示最近一次断开时的屏幕缩略图。',
              value: _savePreviews,
              onChanged: (v) => setState(() => _savePreviews = v),
            ),
          ],
        ),
      ],
    );
  }

  Widget _buildSecurityTab(
    FarlinkTokens tokens,
    FarlinkAppState state,
    FarlinkController ctrl,
  ) {
    return Column(
      children: [
        _SettingsCard(
          children: [
            _SettingsSwitchRow(
              title: '允许他人远程协助',
              value: state.allowRemoteAssist,
              enabled: state.snapshot.coreLoaded,
              onChanged: ctrl.setAllowRemoteAssist,
            ),
            _SettingsSwitchRow(
              title: '仅允许受信任设备连接',
              subtitle: '开启后，未配对且未通过账号同步信任的设备无法接入本机。',
              value: _trustedOnly,
              onChanged: (v) => setState(() => _trustedOnly = v),
            ),
          ],
        ),
        const SizedBox(height: 12),
        _SettingsCard(
          children: [
            _SettingsSwitchRow(
              title: '被控时自动开启隐私屏',
              subtitle: '连接建立后隐藏本机显示内容，保护本地操作隐私。',
              value: _privacyOnConnect,
              onChanged: (v) => setState(() => _privacyOnConnect = v),
            ),
          ],
        ),
      ],
    );
  }

  Widget _buildKeyboardTab(FarlinkTokens tokens) {
    const shortcuts = [
      ('切换全屏显示', ['⌃', '⌥', '↵']),
      ('切换下一块显示器', ['⌃', '⌥', 'N']),
      ('切换观看 / 操作模式', ['⌃', '⌥', 'V']),
    ];

    return Column(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        Text(
          '功能快捷键',
          style: TextStyle(
            fontSize: 12.5,
            fontWeight: FontWeight.w600,
            color: tokens.textSecondary,
          ),
        ),
        const SizedBox(height: 8),
        _SettingsCard(
          children: [
            for (final (label, keys) in shortcuts)
              Padding(
                padding: const EdgeInsets.symmetric(
                  horizontal: 14,
                  vertical: 11,
                ),
                child: Row(
                  children: [
                    Expanded(
                      child: Text(
                        label,
                        style: TextStyle(
                          fontSize: 13,
                          color: tokens.textPrimary,
                        ),
                      ),
                    ),
                    for (final k in keys)
                      Container(
                        margin: const EdgeInsets.only(left: 5),
                        padding: const EdgeInsets.symmetric(
                          horizontal: 8,
                          vertical: 3,
                        ),
                        decoration: BoxDecoration(
                          color: tokens.keycapBg,
                          borderRadius: BorderRadius.circular(6),
                        ),
                        child: Text(
                          k,
                          style: TextStyle(
                            fontSize: 12,
                            fontWeight: FontWeight.w600,
                            color: tokens.keycapText,
                          ),
                        ),
                      ),
                  ],
                ),
              ),
          ],
        ),
      ],
    );
  }

  Widget _buildNetworkTab(FarlinkTokens tokens) {
    return _SettingsCard(
      children: [
        _SettingsSwitchRow(
          title: '使用自建信令服务器',
          value: _selfHosted,
          onChanged: (v) => setState(() => _selfHosted = v),
        ),
        if (_selfHosted)
          Padding(
            padding: const EdgeInsets.fromLTRB(14, 10, 14, 14),
            child: Row(
              children: [
                Expanded(
                  flex: 3,
                  child: ShadInput(
                    controller: _hostCtrl,
                    placeholder: const Text('服务器地址'),
                  ),
                ),
                const SizedBox(width: 8),
                Expanded(
                  child: ShadInput(
                    controller: _portCtrl,
                    placeholder: const Text('端口'),
                  ),
                ),
              ],
            ),
          ),
      ],
    );
  }
}

class _SettingsCard extends StatelessWidget {
  const _SettingsCard({required this.children});
  final List<Widget> children;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return Container(
      decoration: BoxDecoration(
        color: tokens.cardBg,
        borderRadius: BorderRadius.circular(10),
        border: Border.all(color: tokens.border),
      ),
      child: Column(
        children: [
          for (var i = 0; i < children.length; i++) ...[
            if (i > 0)
              Container(
                height: 1,
                margin: const EdgeInsets.symmetric(horizontal: 14),
                color: tokens.separator,
              ),
            children[i],
          ],
        ],
      ),
    );
  }
}

class _SettingsSwitchRow extends StatelessWidget {
  const _SettingsSwitchRow({
    required this.title,
    required this.value,
    required this.onChanged,
    this.enabled = true,
    this.subtitle,
  });

  final String title;
  final String? subtitle;
  final bool value;
  final bool enabled;
  final ValueChanged<bool> onChanged;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return Padding(
      padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 12),
      child: Row(
        crossAxisAlignment: CrossAxisAlignment.center,
        children: [
          Expanded(
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Text(
                  title,
                  style: TextStyle(fontSize: 13.5, color: tokens.textPrimary),
                ),
                if (subtitle != null) ...[
                  const SizedBox(height: 3),
                  Text(
                    subtitle!,
                    style: TextStyle(fontSize: 11.5, color: tokens.textMuted),
                  ),
                ],
              ],
            ),
          ),
          const SizedBox(width: 12),
          ShadSwitch(value: value, enabled: enabled, onChanged: onChanged),
        ],
      ),
    );
  }
}

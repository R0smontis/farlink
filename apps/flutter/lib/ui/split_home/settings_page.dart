import 'package:flutter/foundation.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart' show CaptureSleepProtection;
import '../../core/signaling_binding.dart';
import '../../theme/farlink_theme.dart';
import '../dialogs/signaling_binding_dialog.dart';
import '../session/control_center_menu.dart'
    show fullscreenToolbarShortcut, windowedSmallWindowShortcut;
import 'receive_directory_setting.dart';

/// Unified Windows-style embedded Settings page (`13-win-settings-general.png` &
/// `14-win-settings-security.png` + `04-settings-keyboard.png` / `05-settings-network.png`).
class SettingsPage extends ConsumerStatefulWidget {
  const SettingsPage({super.key, this.initialTab = 0});

  final int initialTab;

  @override
  ConsumerState<SettingsPage> createState() => _SettingsPageState();
}

class _SettingsPageState extends ConsumerState<SettingsPage> {
  // General tab local UI-stub states (backend pending)
  bool _autoLaunch = true;
  bool _autoUpdate = true;
  bool _dragFloatWindow = true;
  bool _clipboardAssistDetect = true;

  // Security tab local UI-stub states (backend pending)
  bool _allowSameAccount = true;
  bool _allowFileTransferInAssist = true;
  bool _clientLockEnabled = false;
  bool _clientLockExpanded = false;
  int _clientLockTimeoutIdx = 1;
  final _clientLockPassCtrl = TextEditingController();

  // Network tab local UI-stub states (backend pending)
  int _proxyMode = 0; // 0=不使用代理, 1=跟随系统代理, 2=HTTP, 3=SOCKS5
  final _proxyHostCtrl = TextEditingController();
  final _proxyPortCtrl = TextEditingController();

  // Existing Farlink-backed states
  late final TextEditingController _hostCtrl;
  late final TextEditingController _portCtrl;
  late bool _selfHosted;
  late final ScrollController _scrollCtrl = ScrollController();
  String? _error;

  @override
  void initState() {
    super.initState();
    final local = ref.read(farlinkControllerProvider).snapshot.local;
    _hostCtrl = TextEditingController(text: local.serverHost);
    _portCtrl = TextEditingController(text: '${local.serverPort}');
    _selfHosted = local.selfHosted;
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (mounted &&
          ref.read(farlinkControllerProvider).settingsTab != widget.initialTab) {
        ref
            .read(farlinkControllerProvider.notifier)
            .setSettingsTab(widget.initialTab);
      }
    });
  }

  @override
  void dispose() {
    _scrollCtrl.dispose();
    _clientLockPassCtrl.dispose();
    _proxyHostCtrl.dispose();
    _proxyPortCtrl.dispose();
    _hostCtrl.dispose();
    _portCtrl.dispose();
    super.dispose();
  }

  bool _wakeSharingSaving = false;

  Future<void> _saveWakeSharing(FarlinkController ctrl, bool enabled) async {
    if (_wakeSharingSaving) return;
    setState(() => _wakeSharingSaving = true);
    try {
      await ctrl.setShareLanWakeMac(enabled);
    } finally {
      if (mounted) setState(() => _wakeSharingSaving = false);
    }
  }

  Future<void> _saveSelfHosted(FarlinkController ctrl) async {
    final host = _hostCtrl.text.trim();
    final port = int.tryParse(_portCtrl.text.trim());
    if (_selfHosted &&
        (host.isEmpty || port == null || port < 1 || port > 65535)) {
      setState(() => _error = '请填写有效的信令服务器地址与端口（1–65535）');
      return;
    }
    setState(() => _error = null);
    await ctrl.updateSettings({
      'self_hosted': _selfHosted,
      'server_host': host,
      'server_port': port ?? 9092,
    });
  }

  Future<void> _importBinding(FarlinkController ctrl) async {
    final endpoint = await showShadDialog<SignalingBinding>(
      context: context,
      builder: (_) => const SignalingBindingDialog(),
    );
    if (!mounted || endpoint == null) return;
    final ok = await ctrl.bindSignalingServer(endpoint);
    if (!mounted || !ok) return;
    setState(() {
      _selfHosted = true;
      _hostCtrl.text = endpoint.serverHost;
      _portCtrl.text = '${endpoint.port}';
      _error = null;
    });
  }

  @override
  Widget build(BuildContext context) {
    final state = ref.watch(farlinkControllerProvider);
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final tokens = FarlinkTokens.of(context);
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    final tab = state.settingsTab.clamp(0, 3);
    const tabs = ['常规', '安全', '键盘', '网络'];

    return ColoredBox(
      color: isDark ? tokens.workspaceBg : const Color(0xFFFAFAFA),
      child: Align(
        alignment: Alignment.topCenter,
        child: SingleChildScrollView(
          controller: _scrollCtrl,
          padding: const EdgeInsets.fromLTRB(32, 22, 32, 32),
          child: ConstrainedBox(
            constraints: const BoxConstraints(maxWidth: 780),
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                Text(
                  '设置',
                  style: TextStyle(
                    fontSize: 22,
                    fontWeight: FontWeight.w700,
                    color: tokens.textPrimary,
                  ),
                ),
                const SizedBox(height: 16),
                Row(
                  children: [
                    for (var i = 0; i < tabs.length; i++)
                      Padding(
                        padding: const EdgeInsets.only(right: 26),
                        child: MouseRegion(
                          cursor: SystemMouseCursors.click,
                          child: GestureDetector(
                            behavior: HitTestBehavior.opaque,
                            onTap: () {
                              setState(() => _error = null);
                              ctrl.setSettingsTab(i);
                              if (_scrollCtrl.hasClients) {
                                _scrollCtrl.jumpTo(0);
                              }
                            },
                            child: Column(
                              mainAxisSize: MainAxisSize.min,
                              children: [
                                Text(
                                  tabs[i],
                                  style: TextStyle(
                                    fontSize: 13.5,
                                    fontWeight: tab == i
                                        ? FontWeight.w600
                                        : FontWeight.w400,
                                    color: tab == i
                                        ? tokens.textPrimary
                                        : tokens.textSecondary,
                                  ),
                                ),
                                const SizedBox(height: 6),
                                AnimatedContainer(
                                  duration: const Duration(milliseconds: 140),
                                  width: 20,
                                  height: 2.5,
                                  decoration: BoxDecoration(
                                    color: tab == i
                                        ? tokens.brandBlue
                                        : const Color(0x00000000),
                                    borderRadius: BorderRadius.circular(2),
                                  ),
                                ),
                              ],
                            ),
                          ),
                        ),
                      ),
                  ],
                ),
                const SizedBox(height: 14),
                if (_error case final error?)
                  Padding(
                    padding: const EdgeInsets.only(bottom: 10),
                    child: Container(
                      padding: const EdgeInsets.symmetric(
                        horizontal: 12,
                        vertical: 8,
                      ),
                      decoration: BoxDecoration(
                        color: tokens.danger.withValues(alpha: 0.1),
                        borderRadius: BorderRadius.circular(8),
                        border: Border.all(
                          color: tokens.danger.withValues(alpha: 0.35),
                        ),
                      ),
                      child: Text(
                        error,
                        style: TextStyle(fontSize: 12.5, color: tokens.danger),
                      ),
                    ),
                  ),
                switch (tab) {
                  0 => _buildGeneralTab(tokens, state, ctrl, isDark),
                  1 => _buildSecurityTab(tokens, state, ctrl, isDark),
                  2 => _buildKeyboardTab(tokens, state.mobileViewer, isDark),
                  _ => _buildNetworkTab(tokens, state, ctrl, isDark),
                },
              ],
            ),
          ),
        ),
      ),
    );
  }

  Widget _buildGeneralTab(
    FarlinkTokens tokens,
    FarlinkAppState state,
    FarlinkController ctrl,
    bool isDark,
  ) {
    final local = state.snapshot.local;
    final savePreviews = state.configuredSaveRemotePreviews;
    final wakeSharing = local.shareLanWakeMac;
    final wakeSharingSupported =
        state.snapshot.coreLoaded && !state.mobileViewer && wakeSharing != null;
    final activeSpec = specForAccent(state.accentColor);

    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        _WinCard(
          isDark: isDark,
          children: [
            Padding(
              padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 13),
              child: Row(
                children: [
                  Icon(
                    LucideIcons.palette,
                    size: 18,
                    color: tokens.textPrimary,
                  ),
                  const SizedBox(width: 14),
                  Expanded(
                    child: Text(
                      '外观模式',
                      style: TextStyle(
                        fontSize: 13.5,
                        fontWeight: FontWeight.w500,
                        color: tokens.textPrimary,
                      ),
                    ),
                  ),
                  _AppearanceModeSwitch(
                    mode: state.themeMode,
                    isDark: isDark,
                    onChanged: ctrl.setThemeMode,
                  ),
                ],
              ),
            ),
            Padding(
              padding: const EdgeInsets.fromLTRB(48, 13, 16, 13),
              child: Row(
                children: [
                  Expanded(
                    child: Column(
                      crossAxisAlignment: CrossAxisAlignment.start,
                      children: [
                        Text(
                          '主题色',
                          style: TextStyle(
                            fontSize: 13.5,
                            fontWeight: FontWeight.w500,
                            color: tokens.textPrimary,
                          ),
                        ),
                        const SizedBox(height: 3),
                        Text(
                          '当前：${activeSpec.label} · ${activeSpec.hex}',
                          style: TextStyle(
                            fontSize: 12,
                            color: tokens.textMuted,
                          ),
                        ),
                      ],
                    ),
                  ),
                  const SizedBox(width: 12),
                  Row(
                    mainAxisSize: MainAxisSize.min,
                    children: [
                      for (var i = 0; i < kFarlinkAccents.length; i++) ...[
                        if (i > 0) const SizedBox(width: 8),
                        _AccentSwatch(
                          spec: kFarlinkAccents[i],
                          selected:
                              state.accentColor == kFarlinkAccents[i].accent,
                          isDark: isDark,
                          onTap: () =>
                              ctrl.setAccentColor(kFarlinkAccents[i].accent),
                        ),
                      ],
                    ],
                  ),
                ],
              ),
            ),
          ],
        ),
        const SizedBox(height: 10),
        _WinCard(
          isDark: isDark,
          children: [
            _WinSwitchRow(
              icon: LucideIcons.power,
              title: '开机自动启动',
              value: _autoLaunch,
              onChanged: (v) => setState(() => _autoLaunch = v),
            ),
            _WinSwitchRow(
              indentWithoutIcon: true,
              title: '向直连设备提供本机唤醒地址',
              subtitle: wakeSharingSupported
                  ? '仅影响以后通过局域网直连提供的地址，不会清除已保存的地址或修改网卡和 BIOS 设置。'
                  : '当前核心不支持设置唤醒地址分享。',
              linkLabel: wakeSharingSupported && wakeSharing == false
                  ? '恢复默认（开启）'
                  : null,
              onLinkTap: wakeSharingSupported && !_wakeSharingSaving
                  ? () => _saveWakeSharing(ctrl, true)
                  : null,
              value: wakeSharingSupported && wakeSharing == true,
              enabled: wakeSharingSupported && !_wakeSharingSaving,
              onChanged: (v) => _saveWakeSharing(ctrl, v),
            ),
          ],
        ),
        const SizedBox(height: 10),
        _WinCard(
          isDark: isDark,
          children: [
            _CaptureSleepProtectionRow(
              status: state.snapshot.coreLoaded && !state.mobileViewer
                  ? local.captureSleepProtection
                  : CaptureSleepProtection.unsupported,
            ),
          ],
        ),
        const SizedBox(height: 10),
        _WinCard(
          isDark: isDark,
          children: [
            _WinSwitchRow(
              icon: LucideIcons.refreshCw,
              title: '自动更新',
              subtitle: '开启后会在电脑闲时自动更新，避免打扰（电脑休眠时无法更新）',
              value: _autoUpdate,
              onChanged: (v) => setState(() => _autoUpdate = v),
            ),
          ],
        ),
        const SizedBox(height: 10),
        _WinCard(
          isDark: isDark,
          children: [
            _WinSwitchRow(
              icon: LucideIcons.pictureInPicture2,
              title: '被控时拖拽文件显示发送浮窗',
              subtitle: '开启后，可在被控时向主控端发送文件',
              value: _dragFloatWindow,
              onChanged: (v) => setState(() => _dragFloatWindow = v),
            ),
          ],
        ),
        const SizedBox(height: 10),
        _WinCard(
          isDark: isDark,
          children: [
            _WinSwitchRow(
              icon: LucideIcons.clipboardCheck,
              title: '远程协助剪贴板识别',
              subtitle: '开启后，可检测剪贴板中邀请协助的信息，快速发起远控',
              value: _clipboardAssistDetect,
              onChanged: (v) => setState(() => _clipboardAssistDetect = v),
            ),
          ],
        ),
        const SizedBox(height: 10),
        _WinCard(
          isDark: isDark,
          children: [
            _WinSwitchRow(
              icon: LucideIcons.image,
              title: '保存远端桌面预览图',
              subtitle: savePreviews == null
                  ? '当前客户端不提供预览图保存设置。'
                  : '在本机保存远程桌面的缩略图，供设备卡片显示。',
              value: savePreviews,
              onChanged: ctrl.setSaveRemotePreviews,
            ),
          ],
        ),
        const SizedBox(height: 10),
        _WinCard(
          isDark: isDark,
          children: const [ReceiveDirectorySetting()],
        ),
      ],
    );
  }

  Widget _buildSecurityTab(
    FarlinkTokens tokens,
    FarlinkAppState state,
    FarlinkController ctrl,
    bool isDark,
  ) {
    final local = state.snapshot.local;
    const lockTimeouts = ['不自动锁定', '5 分钟', '15 分钟', '30 分钟'];

    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        _WinCard(
          isDark: isDark,
          children: [
            _WinSwitchRow(
              icon: LucideIcons.monitorSmartphone,
              title: '允许同账号控制本设备',
              value: _allowSameAccount,
              onChanged: (v) => setState(() => _allowSameAccount = v),
            ),
          ],
        ),
        const SizedBox(height: 10),
        _WinCard(
          isDark: isDark,
          children: [
            _WinSwitchRow(
              icon: LucideIcons.scan,
              title: '允许他人远程协助',
              value: state.allowRemoteAssist,
              enabled: state.snapshot.coreLoaded,
              onChanged: ctrl.setAllowRemoteAssist,
            ),
          ],
        ),
        const SizedBox(height: 10),
        _WinCard(
          isDark: isDark,
          children: [
            Padding(
              padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 14),
              child: Row(
                children: [
                  Icon(
                    LucideIcons.shieldCheck,
                    size: 18,
                    color: tokens.textPrimary,
                  ),
                  const SizedBox(width: 14),
                  Expanded(
                    child: Column(
                      crossAxisAlignment: CrossAxisAlignment.start,
                      children: [
                        Text(
                          '远程协助验证',
                          style: TextStyle(
                            fontSize: 13.5,
                            fontWeight: FontWeight.w500,
                            color: tokens.textPrimary,
                          ),
                        ),
                        const SizedBox(height: 3),
                        Text(
                          '当前版本不支持选择密码类型或开启连接前弹窗确认。',
                          style: TextStyle(
                            fontSize: 12,
                            color: tokens.textMuted,
                          ),
                        ),
                      ],
                    ),
                  ),
                ],
              ),
            ),
          ],
        ),
        const SizedBox(height: 10),
        _WinCard(
          isDark: isDark,
          children: [
            _WinSwitchRow(
              icon: LucideIcons.folderSync,
              title: '被远程协助时允许文件互传',
              subtitle: '开启后，可通过复制粘贴、拖拽与主控端双向传输文件',
              value: _allowFileTransferInAssist,
              onChanged: (v) =>
                  setState(() => _allowFileTransferInAssist = v),
            ),
          ],
        ),
        const SizedBox(height: 10),
        _WinCard(
          isDark: isDark,
          children: [
            _WinSwitchRow(
              icon: LucideIcons.userCheck,
              title: '仅允许受信任设备连接',
              subtitle: '开启后，未配对且未通过账号同步信任的设备无法接入本机',
              value: local.trustedDevicesOnly,
              onChanged: (v) =>
                  ctrl.updateSettings({'trusted_devices_only': v}),
            ),
            _WinSwitchRow(
              icon: LucideIcons.eyeOff,
              title: '被控时自动开启隐私屏',
              subtitle: '连接建立后隐藏本机显示内容，保护本地操作隐私',
              value: local.privacyOnConnect,
              onChanged: (v) => ctrl.updateSettings({'privacy_on_connect': v}),
            ),
          ],
        ),
        const SizedBox(height: 10),
        _WinCard(
          isDark: isDark,
          children: [
            Padding(
              padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 14),
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.stretch,
                children: [
                  Row(
                    children: [
                      Icon(
                        LucideIcons.lock,
                        size: 18,
                        color: tokens.textPrimary,
                      ),
                      const SizedBox(width: 14),
                      Expanded(
                        child: Column(
                          crossAxisAlignment: CrossAxisAlignment.start,
                          children: [
                            Text(
                              '客户端锁定',
                              style: TextStyle(
                                fontSize: 13.5,
                                fontWeight: FontWeight.w500,
                                color: tokens.textPrimary,
                              ),
                            ),
                            const SizedBox(height: 3),
                            Text(
                              '防止客户端设置被修改，保障数据与使用安全',
                              style: TextStyle(
                                fontSize: 12,
                                color: tokens.textMuted,
                              ),
                            ),
                          ],
                        ),
                      ),
                      const SizedBox(width: 12),
                      Text(
                        _clientLockEnabled ? '开' : '关',
                        style: TextStyle(
                          fontSize: 12.5,
                          color: tokens.textSecondary,
                        ),
                      ),
                      const SizedBox(width: 10),
                      ShadSwitch(
                        value: _clientLockEnabled,
                        onChanged: (v) => setState(() {
                          _clientLockEnabled = v;
                          if (v) _clientLockExpanded = true;
                        }),
                      ),
                      const SizedBox(width: 8),
                      ShadButton.ghost(
                        size: ShadButtonSize.sm,
                        width: 28,
                        height: 28,
                        padding: EdgeInsets.zero,
                        onPressed: () => setState(
                          () => _clientLockExpanded = !_clientLockExpanded,
                        ),
                        child: Icon(
                          _clientLockExpanded
                              ? LucideIcons.chevronUp
                              : LucideIcons.chevronDown,
                          size: 15,
                          color: tokens.textSecondary,
                        ),
                      ),
                    ],
                  ),
                  if (_clientLockExpanded) ...[
                    const SizedBox(height: 12),
                    Container(
                      margin: const EdgeInsets.only(left: 32),
                      padding: const EdgeInsets.all(12),
                      decoration: BoxDecoration(
                        color: isDark
                            ? tokens.workspaceBg
                            : const Color(0xFFF8F9FA),
                        borderRadius: BorderRadius.circular(8),
                        border: Border.all(color: tokens.separator),
                      ),
                      child: Column(
                        crossAxisAlignment: CrossAxisAlignment.stretch,
                        children: [
                          Row(
                            children: [
                              Expanded(
                                child: Text(
                                  '自动锁定时间',
                                  style: TextStyle(
                                    fontSize: 12.5,
                                    color: tokens.textPrimary,
                                  ),
                                ),
                              ),
                              _WinDropdownButton(
                                items: lockTimeouts,
                                selectedIndex: _clientLockTimeoutIdx,
                                onSelected: (i) =>
                                    setState(() => _clientLockTimeoutIdx = i),
                              ),
                            ],
                          ),
                          const SizedBox(height: 10),
                          Row(
                            children: [
                              Expanded(
                                child: ShadInput(
                                  controller: _clientLockPassCtrl,
                                  obscureText: true,
                                  placeholder: const Text('设置客户端锁定密码（待接入后端）'),
                                ),
                              ),
                              const SizedBox(width: 8),
                              ShadButton.outline(
                                size: ShadButtonSize.sm,
                                onPressed: () =>
                                    ctrl.emitToast('客户端锁定后端功能待接入'),
                                child: const Text('应用'),
                              ),
                            ],
                          ),
                        ],
                      ),
                    ),
                  ],
                ],
              ),
            ),
          ],
        ),
      ],
    );
  }

  Widget _buildKeyboardTab(
    FarlinkTokens tokens,
    bool mobileViewer,
    bool isDark,
  ) {
    final platform = defaultTargetPlatform;
    final prefix = mobileViewer
        ? null
        : switch (platform) {
            TargetPlatform.macOS => '⌃⌥',
            TargetPlatform.windows || TargetPlatform.linux => 'Ctrl+Alt+',
            _ => null,
          };
    final shortcuts = <(String, String, String?)>[
      if (prefix != null) ...[
        (
          '切换全屏显示',
          '$prefix${platform == TargetPlatform.macOS ? '↵' : 'Enter'}',
          null,
        ),
        ('切换下一个屏幕', '${prefix}N', '已连接且有多个显示屏'),
        ('切换观看 / 操作模式', '${prefix}V', '会话未锁定为仅观看'),
        if (windowedSmallWindowShortcut(platform, false) case final shortcut?)
          (
            '进入或退出小窗模式',
            shortcut,
            platform == TargetPlatform.windows ? '仅窗口模式，使用左 Alt' : '仅窗口模式',
          ),
        if (fullscreenToolbarShortcut(platform, true) case final shortcut?)
          ('固定或取消固定全屏工具栏', shortcut, '仅全屏模式'),
      ],
    ];

    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        Text(
          '仅控制端响应的快捷键',
          style: TextStyle(
            fontSize: 13.5,
            fontWeight: FontWeight.w600,
            color: tokens.textPrimary,
          ),
        ),
        const SizedBox(height: 4),
        Text(
          '不支持添加或编辑自定义快捷键。',
          style: TextStyle(fontSize: 12, color: tokens.textMuted),
        ),
        const SizedBox(height: 18),
        Text(
          '功能快捷键',
          style: TextStyle(
            fontSize: 13.5,
            fontWeight: FontWeight.w600,
            color: tokens.textPrimary,
          ),
        ),
        const SizedBox(height: 4),
        Text(
          shortcuts.isEmpty
              ? '当前平台未提供这些桌面会话快捷键。'
              : '远控画面获得焦点且会话菜单关闭时，组合键的主键由本机处理。',
          style: TextStyle(fontSize: 12, color: tokens.textMuted),
        ),
        if (shortcuts.isNotEmpty) ...[
          const SizedBox(height: 10),
          _WinCard(
            isDark: isDark,
            children: [
              for (final (label, keys, condition) in shortcuts)
                Padding(
                  padding: const EdgeInsets.symmetric(
                    horizontal: 16,
                    vertical: 11,
                  ),
                  child: Row(
                    children: [
                      Expanded(
                        child: Column(
                          crossAxisAlignment: CrossAxisAlignment.start,
                          children: [
                            Text(
                              label,
                              style: TextStyle(
                                fontSize: 13,
                                color: tokens.textPrimary,
                              ),
                            ),
                            if (condition != null)
                              Text(
                                condition,
                                style: TextStyle(
                                  fontSize: 12,
                                  color: tokens.textMuted,
                                ),
                              ),
                          ],
                        ),
                      ),
                      const SizedBox(width: 10),
                      Container(
                        padding: const EdgeInsets.symmetric(
                          horizontal: 8,
                          vertical: 3,
                        ),
                        decoration: BoxDecoration(
                          color: tokens.keycapBg,
                          borderRadius: BorderRadius.circular(6),
                        ),
                        child: Text(
                          keys,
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
      ],
    );
  }

  Widget _buildNetworkTab(
    FarlinkTokens tokens,
    FarlinkAppState state,
    FarlinkController ctrl,
    bool isDark,
  ) {
    const proxyModes = ['不使用代理', '跟随系统代理', 'HTTP 代理', 'SOCKS5 代理'];
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        _WinCard(
          isDark: isDark,
          children: [
            Padding(
              padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 14),
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.stretch,
                children: [
                  Row(
                    children: [
                      Icon(
                        LucideIcons.globe,
                        size: 18,
                        color: tokens.textPrimary,
                      ),
                      const SizedBox(width: 14),
                      Expanded(
                        child: Text(
                          '代理设置',
                          style: TextStyle(
                            fontSize: 13.5,
                            fontWeight: FontWeight.w500,
                            color: tokens.textPrimary,
                          ),
                        ),
                      ),
                      _WinDropdownButton(
                        items: proxyModes,
                        selectedIndex: _proxyMode,
                        onSelected: (i) => setState(() => _proxyMode = i),
                      ),
                    ],
                  ),
                  if (_proxyMode >= 2) ...[
                    const SizedBox(height: 12),
                    Padding(
                      padding: const EdgeInsets.only(left: 32),
                      child: Row(
                        children: [
                          Expanded(
                            flex: 3,
                            child: ShadInput(
                              controller: _proxyHostCtrl,
                              placeholder: const Text('代理主机地址（待接入后端）'),
                            ),
                          ),
                          const SizedBox(width: 8),
                          Expanded(
                            child: ShadInput(
                              controller: _proxyPortCtrl,
                              placeholder: const Text('端口'),
                            ),
                          ),
                        ],
                      ),
                    ),
                  ],
                ],
              ),
            ),
          ],
        ),
        const SizedBox(height: 10),
        _WinCard(
          isDark: isDark,
          children: [
            _WinSwitchRow(
              icon: LucideIcons.server,
              title: '使用自建信令服务器',
              subtitle: '配置自定义信令服务地址和端口以替代默认服务器',
              value: _selfHosted,
              onChanged: (v) => setState(() => _selfHosted = v),
            ),
            if (state.snapshot.canBindSignalingServer && !state.mobileViewer)
              Align(
                alignment: Alignment.centerLeft,
                child: Padding(
                  padding: const EdgeInsets.fromLTRB(48, 4, 16, 10),
                  child: ShadButton.outline(
                    size: ShadButtonSize.sm,
                    onPressed: () => _importBinding(ctrl),
                    child: const Text('粘贴绑定地址'),
                  ),
                ),
              ),
            if (!_selfHosted && state.snapshot.local.selfHosted)
              Align(
                alignment: Alignment.centerLeft,
                child: Padding(
                  padding: const EdgeInsets.fromLTRB(48, 4, 16, 10),
                  child: ShadButton(
                    size: ShadButtonSize.sm,
                    onPressed: () => _saveSelfHosted(ctrl),
                    child: const Text('保存服务器设置'),
                  ),
                ),
              ),
            if (_selfHosted)
              Padding(
                padding: const EdgeInsets.fromLTRB(48, 12, 16, 14),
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
                    const SizedBox(width: 8),
                    ShadButton(
                      size: ShadButtonSize.sm,
                      onPressed: () => _saveSelfHosted(ctrl),
                      child: const Text('保存服务器设置'),
                    ),
                  ],
                ),
              ),
          ],
        ),
      ],
    );
  }
}

class _WinCard extends StatelessWidget {
  const _WinCard({required this.children, required this.isDark});

  final List<Widget> children;
  final bool isDark;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return Container(
      decoration: BoxDecoration(
        color: isDark ? tokens.cardBg : const Color(0xFFFFFFFF),
        borderRadius: BorderRadius.circular(10),
        border: Border.all(color: tokens.border),
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          for (var i = 0; i < children.length; i++) ...[
            if (i > 0)
              Container(
                height: 1,
                color: tokens.separator,
              ),
            children[i],
          ],
        ],
      ),
    );
  }
}

class _CaptureSleepProtectionRow extends StatelessWidget {
  const _CaptureSleepProtectionRow({required this.status});

  final CaptureSleepProtection status;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final detail = switch (status) {
      CaptureSleepProtection.notRequested => '本客户端当前未请求阻止系统休眠。',
      CaptureSleepProtection.requestAccepted =>
        '系统已接受本次采集的休眠保护请求。实际休眠仍由系统决定。',
      CaptureSleepProtection.requestUnconfirmed => '本客户端未能确认系统接受休眠保护请求。',
      CaptureSleepProtection.unsupported => '当前客户端无法报告休眠保护请求状态。',
    };
    return Padding(
      padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 14),
      child: Row(
        children: [
          Icon(LucideIcons.monitor, size: 18, color: tokens.textPrimary),
          const SizedBox(width: 14),
          Expanded(
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Text(
                  '桌面采集的休眠保护',
                  style: TextStyle(
                    fontSize: 13.5,
                    fontWeight: FontWeight.w500,
                    color: tokens.textPrimary,
                  ),
                ),
                const SizedBox(height: 3),
                Text(
                  detail,
                  style: TextStyle(fontSize: 12, color: tokens.textMuted),
                ),
              ],
            ),
          ),
        ],
      ),
    );
  }
}

class _WinSwitchRow extends StatelessWidget {
  const _WinSwitchRow({
    required this.title,
    required this.value,
    required this.onChanged,
    this.icon,
    this.indentWithoutIcon = false,
    this.subtitle,
    this.linkLabel,
    this.onLinkTap,
    this.enabled = true,
  });

  final IconData? icon;
  final bool indentWithoutIcon;
  final String title;
  final String? subtitle;
  final String? linkLabel;
  final VoidCallback? onLinkTap;
  final bool? value;
  final bool enabled;
  final ValueChanged<bool> onChanged;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return Padding(
      padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 14),
      child: Row(
        crossAxisAlignment: CrossAxisAlignment.center,
        children: [
          if (icon != null) ...[
            Icon(icon, size: 18, color: tokens.textPrimary),
            const SizedBox(width: 14),
          ] else if (indentWithoutIcon)
            const SizedBox(width: 32),
          Expanded(
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Text(
                  title,
                  style: TextStyle(
                    fontSize: 13.5,
                    fontWeight: FontWeight.w500,
                    color: tokens.textPrimary,
                  ),
                ),
                if (subtitle != null) ...[
                  const SizedBox(height: 3),
                  Wrap(
                    crossAxisAlignment: WrapCrossAlignment.center,
                    children: [
                      Text(
                        subtitle!,
                        style: TextStyle(fontSize: 12, color: tokens.textMuted),
                      ),
                      if (linkLabel != null && onLinkTap != null) ...[
                        const SizedBox(width: 6),
                        GestureDetector(
                          onTap: onLinkTap,
                          child: MouseRegion(
                            cursor: SystemMouseCursors.click,
                            child: Text(
                              linkLabel!,
                              style: TextStyle(
                                fontSize: 12,
                                color: tokens.keycapText,
                              ),
                            ),
                          ),
                        ),
                      ],
                    ],
                  ),
                ],
              ],
            ),
          ),
          if (value case final saved?) ...[
            const SizedBox(width: 12),
            Text(
              saved ? '开' : '关',
              style: TextStyle(fontSize: 12.5, color: tokens.textSecondary),
            ),
            const SizedBox(width: 10),
            ShadSwitch(value: saved, enabled: enabled, onChanged: onChanged),
          ],
        ],
      ),
    );
  }
}

class _WinDropdownButton extends StatefulWidget {
  const _WinDropdownButton({
    required this.items,
    required this.selectedIndex,
    required this.onSelected,
  });

  final List<String> items;
  final int selectedIndex;
  final ValueChanged<int> onSelected;

  @override
  State<_WinDropdownButton> createState() => _WinDropdownButtonState();
}

class _WinDropdownButtonState extends State<_WinDropdownButton> {
  final _ctrl = ShadPopoverController();

  @override
  void dispose() {
    _ctrl.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    final idx = widget.selectedIndex.clamp(0, widget.items.length - 1);

    return ShadPopover(
      controller: _ctrl,
      anchor: const ShadAnchorAuto(offset: Offset(0, 4)),
      popover: (_) => Container(
        width: 184,
        padding: const EdgeInsets.symmetric(vertical: 4),
        decoration: BoxDecoration(
          color: tokens.workspaceBg,
          borderRadius: BorderRadius.circular(8),
          border: Border.all(color: tokens.border),
          boxShadow: const [
            BoxShadow(
              color: Color(0x22000000),
              blurRadius: 14,
              offset: Offset(0, 6),
            ),
          ],
        ),
        child: Column(
          mainAxisSize: MainAxisSize.min,
          children: [
            for (var i = 0; i < widget.items.length; i++)
              GestureDetector(
                behavior: HitTestBehavior.opaque,
                onTap: () {
                  _ctrl.hide();
                  widget.onSelected(i);
                },
                child: MouseRegion(
                  cursor: SystemMouseCursors.click,
                  child: Container(
                    height: 32,
                    padding: const EdgeInsets.symmetric(horizontal: 10),
                    alignment: Alignment.centerLeft,
                    child: Row(
                      children: [
                        SizedBox(
                          width: 16,
                          child: idx == i
                              ? Icon(
                                  LucideIcons.check,
                                  size: 13,
                                  color: tokens.keycapText,
                                )
                              : null,
                        ),
                        const SizedBox(width: 4),
                        Expanded(
                          child: Text(
                            widget.items[i],
                            overflow: TextOverflow.ellipsis,
                            style: TextStyle(
                              fontSize: 12.5,
                              fontWeight: idx == i
                                  ? FontWeight.w600
                                  : FontWeight.w400,
                              color: idx == i
                                  ? tokens.keycapText
                                  : tokens.textPrimary,
                            ),
                          ),
                        ),
                      ],
                    ),
                  ),
                ),
              ),
          ],
        ),
      ),
      child: GestureDetector(
        onTap: _ctrl.toggle,
        child: MouseRegion(
          cursor: SystemMouseCursors.click,
          child: Container(
            height: 32,
            padding: const EdgeInsets.symmetric(horizontal: 12),
            decoration: BoxDecoration(
              color: isDark ? tokens.softButtonBg : const Color(0xFFFFFFFF),
              borderRadius: BorderRadius.circular(7),
              border: Border.all(color: tokens.border),
            ),
            child: Row(
              mainAxisSize: MainAxisSize.min,
              children: [
                Text(
                  widget.items[idx],
                  style: TextStyle(fontSize: 12.5, color: tokens.textPrimary),
                ),
                const SizedBox(width: 8),
                Icon(
                  LucideIcons.chevronDown,
                  size: 14,
                  color: tokens.textSecondary,
                ),
              ],
            ),
          ),
        ),
      ),
    );
  }
}

class _AppearanceModeSwitch extends StatelessWidget {
  const _AppearanceModeSwitch({
    required this.mode,
    required this.isDark,
    required this.onChanged,
  });

  final FarlinkThemeMode mode;
  final bool isDark;
  final ValueChanged<FarlinkThemeMode> onChanged;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    const items = [
      (FarlinkThemeMode.light, '浅色'),
      (FarlinkThemeMode.dark, '深色'),
      (FarlinkThemeMode.system, '跟随系统'),
    ];
    return Container(
      padding: const EdgeInsets.all(3),
      decoration: BoxDecoration(
        color: isDark ? tokens.workspaceBg : const Color(0xFFF1F2F4),
        borderRadius: BorderRadius.circular(8),
        border: Border.all(color: tokens.border),
      ),
      child: Row(
        mainAxisSize: MainAxisSize.min,
        children: [
          for (final (value, label) in items)
            GestureDetector(
              behavior: HitTestBehavior.opaque,
              onTap: () => onChanged(value),
              child: MouseRegion(
                cursor: SystemMouseCursors.click,
                child: AnimatedContainer(
                  duration: const Duration(milliseconds: 120),
                  padding: const EdgeInsets.symmetric(
                    horizontal: 10,
                    vertical: 4,
                  ),
                  decoration: BoxDecoration(
                    color: mode == value
                        ? (isDark
                              ? tokens.cardHoverBg
                              : const Color(0xFFFFFFFF))
                        : const Color(0x00000000),
                    borderRadius: BorderRadius.circular(6),
                    boxShadow: mode == value && !isDark
                        ? const [
                            BoxShadow(
                              color: Color(0x14000000),
                              blurRadius: 4,
                              offset: Offset(0, 1),
                            ),
                          ]
                        : null,
                  ),
                  child: Text(
                    label,
                    style: TextStyle(
                      fontSize: 12,
                      fontWeight:
                          mode == value ? FontWeight.w600 : FontWeight.w400,
                      color: mode == value
                          ? tokens.textPrimary
                          : tokens.textSecondary,
                    ),
                  ),
                ),
              ),
            ),
        ],
      ),
    );
  }
}

class _AccentSwatch extends StatefulWidget {
  const _AccentSwatch({
    required this.spec,
    required this.selected,
    required this.isDark,
    required this.onTap,
  });

  final FarlinkAccentSpec spec;
  final bool selected;
  final bool isDark;
  final VoidCallback onTap;

  @override
  State<_AccentSwatch> createState() => _AccentSwatchState();
}

class _AccentSwatchState extends State<_AccentSwatch> {
  bool _hovered = false;

  @override
  Widget build(BuildContext context) {
    final fill = widget.isDark
        ? widget.spec.darkPrimary
        : widget.spec.lightPrimary;
    final checkColor = widget.isDark
        ? widget.spec.darkOnPrimary
        : widget.spec.lightOnPrimary;
    final tokens = FarlinkTokens.of(context);

    return ShadTooltip(
      builder: (_) => Text('${widget.spec.label} (${widget.spec.hex})'),
      child: Semantics(
        label: '${widget.spec.label} ${widget.spec.hex}',
        selected: widget.selected,
        button: true,
        child: MouseRegion(
          cursor: SystemMouseCursors.click,
          onEnter: (_) => setState(() => _hovered = true),
          onExit: (_) => setState(() => _hovered = false),
          child: GestureDetector(
            onTap: widget.onTap,
            child: AnimatedContainer(
              duration: const Duration(milliseconds: 120),
              width: 30,
              height: 30,
              padding: const EdgeInsets.all(3),
              decoration: BoxDecoration(
                shape: BoxShape.circle,
                border: Border.all(
                  color: widget.selected
                      ? fill
                      : (_hovered ? tokens.border : const Color(0x00000000)),
                  width: 2,
                ),
              ),
              child: DecoratedBox(
                decoration: BoxDecoration(
                  shape: BoxShape.circle,
                  color: fill,
                  border: Border.all(
                    color: widget.isDark
                        ? const Color(0x28FFFFFF)
                        : const Color(0x18000000),
                  ),
                ),
                child: widget.selected
                    ? Center(
                        child: Icon(
                          LucideIcons.check,
                          size: 13,
                          color: checkColor,
                        ),
                      )
                    : null,
              ),
            ),
          ),
        ),
      ),
    );
  }
}

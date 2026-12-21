import 'dart:async';
import 'dart:io';

import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/app_access_lock.dart';
import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart'
    show CaptureSleepProtection, LocalDeviceState;
import '../../core/local_preferences.dart';
import '../../core/session_media.dart';
import '../../core/server_certificate.dart';
import '../../core/signaling_binding.dart';
import '../../theme/farlink_theme.dart';
import '../dialogs/account_trusted_settings_dialogs.dart';
import '../dialogs/server_certificate_dialog.dart';
import '../dialogs/signaling_binding_dialog.dart';
import '../session/floating_ball.dart';
import '../session/keyboard_shortcut_settings.dart';
import '../widgets/mobile_page_route.dart';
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
  NetworkProxyMode? _proxyDraftMode;
  final _proxyHostCtrl = TextEditingController();
  final _proxyPortCtrl = TextEditingController();
  String? _proxyError;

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
    _loadProxyEndpoint(local.preferences.proxy);
    _hostCtrl = TextEditingController(text: local.serverHost);
    _portCtrl = TextEditingController(
      text: local.serverPort > 0 ? '${local.serverPort}' : '9099',
    );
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
    _proxyHostCtrl.dispose();
    _proxyPortCtrl.dispose();
    _hostCtrl.dispose();
    _portCtrl.dispose();
    super.dispose();
  }

  bool _wakeSharingSaving = false;
  bool _checkingServerCert = false;

  Future<void> _saveWakeSharing(FarlinkController ctrl, bool enabled) async {
    if (_wakeSharingSaving) return;
    setState(() => _wakeSharingSaving = true);
    try {
      await ctrl.setShareLanWakeMac(enabled);
    } finally {
      if (mounted) setState(() => _wakeSharingSaving = false);
    }
  }

  Future<void> _inspectAndMaybePromptCert(
    FarlinkController ctrl,
    String host,
    int port, {
    bool openAlways = false,
  }) async {
    if (_checkingServerCert || !mounted) return;
    if (!openAlways && !ctrl.supportsAutoServerCertInspect) return;
    setState(() => _checkingServerCert = true);
    final info = await ctrl.inspectServerCertificate(host: host, port: port);
    if (!mounted) return;
    setState(() => _checkingServerCert = false);
    if (openAlways || (info.ok && !info.trusted)) {
      await showServerCertificateDialog(
        context,
        host: info.host.isNotEmpty ? info.host : host,
        port: info.port > 0 ? info.port : port,
        initialInfo: info,
      );
    } else if (!info.ok) {
      ctrl.emitToast(
        '已保存服务器设置，但暂未能验证证书',
        detail: describeCertificateErrorCode(info.verifyErrorCode),
        isError: true,
      );
    }
  }

  Future<void> _saveSelfHosted(FarlinkController ctrl) async {
    if (!_selfHosted) {
      final local = ref.read(farlinkControllerProvider).snapshot.local;
      final port =
          int.tryParse(_portCtrl.text.trim()) ??
          (local.serverPort > 0 ? local.serverPort : 9099);
      setState(() => _error = null);
      await ctrl.updateSettings({
        'self_hosted': false,
        'server_host': _hostCtrl.text.trim(),
        'server_port': port,
      });
      return;
    }
    final parsed = parseServerEndpointInput(
      _hostCtrl.text,
      _portCtrl.text,
      defaultPort: 9099,
    );
    if (parsed == null) {
      setState(() => _error = '请填写有效的服务器地址与端口（支持 IP、域名或 wss:// 地址）');
      return;
    }
    setState(() {
      _hostCtrl.text = parsed.host;
      _portCtrl.text = '${parsed.port}';
      _error = null;
    });
    final ok = await ctrl.updateSettings({
      'self_hosted': true,
      'server_host': parsed.host,
      'server_port': parsed.port,
    });
    if (!mounted || !ok) return;
    await _inspectAndMaybePromptCert(ctrl, parsed.host, parsed.port);
  }

  Future<void> _inspectDraftCert(FarlinkController ctrl) async {
    final parsed = parseServerEndpointInput(
      _hostCtrl.text,
      _portCtrl.text,
      defaultPort: 9099,
    );
    if (parsed == null) {
      setState(() => _error = '请先填写有效的服务器地址与端口');
      return;
    }
    setState(() {
      _hostCtrl.text = parsed.host;
      _portCtrl.text = '${parsed.port}';
      _error = null;
    });
    await _inspectAndMaybePromptCert(
      ctrl,
      parsed.host,
      parsed.port,
      openAlways: true,
    );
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
    await _inspectAndMaybePromptCert(ctrl, endpoint.serverHost, endpoint.port);
  }

  void _loadProxyEndpoint(NetworkProxy? proxy) {
    _proxyHostCtrl.text = proxy?.host ?? '';
    _proxyPortCtrl.text = proxy == null || proxy.port == 0 ? '' : '${proxy.port}';
  }

  void _editProxy(NetworkProxyMode mode) {
    setState(() {
      _proxyDraftMode = mode;
      _proxyError = null;
    });
  }

  void _saveProxy(FarlinkController ctrl, NetworkProxyMode mode) {
    final host = mode.needsEndpoint ? _proxyHostCtrl.text.trim() : '';
    final port = mode.needsEndpoint ? int.tryParse(_proxyPortCtrl.text.trim()) : 0;
    if (mode.needsEndpoint && (host.isEmpty || port == null || port < 1 || port > 65535)) {
      setState(() => _proxyError = '请输入代理主机地址与端口（1–65535）。');
      return;
    }
    final saved = ctrl.setNetworkProxy(NetworkProxy(mode, host: host, port: port!));
    setState(() {
      if (saved) {
        _proxyDraftMode = null;
        _loadProxyEndpoint(ref.read(farlinkControllerProvider).snapshot.local.preferences.proxy);
      }
      _proxyError = saved ? null : '代理设置未保存。请检查地址和端口后重试。';
    });
  }

  @override
  Widget build(BuildContext context) {
    final state = ref.watch(farlinkControllerProvider);
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    ref.listen(farlinkControllerProvider.select((s) => s.snapshot.local.preferences.proxy),
      (_, proxy) {
        if (_proxyDraftMode == null) _loadProxyEndpoint(proxy);
      },
    );
    final tokens = FarlinkTokens.of(context);
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    final isMobile = state.mobileViewer;
    final visibleTabs = isMobile
        ? const [(0, '常规'), (1, '安全'), (3, '网络')]
        : const [(0, '常规'), (1, '安全'), (2, '键盘'), (3, '网络')];
    final rawTab = state.settingsTab.clamp(0, 3);
    final tab = visibleTabs.any((t) => t.$1 == rawTab)
        ? rawTab
        : visibleTabs.first.$1;

    return ColoredBox(
      color: isDark ? tokens.workspaceBg : const Color(0xFFF5F6F8),
      child: Align(
        alignment: Alignment.topCenter,
        child: SingleChildScrollView(
          controller: _scrollCtrl,
          padding: isMobile
              ? const EdgeInsets.fromLTRB(16, 12, 16, 28)
              : const EdgeInsets.fromLTRB(32, 22, 32, 32),
          child: ConstrainedBox(
            constraints: const BoxConstraints(maxWidth: 780),
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                if (!isMobile) ...[
                  Text(
                    '设置',
                    style: TextStyle(
                      fontSize: 22,
                      fontWeight: FontWeight.w700,
                      color: tokens.textPrimary,
                    ),
                  ),
                  const SizedBox(height: 16),
                ],
                Row(
                  children: [
                    for (final (tabIndex, label) in visibleTabs)
                      Padding(
                        padding: const EdgeInsets.only(right: 26),
                        child: MouseRegion(
                          cursor: SystemMouseCursors.click,
                          child: GestureDetector(
                            behavior: HitTestBehavior.opaque,
                            onTap: () {
                              setState(() => _error = null);
                              ctrl.setSettingsTab(tabIndex);
                              if (_scrollCtrl.hasClients) {
                                _scrollCtrl.jumpTo(0);
                              }
                            },
                            child: Column(
                              mainAxisSize: MainAxisSize.min,
                              children: [
                                Text(
                                  label,
                                  style: TextStyle(
                                    fontSize: 13.5,
                                    fontWeight: tab == tabIndex
                                        ? FontWeight.w600
                                        : FontWeight.w400,
                                    color: tab == tabIndex
                                        ? tokens.textPrimary
                                        : tokens.textSecondary,
                                  ),
                                ),
                                const SizedBox(height: 6),
                                AnimatedContainer(
                                  duration: farlinkButtonFeedback,
                                  width: 20,
                                  height: 2.5,
                                  decoration: BoxDecoration(
                                    color: tab == tabIndex
                                        ? tokens.brandBlue
                                        : tokens.brandBlue.withValues(alpha: 0),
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
                        borderRadius: farlinkFieldRadius,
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
                AnimatedSwitcher(
                  duration: farlinkButtonFeedback,
                  switchInCurve: Curves.easeOutCubic,
                  switchOutCurve: Curves.easeInCubic,
                  child: KeyedSubtree(
                    key: ValueKey(tab),
                    child: switch (tab) {
                      0 => _buildGeneralTab(tokens, state, ctrl, isDark),
                      1 => _buildSecurityTab(tokens, state, ctrl, isDark),
                      2 => const KeyboardShortcutSettings(),
                      _ => _buildNetworkTab(tokens, state, ctrl, isDark),
                    },
                  ),
                ),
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
    final preferences = local.preferences;
    final loginDetail = switch (preferences.loginItemStatus) {
      'enabled' => '系统已登记登录时打开 FarLink。',
      'absent' => '当前没有 FarLink 登录项。',
      'needs_approval' => '请在系统设置中批准 FarLink 登录项。',
      'unavailable' => '无法确认当前登录项。',
      _ => '当前客户端不提供登录项设置。',
    };
    final updateButtonText = TextStyle(
      fontFamily: farlinkDefaultFontFamily(),
      fontFamilyFallback: farlinkFontFamilyFallback(),
      fontSize: 13,
      fontWeight: FontWeight.w400,
      height: 1.3,
      leadingDistribution: TextLeadingDistribution.even,
      letterSpacing: .6,
    );
    final updateStatus = preferences.updateCheckStatus;
    final updateDetail = switch (updateStatus) {
      'checking' => '正在检查更新…',
      'current' => '当前已是最新版本。',
      'available' => '可更新至 ${preferences.updateReleaseTag}。',
      'proxy_failed' => '更新检查无法通过配置的代理连接。',
      'failed' => '更新检查失败，请稍后重试。',
      null => '当前客户端不提供更新检查。',
      _ => '开启后，FarLink 运行期间会定期检查新版本。',
    };
    final savePreviews = state.configuredSaveRemotePreviews;
    final wakeSharing = local.shareLanWakeMac;
    final wakeSharingSupported =
        state.snapshot.coreLoaded && !state.mobileViewer && wakeSharing != null;
    final activeSpec = specForAccent(state.accentColor);
    final isMobile = state.mobileViewer;
    final appearanceCard = _WinCard(
      isDark: isDark,
      children: [
        Padding(
          padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 13),
          child: isMobile
              ? Column(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    Row(
                      children: [
                        Icon(
                          LucideIcons.palette,
                          size: 18,
                          color: tokens.textPrimary,
                        ),
                        const SizedBox(width: 10),
                        Text(
                          '外观模式',
                          style: TextStyle(
                            fontSize: 13.5,
                            fontWeight: FontWeight.w500,
                            color: tokens.textPrimary,
                          ),
                        ),
                      ],
                    ),
                    const SizedBox(height: 10),
                    _AppearanceModeSwitch(
                      mode: state.themeMode,
                      isDark: isDark,
                      onChanged: ctrl.setThemeMode,
                    ),
                  ],
                )
              : Row(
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
          padding: isMobile
              ? const EdgeInsets.fromLTRB(16, 12, 16, 14)
              : const EdgeInsets.fromLTRB(48, 13, 16, 13),
          child: isMobile
              ? Column(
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
                    const SizedBox(height: 10),
                    Wrap(
                      spacing: 10,
                      runSpacing: 10,
                      children: [
                        for (final spec in kFarlinkAccents)
                          _AccentSwatch(
                            spec: spec,
                            selected: state.accentColor == spec.accent,
                            isDark: isDark,
                            onTap: () => ctrl.setAccentColor(spec.accent),
                          ),
                      ],
                    ),
                  ],
                )
              : Row(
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
                    Wrap(
                      spacing: 8,
                      runSpacing: 8,
                      children: [
                        for (final spec in kFarlinkAccents)
                          _AccentSwatch(
                            spec: spec,
                            selected: state.accentColor == spec.accent,
                            isDark: isDark,
                            onTap: () => ctrl.setAccentColor(spec.accent),
                          ),
                      ],
                    ),
                  ],
                ),
        ),
        if (!isMobile &&
            (preferences.themeMode == null || preferences.accentColor == null))
          Padding(
            padding: const EdgeInsets.fromLTRB(48, 12, 16, 12),
            child: Text('当前客户端的外观更改仅本次有效。',
                style: TextStyle(fontSize: 12, color: tokens.textMuted)),
          ),
      ],
    );

    final previewSource = state.configuredRemotePreviewSource;
    final previewCard = _WinCard(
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
        if (savePreviews == true && previewSource != null)
          Padding(
            padding: EdgeInsets.fromLTRB(isMobile ? 16 : 48, 10, 16, 12),
            child: Row(
              children: [
                Expanded(
                  child: Text(
                    '预览图来源',
                    style: TextStyle(
                      fontSize: 13,
                      fontWeight: FontWeight.w500,
                      color: tokens.textPrimary,
                    ),
                  ),
                ),
                const SizedBox(width: 8),
                SizedBox(
                  width: isMobile ? 158 : 184,
                  child: _WinDropdownButton(
                    items: const ['桌面壁纸（默认）', '实时画面截图'],
                    selectedIndex: previewSource == 'screenshot' ? 1 : 0,
                    onSelected: (i) {
                      final source = i == 1 ? 'screenshot' : 'wallpaper';
                      if (previewSource != source) ctrl.setRemotePreviewSource(source);
                    },
                  ),
                ),
              ],
            ),
          ),
      ],
    );

    if (isMobile) {
      final mu = state.mobileUpdate;
      final isAndroid = Platform.isAndroid;
      final mobileUpdateDetail = switch (mu.checkStatus) {
        'checking' => '正在检查更新…',
        'current' => '当前已是最新版本（${local.version}）。',
        'available' => '发现新版本 ${mu.tag.isNotEmpty ? mu.tag : mu.version}。',
        'failed' => mu.error.isNotEmpty ? '检查更新失败：${mu.error}' : '检查更新失败，请稍后重试。',
        _ => '当前版本 ${local.version}，点击检查并自动下载安装包。',
      };
      final mobileDownloading =
          mu.downloadStatus == 'downloading' || mu.downloadStatus == 'verifying';
      final mobileProgress = mu.totalBytes > 0
          ? (mu.downloadedBytes / mu.totalBytes).clamp(0.0, 1.0)
          : null;
      return Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          appearanceCard,
          const SizedBox(height: 10),
          _WinCard(
            isDark: isDark,
            children: [
              _WinSwitchRow(
                icon: LucideIcons.logOut,
                title: '断开远控会话时二次确认',
                subtitle: '退出远控连接前弹出确认提示',
                value: !state.skipCloseSessionConfirm,
                onChanged: (v) => ctrl.setSkipCloseSessionConfirm(!v),
              ),
            ],
          ),
          if (isAndroid) ...[
            const SizedBox(height: 10),
            _WinCard(
              isDark: isDark,
              children: [
                Padding(
                  padding: const EdgeInsets.fromLTRB(16, 13, 16, 13),
                  child: Column(
                    crossAxisAlignment: CrossAxisAlignment.start,
                    children: [
                      Row(
                        children: [
                          Icon(
                            LucideIcons.refreshCw,
                            size: 16,
                            color: tokens.textSecondary,
                          ),
                          const SizedBox(width: 12),
                          Expanded(
                            child: Column(
                              crossAxisAlignment: CrossAxisAlignment.start,
                              children: [
                                Text(
                                  '应用更新',
                                  style: TextStyle(
                                    fontSize: 13.5,
                                    fontWeight: FontWeight.w500,
                                    color: tokens.textPrimary,
                                  ),
                                ),
                                const SizedBox(height: 2),
                                Text(
                                  mobileUpdateDetail,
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
                      if (mobileDownloading) ...[
                        const SizedBox(height: 10),
                        ClipRRect(
                          borderRadius: BorderRadius.circular(4),
                          child: SizedBox(
                            height: 6,
                            child: Stack(
                              fit: StackFit.expand,
                              children: [
                                ColoredBox(color: tokens.softButtonBg),
                                if (mobileProgress != null)
                                  FractionallySizedBox(
                                    alignment: Alignment.centerLeft,
                                    widthFactor: mobileProgress,
                                    child: ColoredBox(color: tokens.brandBlue),
                                  ),
                              ],
                            ),
                          ),
                        ),
                        const SizedBox(height: 4),
                        Text(
                          mu.downloadStatus == 'verifying'
                              ? '正在校验安装包完整性…'
                              : mobileProgress != null
                              ? '正在下载 ${(mobileProgress * 100).round()}% (${(mu.downloadedBytes / 1048576).toStringAsFixed(1)} / ${(mu.totalBytes / 1048576).toStringAsFixed(1)} MB)'
                              : '正在下载更新包…',
                          style: TextStyle(
                            fontSize: 11,
                            color: tokens.textSecondary,
                          ),
                        ),
                      ],
                      const SizedBox(height: 10),
                      Wrap(
                        spacing: 8,
                        runSpacing: 8,
                        children: [
                          ShadButton.outline(
                            size: ShadButtonSize.sm,
                            textStyle: updateButtonText,
                            enabled: mu.checkStatus != 'checking' && !mobileDownloading,
                            onPressed:
                                mu.checkStatus == 'checking' || mobileDownloading
                                ? null
                                : ctrl.checkForUpdate,
                            child: const Text('检查更新'),
                          ),
                          if (mu.checkStatus == 'available' &&
                              mu.downloadUrl.isNotEmpty &&
                              !mobileDownloading &&
                              mu.downloadStatus != 'needs_permission')
                            ShadButton(
                              size: ShadButtonSize.sm,
                              onPressed: ctrl.downloadAndInstallMobileUpdate,
                              child: const Text('下载并安装'),
                            ),
                          if (mobileDownloading)
                            ShadButton.outline(
                              size: ShadButtonSize.sm,
                              onPressed: ctrl.cancelMobileUpdateDownload,
                              child: const Text('取消下载'),
                            ),
                          if (mu.downloadStatus == 'needs_permission')
                            ShadButton(
                              size: ShadButtonSize.sm,
                              onPressed: ctrl.installPendingMobileUpdate,
                              child: const Text('授权后继续安装'),
                            ),
                        ],
                      ),
                    ],
                  ),
                ),
              ],
            ),
          ],
          if (savePreviews != null) ...[
            const SizedBox(height: 10),
            previewCard,
          ],
        ],
      );
    }

    final dlStatus = preferences.updateDownloadStatus ?? 'idle';
    final isDownloading = dlStatus == 'downloading' || dlStatus == 'verifying';
    final isReady = dlStatus == 'ready';
    final canCheck = updateStatus != 'checking' && !isDownloading;
    final showUpdateDetails = updateStatus == 'available' ||
        isDownloading ||
        isReady ||
        (dlStatus == 'failed' && (preferences.updateError ?? '').isNotEmpty);

    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        appearanceCard,
        const SizedBox(height: 10),
        _WinCard(
          isDark: isDark,
          children: [
            _WinSwitchRow(
              icon: LucideIcons.power,
              title: '开机自动启动',
              subtitle: loginDetail,
              value: switch (preferences.loginItemStatus) {
                'enabled' || 'needs_approval' => true,
                'absent' => false,
                _ => preferences.openAtLogin,
              },
              enabled: preferences.loginItemStatus != 'unavailable',
              onChanged: ctrl.setOpenAtLogin,
            ),
            if (local.platform == 'macos')
              _WinSwitchRow(
                indentWithoutIcon: true,
                title: '关闭主窗口时隐藏到菜单栏托盘',
                subtitle: '关闭窗口后继续在后台运行，可从菜单栏图标重新打开或退出',
                value: state.closeToTray,
                onChanged: ctrl.setCloseToTray,
              ),
            _WinSwitchRow(
              indentWithoutIcon: true,
              title: '断开远控会话时二次确认',
              subtitle: '关闭连接窗口或退出远控前弹出确认提示',
              value: !state.skipCloseSessionConfirm,
              onChanged: (v) => ctrl.setSkipCloseSessionConfirm(!v),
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
            _WinSwitchRow(
              icon: LucideIcons.monitor,
              title: '桌面采集的休眠保护',
              subtitle: switch (local.captureSleepProtection) {
                CaptureSleepProtection.notRequested => '当前未请求阻止系统休眠。',
                CaptureSleepProtection.requestAccepted => '系统已接受本次采集的休眠保护请求。',
                CaptureSleepProtection.requestUnconfirmed => '无法确认系统已接受休眠保护请求。',
                CaptureSleepProtection.unsupported => '当前客户端无法报告休眠保护请求状态。',
              },
              value: preferences.capturePreventSleep,
              onChanged: ctrl.setCapturePreventSleep,
            ),
          ],
        ),
        const SizedBox(height: 10),
        _WinCard(
          isDark: isDark,
          children: [
            _WinSwitchRow(
              icon: LucideIcons.refreshCw,
              title: '自动检查更新',
              subtitle: updateDetail,
              value: preferences.automaticUpdateChecks,
              onChanged: ctrl.setAutomaticUpdateChecks,
              beforeSwitch: updateStatus == null
                  ? null
                  : ShadButton(
                      size: ShadButtonSize.sm,
                      enabled: canCheck,
                      height: 32,
                      padding: const EdgeInsets.symmetric(horizontal: 14),
                      textStyle: updateButtonText,
                      backgroundColor: canCheck ? tokens.brandBlue : tokens.textMuted,
                      onPressed: canCheck ? ctrl.checkForUpdate : null,
                      child: const Text('检查更新'),
                    ),
            ),
            if (updateStatus != null && showUpdateDetails)
              Padding(
                padding: const EdgeInsets.fromLTRB(48, 12, 16, 12),
                child: Builder(
                  builder: (_) {
                    final dlBytes = preferences.updateDownloadedBytes ?? 0;
                    final totalBytes = preferences.updateTotalBytes ?? 0;
                    final canAuto = preferences.updateCanAutoInstall == true;
                    final progress = totalBytes > 0
                        ? (dlBytes / totalBytes).clamp(0.0, 1.0)
                        : null;
                    return Column(
                      crossAxisAlignment: CrossAxisAlignment.start,
                      children: [
                        if (isDownloading) ...[
                          ClipRRect(
                            borderRadius: BorderRadius.circular(4),
                            child: SizedBox(
                              height: 6,
                              child: Stack(
                                fit: StackFit.expand,
                                children: [
                                  ColoredBox(color: tokens.softButtonBg),
                                  if (progress != null)
                                    FractionallySizedBox(
                                      alignment: Alignment.centerLeft,
                                      widthFactor: progress,
                                      child: ColoredBox(color: tokens.brandBlue),
                                    ),
                                ],
                              ),
                            ),
                          ),
                          const SizedBox(height: 5),
                          Text(
                            dlStatus == 'verifying'
                                ? '正在校验安装包 SHA-256…'
                                : progress != null
                                ? '正在下载更新 ${(progress * 100).round()}% (${(dlBytes / 1048576).toStringAsFixed(1)} / ${(totalBytes / 1048576).toStringAsFixed(1)} MB)'
                                : '正在下载更新包…',
                            style: TextStyle(
                              fontSize: 11.5,
                              color: tokens.textSecondary,
                            ),
                          ),
                          const SizedBox(height: 8),
                        ] else if (dlStatus == 'failed' &&
                            (preferences.updateError ?? '').isNotEmpty) ...[
                          Text(
                            '自动更新失败：${preferences.updateError}',
                            style: TextStyle(
                              fontSize: 11.5,
                              color: tokens.danger,
                            ),
                          ),
                          const SizedBox(height: 8),
                        ] else if (isReady) ...[
                          Text(
                            '新版本已下载并校验通过，点击下方按钮自动完成替换并重启。',
                            style: TextStyle(
                              fontSize: 11.5,
                              color: tokens.onlineGreen,
                            ),
                          ),
                          const SizedBox(height: 8),
                        ],
                        Wrap(
                          spacing: 8,
                          runSpacing: 8,
                          children: [
                            if (updateStatus == 'available' &&
                                canAuto &&
                                !isDownloading &&
                                !isReady)
                              ShadButton(
                                size: ShadButtonSize.sm,
                                onPressed: ctrl.downloadUpdate,
                                child: const Text('立即自动更新'),
                              ),
                            if (isDownloading)
                              ShadButton.outline(
                                size: ShadButtonSize.sm,
                                onPressed: ctrl.cancelUpdateDownload,
                                child: const Text('取消下载'),
                              ),
                            if (isReady)
                              ShadButton(
                                size: ShadButtonSize.sm,
                                onPressed: () =>
                                    unawaited(ctrl.installDownloadedUpdate()),
                                child: const Text('安装并重启'),
                              ),
                            if (updateStatus == 'available')
                              ShadButton.outline(
                                size: ShadButtonSize.sm,
                                onPressed: ctrl.openUpdateRelease,
                                child: const Text('查看新版本'),
                              ),
                          ],
                        ),
                      ],
                    );
                  },
                ),
              ),
            _SettingsLinkRow(
              icon: LucideIcons.info,
              title: '关于 Farlink',
              detail: '版本 ${local.version}',
              onPressed: () => showFarlinkAboutDialog(context, local),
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
              subtitle: preferences.dragDropPrompt == null
                  ? '当前客户端不提供被控端拖放提示。'
                  : '将文件拖入 FarLink 后，可确认发送给当前主控端。',
              value: preferences.dragDropPrompt,
              onChanged: ctrl.setDragDropPrompt,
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
              subtitle: preferences.clipboardAssistDetect == null
                  ? '当前客户端不提供协助信息识别。'
                  : '在前台打开远程协助时提示使用剪贴板中的设备信息。',
              value: preferences.clipboardAssistDetect,
              onChanged: ctrl.setClipboardAssistDetect,
            ),
          ],
        ),
        const SizedBox(height: 10),
        previewCard,
        const SizedBox(height: 10),
        _WinCard(
          isDark: isDark,
          children: const [ReceiveDirectorySetting()],
        ),
      ],
    );
  }

  void _openTrustedDialog() {
    if (ref.read(farlinkControllerProvider).mobileViewer) {
      unawaited(
        pushMobileSecondaryPage<void>(
          context,
          title: '受信任设备',
          bodyBuilder: (_) => const TrustedDevicesDialog(),
        ),
      );
      return;
    }
    showShadDialog<void>(
      context: context,
      builder: (_) => const TrustedDevicesDialog(),
    );
  }

  Widget _buildSecurityTab(
    FarlinkTokens tokens,
    FarlinkAppState state,
    FarlinkController ctrl,
    bool isDark,
  ) {
    final local = state.snapshot.local;
    final trustedDevices = _SettingsLinkRow(
      icon: LucideIcons.shieldCheck,
      title: '受信任设备',
      detail: '${state.snapshot.trustedDevices.length} 台',
      onPressed: _openTrustedDialog,
    );
    final trustedOnly = _WinSwitchRow(
      icon: LucideIcons.userCheck,
      title: '仅允许受信任设备连接',
      subtitle: '开启后，未配对且未通过账号同步信任的设备无法接入本机',
      value: local.trustedDevicesOnly,
      onChanged: state.mobileViewer
          ? ctrl.setTrustedOnly
          : (v) => ctrl.updateSettings({'trusted_devices_only': v}),
    );
    if (state.mobileViewer) {
      return _WinCard(isDark: isDark, children: [trustedOnly, trustedDevices]);
    }
    final sameAccount = state.configuredSameAccountControl;
    final hostFileTransfer = state.configuredHostFileTransfer;
    final microphonePlayback = local.microphonePlaybackAllowed;
    final playbackBlock = local.microphonePlaybackUnavailable;
    final appLock = ctrl.supportsAppLock ? state.appLock : null;
    final appLockSubtitle = switch (appLock) {
      null => '当前桌面核心不支持客户端锁定。',
      AppLockState(enabled: false) => '使用本机应用口令保护客户端。',
      AppLockState(:final idleMinutes, :final lockOnStart) =>
        '空闲 $idleMinutes 分钟后锁定 · 启动时${lockOnStart ? '锁定' : '保持解锁'}',
    };

    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        _WinCard(
          isDark: isDark,
          children: [
            _WinSwitchRow(
              icon: LucideIcons.monitorSmartphone,
              title: '允许同账号控制本设备',
              subtitle: switch ((sameAccount, local.sameAccountControlEffective)) {
                (null, _) => '当前核心不支持同账号控制。',
                (true, false) => '已开启，须允许远程协助且账号设备已验证后才会生效。',
                _ => '关闭会断开依赖账号信任的连接；手动配对和独立授权不受影响。',
              },
              value: sameAccount,
              onChanged: ctrl.setAllowSameAccountControl,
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
              subtitle: state.configuredRemoteAssist == null
                  ? '当前核心未报告入站协助设置。'
                  : '关闭会停止接收入站连接并断开现有协助；仍可主动连接其他设备。',
              value: state.configuredRemoteAssist,
              onChanged: ctrl.setAllowRemoteAssist,
            ),
          ],
        ),
        const SizedBox(height: 10),
        _WinCard(
          isDark: isDark,
          children: [
            _WinSwitchRow(
              icon: LucideIcons.shieldCheck,
              title: '连接前本机弹窗确认',
              subtitle: state.configuredConfirmIncomingConnections == null
                  ? '当前核心不支持连接前本机弹窗确认。'
                  : '开启后，新的入站远控需在本机窗口手动确认，30 秒未确认或客户端锁定时自动拒绝。',
              value: state.configuredConfirmIncomingConnections,
              onChanged: ctrl.setConfirmIncomingConnections,
            ),
            Padding(
              padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 12),
              child: Row(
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
                          '远程协助验证',
                          style: TextStyle(
                            fontSize: 13.5,
                            fontWeight: FontWeight.w500,
                            color: tokens.textPrimary,
                          ),
                        ),
                        const SizedBox(height: 3),
                        Text(
                          '当前版本暂不支持选择密码类型。',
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
              subtitle: hostFileTransfer == null
                  ? '当前核心无法设置本机的文件互传权限。'
                  : '允许通过文件窗口、拖拽和剪贴板互传文件。关闭会立即撤权，重新开启后需重新连接。',
              value: hostFileTransfer ?? false,
              enabled: hostFileTransfer != null,
              onChanged: ctrl.setHostFileTransferAllowed,
            ),
          ],
        ),
        if (microphonePlayback != null) ...[
          const SizedBox(height: 10),
          _WinCard(
            isDark: isDark,
            children: [
              _WinSwitchRow(
                icon: LucideIcons.mic,
                title: '允许播放控制端麦克风',
                subtitle: playbackBlock == null
                    ? '仅在本次运行期间有效。关闭会立即停止播放。'
                    : sessionMediaReason(playbackBlock),
                value: microphonePlayback,
                enabled: microphonePlayback || playbackBlock == null,
                onChanged: ctrl.setMicrophonePlaybackAllowed,
              ),
            ],
          ),
        ],
        const SizedBox(height: 10),
        _WinCard(
          isDark: isDark,
          children: [
            trustedOnly,
            trustedDevices,
            _WinSwitchRow(
              icon: LucideIcons.eyeOff,
              title: '被控时自动开启隐私屏',
              subtitle: '连接建立后隐藏本机显示内容，保护本地操作隐私',
              value: local.privacyOnConnect,
              onChanged: (v) => ctrl.updateSettings({'privacy_on_connect': v}),
            ),
          ],
        ),
        if (!state.mobileViewer) ...[
          const SizedBox(height: 10),
          _WinCard(
            isDark: isDark,
            children: [
              _WinSwitchRow(
                icon: LucideIcons.lock,
                title: '客户端锁定',
                subtitle: appLockSubtitle,
                value: appLock?.enabled ?? false,
                enabled: appLock != null,
                onChanged: (enabled) {
                  if (appLock != null) _editAppLock(ctrl, appLock, disable: !enabled);
                },
              ),
              if (appLock?.enabled == true)
                Padding(
                  padding: const EdgeInsets.fromLTRB(48, 12, 16, 12),
                  child: Wrap(
                    spacing: 8,
                    runSpacing: 8,
                    children: [
                      ShadButton.outline(
                        onPressed: () => _editAppLock(ctrl, appLock!),
                        child: const Text('修改锁定设置'),
                      ),
                      ShadButton.outline(
                        onPressed: () {
                          final result = ctrl.changeAppLock(AppLockAction.lock);
                          if (result != AppLockResult.ok) {
                            ctrl.emitToast(result.errorMessage, isError: true);
                          }
                        },
                        child: const Text('立即锁定'),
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

  void _editAppLock(
    FarlinkController controller,
    AppLockState lock, {
    bool disable = false,
  }) {
    showShadDialog<void>(
      context: context,
      builder: (_) => _AppLockSettingsDialog(
        controller: controller,
        lock: lock,
        disable: disable,
      ),
    );
  }

  Widget _buildNetworkTab(
    FarlinkTokens tokens,
    FarlinkAppState state,
    FarlinkController ctrl,
    bool isDark,
  ) {
    const proxyModes = ['不使用代理', '跟随系统代理', 'HTTP 代理', 'SOCKS5 代理'];
    final preferences = state.snapshot.local.preferences;
    final savedProxy = preferences.proxy;
    final mode = _proxyDraftMode ?? savedProxy?.mode ?? NetworkProxyMode.direct;
    final proxyDetail = switch (preferences.signalProxyStatus) {
      'direct' => '当前信令连接使用直连。',
      'http' => '当前信令连接通过 HTTP 代理。',
      'socks5' => '当前信令连接通过 SOCKS5 代理。',
      'pending' => '正在建立新的信令连接。',
      'deferred' => '现有会话继续使用原连接。会话结束后将应用新代理。',
      'managed' => '用于本应用发起的连接和更新检查。主机服务独立连接。',
      'unavailable' => '无法使用配置的代理建立信令连接。',
      'failed' => '信令连接失败，请检查代理与服务器。',
      _ => '适用于信令连接和更新检查。',
    };
    final isMobile = state.mobileViewer;
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        if (!isMobile) ...[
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
                      if (savedProxy != null)
                        _WinDropdownButton(
                          items: proxyModes,
                          selectedIndex: mode.index,
                          onSelected: (i) => _editProxy(NetworkProxyMode.values[i]),
                        ),
                    ],
                  ),
                  const SizedBox(height: 8),
                  Padding(
                    padding: const EdgeInsets.only(left: 32),
                    child: Text(
                      savedProxy == null ? '当前客户端不提供代理设置。' : proxyDetail,
                      style: TextStyle(fontSize: 12, color: tokens.textMuted),
                    ),
                  ),
                  if (savedProxy != null && mode.needsEndpoint) ...[
                    const SizedBox(height: 12),
                    Padding(
                      padding: const EdgeInsets.only(left: 32),
                      child: Row(
                        children: [
                          Expanded(
                            flex: 3,
                            child: ShadInput(
                              controller: _proxyHostCtrl,
                              onChanged: (_) => _editProxy(mode),
                              placeholder: const Text('代理主机地址'),
                            ),
                          ),
                          const SizedBox(width: 8),
                          Expanded(
                            child: ShadInput(
                              controller: _proxyPortCtrl,
                              onChanged: (_) => _editProxy(mode),
                              keyboardType: TextInputType.number,
                              placeholder: const Text('端口'),
                            ),
                          ),
                        ],
                      ),
                    ),
                  ],
                  if (savedProxy != null && _proxyDraftMode != null) ...[
                    const SizedBox(height: 10),
                    Align(
                      alignment: Alignment.centerLeft,
                      child: Padding(
                        padding: const EdgeInsets.only(left: 32),
                        child: ShadButton(
                          size: ShadButtonSize.sm,
                          onPressed: () => _saveProxy(ctrl, mode),
                          child: const Text('保存代理设置'),
                        ),
                      ),
                    ),
                    if (_proxyError case final error?)
                      Padding(
                        padding: const EdgeInsets.only(left: 32, top: 8),
                        child: Text(error, style: TextStyle(color: tokens.danger)),
                      ),
                  ],
                ],
              ),
            ),
          ],
        ),
        const SizedBox(height: 10),
        ],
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
                padding: isMobile
                    ? const EdgeInsets.fromLTRB(16, 10, 16, 14)
                    : const EdgeInsets.fromLTRB(48, 12, 16, 14),
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.stretch,
                  children: [
                    if (isMobile) ...[
                      ShadInput(
                        controller: _hostCtrl,
                        placeholder: const Text('服务器地址（IP、域名或 wss://）'),
                      ),
                      const SizedBox(height: 8),
                      ShadInput(
                        controller: _portCtrl,
                        keyboardType: TextInputType.number,
                        placeholder: const Text('端口 (9099)'),
                      ),
                    ] else
                      Row(
                        children: [
                          Expanded(
                            flex: 3,
                            child: ShadInput(
                              controller: _hostCtrl,
                              placeholder: const Text('服务器地址（IP、域名或 wss://）'),
                            ),
                          ),
                          const SizedBox(width: 8),
                          Expanded(
                            child: ShadInput(
                              controller: _portCtrl,
                              keyboardType: TextInputType.number,
                              placeholder: const Text('端口 (9099)'),
                            ),
                          ),
                        ],
                      ),
                    const SizedBox(height: 10),
                    Wrap(
                      spacing: 8,
                      runSpacing: 8,
                      children: [
                        ShadButton(
                          size: ShadButtonSize.sm,
                          onPressed: _checkingServerCert
                              ? null
                              : () => _saveSelfHosted(ctrl),
                          child: Text(
                            _checkingServerCert ? '正在检测证书…' : '保存并检测证书',
                          ),
                        ),
                        ShadButton.outline(
                          size: ShadButtonSize.sm,
                          onPressed: _checkingServerCert
                              ? null
                              : () => _inspectDraftCert(ctrl),
                          child: const Text('查看目标证书'),
                        ),
                        if (state.snapshot.local.trustedServerCertManaged)
                          ShadButton.outline(
                            size: ShadButtonSize.sm,
                            onPressed: _checkingServerCert
                                ? null
                                : () => ctrl.clearTrustedServerCertificate(),
                            child: const Text('移除证书信任'),
                          ),
                      ],
                    ),
                    if (_error case final message?) ...[
                      const SizedBox(height: 8),
                      Text(
                        message,
                        style: TextStyle(fontSize: 12, color: tokens.danger),
                      ),
                    ],
                    if (state.snapshot.local.serverHost.isNotEmpty) ...[
                      const SizedBox(height: 12),
                      _ServerTlsStatusCard(
                        tokens: tokens,
                        local: state.snapshot.local,
                        checking: _checkingServerCert,
                        onInspect: () => _inspectAndMaybePromptCert(
                          ctrl,
                          state.snapshot.local.serverHost,
                          state.snapshot.local.serverPort > 0
                              ? state.snapshot.local.serverPort
                              : 9099,
                          openAlways: true,
                        ),
                        onReconnect: ctrl.reconnectSignal,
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
}

class _AppLockSettingsDialog extends StatefulWidget {
  const _AppLockSettingsDialog({
    required this.controller,
    required this.lock,
    required this.disable,
  });

  final FarlinkController controller;
  final AppLockState lock;
  final bool disable;

  @override
  State<_AppLockSettingsDialog> createState() => _AppLockSettingsDialogState();
}

class _AppLockSettingsDialogState extends State<_AppLockSettingsDialog> {
  final _currentPassword = TextEditingController();
  final _newPassword = TextEditingController();
  final _confirmPassword = TextEditingController();
  late int _idleMinutes = widget.lock.idleMinutes;
  late bool _lockOnStart = widget.lock.lockOnStart;
  String? _error;

  @override
  void dispose() {
    _currentPassword.dispose();
    _newPassword.dispose();
    _confirmPassword.dispose();
    super.dispose();
  }

  void _save() {
    if (widget.lock.enabled && _currentPassword.text.isEmpty) {
      setState(() => _error = '请输入当前本机应用口令。');
      return;
    }
    if (!widget.disable && _newPassword.text != _confirmPassword.text) {
      setState(() => _error = '两次输入的新口令不一致。');
      return;
    }
    final result = widget.controller.changeAppLock(
      widget.disable ? AppLockAction.disable : AppLockAction.configure,
      currentPassword: widget.lock.enabled ? _currentPassword.text : null,
      newPassword: widget.disable ? null : _newPassword.text,
      idleMinutes: _idleMinutes,
      lockOnStart: _lockOnStart,
    );
    _currentPassword.clear();
    if (result == AppLockResult.ok) {
      _newPassword.clear();
      _confirmPassword.clear();
      Navigator.of(context).pop();
    } else {
      setState(() => _error = result.errorMessage);
    }
  }

  @override
  Widget build(BuildContext context) {
    final enabled = widget.lock.enabled;
    final tokens = FarlinkTokens.of(context);
    return ShadDialog(
      title: Text(widget.disable ? '关闭客户端锁定' : enabled ? '修改锁定设置' : '启用客户端锁定'),
      description: Text(widget.disable
          ? '请输入本机应用口令确认关闭。'
          : '本机应用口令至少 6 个字符，用于解锁此客户端。'),
      actions: [
        ShadButton.outline(
          onPressed: () => Navigator.of(context).pop(),
          child: const Text('取消'),
        ),
        ShadButton(
          onPressed: _save,
          child: Text(widget.disable ? '确认关闭' : '保存'),
        ),
      ],
      child: Column(
        mainAxisSize: MainAxisSize.min,
        crossAxisAlignment: CrossAxisAlignment.stretch,
        spacing: 10,
        children: [
          if (enabled)
            _passwordField('当前本机应用口令', _currentPassword, autofocus: true),
          if (!widget.disable) ...[
            _passwordField(
              enabled ? '新口令（留空则保留）' : '本机应用口令',
              _newPassword,
              autofocus: !enabled,
            ),
            _passwordField('确认新口令', _confirmPassword),
            Row(
              children: [
                const Expanded(child: Text('自动锁定时间')),
                _WinDropdownButton(
                  items: [for (final minutes in AppLockState.idleOptions) '$minutes 分钟'],
                  selectedIndex: AppLockState.idleOptions.indexOf(_idleMinutes),
                  onSelected: (index) => setState(() {
                    _idleMinutes = AppLockState.idleOptions[index];
                  }),
                ),
              ],
            ),
            Row(
              children: [
                const Expanded(child: Text('启动时锁定')),
                ShadSwitch(
                  value: _lockOnStart,
                  onChanged: (value) => setState(() => _lockOnStart = value),
                ),
              ],
            ),
          ],
          if (_error case final message?)
            Semantics(
              liveRegion: true,
              child: Text(message, style: TextStyle(color: tokens.danger)),
            ),
        ],
      ),
    );
  }

  Widget _passwordField(
    String label,
    TextEditingController controller, {
    bool autofocus = false,
  }) => Column(
    crossAxisAlignment: CrossAxisAlignment.stretch,
    spacing: 4,
    children: [
      Text(label),
      Semantics(
        label: label,
        child: ShadInput(
          controller: controller,
          autofocus: autofocus,
          obscureText: true,
          autocorrect: false,
          enableSuggestions: false,
        ),
      ),
    ],
  );
}

void showFarlinkAboutDialog(BuildContext context, LocalDeviceState local) {
  final tokens = FarlinkTokens.of(context);
  final platform = switch (local.platform) {
    'windows' => 'Windows',
    'macos' => 'macOS',
    'linux' => 'Linux',
    'ios' => 'iOS',
    'android' => 'Android',
    _ => local.platform,
  };
  showShadDialog<void>(
    context: context,
    builder: (ctx) => ShadDialog(
      constraints: const BoxConstraints(maxWidth: 360),
      title: const Text('关于 Farlink'),
      actions: [
        ShadButton(
          size: ShadButtonSize.sm,
          onPressed: () => Navigator.of(ctx).pop(),
          child: const Text('关闭'),
        ),
      ],
      child: Padding(
        padding: const EdgeInsets.symmetric(vertical: 10),
        child: Row(
          children: [
            const FarlinkAppIconBadge(size: 48, borderRadius: 8),
            const SizedBox(width: 14),
            Expanded(
              child: Column(
                mainAxisSize: MainAxisSize.min,
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  Text(
                    '版本 ${local.version} · $platform',
                    style: TextStyle(
                      fontSize: 13.5,
                      fontWeight: FontWeight.w500,
                      color: tokens.textPrimary,
                    ),
                  ),
                  const SizedBox(height: 5),
                  Text(
                    local.signalConnected
                        ? (local.selfHosted ? '信令服务已连接（自建）' : '信令服务已连接')
                        : '信令服务未连接',
                    style: TextStyle(fontSize: 12, color: tokens.textMuted),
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

class _SettingsLinkRow extends StatelessWidget {
  const _SettingsLinkRow({
    required this.icon,
    required this.title,
    required this.detail,
    required this.onPressed,
  });

  final IconData icon;
  final String title;
  final String detail;
  final VoidCallback onPressed;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return ShadButton.ghost(
      expands: true,
      height: 48,
      padding: const EdgeInsets.symmetric(horizontal: 16),
      onPressed: onPressed,
      child: Row(
        children: [
          Icon(icon, size: 18, color: tokens.textPrimary),
          const SizedBox(width: 14),
          Text(
            title,
            style: TextStyle(
              fontSize: 13.5,
              fontWeight: FontWeight.w500,
              color: tokens.textPrimary,
            ),
          ),
          const SizedBox(width: 12),
          Expanded(
            child: Text(
              detail,
              maxLines: 1,
              overflow: TextOverflow.ellipsis,
              textAlign: TextAlign.end,
              style: TextStyle(
                fontSize: 12.5,
                fontWeight: FontWeight.w400,
                color: tokens.textSecondary,
              ),
            ),
          ),
          const SizedBox(width: 8),
          Icon(LucideIcons.chevronRight, size: 14, color: tokens.textMuted),
        ],
      ),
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
        borderRadius: farlinkPanelRadius,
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
    this.beforeSwitch,
    this.enabled = true,
  });

  final IconData? icon;
  final bool indentWithoutIcon;
  final String title;
  final String? subtitle;
  final String? linkLabel;
  final VoidCallback? onLinkTap;
  final Widget? beforeSwitch;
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
          if (beforeSwitch case final action?) ...[
            const SizedBox(width: 12),
            action,
          ],
          if (value case final saved?) ...[
            const SizedBox(width: 12),
            Semantics(
              label: title,
              child: ShadSwitch(value: saved, enabled: enabled, onChanged: onChanged),
            ),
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
        padding: const EdgeInsets.symmetric(vertical: 5),
        decoration: BoxDecoration(
          color: isDark ? tokens.pillBg : const Color(0xFFFFFFFF),
          borderRadius: farlinkPanelRadius,
          border: Border.all(color: tokens.border),
          boxShadow: const [
            BoxShadow(
              color: Color(0x1C000000),
              blurRadius: 16,
              offset: Offset(0, 6),
            ),
          ],
        ),
        child: Column(
          mainAxisSize: MainAxisSize.min,
          children: [
            for (var i = 0; i < widget.items.length; i++)
              _WinDropdownOption(
                label: widget.items[i],
                selected: idx == i,
                onTap: () {
                  _ctrl.hide();
                  widget.onSelected(i);
                },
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
              borderRadius: farlinkFieldRadius,
              border: Border.all(color: tokens.border),
            ),
            child: Row(
              mainAxisSize: MainAxisSize.min,
              mainAxisAlignment: MainAxisAlignment.spaceBetween,
              children: [
                Flexible(
                  child: Text(
                    widget.items[idx],
                    maxLines: 1,
                    overflow: TextOverflow.ellipsis,
                    style: TextStyle(fontSize: 12.5, color: tokens.textPrimary),
                  ),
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

class _WinDropdownOption extends StatefulWidget {
  const _WinDropdownOption({
    required this.label,
    required this.selected,
    required this.onTap,
  });

  final String label;
  final bool selected;
  final VoidCallback onTap;

  @override
  State<_WinDropdownOption> createState() => _WinDropdownOptionState();
}

class _WinDropdownOptionState extends State<_WinDropdownOption> {
  bool _hovered = false;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return MouseRegion(
      cursor: SystemMouseCursors.click,
      onEnter: (_) => setState(() => _hovered = true),
      onExit: (_) => setState(() => _hovered = false),
      child: GestureDetector(
        behavior: HitTestBehavior.opaque,
        onTap: widget.onTap,
        child: Container(
          height: 30,
          margin: const EdgeInsets.symmetric(horizontal: 5),
          padding: const EdgeInsets.symmetric(horizontal: 8),
          decoration: BoxDecoration(
            color: _hovered
                ? tokens.sidebarHoverBg
                : tokens.sidebarHoverBg.withValues(alpha: 0),
            borderRadius: farlinkCompactButtonRadius,
          ),
          alignment: Alignment.centerLeft,
          child: Row(
            children: [
              SizedBox(
                width: 16,
                child: widget.selected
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
                  widget.label,
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(
                    fontSize: 12.5,
                    fontWeight:
                        widget.selected ? FontWeight.w600 : FontWeight.w400,
                    color: widget.selected
                        ? tokens.keycapText
                        : tokens.textPrimary,
                  ),
                ),
              ),
            ],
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
        borderRadius: farlinkButtonRadius,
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
                  duration: farlinkButtonFeedback,
                  padding: const EdgeInsets.symmetric(
                    horizontal: 10,
                    vertical: 4,
                  ),
                  decoration: BoxDecoration(
                    color: mode == value
                        ? (isDark
                              ? tokens.cardHoverBg
                              : const Color(0xFFFFFFFF))
                        : (isDark
                              ? tokens.cardHoverBg
                              : const Color(0xFFFFFFFF))
                            .withValues(alpha: 0),
                    borderRadius: farlinkCompactButtonRadius,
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
              duration: farlinkButtonFeedback,
              width: 30,
              height: 30,
              padding: const EdgeInsets.all(3),
              decoration: BoxDecoration(
                shape: BoxShape.circle,
                border: Border.all(
                  color: widget.selected
                      ? fill
                      : (_hovered
                            ? tokens.border
                            : tokens.border.withValues(alpha: 0)),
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

class _ServerTlsStatusCard extends StatelessWidget {
  const _ServerTlsStatusCard({
    required this.tokens,
    required this.local,
    required this.checking,
    required this.onInspect,
    required this.onReconnect,
  });

  final FarlinkTokens tokens;
  final LocalDeviceState local;
  final bool checking;
  final VoidCallback onInspect;
  final VoidCallback onReconnect;

  @override
  Widget build(BuildContext context) {
    final isTlsError = local.signalTlsError;
    final connected = local.signalConnected;
    final statusColor = connected
        ? tokens.onlineGreen
        : isTlsError
        ? tokens.warning
        : tokens.textMuted;
    final statusText = connected
        ? '信令与 TLS 连接正常'
        : isTlsError
        ? '目标服务器 TLS 证书尚未受信任'
        : local.signalStatus == 'connecting' ||
              local.signalStatus == 'reconnecting'
        ? '正在连接信令服务器…'
        : '信令尚未连接';
    final hasPinnedCert = local.trustedServerCertFingerprint.isNotEmpty;

    return Container(
      padding: const EdgeInsets.all(12),
      decoration: BoxDecoration(
        color: isTlsError
            ? tokens.warning.withValues(alpha: 0.08)
            : tokens.cardBg,
        borderRadius: farlinkPanelRadius,
        border: Border.all(
          color: isTlsError
              ? tokens.warning.withValues(alpha: 0.35)
              : tokens.border,
        ),
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Row(
            children: [
              Container(
                width: 8,
                height: 8,
                decoration: BoxDecoration(
                  shape: BoxShape.circle,
                  color: statusColor,
                ),
              ),
              const SizedBox(width: 8),
              Expanded(
                child: Text(
                  '$statusText（${local.serverHost}:${local.serverPort > 0 ? local.serverPort : 9099}）',
                  style: TextStyle(
                    fontSize: 12.5,
                    fontWeight: FontWeight.w600,
                    color: tokens.textPrimary,
                  ),
                ),
              ),
              if (isTlsError)
                ShadButton(
                  size: ShadButtonSize.sm,
                  onPressed: checking ? null : onInspect,
                  child: const Text('查看并信任证书'),
                )
              else if (!connected)
                ShadButton.outline(
                  size: ShadButtonSize.sm,
                  onPressed: onReconnect,
                  child: const Text('重连'),
                ),
            ],
          ),
          if (hasPinnedCert) ...[
            const SizedBox(height: 6),
            Text(
              '已信任自建证书 · SHA-256: ${shortFingerprint(local.trustedServerCertFingerprint)}',
              style: TextStyle(
                fontSize: 11,
                fontFamily: 'monospace',
                color: tokens.textSecondary,
              ),
            ),
          ] else if (isTlsError) ...[
            const SizedBox(height: 6),
            Text(
              '点击「查看并信任证书」核对服务器指纹，确认后信令服务与账号登录将立即生效。',
              style: TextStyle(fontSize: 11.5, color: tokens.textSecondary),
            ),
          ],
        ],
      ),
    );
  }
}

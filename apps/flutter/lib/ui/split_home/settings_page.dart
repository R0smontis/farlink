import 'dart:async';
import 'dart:io';
import 'dart:convert';

import 'package:flutter/widgets.dart';
import 'package:url_launcher/url_launcher.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../widgets/form_dialog.dart';

import '../../core/app_access_lock.dart';
import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart'
    show CaptureSleepProtection, LocalDeviceState;
import '../../core/local_preferences.dart';
import '../../core/mcp/desktop_setup.dart';
import '../../core/session_media.dart';
import '../../core/server_certificate.dart';
import '../../core/signaling_binding.dart';
import '../../theme/farlink_theme.dart';
import '../dialogs/account_trusted_settings_dialogs.dart';
import '../dialogs/server_certificate_dialog.dart';
import '../dialogs/device_confirmation.dart';
import '../dialogs/signaling_binding_dialog.dart';
import '../session/keyboard_shortcut_settings.dart';
import '../widgets/home_icon.dart';
import '../widgets/settings_dropdown.dart';
import 'mcp_settings.dart';
import 'receive_directory_setting.dart';
import 'windows_home_layout.dart';

/// Unified Windows-style embedded Settings page (`13-win-settings-general.png` &
/// `14-win-settings-security.png` + `04-settings-keyboard.png` / `05-settings-network.png`).
class SettingsPage extends ConsumerStatefulWidget {
  const SettingsPage({super.key, this.initialTab = 0, this.updateAnchor});

  final int initialTab;
  final Key? updateAnchor;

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
    final windows = WindowsHome.enabled && !isMobile;
    final visibleTabs = [
      (0, '常规'),
      (1, '安全'),
      if (!isMobile) (2, '键盘'),
      (3, '网络'),
      if (!isMobile && McpDesktopSetup.supported) (4, 'MCP'),
    ];
    final tab = visibleTabs.any((t) => t.$1 == state.settingsTab)
        ? state.settingsTab
        : 0;

    final tabs = Wrap(
      spacing: windows ? 32 : 26,
      runSpacing: 8,
      children: [
        for (final (index, label) in visibleTabs)
          Semantics(
            selected: tab == index,
            button: true,
            child: MouseRegion(
              cursor: SystemMouseCursors.click,
              child: GestureDetector(
                behavior: HitTestBehavior.opaque,
                onTap: () {
                  setState(() => _error = null);
                  ctrl.setSettingsTab(index);
                  if (_scrollCtrl.hasClients) _scrollCtrl.jumpTo(0);
                },
                child: Column(
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    Text(
                      label,
                      style: TextStyle(
                        fontSize: windows ? 14 : 13.5,
                        height: windows ? 20 / 14 : null,
                        fontWeight: tab == index ? FontWeight.w600 : FontWeight.w400,
                        color: tab == index ? tokens.textPrimary : tokens.textSecondary,
                      ),
                    ),
                    const SizedBox(height: 6),
                    AnimatedContainer(
                      duration: farlinkButtonFeedback,
                      width: windows ? 16 : 20,
                      height: windows ? 3 : 2.5,
                      decoration: BoxDecoration(
                        color: tokens.brandBlue.withValues(alpha: tab == index ? 1 : 0),
                        borderRadius: BorderRadius.circular(2),
                      ),
                    ),
                  ],
                ),
              ),
            ),
          ),
      ],
    );
    final heading = Text(
      '设置',
      style: TextStyle(
        fontSize: windows ? 24 : 22,
        fontWeight: FontWeight.w700,
        color: tokens.textPrimary,
      ),
    );
    final body = Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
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
              1 => _buildSecurityTab(tokens, state, ctrl, isDark),
              2 => const KeyboardShortcutSettings(useHomeIcons: true),
              3 => _buildNetworkTab(tokens, state, ctrl, isDark),
              4 => const McpSettings(),
              _ => _buildGeneralTab(tokens, state, ctrl, isDark),
            },
          ),
        ),
      ],
    );

    if (windows) {
      return LayoutBuilder(
        builder: (_, box) {
          final gutter = WindowsHome.gutter(box.maxWidth);
          return ColoredBox(
            color: WindowsHome.workspace(tokens),
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                Padding(
                  padding: EdgeInsets.symmetric(horizontal: gutter),
                  child: SizedBox(
                    height: WindowsHome.heading,
                    child: Align(alignment: Alignment.centerLeft, child: heading),
                  ),
                ),
                Padding(
                  padding: EdgeInsets.fromLTRB(gutter, 7, gutter, 16),
                  child: tabs,
                ),
                Expanded(
                  child: RawScrollbar(
                    controller: _scrollCtrl,
                    thumbVisibility: true,
                    interactive: true,
                    thickness: 3,
                    radius: const Radius.circular(2),
                    crossAxisMargin: 4,
                    thumbColor: tokens.textSecondary.withValues(alpha: .55),
                    child: SingleChildScrollView(
                      controller: _scrollCtrl,
                      padding: EdgeInsets.fromLTRB(gutter, 0, gutter, 24),
                      child: body,
                    ),
                  ),
                ),
              ],
            ),
          );
        },
      );
    }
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
                if (!isMobile) ...[heading, const SizedBox(height: 16)],
                tabs,
                const SizedBox(height: 14),
                body,
              ],
            ),
          ),
        ),
      ),
    );
  }

  Widget get _cardGap => SizedBox(height: WindowsHome.enabled ? WindowsHome.rowGap : 10);

  Widget _buildGeneralTab(
    FarlinkTokens tokens,
    FarlinkAppState state,
    FarlinkController ctrl,
    bool isDark,
  ) {
    final local = state.snapshot.local;
    final preferences = local.preferences;
    final loginDetail = switch (preferences.loginItemStatus) {
      'needs_approval' => '请在系统设置中批准 FarLink 登录项。',
      'unavailable' => '无法确认当前登录项。',
      _ => null,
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
          padding: WindowsHome.enabled ? const EdgeInsets.fromLTRB(19, 13, 15, 13)
              : const EdgeInsets.symmetric(horizontal: 16, vertical: 13),
          child: isMobile
              ? Column(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    Row(
                      children: [
                        HomeIcon(
                          HomeGlyph.palette,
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
                    HomeIcon(
                      HomeGlyph.palette,
                      size: WindowsHome.enabled ? 22 : 18,
                      color: tokens.textPrimary,
                    ),
                    SizedBox(width: WindowsHome.enabled ? 18 : 14),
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
              : EdgeInsets.fromLTRB(WindowsHome.enabled ? 59 : 48, 13, 16, 13),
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
            padding: EdgeInsets.fromLTRB(WindowsHome.enabled ? 59 : 48, 12, 16, 12),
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
          icon: HomeGlyph.preview,
          title: '保存远端桌面预览图',
          subtitle: savePreviews == null
              ? '当前客户端不提供预览图保存设置。'
              : '在本机保存远程桌面的缩略图，供设备卡片显示。',
          value: savePreviews,
          onChanged: ctrl.setSaveRemotePreviews,
        ),
        if (savePreviews == true && previewSource != null)
          Padding(
            padding: EdgeInsets.fromLTRB(isMobile ? 16 : WindowsHome.enabled ? 59 : 48, 10, 16, 12),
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
                  child: SettingsDropdown(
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
        _ => '当前版本 ${local.version}',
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
                icon: HomeGlyph.logout,
                title: '关闭远控窗口弹窗确认',
                value: !state.skipCloseSessionConfirm,
                onChanged: (v) => ctrl.setSkipCloseSessionConfirm(!v),
              ),
            ],
          ),
          if (isAndroid || Platform.isIOS) ...[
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
                          HomeIcon(
                            HomeGlyph.refresh,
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
                          if (Platform.isIOS && mu.checkStatus == 'available' &&
                              mu.releaseUrl.isNotEmpty)
                            ShadButton(
                              size: ShadButtonSize.sm,
                              onPressed: ctrl.openMobileUpdateRelease,
                              child: const Text('查看发布页'),
                            ),
                          if (isAndroid && mu.checkStatus == 'available' &&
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
                          if (isAndroid && mu.downloadStatus == 'needs_permission')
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

    final windows = WindowsHome.enabled;
    final confirmClose = _WinSwitchRow(
      icon: windows ? HomeGlyph.logout : null,
      indentWithoutIcon: true,
      title: '关闭远控窗口弹窗确认',
      value: !state.skipCloseSessionConfirm,
      onChanged: (v) => ctrl.setSkipCloseSessionConfirm(!v),
    );
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        if (!windows) ...[appearanceCard, _cardGap],
        _WinCard(
          isDark: isDark,
          children: [
            _WinSwitchRow(
              icon: HomeGlyph.shutdown,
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
            if (!windows && local.platform == 'macos')
              _WinSwitchRow(
                indentWithoutIcon: true,
                title: '关闭主窗口时隐藏到菜单栏托盘',
                subtitle: '关闭窗口后继续在后台运行，可从菜单栏图标重新打开或退出',
                value: state.closeToTray,
                onChanged: ctrl.setCloseToTray,
              ),
            _WinSwitchRow(
              icon: windows ? HomeGlyph.menuWindow : null,
              indentWithoutIcon: true,
              title: local.platform == 'macos'
                  ? '控制窗口使用独立程序坞图标'
                  : '控制窗口使用独立任务栏图标',
              subtitle: '关闭时与主界面共用图标。下次打开控制窗口时生效。',
              value: state.independentSessionIcon,
              onChanged: ctrl.setIndependentSessionIcon,
            ),
            if (!windows) confirmClose,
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
        _cardGap,
        _WinCard(
          isDark: isDark,
          children: [
            _WinSwitchRow(
              icon: HomeGlyph.display,
              title: '防止被控端休眠',
              subtitle: switch (local.captureSleepProtection) {
                CaptureSleepProtection.notRequested || CaptureSleepProtection.requestAccepted =>
                  windows ? '被控期间保持电脑唤醒，避免休眠中断连接。' : null,
                CaptureSleepProtection.requestUnconfirmed => '无法确认系统已接受休眠保护请求。',
                CaptureSleepProtection.unsupported => '当前客户端无法报告休眠保护请求状态。',
              },
              value: preferences.capturePreventSleep,
              onChanged: ctrl.setCapturePreventSleep,
            ),
          ],
        ),
        _cardGap,
        _WinCard(
          isDark: isDark,
          children: [
            _WinSwitchRow(
              key: widget.updateAnchor,
              icon: HomeGlyph.update,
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
                padding: EdgeInsets.fromLTRB(WindowsHome.enabled ? 59 : 48, 12, 16, 12),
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
          ],
        ),
        _cardGap,
        _WinCard(
          isDark: isDark,
          children: [
            _WinSwitchRow(
              icon: HomeGlyph.smallWindow,
              title: '被控时拖拽文件显示发送浮窗',
              subtitle: preferences.dragDropPrompt == null
                  ? '当前客户端不提供被控端拖放提示。'
                  : '将文件拖入 FarLink 后，可确认发送给当前主控端。',
              value: preferences.dragDropPrompt,
              onChanged: ctrl.setDragDropPrompt,
            ),
          ],
        ),
        _cardGap,
        _WinCard(
          isDark: isDark,
          children: [
            _WinSwitchRow(
              icon: HomeGlyph.clipboard,
              title: '远程协助剪贴板识别',
              subtitle: preferences.clipboardAssistDetect == null
                  ? '当前客户端不提供协助信息识别。'
                  : '在前台打开远程协助时提示使用剪贴板中的设备信息。',
              value: preferences.clipboardAssistDetect,
              onChanged: ctrl.setClipboardAssistDetect,
            ),
          ],
        ),
        _cardGap,
        if (!windows) ...[previewCard, _cardGap],
        _WinCard(
          isDark: isDark,
          children: const [ReceiveDirectorySetting()],
        ),
        if (windows) ...[
          _cardGap,
          previewCard,
          _cardGap,
          _WinCard(isDark: isDark, children: [confirmClose]),
          _cardGap,
          appearanceCard,
        ],
      ],
    );
  }

  void _openTrustedDialog() {
    showShadDialog<void>(
      context: context,
      builder: (_) => const TrustedDevicesDialog(),
    );
  }

  Future<void> _restoreCableInput(FarlinkController ctrl) async {
    const title = '解除 CABLE Input 静音';
    const message = '其他使用这条虚拟音频线路的应用也会收到声音。是否解除静音？扬声器、默认设备和音量保持不变。';
    final accepted = await showDeviceConfirmation(
      context: context,
      title: title, message: message, confirmLabel: '解除静音',
      fallback: (dialog) => ShadDialog.alert(
        title: const Text(title), description: const Text(message),
        actions: [
          ShadButton.outline(onPressed: () => Navigator.pop(dialog, false), child: const Text('取消')),
          ShadButton(onPressed: () => Navigator.pop(dialog, true), child: const Text('解除静音')),
        ],
      ),
    );
    if (mounted && accepted) ctrl.unmuteVirtualCableInput();
  }

  Widget _buildSecurityTab(
    FarlinkTokens tokens,
    FarlinkAppState state,
    FarlinkController ctrl,
    bool isDark,
  ) {
    final local = state.snapshot.local;
    final account = state.snapshot.account;
    final policy = account.controlPolicy;
    final multiControl = _WinSwitchRow(
      key: const ValueKey('allow-multi-control'),
      icon: HomeGlyph.session,
      title: '允许多控一',
      subtitle: !account.signedIn
          ? '登录后可设置本账号下所有设备的多控规则。'
          : policy == null
          ? '请先同步账号，确认服务器已支持多控设置。'
          : '对本账号所有设备生效。关闭后，新主控须先接管，已有连接不会自动断开。观看和文件传输不受影响。',
      value: account.signedIn ? policy?.allowMultiControl : null,
      enabled: account.signedIn && policy != null && !account.busy,
      onChanged: ctrl.setAllowMultiControl,
    );
    if (state.mobileViewer) {
      return Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          _WinCard(isDark: isDark, children: [multiControl]),
          _cardGap,
          _WinCard(isDark: isDark, children: const [MobileTrustedDevices()]),
        ],
      );
    }
    final trustedDevices = _SettingsLinkRow(
      icon: HomeGlyph.security,
      title: '受信任设备',
      detail: '${state.snapshot.trustedDevices.length} 台',
      onPressed: _openTrustedDialog,
    );
    final trustedOnly = _WinSwitchRow(
      icon: HomeGlyph.trusted,
      title: '仅允许受信任设备连接',
      subtitle: '开启后，未配对且未通过账号同步信任的设备无法接入本机',
      value: local.trustedDevicesOnly,
      onChanged: (v) => ctrl.updateSettings({'trusted_devices_only': v}),
    );
    final sameAccount = state.configuredSameAccountControl;
    final hostFileTransfer = state.configuredHostFileTransfer;
    final microphonePlayback = local.microphonePlaybackAllowed;
    final playbackBlock = local.microphonePlaybackUnavailable;
    final cable = playbackBlock == null && microphonePlayback == true && local.platform == 'windows'
        ? local.microphoneCableWarning : null;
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
              icon: HomeGlyph.myDevices,
              title: '允许同账号控制本设备',
              subtitle: switch ((sameAccount, local.sameAccountControlEffective)) {
                (null, _) => '当前核心不支持同账号控制。',
                (true, false) => '已开启，须允许远程协助且账号设备已验证后才会生效。',
                _ => '关闭会断开依赖账号信任的连接；手动配对和独立授权不受影响。',
              },
              value: sameAccount,
              onChanged: ctrl.setAllowSameAccountControl,
            ),
            multiControl,
          ],
        ),
        _cardGap,
        _WinCard(
          isDark: isDark,
          children: [
            _WinSwitchRow(
              icon: HomeGlyph.assistance,
              title: '允许他人远程协助',
              subtitle: state.configuredRemoteAssist == null
                  ? '当前核心未报告入站协助设置。'
                  : '关闭会停止接收入站连接并断开现有协助；仍可主动连接其他设备。',
              value: state.configuredRemoteAssist,
              onChanged: ctrl.setAllowRemoteAssist,
            ),
          ],
        ),
        _cardGap,
        _WinCard(
          isDark: isDark,
          children: [
            _WinSwitchRow(
              icon: HomeGlyph.security,
              title: '连接前本机弹窗确认',
              subtitle: state.configuredConfirmIncomingConnections == null
                  ? '当前核心不支持连接前本机弹窗确认。'
                  : '开启后，新的入站远控需在本机窗口手动确认，30 秒未确认或客户端锁定时自动拒绝。',
              value: state.configuredConfirmIncomingConnections,
              onChanged: ctrl.setConfirmIncomingConnections,
            ),
            Padding(
              padding: WindowsHome.enabled ? const EdgeInsets.fromLTRB(19, 14, 15, 14)
                  : const EdgeInsets.symmetric(horizontal: 16, vertical: 12),
              child: Row(
                children: [
                  HomeIcon(
                    HomeGlyph.lock,
                    size: WindowsHome.enabled ? 22 : 18,
                    color: tokens.textPrimary,
                  ),
                  SizedBox(width: WindowsHome.enabled ? 18 : 14),
                  Expanded(
                    child: Column(
                      crossAxisAlignment: CrossAxisAlignment.start,
                      children: [
                        Text(
                          '远程协助验证',
                          style: TextStyle(
                            fontSize: WindowsHome.enabled ? 14 : 13.5,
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
        _cardGap,
        _WinCard(
          isDark: isDark,
          children: [
            _WinSwitchRow(
              icon: HomeGlyph.fileTransfer,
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
          _cardGap,
          _WinCard(
            isDark: isDark,
            children: [
              _WinSwitchRow(
                icon: HomeGlyph.mic,
                title: local.platform == 'windows' ? '允许接收控制端麦克风' : '允许播放控制端麦克风',
                subtitle: switch (cable) {
                  'host_cable_input_muted' => 'CABLE Input 已静音，应用无法收到主控端的声音。',
                  'host_cable_input_silent' => '请在 Windows 声音设置中调高 CABLE Input 的输出音量。',
                  'host_cable_output_silent' => '请检查 Windows 声音设置中 CABLE Output 的输入音量和静音状态。',
                  'host_cable_app_silent' => '请在 Windows 音量合成器中恢复 Farlink 的音量。',
                  _ => playbackBlock != null
                      ? sessionMediaReason(playbackBlock)
                      : local.platform == 'windows'
                          ? '仅本次运行有效。保持扬声器为默认输出，确认 CABLE Input 未静音，在应用中选择 CABLE Output 作为麦克风。'
                          : '仅在本次运行期间有效。关闭会立即停止播放。',
                },
                linkLabel: playbackBlock == 'host_virtual_microphone_missing'
                    ? 'VB-CABLE 官网' : cable == 'host_cable_input_muted'
                    ? '解除静音' : cable != null ? '声音设置' : null,
                onLinkTap: () async {
                  if (cable == 'host_cable_input_muted') return _restoreCableInput(ctrl);
                  final url = cable == null ? Uri.https('vb-audio.com', '/Cable/')
                      : Uri.parse(cable == 'host_cable_app_silent' ? 'ms-settings:apps-volume' : 'ms-settings:sound');
                  if (!await launchUrl(url, mode: LaunchMode.externalApplication) && mounted) {
                    ctrl.emitToast('无法打开系统页面', isError: true);
                  }
                },
                value: microphonePlayback,
                enabled: microphonePlayback || playbackBlock == null,
                onChanged: ctrl.setMicrophonePlaybackAllowed,
              ),
            ],
          ),
        ],
        _cardGap,
        _WinCard(
          isDark: isDark,
          children: [
            trustedOnly,
            trustedDevices,
            _WinSwitchRow(
              icon: HomeGlyph.privacy,
              title: '被控时自动开启隐私屏',
              subtitle: '连接建立后隐藏本机显示内容，保护本地操作隐私',
              value: local.privacyOnConnect,
              onChanged: (v) => ctrl.updateSettings({'privacy_on_connect': v}),
            ),
          ],
        ),
        if (!state.mobileViewer) ...[
          _cardGap,
          _WinCard(
            isDark: isDark,
            children: [
              _WinSwitchRow(
                icon: HomeGlyph.lock,
                title: '客户端锁定',
                subtitle: appLockSubtitle,
                value: appLock?.enabled ?? false,
                enabled: appLock != null,
                onChanged: (enabled) {
                  if (appLock != null) showAppLockSettings(context, ctrl, appLock, disable: !enabled);
                },
              ),
              if (appLock?.enabled == true)
                Padding(
                  padding: EdgeInsets.fromLTRB(WindowsHome.enabled ? 59 : 48, 12, 16, 12),
                  child: Wrap(
                    spacing: 8,
                    runSpacing: 8,
                    children: [
                      ShadButton.outline(
                        onPressed: () => showAppLockSettings(context, ctrl, appLock!),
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

  Widget _buildNetworkTab(
    FarlinkTokens tokens,
    FarlinkAppState state,
    FarlinkController ctrl,
    bool isDark,
  ) {
    const proxyModes = ['不使用代理', '跟随系统代理', '手动代理'];
    final preferences = state.snapshot.local.preferences;
    final savedProxy = preferences.proxy;
    final mode = _proxyDraftMode ?? savedProxy?.mode ?? NetworkProxyMode.direct;
    final host = _proxyHostCtrl.text.trim();
    final port = int.tryParse(_proxyPortCtrl.text.trim()) ?? 0;
    final valid = !mode.needsEndpoint || (host.isNotEmpty && port > 0 && port <= 65535);
    final dirty = savedProxy != null && (mode != savedProxy.mode ||
        (mode.needsEndpoint && (savedProxy.host != host || savedProxy.port != port)));
    final local = state.snapshot.local;
    final endpoint = parseServerEndpointInput(_hostCtrl.text, _portCtrl.text, defaultPort: 9099);
    final canSaveServer = !_checkingServerCert && endpoint != null &&
        (!local.selfHosted || endpoint.host != local.serverHost || endpoint.port != local.serverPort);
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
    final windows = WindowsHome.enabled && !isMobile;
    final showProxyStatus = !windows || savedProxy == null ||
        mode != NetworkProxyMode.direct || preferences.signalProxyStatus != 'direct';
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        if (!isMobile) ...[
        _WinCard(
          isDark: isDark,
          children: [
            Padding(
              padding: windows ? const EdgeInsets.fromLTRB(19, 15, 15, 15)
                  : const EdgeInsets.symmetric(horizontal: 16, vertical: 14),
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.stretch,
                children: [
                  Row(
                    children: [
                      HomeIcon(
                        HomeGlyph.network,
                        size: windows ? 22 : 18,
                        color: tokens.textPrimary,
                      ),
                      SizedBox(width: windows ? 18 : 14),
                      Expanded(
                        child: Text(
                          '代理设置',
                          style: TextStyle(
                            fontSize: windows ? 14 : 13.5,
                            fontWeight: FontWeight.w500,
                            color: tokens.textPrimary,
                          ),
                        ),
                      ),
                      if (savedProxy != null)
                        SettingsDropdown(
                          items: proxyModes,
                          width: windows ? 120 : null,
                          compact: windows,
                          selectedIndex: mode.needsEndpoint ? 2 : mode.index,
                          onSelected: (i) => _editProxy(i == 2 && savedProxy.mode.needsEndpoint
                              ? savedProxy.mode : NetworkProxyMode.values[i]),
                        ),
                    ],
                  ),
                  if (showProxyStatus) ...[
                    const SizedBox(height: 8),
                    Padding(
                      padding: EdgeInsets.only(left: windows ? 40 : 32),
                      child: Text(
                        savedProxy == null ? '当前客户端不提供代理设置。' : proxyDetail,
                        style: TextStyle(fontSize: 12, color: tokens.textMuted),
                      ),
                    ),
                  ],
                  if (savedProxy != null)
                    AnimatedSize(
                      duration: MediaQuery.disableAnimationsOf(context)
                          ? Duration.zero : const Duration(milliseconds: 150),
                      alignment: Alignment.topCenter,
                      child: Column(children: [
                        if (mode.needsEndpoint)
                          for (final (label, field) in <(String, Widget)>[
                            ('协议', Align(
                              alignment: Alignment.centerLeft,
                              child: SettingsDropdown(
                                width: 160,
                                items: const ['HTTP', 'SOCKS5'],
                                selectedIndex: mode == NetworkProxyMode.http ? 0 : 1,
                                onSelected: (i) => _editProxy(i == 0
                                    ? NetworkProxyMode.http : NetworkProxyMode.socks5),
                              ),
                            )),
                            ('地址', ShadInput(
                              controller: _proxyHostCtrl,
                              onChanged: (_) => _editProxy(mode),
                              placeholder: const Text('代理主机地址'),
                            )),
                            ('端口', ShadInput(
                              controller: _proxyPortCtrl,
                              onChanged: (_) => _editProxy(mode),
                              keyboardType: TextInputType.number,
                              placeholder: const Text('1–65535'),
                            )),
                          ])
                            Padding(
                              padding: EdgeInsets.only(left: windows ? 40 : 32, top: 12),
                              child: Row(children: [
                                SizedBox(width: 64, child: Text(label)),
                                Expanded(child: field),
                              ]),
                            ),
                        if (mode.needsEndpoint || dirty || _proxyDraftMode != null)
                          Padding(
                            padding: const EdgeInsets.only(top: 14),
                            child: Row(mainAxisAlignment: MainAxisAlignment.end, children: [
                              ShadButton.outline(
                                size: ShadButtonSize.sm,
                                enabled: dirty,
                                onPressed: dirty ? () => setState(() {
                                  _proxyDraftMode = null;
                                  _proxyError = null;
                                  _loadProxyEndpoint(savedProxy);
                                }) : null,
                                child: const Text('重置'),
                              ),
                              const SizedBox(width: 8),
                              ShadButton(
                                size: ShadButtonSize.sm,
                                enabled: dirty && valid,
                                backgroundColor: dirty && valid ? tokens.brandBlue : tokens.textMuted,
                                onPressed: dirty && valid ? () => _saveProxy(ctrl, mode) : null,
                                child: const Text('保存代理设置'),
                              ),
                            ]),
                          ),
                        if (_proxyError case final error?)
                          Padding(padding: const EdgeInsets.only(top: 8),
                            child: Text(error, style: TextStyle(color: tokens.danger))),
                      ]),
                    ),
                ],
              ),
            ),
          ],
        ),
        _cardGap,
        ],
        _WinCard(
          isDark: isDark,
          children: [
            _WinSwitchRow(
              icon: HomeGlyph.server,
              title: '使用自建信令服务器',
              subtitle: '配置自定义信令服务地址和端口以替代默认服务器',
              value: _selfHosted,
              onChanged: (v) => setState(() => _selfHosted = v),
            ),
            if (state.snapshot.canBindSignalingServer && !state.mobileViewer)
              Align(
                alignment: Alignment.centerLeft,
                child: Padding(
                  padding: EdgeInsets.fromLTRB(WindowsHome.enabled ? 59 : 48, 4, 16, 10),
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
                  padding: EdgeInsets.fromLTRB(WindowsHome.enabled ? 59 : 48, 4, 16, 10),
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
                    : EdgeInsets.fromLTRB(WindowsHome.enabled ? 59 : 48, 12, 16, 14),
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.stretch,
                  children: [
                    if (isMobile) ...[
                      ShadInput(
                        controller: _hostCtrl,
                        onChanged: (_) => setState(() => _error = null),
                        placeholder: const Text('服务器地址（IP、域名或 wss://）'),
                      ),
                      const SizedBox(height: 8),
                      ShadInput(
                        controller: _portCtrl,
                        onChanged: (_) => setState(() => _error = null),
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
                              onChanged: (_) => setState(() => _error = null),
                              placeholder: const Text('服务器地址（IP、域名或 wss://）'),
                            ),
                          ),
                          const SizedBox(width: 8),
                          Expanded(
                            child: ShadInput(
                              controller: _portCtrl,
                              onChanged: (_) => setState(() => _error = null),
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
                          enabled: canSaveServer,
                          backgroundColor: canSaveServer ? tokens.brandBlue : tokens.textMuted,
                          onPressed: canSaveServer ? () => _saveSelfHosted(ctrl) : null,
                          child: Text(
                            _checkingServerCert ? '正在检测证书…' : '保存并检测证书',
                          ),
                        ),
                        ShadButton.outline(
                          size: ShadButtonSize.sm,
                          enabled: !_checkingServerCert && endpoint != null,
                          onPressed: _checkingServerCert || endpoint == null
                              ? null : () => _inspectDraftCert(ctrl),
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

void showAppLockSettings(
  BuildContext context,
  FarlinkController controller,
  AppLockState lock, {
  bool disable = false,
}) {
  showShadDialog<void>(
    context: context,
    barrierColor: formBackdrop,
    builder: (_) => _AppLockSettingsDialog(
      controller: controller,
      lock: lock,
      disable: disable,
    ),
  );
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
    final password = _newPassword.text;
    final valid = (!enabled || _currentPassword.text.isNotEmpty) &&
        (widget.disable || (password == _confirmPassword.text &&
          ((password.runes.length >= 6 && utf8.encode(password).length <= 256) ||
           (enabled && password.isEmpty && (_idleMinutes != widget.lock.idleMinutes ||
              _lockOnStart != widget.lock.lockOnStart)))));
    return FormDialog(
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
          enabled: valid,
          backgroundColor: valid ? tokens.brandBlue : tokens.textMuted,
          onPressed: valid ? _save : null,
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
                SettingsDropdown(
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
          if (!widget.disable && _confirmPassword.text.isNotEmpty && password != _confirmPassword.text)
            Text('两次输入的新口令不一致。', style: TextStyle(color: tokens.danger))
          else if (_error case final message?)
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
        child: PasswordInput(
          onChanged: (_) => setState(() => _error = null),
          controller: controller,
          autofocus: autofocus,
        ),
      ),
    ],
  );
}

class _SettingsLinkRow extends StatelessWidget {
  const _SettingsLinkRow({
    required this.icon,
    required this.title,
    required this.detail,
    required this.onPressed,
  });

  final HomeGlyph icon;
  final String title;
  final String detail;
  final VoidCallback onPressed;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final windows = WindowsHome.enabled;
    return ShadButton.ghost(
      expands: true,
      height: windows ? 56 : 48,
      padding: windows ? const EdgeInsets.only(left: 19, right: 15) : const EdgeInsets.symmetric(horizontal: 16),
      onPressed: onPressed,
      child: Row(
        children: [
          HomeIcon(icon, size: windows ? 22 : 18, color: tokens.textPrimary),
          SizedBox(width: windows ? 18 : 14),
          Text(
            title,
            style: TextStyle(
              fontSize: windows ? 14 : 13.5,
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
          HomeIcon(HomeGlyph.right, size: 14, color: tokens.textMuted),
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
        borderRadius: WindowsHome.enabled ? WindowsHome.cardRadius : farlinkPanelRadius,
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
    super.key,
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

  final HomeGlyph? icon;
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
    final windows = WindowsHome.enabled;
    return Container(
      constraints: windows ? const BoxConstraints(minHeight: 70) : null,
      padding: windows
          ? const EdgeInsets.fromLTRB(19, 10, 15, 10)
          : EdgeInsets.symmetric(horizontal: 16, vertical: subtitle == null ? 11 : 14),
      child: Row(
        crossAxisAlignment: CrossAxisAlignment.center,
        children: [
          if (icon case final glyph?) ...[
            HomeIcon(glyph, size: windows ? 22 : 18, color: tokens.textPrimary),
            SizedBox(width: windows ? 18 : 14),
          ] else if (indentWithoutIcon)
            SizedBox(width: windows ? 40 : 32),
          Expanded(
            child: Column(
              mainAxisSize: MainAxisSize.min,
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Text(
                  title,
                  style: TextStyle(
                    fontSize: windows ? 14 : 13.5,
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
                        style: TextStyle(fontSize: 12, color: windows ? tokens.textSecondary : tokens.textMuted),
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
            if (windows) ...[
              ExcludeSemantics(
                child: Text(saved ? '开' : '关',
                    style: TextStyle(fontSize: 14, color: enabled ? tokens.textPrimary : tokens.textMuted)),
              ),
              const SizedBox(width: 12),
            ],
            Semantics(
              label: title,
              child: ShadSwitch(
                value: saved,
                enabled: enabled,
                onChanged: onChanged,
                width: windows ? 40 : null,
                height: windows ? 20 : null,
                margin: windows ? 4 : null,
                thumbColor: windows && !saved ? tokens.textSecondary : null,
                uncheckedTrackColor: windows ? tokens.border : null,
              ),
            ),
          ],
        ],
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
                        child: HomeIcon(
                          HomeGlyph.check,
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

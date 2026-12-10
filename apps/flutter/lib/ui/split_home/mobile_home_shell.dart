import 'dart:io';

import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/app_access_lock.dart';
import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';
import '../session/floating_ball.dart';
import 'all_devices_page.dart';
import 'favorites_page.dart';
import 'home_devices_provider.dart';
import 'remote_assist_page.dart';
import 'settings_page.dart';
import 'split_home_sidebar.dart';

enum _MobileSubView { allDevices, deviceDetail, favorites, settings }

/// 改版后的 mobile 3-tab home shell (`我的设备` / `远程协助` / `我的`).
class MobileHomeShell extends ConsumerStatefulWidget {
  const MobileHomeShell({
    super.key,
    required this.onConnectDevice,
    required this.onConnectPartner,
    required this.onOpenLanConnect,
    required this.onOpenAccount,
    required this.onOpenTrusted,
    required this.onFileTransfer,
    required this.onPortForward,
    required this.onOpenMoreTools,
    required this.onAddQuickLaunch,
    required this.onShowDeviceInfo,
    required this.onRenameDevice,
    required this.onDeleteDevice,
    required this.onAddFavorite,
    required this.onOpenAbout,
  });

  final Future<void> Function(DeviceEntry device, {bool viewOnly})
  onConnectDevice;
  final void Function(String partnerId) onConnectPartner;
  final VoidCallback onOpenLanConnect;
  final VoidCallback onOpenAccount;
  final VoidCallback onOpenTrusted;
  final void Function(DeviceEntry device) onFileTransfer;
  final void Function(DeviceEntry device) onPortForward;
  final void Function(DeviceEntry device) onOpenMoreTools;
  final void Function(DeviceEntry device) onAddQuickLaunch;
  final void Function(DeviceEntry device, bool isLocal) onShowDeviceInfo;
  final void Function(DeviceEntry device) onRenameDevice;
  final void Function(DeviceEntry device) onDeleteDevice;
  final VoidCallback onAddFavorite;
  final VoidCallback onOpenAbout;

  @override
  ConsumerState<MobileHomeShell> createState() => _MobileHomeShellState();
}

class _MobileHomeShellState extends ConsumerState<MobileHomeShell> {
  int _tabIndex = 0;
  _MobileSubView? _subView;
  int _settingsInitialTab = 0;
  bool _onlineExpanded = true;
  bool _offlineExpanded = true;
  final _partnerCtrl = TextEditingController();

  @override
  void dispose() {
    _partnerCtrl.dispose();
    super.dispose();
  }

  void _selectTab(int index) {
    setState(() {
      _tabIndex = index;
      _subView = null;
    });
  }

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
    final devices = ref.watch(homeDeviceListProvider);
    final selectedDevice = ref.watch(homeSelectedDeviceProvider);

    final Widget content = switch (_subView) {
      _MobileSubView.allDevices => _MobileSubPageScaffold(
        title: '全部设备',
        onBack: () => setState(() => _subView = null),
        child: AllDevicesPage(
          onShowDeviceInfo: widget.onShowDeviceInfo,
          onOpenDevice: (d) {
            ctrl.selectDevice(d.id);
            setState(() => _subView = _MobileSubView.deviceDetail);
          },
        ),
      ),
      _MobileSubView.deviceDetail when selectedDevice != null =>
        _MobileDeviceDetailView(
          device: selectedDevice,
          onBack: () => setState(() => _subView = null),
          onEnterDesktop: () =>
              widget.onConnectDevice(selectedDevice, viewOnly: false),
          onWatchMode: () =>
              widget.onConnectDevice(selectedDevice, viewOnly: true),
          onFileTransfer: () => widget.onFileTransfer(selectedDevice),
          onPortForward: () => widget.onPortForward(selectedDevice),
          onMoreTools: () => widget.onOpenMoreTools(selectedDevice),
          onAddQuickLaunch: () => widget.onAddQuickLaunch(selectedDevice),
          onShowInfo: () => widget.onShowDeviceInfo(selectedDevice, false),
          onWake: () => ctrl.wakeDevice(selectedDevice.wakeMac),
          quickItems: state.quickLaunchByDevice[selectedDevice.id] ?? const [],
          onRemoveQuickItem: (itemId) =>
              ctrl.removeQuickLaunch(selectedDevice.id, itemId),
        ),
      _MobileSubView.favorites => _MobileSubPageScaffold(
        title: '收藏设备',
        onBack: () => setState(() => _subView = null),
        child: FavoritesPage(
          onAddFavorite: widget.onAddFavorite,
          onOpenDevice: (d) {
            ctrl.selectDevice(d.id);
            setState(() {
              _tabIndex = 0;
              _subView = _MobileSubView.deviceDetail;
            });
          },
          onShowDeviceInfo: (d) => widget.onShowDeviceInfo(d, false),
        ),
      ),
      _MobileSubView.settings => _MobileSubPageScaffold(
        title: '设置',
        onBack: () => setState(() => _subView = null),
        child: SettingsPage(initialTab: _settingsInitialTab),
      ),
      _ => switch (_tabIndex) {
        0 => _buildMyDevicesTab(tokens, devices, ctrl),
        1 => _buildRemoteAssistTab(tokens, state, devices, ctrl),
        _ => _buildMineTab(tokens, state, ctrl),
      },
    };

    return ColoredBox(
      color: tokens.workspaceBg,
      child: Column(
        children: [
          Expanded(
            child: AnimatedSwitcher(
              duration: const Duration(milliseconds: 170),
              switchInCurve: Curves.easeOutCubic,
              switchOutCurve: Curves.easeInCubic,
              child: KeyedSubtree(
                key: ValueKey((_tabIndex, _subView, selectedDevice?.id)),
                child: content,
              ),
            ),
          ),
          _MobileBottomBar(
            activeIndex: _tabIndex,
            onSelect: _selectTab,
          ),
        ],
      ),
    );
  }

  Widget _buildMyDevicesTab(
    FarlinkTokens tokens,
    List<DeviceEntry> devices,
    FarlinkController ctrl,
  ) {
    final online = [
      for (final d in devices)
        if (d.online || d.lan || d.connected) d,
    ];
    final offline = [
      for (final d in devices)
        if (!(d.online || d.lan || d.connected)) d,
    ];

    return Column(
      children: [
        Container(
          height: 54,
          padding: const EdgeInsets.symmetric(horizontal: 18),
          decoration: BoxDecoration(
            color: tokens.workspaceBg,
            border: Border(bottom: BorderSide(color: tokens.separator)),
          ),
          child: Row(
            children: [
              Container(
                width: 24,
                height: 24,
                decoration: BoxDecoration(
                  color: tokens.brandBlue,
                  borderRadius: BorderRadius.circular(6),
                ),
                child: Center(
                  child: FarlinkLogoMark(size: 14, color: tokens.onBrand),
                ),
              ),
              const SizedBox(width: 9),
              Text(
                '可控设备',
                style: TextStyle(
                  fontSize: 17,
                  fontWeight: FontWeight.w600,
                  color: tokens.textPrimary,
                ),
              ),
              const Spacer(),
              GestureDetector(
                onTap: () => setState(() => _subView = _MobileSubView.allDevices),
                child: Container(
                  height: 30,
                  padding: const EdgeInsets.symmetric(horizontal: 12),
                  alignment: Alignment.center,
                  decoration: BoxDecoration(
                    color: tokens.softButtonBg,
                    borderRadius: BorderRadius.circular(15),
                  ),
                  child: Text(
                    '全部设备',
                    style: TextStyle(
                      fontSize: 12.5,
                      fontWeight: FontWeight.w500,
                      color: tokens.textPrimary,
                    ),
                  ),
                ),
              ),
              const SizedBox(width: 8),
              GestureDetector(
                onTap: widget.onOpenLanConnect,
                child: Container(
                  width: 32,
                  height: 32,
                  decoration: BoxDecoration(
                    color: tokens.softButtonBg,
                    shape: BoxShape.circle,
                  ),
                  child: Icon(
                    LucideIcons.cable,
                    size: 15,
                    color: tokens.textPrimary,
                  ),
                ),
              ),
            ],
          ),
        ),
        Expanded(
          child: ListView(
            padding: const EdgeInsets.fromLTRB(16, 14, 16, 20),
            children: [
              if (devices.isEmpty)
                Container(
                  padding: const EdgeInsets.all(20),
                  decoration: BoxDecoration(
                    color: tokens.cardBg,
                    borderRadius: BorderRadius.circular(12),
                    border: Border.all(color: tokens.border),
                  ),
                  child: Column(
                    children: [
                      Icon(
                        LucideIcons.monitorSmartphone,
                        size: 32,
                        color: tokens.textMuted,
                      ),
                      const SizedBox(height: 10),
                      Text(
                        '暂无已保存的可控设备',
                        style: TextStyle(
                          fontSize: 14,
                          fontWeight: FontWeight.w600,
                          color: tokens.textPrimary,
                        ),
                      ),
                      const SizedBox(height: 6),
                      Text(
                        '使用设备 ID 远程协助或局域网 IP 直连添加设备',
                        textAlign: TextAlign.center,
                        style: TextStyle(
                          fontSize: 12.5,
                          color: tokens.textSecondary,
                        ),
                      ),
                      const SizedBox(height: 16),
                      Row(
                        children: [
                          Expanded(
                            child: ShadButton(
                              size: ShadButtonSize.sm,
                              onPressed: () => _selectTab(1),
                              child: const Text('前往远程协助'),
                            ),
                          ),
                          const SizedBox(width: 10),
                          Expanded(
                            child: ShadButton.outline(
                              size: ShadButtonSize.sm,
                              onPressed: widget.onOpenLanConnect,
                              child: const Text('局域网直连'),
                            ),
                          ),
                        ],
                      ),
                    ],
                  ),
                )
              else ...[
                _MobileSectionHeader(
                  title: '在线设备',
                  count: online.length,
                  expanded: _onlineExpanded,
                  onTap: () =>
                      setState(() => _onlineExpanded = !_onlineExpanded),
                ),
                if (_onlineExpanded) ...[
                  const SizedBox(height: 8),
                  for (final d in online)
                    _MobileDeviceCard(
                      device: d,
                      online: true,
                      onTap: () {
                        ctrl.selectDevice(d.id);
                        setState(() => _subView = _MobileSubView.deviceDetail);
                      },
                    ),
                ],
                if (offline.isNotEmpty) ...[
                  const SizedBox(height: 12),
                  _MobileSectionHeader(
                    title: '离线设备',
                    count: offline.length,
                    expanded: _offlineExpanded,
                    onTap: () =>
                        setState(() => _offlineExpanded = !_offlineExpanded),
                  ),
                  if (_offlineExpanded) ...[
                    const SizedBox(height: 8),
                    for (final d in offline)
                      _MobileDeviceCard(
                        device: d,
                        online: false,
                        onTap: () {
                          ctrl.selectDevice(d.id);
                          setState(
                            () => _subView = _MobileSubView.deviceDetail,
                          );
                        },
                      ),
                  ],
                ],
              ],
            ],
          ),
        ),
      ],
    );
  }

  Widget _buildRemoteAssistTab(
    FarlinkTokens tokens,
    FarlinkAppState state,
    List<DeviceEntry> devices,
    FarlinkController ctrl,
  ) {
    final assistHeader = Container(
      height: 54,
      padding: const EdgeInsets.symmetric(horizontal: 18),
      decoration: BoxDecoration(
        color: tokens.workspaceBg,
        border: Border(bottom: BorderSide(color: tokens.separator)),
      ),
      alignment: Alignment.centerLeft,
      child: Text(
        '远程协助',
        style: TextStyle(
          fontSize: 17,
          fontWeight: FontWeight.w600,
          color: tokens.textPrimary,
        ),
      ),
    );

    if (!state.mobileViewer) {
      return Column(
        children: [
          assistHeader,
          Expanded(
            child: RemoteAssistPage(
              onConnectPartner: widget.onConnectPartner,
              onOpenSecuritySettings: () {
                setState(() {
                  _settingsInitialTab = 1;
                  _subView = _MobileSubView.settings;
                });
              },
              onOpenLanConnect: widget.onOpenLanConnect,
              onOpenNetworkSettings: () {
                setState(() {
                  _settingsInitialTab = 3;
                  _subView = _MobileSubView.settings;
                });
              },
            ),
          ),
        ],
      );
    }

    final canConnect = _partnerCtrl.text.replaceAll(' ', '').trim().isNotEmpty;
    final recentIds = devices.where((d) => !d.lan && d.id.isNotEmpty).toList();

    return Column(
      children: [
        assistHeader,
        Expanded(
          child: SingleChildScrollView(
            padding: const EdgeInsets.fromLTRB(16, 18, 16, 24),
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                Container(
                  padding: const EdgeInsets.all(18),
                  decoration: BoxDecoration(
                    color: tokens.cardBg,
                    borderRadius: BorderRadius.circular(14),
                    border: Border.all(color: tokens.border),
                  ),
                  child: Column(
                    crossAxisAlignment: CrossAxisAlignment.stretch,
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
                        margin: const EdgeInsets.symmetric(vertical: 14),
                        color: tokens.separator,
                      ),
                      Text(
                        '伙伴的设备 ID',
                        style: TextStyle(
                          fontSize: 12.5,
                          color: tokens.textSecondary,
                        ),
                      ),
                      const SizedBox(height: 8),
                      ShadInput(
                        controller: _partnerCtrl,
                        placeholder: const Text('请输入 9 位设备 ID'),
                        onChanged: (_) => setState(() {}),
                        onSubmitted: (v) {
                          final id = v.replaceAll(' ', '').trim();
                          if (id.isNotEmpty) widget.onConnectPartner(id);
                        },
                      ),
                      const SizedBox(height: 16),
                      GestureDetector(
                        onTap: canConnect
                            ? () => widget.onConnectPartner(
                                _partnerCtrl.text.replaceAll(' ', '').trim(),
                              )
                            : null,
                        child: AnimatedContainer(
                          duration: const Duration(milliseconds: 140),
                          height: 44,
                          alignment: Alignment.center,
                          decoration: BoxDecoration(
                            color: canConnect
                                ? tokens.brandBlue
                                : tokens.softButtonBg,
                            borderRadius: BorderRadius.circular(10),
                          ),
                          child: Text(
                            '开始远控',
                            style: TextStyle(
                              fontSize: 15,
                              fontWeight: FontWeight.w600,
                              color: canConnect
                                  ? tokens.onBrand
                                  : tokens.textMuted,
                            ),
                          ),
                        ),
                      ),
                    ],
                  ),
                ),
                const SizedBox(height: 14),
                Container(
                  padding: const EdgeInsets.symmetric(vertical: 10),
                  decoration: BoxDecoration(
                    color: tokens.cardBg,
                    borderRadius: BorderRadius.circular(12),
                    border: Border.all(color: tokens.border),
                  ),
                  child: Row(
                    children: [
                      Expanded(
                        child: _MobileQuickLink(
                          icon: LucideIcons.cable,
                          label: 'IP 直连',
                          onTap: widget.onOpenLanConnect,
                        ),
                      ),
                      Container(width: 1, height: 22, color: tokens.separator),
                      Expanded(
                        child: _MobileQuickLink(
                          icon: LucideIcons.bookmark,
                          label: '收藏设备',
                          onTap: () => setState(
                            () => _subView = _MobileSubView.favorites,
                          ),
                        ),
                      ),
                      Container(width: 1, height: 22, color: tokens.separator),
                      Expanded(
                        child: _MobileQuickLink(
                          icon: LucideIcons.server,
                          label: '信令设置',
                          onTap: () {
                            setState(() {
                              _settingsInitialTab = 3;
                              _subView = _MobileSubView.settings;
                            });
                          },
                        ),
                      ),
                    ],
                  ),
                ),
                if (recentIds.isNotEmpty) ...[
                  const SizedBox(height: 18),
                  Text(
                    '最近连接',
                    style: TextStyle(
                      fontSize: 13,
                      fontWeight: FontWeight.w600,
                      color: tokens.textSecondary,
                    ),
                  ),
                  const SizedBox(height: 8),
                  for (final d in recentIds.take(5))
                    _MobileDeviceCard(
                      device: d,
                      online: d.online,
                      onTap: () => widget.onConnectPartner(d.id),
                    ),
                ],
              ],
            ),
          ),
        ),
      ],
    );
  }

  Widget _buildMineTab(
    FarlinkTokens tokens,
    FarlinkAppState state,
    FarlinkController ctrl,
  ) {
    final local = state.snapshot.local;
    final account = state.snapshot.account;
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    final appLockEnabled = state.appLock?.enabled == true;

    return Column(
      children: [
        Container(
          height: 54,
          padding: const EdgeInsets.symmetric(horizontal: 18),
          decoration: BoxDecoration(
            color: tokens.workspaceBg,
            border: Border(bottom: BorderSide(color: tokens.separator)),
          ),
          alignment: Alignment.centerLeft,
          child: Text(
            '我的',
            style: TextStyle(
              fontSize: 17,
              fontWeight: FontWeight.w600,
              color: tokens.textPrimary,
            ),
          ),
        ),
        Expanded(
          child: ListView(
            padding: const EdgeInsets.fromLTRB(16, 16, 16, 24),
            children: [
              // Account & status card
              GestureDetector(
                onTap: widget.onOpenAccount,
                child: Container(
                  padding: const EdgeInsets.all(16),
                  decoration: BoxDecoration(
                    color: tokens.cardBg,
                    borderRadius: BorderRadius.circular(14),
                    border: Border.all(color: tokens.border),
                  ),
                  child: Row(
                    children: [
                      Container(
                        width: 44,
                        height: 44,
                        decoration: BoxDecoration(
                          color: tokens.brandBlue,
                          borderRadius: BorderRadius.circular(12),
                        ),
                        child: Center(
                          child: FarlinkLogoMark(
                            size: 24,
                            color: tokens.onBrand,
                          ),
                        ),
                      ),
                      const SizedBox(width: 14),
                      Expanded(
                        child: Column(
                          crossAxisAlignment: CrossAxisAlignment.start,
                          children: [
                            Text(
                              account.signedIn && account.username.isNotEmpty
                                  ? account.username
                                  : '点击登录账号',
                              style: TextStyle(
                                fontSize: 15.5,
                                fontWeight: FontWeight.w600,
                                color: tokens.textPrimary,
                              ),
                            ),
                            const SizedBox(height: 4),
                            Row(
                              children: [
                                Container(
                                  width: 7,
                                  height: 7,
                                  decoration: BoxDecoration(
                                    shape: BoxShape.circle,
                                    color: local.signalConnected
                                        ? tokens.onlineGreen
                                        : tokens.danger,
                                  ),
                                ),
                                const SizedBox(width: 6),
                                Flexible(
                                  child: Text(
                                    local.signalConnected
                                        ? (local.deviceId.isNotEmpty
                                              ? '本机 ID ${_formatId(local.deviceId)}'
                                              : '信令已连接')
                                        : '信令未连接',
                                    overflow: TextOverflow.ellipsis,
                                    style: TextStyle(
                                      fontSize: 12,
                                      color: tokens.textSecondary,
                                    ),
                                  ),
                                ),
                              ],
                            ),
                          ],
                        ),
                      ),
                      Icon(
                        LucideIcons.chevronRight,
                        size: 16,
                        color: tokens.textMuted,
                      ),
                    ],
                  ),
                ),
              ),
              const SizedBox(height: 14),
              Container(
                decoration: BoxDecoration(
                  color: tokens.cardBg,
                  borderRadius: BorderRadius.circular(14),
                  border: Border.all(color: tokens.border),
                ),
                child: Column(
                  children: [
                    _MobileMenuRow(
                      icon: LucideIcons.circleUser,
                      label: '账号与同步',
                      onTap: widget.onOpenAccount,
                    ),
                    _MobileDivider(color: tokens.separator),
                    _MobileMenuRow(
                      icon: LucideIcons.server,
                      label: '信令服务器设置',
                      trailingText: local.selfHosted ? '自建' : '默认',
                      onTap: () => setState(() {
                        _settingsInitialTab = 3;
                        _subView = _MobileSubView.settings;
                      }),
                    ),
                    _MobileDivider(color: tokens.separator),
                    _MobileMenuRow(
                      icon: LucideIcons.cable,
                      label: '局域网直连',
                      onTap: widget.onOpenLanConnect,
                    ),
                    _MobileDivider(color: tokens.separator),
                    _MobileMenuRow(
                      icon: LucideIcons.bookmark,
                      label: '收藏设备',
                      onTap: () =>
                          setState(() => _subView = _MobileSubView.favorites),
                    ),
                    _MobileDivider(color: tokens.separator),
                    _MobileMenuRow(
                      icon: LucideIcons.shieldCheck,
                      label: '受信任设备',
                      trailingText: '${state.snapshot.trustedDevices.length}',
                      onTap: widget.onOpenTrusted,
                    ),
                    _MobileDivider(color: tokens.separator),
                    _MobileMenuRow(
                      icon: LucideIcons.palette,
                      label: '切换外观模式',
                      trailingText: isDark ? '深色' : '浅色',
                      onTap: ctrl.cycleThemeMode,
                    ),
                    if (appLockEnabled) ...[
                      _MobileDivider(color: tokens.separator),
                      _MobileMenuRow(
                        icon: LucideIcons.lock,
                        label: '安全锁定',
                        onTap: () => ctrl.changeAppLock(AppLockAction.lock),
                      ),
                    ],
                    _MobileDivider(color: tokens.separator),
                    _MobileMenuRow(
                      icon: LucideIcons.settings,
                      label: '设置',
                      onTap: () => setState(() {
                        _settingsInitialTab = 0;
                        _subView = _MobileSubView.settings;
                      }),
                    ),
                    _MobileDivider(color: tokens.separator),
                    _MobileMenuRow(
                      icon: LucideIcons.info,
                      label: '关于 Farlink',
                      trailingText: local.version,
                      onTap: widget.onOpenAbout,
                    ),
                  ],
                ),
              ),
              if (local.deviceId.isNotEmpty) ...[
                const SizedBox(height: 12),
                ShadButton.outline(
                  size: ShadButtonSize.sm,
                  onPressed: () {
                    Clipboard.setData(ClipboardData(text: local.deviceId));
                    ctrl.emitToast('已复制设备 ID');
                  },
                  leading: Icon(
                    LucideIcons.refreshCw,
                    size: 13,
                    color: tokens.textSecondary,
                  ),
                  child: Text('复制本机设备 ID (${_formatId(local.deviceId)})'),
                ),
              ],
            ],
          ),
        ),
      ],
    );
  }
}

class _MobileBottomBar extends StatelessWidget {
  const _MobileBottomBar({
    required this.activeIndex,
    required this.onSelect,
  });

  final int activeIndex;
  final ValueChanged<int> onSelect;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    const items = [
      (icon: LucideIcons.monitorSmartphone, label: '我的设备'),
      (icon: LucideIcons.scan, label: '远程协助'),
      (icon: LucideIcons.circleUser, label: '我的'),
    ];
    return Container(
      height: 60,
      decoration: BoxDecoration(
        color: tokens.sidebarBg,
        border: Border(top: BorderSide(color: tokens.separator)),
      ),
      child: Row(
        children: [
          for (var i = 0; i < items.length; i++)
            Expanded(
              child: GestureDetector(
                behavior: HitTestBehavior.opaque,
                onTap: () => onSelect(i),
                child: Column(
                  mainAxisAlignment: MainAxisAlignment.center,
                  children: [
                    AnimatedContainer(
                      duration: const Duration(milliseconds: 150),
                      padding: const EdgeInsets.symmetric(
                        horizontal: 14,
                        vertical: 4,
                      ),
                      decoration: BoxDecoration(
                        color: activeIndex == i
                            ? tokens.keycapBg
                            : const Color(0x00000000),
                        borderRadius: BorderRadius.circular(12),
                      ),
                      child: Icon(
                        items[i].icon,
                        size: 18,
                        color: activeIndex == i
                            ? tokens.brandBlue
                            : tokens.textMuted,
                      ),
                    ),
                    const SizedBox(height: 2),
                    Text(
                      items[i].label,
                      style: TextStyle(
                        fontSize: 11,
                        fontWeight: activeIndex == i
                            ? FontWeight.w600
                            : FontWeight.w400,
                        color: activeIndex == i
                            ? tokens.brandBlue
                            : tokens.textMuted,
                      ),
                    ),
                  ],
                ),
              ),
            ),
        ],
      ),
    );
  }
}

class _MobileSubPageScaffold extends StatelessWidget {
  const _MobileSubPageScaffold({
    required this.title,
    required this.onBack,
    required this.child,
  });

  final String title;
  final VoidCallback onBack;
  final Widget child;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return Column(
      children: [
        Container(
          height: 52,
          padding: const EdgeInsets.symmetric(horizontal: 12),
          decoration: BoxDecoration(
            color: tokens.workspaceBg,
            border: Border(bottom: BorderSide(color: tokens.separator)),
          ),
          child: Row(
            children: [
              GestureDetector(
                onTap: onBack,
                child: Padding(
                  padding: const EdgeInsets.all(6),
                  child: Icon(
                    LucideIcons.chevronLeft,
                    size: 20,
                    color: tokens.textPrimary,
                  ),
                ),
              ),
              const SizedBox(width: 6),
              Text(
                title,
                style: TextStyle(
                  fontSize: 16,
                  fontWeight: FontWeight.w600,
                  color: tokens.textPrimary,
                ),
              ),
            ],
          ),
        ),
        Expanded(child: child),
      ],
    );
  }
}

class _MobileSectionHeader extends StatelessWidget {
  const _MobileSectionHeader({
    required this.title,
    required this.count,
    required this.expanded,
    required this.onTap,
  });

  final String title;
  final int count;
  final bool expanded;
  final VoidCallback onTap;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return GestureDetector(
      onTap: onTap,
      behavior: HitTestBehavior.opaque,
      child: Padding(
        padding: const EdgeInsets.symmetric(vertical: 4),
        child: Row(
          children: [
            Text(
              '$title $count',
              style: TextStyle(
                fontSize: 14,
                fontWeight: FontWeight.w600,
                color: tokens.textPrimary,
              ),
            ),
            const SizedBox(width: 4),
            AnimatedRotation(
              turns: expanded ? 0.5 : 0.0,
              duration: const Duration(milliseconds: 150),
              child: Icon(
                LucideIcons.chevronDown,
                size: 14,
                color: tokens.textMuted,
              ),
            ),
          ],
        ),
      ),
    );
  }
}

class _MobileDeviceCard extends StatelessWidget {
  const _MobileDeviceCard({
    required this.device,
    required this.online,
    required this.onTap,
  });

  final DeviceEntry device;
  final bool online;
  final VoidCallback onTap;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final thumbFile = device.thumbnailPath.isNotEmpty
        ? File(device.thumbnailPath)
        : null;
    final hasThumb = thumbFile != null && thumbFile.existsSync();

    return Padding(
      padding: const EdgeInsets.only(bottom: 10),
      child: GestureDetector(
        onTap: onTap,
        child: Container(
          height: 82,
          padding: const EdgeInsets.all(10),
          decoration: BoxDecoration(
            color: tokens.cardBg,
            borderRadius: BorderRadius.circular(12),
            border: Border.all(color: tokens.border),
          ),
          child: Row(
            children: [
              ClipRRect(
                borderRadius: BorderRadius.circular(8),
                child: Container(
                  width: 96,
                  height: double.infinity,
                  color: const Color(0xFF14171D),
                  child: hasThumb
                      ? Image.file(
                          thumbFile,
                          fit: BoxFit.cover,
                          errorBuilder: (_, __, ___) => Center(
                            child: PlatformRoundedTile(
                              platform: device.platform,
                              size: 28,
                              active: online,
                            ),
                          ),
                        )
                      : Center(
                          child: PlatformRoundedTile(
                            platform: device.platform,
                            size: 28,
                            active: online,
                          ),
                        ),
                ),
              ),
              const SizedBox(width: 12),
              Expanded(
                child: Column(
                  mainAxisAlignment: MainAxisAlignment.center,
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    Row(
                      children: [
                        Container(
                          width: 7,
                          height: 7,
                          decoration: BoxDecoration(
                            shape: BoxShape.circle,
                            color: online ? tokens.onlineGreen : tokens.tileGray,
                          ),
                        ),
                        const SizedBox(width: 6),
                        Expanded(
                          child: Text(
                            device.displayName.isNotEmpty
                                ? device.displayName
                                : device.id,
                            overflow: TextOverflow.ellipsis,
                            style: TextStyle(
                              fontSize: 14.5,
                              fontWeight: FontWeight.w600,
                              color: tokens.textPrimary,
                            ),
                          ),
                        ),
                      ],
                    ),
                    const SizedBox(height: 5),
                    Text(
                      device.lan ? device.endpoint : device.id,
                      overflow: TextOverflow.ellipsis,
                      style: TextStyle(
                        fontSize: 12,
                        fontFeatures: const [FontFeature.tabularFigures()],
                        color: tokens.textMuted,
                      ),
                    ),
                  ],
                ),
              ),
              Icon(LucideIcons.chevronRight, size: 16, color: tokens.textMuted),
            ],
          ),
        ),
      ),
    );
  }
}

class _MobileDeviceDetailView extends StatelessWidget {
  const _MobileDeviceDetailView({
    required this.device,
    required this.onBack,
    required this.onEnterDesktop,
    required this.onWatchMode,
    required this.onFileTransfer,
    required this.onPortForward,
    required this.onMoreTools,
    required this.onAddQuickLaunch,
    required this.onShowInfo,
    required this.onWake,
    required this.quickItems,
    required this.onRemoveQuickItem,
  });

  final DeviceEntry device;
  final VoidCallback onBack;
  final VoidCallback onEnterDesktop;
  final VoidCallback onWatchMode;
  final VoidCallback onFileTransfer;
  final VoidCallback onPortForward;
  final VoidCallback onMoreTools;
  final VoidCallback onAddQuickLaunch;
  final VoidCallback onShowInfo;
  final VoidCallback onWake;
  final List<QuickLaunchItem> quickItems;
  final ValueChanged<String> onRemoveQuickItem;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final isOnline = device.online || device.lan || device.connected;

    return Column(
      children: [
        Container(
          height: 52,
          padding: const EdgeInsets.symmetric(horizontal: 12),
          decoration: BoxDecoration(
            color: tokens.workspaceBg,
            border: Border(bottom: BorderSide(color: tokens.separator)),
          ),
          child: Row(
            children: [
              GestureDetector(
                onTap: onBack,
                child: Padding(
                  padding: const EdgeInsets.all(6),
                  child: Icon(
                    LucideIcons.chevronLeft,
                    size: 20,
                    color: tokens.textPrimary,
                  ),
                ),
              ),
              const SizedBox(width: 6),
              Expanded(
                child: Text(
                  device.displayName.isNotEmpty
                      ? device.displayName
                      : device.id,
                  overflow: TextOverflow.ellipsis,
                  style: TextStyle(
                    fontSize: 15.5,
                    fontWeight: FontWeight.w600,
                    color: tokens.textPrimary,
                  ),
                ),
              ),
              GestureDetector(
                onTap: onShowInfo,
                child: Padding(
                  padding: const EdgeInsets.all(6),
                  child: Icon(
                    LucideIcons.ellipsisVertical,
                    size: 17,
                    color: tokens.textSecondary,
                  ),
                ),
              ),
            ],
          ),
        ),
        Expanded(
          child: SingleChildScrollView(
            padding: const EdgeInsets.fromLTRB(16, 14, 16, 24),
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                GestureDetector(
                  onTap: isOnline
                      ? onEnterDesktop
                      : (device.wakeMac.isNotEmpty ? onWake : onEnterDesktop),
                  child: Container(
                    height: 178,
                    decoration: BoxDecoration(
                      color: const Color(0xFF0A0B0D),
                      borderRadius: BorderRadius.circular(14),
                      border: Border.all(color: tokens.border),
                    ),
                    child: Center(
                      child: isOnline
                          ? Column(
                              mainAxisSize: MainAxisSize.min,
                              children: [
                                Container(
                                  padding: const EdgeInsets.symmetric(
                                    horizontal: 18,
                                    vertical: 9,
                                  ),
                                  decoration: BoxDecoration(
                                    color: tokens.brandBlue,
                                    borderRadius: BorderRadius.circular(20),
                                  ),
                                  child: Text(
                                    '进入桌面',
                                    style: TextStyle(
                                      fontSize: 14,
                                      fontWeight: FontWeight.w600,
                                      color: tokens.onBrand,
                                    ),
                                  ),
                                ),
                                const SizedBox(height: 8),
                                Text(
                                  device.lan ? device.endpoint : device.id,
                                  style: const TextStyle(
                                    fontSize: 11.5,
                                    color: Color(0xAAFFFFFF),
                                  ),
                                ),
                              ],
                            )
                          : Column(
                              mainAxisSize: MainAxisSize.min,
                              children: [
                                Icon(
                                  LucideIcons.power,
                                  size: 28,
                                  color: tokens.textMuted,
                                ),
                                const SizedBox(height: 8),
                                Text(
                                  device.wakeMac.isNotEmpty
                                      ? '远程开机'
                                      : '尝试连接',
                                  style: const TextStyle(
                                    fontSize: 13.5,
                                    color: Color(0xDDFFFFFF),
                                  ),
                                ),
                              ],
                            ),
                    ),
                  ),
                ),
                const SizedBox(height: 14),
                Container(
                  padding: const EdgeInsets.symmetric(vertical: 12),
                  decoration: BoxDecoration(
                    color: tokens.cardBg,
                    borderRadius: BorderRadius.circular(12),
                    border: Border.all(color: tokens.border),
                  ),
                  child: Row(
                    children: [
                      Expanded(
                        child: _MobileQuickLink(
                          icon: LucideIcons.folderSync,
                          label: '文件传输',
                          onTap: onFileTransfer,
                        ),
                      ),
                      Expanded(
                        child: _MobileQuickLink(
                          icon: LucideIcons.monitorPlay,
                          label: '观看模式',
                          onTap: onWatchMode,
                        ),
                      ),
                      Expanded(
                        child: _MobileQuickLink(
                          icon: LucideIcons.cable,
                          label: '端口映射',
                          onTap: onPortForward,
                        ),
                      ),
                      Expanded(
                        child: _MobileQuickLink(
                          icon: LucideIcons.info,
                          label: '更多',
                          onTap: onMoreTools,
                        ),
                      ),
                    ],
                  ),
                ),
                const SizedBox(height: 18),
                Row(
                  children: [
                    Text(
                      '快速启动',
                      style: TextStyle(
                        fontSize: 15,
                        fontWeight: FontWeight.w600,
                        color: tokens.textPrimary,
                      ),
                    ),
                    const Spacer(),
                    GestureDetector(
                      onTap: onAddQuickLaunch,
                      child: Icon(
                        LucideIcons.plus,
                        size: 16,
                        color: tokens.textSecondary,
                      ),
                    ),
                  ],
                ),
                const SizedBox(height: 10),
                if (quickItems.isEmpty)
                  GestureDetector(
                    onTap: onAddQuickLaunch,
                    child: Container(
                      height: 84,
                      decoration: BoxDecoration(
                        color: tokens.cardBg,
                        borderRadius: BorderRadius.circular(12),
                        border: Border.all(color: tokens.border),
                      ),
                      alignment: Alignment.center,
                      child: Text(
                        '+ 添加快速启动项',
                        style: TextStyle(
                          fontSize: 13,
                          color: tokens.textSecondary,
                        ),
                      ),
                    ),
                  )
                else
                  Wrap(
                    spacing: 10,
                    runSpacing: 10,
                    children: [
                      for (final item in quickItems)
                        GestureDetector(
                          onTap: onEnterDesktop,
                          onLongPress: () => onRemoveQuickItem(item.id),
                          child: Container(
                            padding: const EdgeInsets.symmetric(
                              horizontal: 14,
                              vertical: 10,
                            ),
                            decoration: BoxDecoration(
                              color: tokens.cardBg,
                              borderRadius: BorderRadius.circular(10),
                              border: Border.all(color: tokens.border),
                            ),
                            child: Text(
                              item.title,
                              style: TextStyle(
                                fontSize: 13,
                                color: tokens.textPrimary,
                              ),
                            ),
                          ),
                        ),
                    ],
                  ),
              ],
            ),
          ),
        ),
      ],
    );
  }
}

class _MobileQuickLink extends StatelessWidget {
  const _MobileQuickLink({
    required this.icon,
    required this.label,
    required this.onTap,
  });

  final IconData icon;
  final String label;
  final VoidCallback onTap;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return GestureDetector(
      onTap: onTap,
      behavior: HitTestBehavior.opaque,
      child: Column(
        mainAxisSize: MainAxisSize.min,
        children: [
          Icon(icon, size: 17, color: tokens.textPrimary),
          const SizedBox(height: 5),
          Text(
            label,
            style: TextStyle(fontSize: 11.5, color: tokens.textSecondary),
          ),
        ],
      ),
    );
  }
}

class _MobileMenuRow extends StatelessWidget {
  const _MobileMenuRow({
    required this.icon,
    required this.label,
    required this.onTap,
    this.trailingText,
  });

  final IconData icon;
  final String label;
  final VoidCallback onTap;
  final String? trailingText;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    return GestureDetector(
      onTap: onTap,
      behavior: HitTestBehavior.opaque,
      child: Container(
        height: 48,
        padding: const EdgeInsets.symmetric(horizontal: 14),
        child: Row(
          children: [
            Icon(icon, size: 16, color: tokens.textSecondary),
            const SizedBox(width: 12),
            Expanded(
              child: Text(
                label,
                style: TextStyle(fontSize: 14, color: tokens.textPrimary),
              ),
            ),
            if (trailingText != null) ...[
              Text(
                trailingText!,
                style: TextStyle(fontSize: 12.5, color: tokens.textMuted),
              ),
              const SizedBox(width: 6),
            ],
            Icon(LucideIcons.chevronRight, size: 15, color: tokens.textMuted),
          ],
        ),
      ),
    );
  }
}

class _MobileDivider extends StatelessWidget {
  const _MobileDivider({required this.color});
  final Color color;

  @override
  Widget build(BuildContext context) {
    return Container(
      height: 1,
      margin: const EdgeInsets.only(left: 42),
      color: color,
    );
  }
}

import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:math' as math;

import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/android_host_events.dart';
import '../../core/app_access_lock.dart';
import '../../core/connection_history.dart';
import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../theme/farlink_theme.dart';
import '../dialogs/account_actions.dart';
import '../dialogs/server_certificate_dialog.dart';
import '../session/floating_ball.dart';
import '../widgets/mobile_page_route.dart';
import '../widgets/home_icon.dart';
import '../widgets/android_icon.dart';
import 'all_devices_page.dart';
import 'android_widgets.dart';
import 'device_control_panel.dart';
import 'device_tools.dart';
import 'favorites_page.dart';
import 'home_devices_provider.dart';
import 'partner_target.dart';
import 'remote_assist_page.dart';
import 'settings_page.dart';
import 'split_home_sidebar.dart';

part 'android_home.dart';
part 'android_host_card.dart';
part 'android_device.dart';

enum _MobileSubView { allDevices, deviceDetail, favorites, settings, recent }

/// 改版后的 mobile 3-tab home shell (`我的设备` / `远程协助` / `我的`).
class MobileHomeShell extends ConsumerStatefulWidget {
  const MobileHomeShell({
    super.key,
    required this.onConnectDevice,
    required this.onConnectPartner,
    required this.onOpenAccount,
    required this.onFileTransfer,
    required this.onPortForward,
    required this.onOpenMoreTools,
    required this.onAddQuickLaunch,
    required this.onShowDeviceInfo,
    required this.onRenameDevice,
    required this.onDeleteDevice,
    required this.onAddFavorite,
    required this.onOpenAbout,
    this.onDevicePreferences,
    this.onShutdown,
    this.onReboot,
    this.onLaunchQuickItem,
  });

  final Future<void> Function(DeviceEntry device, {bool viewOnly})
  onConnectDevice;
  final ValueChanged<String> onConnectPartner;
  final VoidCallback onOpenAccount;
  final void Function(DeviceEntry device) onFileTransfer;
  final void Function(DeviceEntry device) onPortForward;
  final void Function(DeviceEntry device) onOpenMoreTools;
  final void Function(DeviceEntry device) onAddQuickLaunch;
  final void Function(DeviceEntry device, bool isLocal) onShowDeviceInfo;
  final void Function(DeviceEntry device) onRenameDevice;
  final void Function(DeviceEntry device) onDeleteDevice;
  final VoidCallback onAddFavorite;
  final VoidCallback onOpenAbout;
  final void Function(DeviceEntry device)? onDevicePreferences;
  final void Function(DeviceEntry device)? onShutdown;
  final void Function(DeviceEntry device)? onReboot;
  final void Function(DeviceEntry device, QuickLaunchItem item)?
      onLaunchQuickItem;

  @override
  ConsumerState<MobileHomeShell> createState() => _MobileHomeShellState();
}

class _MobileHomeShellState extends ConsumerState<MobileHomeShell> {
  int _tabIndex = 0;
  late final PageController _pageController = PageController(
    initialPage: _tabIndex,
  );
  final List<_MobileSubView> _subViewStack = [];
  int _settingsInitialTab = 0;
  bool _onlineExpanded = true;
  bool _offlineExpanded = true;
  bool _exitArmed = false;
  Timer? _exitResetTimer;
  final _partnerCtrl = TextEditingController();

  _MobileSubView? get _subView =>
      _subViewStack.isEmpty ? null : _subViewStack.last;

  Color _canvasBg(bool isDark, FarlinkTokens tokens) =>
      isDark ? tokens.workspaceBg : const Color(0xFFF4F5F7);

  Color _cardSurface(bool isDark, FarlinkTokens tokens) =>
      isDark ? tokens.cardBg : const Color(0xFFFFFFFF);

  List<BoxShadow>? _cardShadow(bool isDark) => isDark
      ? null
      : const [
          BoxShadow(
            color: Color(0x0A000000),
            blurRadius: 10,
            offset: Offset(0, 2),
          ),
        ];

  @override
  void dispose() {
    _exitResetTimer?.cancel();
    _pageController.dispose();
    _partnerCtrl.dispose();
    super.dispose();
  }

  void _disarmExit() {
    _exitResetTimer?.cancel();
    _exitResetTimer = null;
    _exitArmed = false;
  }

  bool _subViewForward = true;

  void _pushSubView(_MobileSubView view, {int? settingsTab, int? tabIndex}) {
    setState(() {
      _subViewForward = true;
      _disarmExit();
      if (settingsTab != null) {
        _settingsInitialTab = settingsTab;
      }
      if (tabIndex != null) {
        _tabIndex = tabIndex;
      }
      if (_subViewStack.isEmpty || _subViewStack.last != view) {
        _subViewStack.add(view);
      }
    });
  }

  void _popSubView() {
    if (_subViewStack.isEmpty) return;
    setState(() {
      _subViewForward = false;
      _disarmExit();
      _subViewStack.removeLast();
    });
  }

  void _selectTab(int index) {
    final hadSubView = _subViewStack.isNotEmpty;
    setState(() {
      _subViewForward = false;
      _disarmExit();
      _tabIndex = index;
      _subViewStack.clear();
    });
    if (_pageController.hasClients) {
      if (hadSubView) {
        _pageController.jumpToPage(index);
      } else {
        unawaited(
          _pageController.animateToPage(
            index,
            duration: kMobileSecondaryForwardDuration,
            curve: kMobileSecondaryForwardCurve,
          ),
        );
      }
    } else {
      WidgetsBinding.instance.addPostFrameCallback((_) {
        if (mounted && _pageController.hasClients) {
          _pageController.jumpToPage(index);
        }
      });
    }
  }

  Future<void> _openConnectionHistory() async {
    if (!await ConnectionHistory.show(context) && mounted) {
      ref
          .read(farlinkControllerProvider.notifier)
          .emitToast('连接记录暂时不可用', isError: true);
    }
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
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    final devices = ref.watch(homeDeviceListProvider);
    final selectedDevice = ref.watch(homeSelectedDeviceProvider);
    final android = state.snapshot.local.platform == 'android';
    void openDetail(DeviceEntry device) {
      ctrl.selectDevice(device.id);
      _pushSubView(_MobileSubView.deviceDetail);
    }

    final Widget content = switch (_subView) {
      _MobileSubView.allDevices => _MobileSubPageScaffold(
        android: android,
        title: '全部设备',
        onBack: _popSubView,
        child: AllDevicesPage(
          onShowDeviceInfo: widget.onShowDeviceInfo,
          onOpenDevice: openDetail,
          onConnectAndroid: widget.onConnectDevice,
        ),
      ),
      _MobileSubView.recent => _MobileSubPageScaffold(
        android: android,
        title: '最近连接',
        onBack: _popSubView,
        child: _AndroidRecent(
          devices: state.snapshot.devices,
          onConnect: (d) => widget.onConnectDevice(d, viewOnly: false),
        ),
      ),
      _MobileSubView.deviceDetail
          when android &&
              (selectedDevice == null ||
                  selectedDevice.id != state.selectedDeviceId) =>
        _MobileSubPageScaffold(
          android: true,
          title: '设备详情',
          onBack: _popSubView,
          child: const Center(child: Text('设备已不在列表中')),
        ),
      _MobileSubView.deviceDetail when android && selectedDevice != null =>
        _AndroidDevice(
          key: ValueKey(selectedDevice.id),
          device: selectedDevice,
          actions: widget,
          onBack: _popSubView,
        ),
      _MobileSubView.deviceDetail when selectedDevice != null =>
        _MobileDeviceDetailView(
          device: selectedDevice,
          onBack: _popSubView,
          onEnterDesktop: () =>
              widget.onConnectDevice(selectedDevice, viewOnly: false),
          onWatchMode: () =>
              widget.onConnectDevice(selectedDevice, viewOnly: true),
          onFileTransfer: () => widget.onFileTransfer(selectedDevice),
          onPortForward: () => widget.onPortForward(selectedDevice),
          onMoreTools: () => widget.onOpenMoreTools(selectedDevice),
          onAddQuickLaunch: () => widget.onAddQuickLaunch(selectedDevice),
          onShowInfo: () => widget.onShowDeviceInfo(selectedDevice, false),
          onDevicePreferences: widget.onDevicePreferences != null
              ? () => widget.onDevicePreferences!(selectedDevice)
              : null,
          onShutdown: widget.onShutdown != null
              ? () => widget.onShutdown!(selectedDevice)
              : null,
          onReboot: widget.onReboot != null
              ? () => widget.onReboot!(selectedDevice)
              : null,
          onLaunchQuickItem: widget.onLaunchQuickItem != null
              ? (item) => widget.onLaunchQuickItem!(selectedDevice, item)
              : null,
          canWake: ctrl.canWakeDevice(selectedDevice),
          onWake: () => ctrl.wakeDevice(
            selectedDevice.wakeMac,
            deviceId: selectedDevice.id,
          ),
          quickItems: state.quickLaunchByDevice[selectedDevice.id] ?? const [],
          onRemoveQuickItem: (itemId) =>
              ctrl.removeQuickLaunch(selectedDevice.id, itemId),
        ),
      _MobileSubView.favorites => _MobileSubPageScaffold(
        android: android,
        title: '收藏设备',
        onBack: _popSubView,
        child: FavoritesPage(
          onAddFavorite: widget.onAddFavorite,
          onOpenDevice: (d) {
            ctrl.selectDevice(d.id);
            _pushSubView(_MobileSubView.deviceDetail);
          },
          onShowDeviceInfo: (d) => widget.onShowDeviceInfo(d, false),
        ),
      ),
      _MobileSubView.settings => _MobileSubPageScaffold(
        android: android,
        title: '设置',
        onBack: _popSubView,
        child: SettingsPage(initialTab: _settingsInitialTab),
      ),
      _ => PageView(
        key: android ? const PageStorageKey('android-primary-tabs') : null,
        controller: _pageController,
        physics: const BouncingScrollPhysics(
          parent: AlwaysScrollableScrollPhysics(),
        ),
        onPageChanged: (index) {
          if (_tabIndex != index) {
            setState(() {
              _disarmExit();
              _tabIndex = index;
            });
          }
        },
        children: android
            ? [
                _AndroidDevices(
                  devices: devices,
                  onAll: () => _pushSubView(_MobileSubView.allDevices),
                  onRefresh: ctrl.refreshMobileDevices,
                  onDetail: openDetail,
                  onConnect: (d) {
                    ctrl.selectDevice(d.id);
                    unawaited(widget.onConnectDevice(d, viewOnly: false));
                  },
                  onAssist: () => _selectTab(1),
                ),
                _AndroidAssist(
                  active: _tabIndex == 1,
                  input: _partnerCtrl,
                  onStart: widget.onConnectPartner,
                  onRecent: () => _pushSubView(_MobileSubView.recent),
                  onFavorites: () => _pushSubView(_MobileSubView.favorites),
                ),
                _AndroidMine(
                  actions: widget,
                  onHistory: _openConnectionHistory,
                  state: state,
                  deviceId: _formatId(state.snapshot.local.deviceId),
                  onSettings: (index) =>
                      _pushSubView(_MobileSubView.settings, settingsTab: index),
                  onFavorites: () => _pushSubView(_MobileSubView.favorites),
                  onLock: () => ctrl.changeAppLock(AppLockAction.lock),
                  onCopy: () {
                    Clipboard.setData(
                      ClipboardData(text: state.snapshot.local.deviceId),
                    );
                    ctrl.emitToast('已复制设备 ID');
                  },
                ),
              ]
            : [
                _buildMyDevicesTab(tokens, isDark, devices, ctrl),
                _buildRemoteAssistTab(tokens, isDark, state, devices, ctrl),
                _buildMineTab(tokens, isDark, state, ctrl),
              ],
      ),
    };

    final canPopRoot = _subViewStack.isEmpty && _tabIndex == 0 && _exitArmed;

    return PopScope(
      canPop: canPopRoot,
      onPopInvokedWithResult: (didPop, _) {
        if (didPop) return;
        if (_subViewStack.isNotEmpty) {
          _popSubView();
          return;
        }
        if (_tabIndex != 0) {
          _selectTab(0);
          return;
        }
        if (!_exitArmed) {
          setState(() => _exitArmed = true);
          _exitResetTimer?.cancel();
          _exitResetTimer = Timer(const Duration(seconds: 2), () {
            if (mounted) {
              setState(() => _exitArmed = false);
            }
          });
          ctrl.emitToast('再按一次返回退出应用');
        }
      },
      child: ColoredBox(
        color: android
            ? AndroidStyle.of(context).canvas
            : _canvasBg(isDark, tokens),
        child: SafeArea(
          top: true,
          bottom: !android || _subView != null,
          child: Column(
            children: [
              Expanded(
                child: AnimatedSwitcher(
                  duration: kMobileSecondaryForwardDuration,
                  reverseDuration: kMobileSecondaryReverseDuration,
                  switchInCurve: kMobileSecondaryForwardCurve,
                  switchOutCurve: kMobileSecondaryReverseCurve,
                  layoutBuilder: (currentChild, previousChildren) {
                    return Stack(
                      fit: StackFit.expand,
                      children: [
                        if (_subViewForward) ...previousChildren,
                        if (currentChild != null) currentChild,
                        if (!_subViewForward) ...previousChildren,
                      ],
                    );
                  },
                  transitionBuilder: (child, animation) {
                    final activeKey = _subView == null
                        ? const ValueKey<String>('root_tabs')
                        : ValueKey((_subView, selectedDevice?.id));
                    final isIncoming = child.key == activeKey;
                    if (_subViewForward) {
                      // Pushing a secondary page: incoming slides in full-width from right,
                      // outgoing parallaxes left & scales down (matching MobileSecondaryPageRoute).
                      if (isIncoming) {
                        return buildMobileSecondaryTransition(
                          animation: animation,
                          secondaryAnimation: kAlwaysDismissedAnimation,
                          child: child,
                        );
                      }
                      final outgoingAnim = ReverseAnimation(animation);
                      return buildMobileSecondaryTransition(
                        animation: kAlwaysCompleteAnimation,
                        secondaryAnimation: outgoingAnim,
                        child: child,
                      );
                    } else {
                      // Popping back: outgoing secondary page slides out full-width to right,
                      // incoming previous page un-parallaxes back from left.
                      if (isIncoming) {
                        final incomingParallax = ReverseAnimation(animation);
                        return buildMobileSecondaryTransition(
                          animation: kAlwaysCompleteAnimation,
                          secondaryAnimation: incomingParallax,
                          child: child,
                        );
                      }
                      return buildMobileSecondaryTransition(
                        animation: animation,
                        secondaryAnimation: kAlwaysDismissedAnimation,
                        child: child,
                      );
                    }
                  },
                  child: KeyedSubtree(
                    key: _subView == null
                        ? const ValueKey<String>('root_tabs')
                        : ValueKey((_subView, selectedDevice?.id)),
                    child: android && _subView == null
                        ? ColoredBox(
                            color: AndroidStyle.of(context).canvas,
                            child: content,
                          )
                        : content,
                  ),
                ),
              ),
              if (android && _subView == null)
                _AndroidTabs(index: _tabIndex, onSelect: _selectTab)
              else if (!android)
                _MobileBottomBar(activeIndex: _tabIndex, onSelect: _selectTab),
            ],
          ),
        ),
      ),
    );
  }

  Widget _buildMyDevicesTab(
    FarlinkTokens tokens,
    bool isDark,
    List<DeviceEntry> devices,
    FarlinkController ctrl,
  ) {
    final online = [
      for (final d in devices)
        if (d.online || d.connected || (d.lan && !d.presenceKnown)) d,
    ];
    final offline = [
      for (final d in devices)
        if (!(d.online || d.connected || (d.lan && !d.presenceKnown))) d,
    ];

    return Column(
      children: [
        Container(
          height: 54,
          padding: const EdgeInsets.symmetric(horizontal: 18),
          color: _canvasBg(isDark, tokens),
          child: Row(
            children: [
              const FarlinkAppIconBadge(size: 24, borderRadius: 6),
              const SizedBox(width: 9),
              Text(
                '可控设备',
                style: TextStyle(
                  fontSize: 19,
                  fontWeight: FontWeight.w700,
                  color: tokens.textPrimary,
                ),
              ),
              const Spacer(),
              GestureDetector(
                onTap: () => _pushSubView(_MobileSubView.allDevices),
                child: Container(
                  height: 32,
                  padding: const EdgeInsets.symmetric(horizontal: 12),
                  alignment: Alignment.center,
                  decoration: BoxDecoration(
                    color: _cardSurface(isDark, tokens),
                    borderRadius: farlinkDialogRadius,
                    boxShadow: _cardShadow(isDark),
                  ),
                  child: Row(
                    mainAxisSize: MainAxisSize.min,
                    children: [
                      Icon(
                        LucideIcons.layoutGrid,
                        size: 13.5,
                        color: tokens.brandBlue,
                      ),
                      const SizedBox(width: 5),
                      Text(
                        '全部设备',
                        style: TextStyle(
                          fontSize: 12.5,
                          fontWeight: FontWeight.w500,
                          color: tokens.textPrimary,
                        ),
                      ),
                    ],
                  ),
                ),
              ),
            ],
          ),
        ),
        Expanded(
          child: _MobilePullToRefresh(
            accent: tokens.brandBlue,
            textMuted: tokens.textMuted,
            onRefresh: ctrl.refreshMobileDevices,
            child: ListView(
              physics: const BouncingScrollPhysics(
                parent: AlwaysScrollableScrollPhysics(),
              ),
              padding: const EdgeInsets.fromLTRB(16, 10, 16, 20),
              children: [
              if (devices.isEmpty)
                Container(
                  padding: const EdgeInsets.all(20),
                  decoration: BoxDecoration(
                    color: _cardSurface(isDark, tokens),
                    borderRadius: farlinkDialogRadius,
                    boxShadow: _cardShadow(isDark),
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
                        '在远程协助中输入设备 ID 或 IP 地址',
                        textAlign: TextAlign.center,
                        style: TextStyle(
                          fontSize: 12.5,
                          color: tokens.textSecondary,
                        ),
                      ),
                      const SizedBox(height: 16),
                      ShadButton(
                        size: ShadButtonSize.sm,
                        onPressed: () => _selectTab(1),
                        child: const Text('前往远程协助'),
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
                      onQuickConnect: () {
                        ctrl.selectDevice(d.id);
                        unawaited(widget.onConnectDevice(d, viewOnly: false));
                      },
                      onTap: () {
                        ctrl.selectDevice(d.id);
                        _pushSubView(_MobileSubView.deviceDetail);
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
                        onQuickConnect: () {
                          ctrl.selectDevice(d.id);
                          unawaited(widget.onConnectDevice(d, viewOnly: false));
                        },
                        onTap: () {
                          ctrl.selectDevice(d.id);
                          _pushSubView(_MobileSubView.deviceDetail);
                        },
                      ),
                  ],
                ],
              ],
            ],
            ),
          ),
        ),
      ],
    );
  }

  Widget _buildRemoteAssistTab(
    FarlinkTokens tokens,
    bool isDark,
    FarlinkAppState state,
    List<DeviceEntry> devices,
    FarlinkController ctrl,
  ) {
    final assistHeader = Container(
      height: 52,
      padding: const EdgeInsets.symmetric(horizontal: 18),
      color: _canvasBg(isDark, tokens),
      alignment: Alignment.centerLeft,
      child: Text(
        '远程协助',
        style: TextStyle(
          fontSize: 19,
          fontWeight: FontWeight.w700,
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
                _pushSubView(_MobileSubView.settings, settingsTab: 1);
              },
              onOpenNetworkSettings: () {
                _pushSubView(_MobileSubView.settings, settingsTab: 3);
              },
            ),
          ),
        ],
      );
    }

    void submit(String value) {
      final target = normalizePartnerInput(value);
      if (target.isNotEmpty) widget.onConnectPartner(target);
    }

    final canConnect = _partnerCtrl.text.trim().isNotEmpty;
    final recentIds = devices.where((d) => !d.lan && d.id.isNotEmpty).toList();

    return Column(
      children: [
        assistHeader,
        Expanded(
          child: SingleChildScrollView(
            padding: const EdgeInsets.fromLTRB(16, 12, 16, 24),
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                Container(
                  padding: const EdgeInsets.all(20),
                  decoration: BoxDecoration(
                    color: _cardSurface(isDark, tokens),
                    borderRadius: farlinkDialogRadius,
                    boxShadow: _cardShadow(isDark),
                  ),
                  child: Column(
                    crossAxisAlignment: CrossAxisAlignment.stretch,
                    children: [
                      Text(
                        '远控伙伴设备',
                        style: TextStyle(
                          fontSize: 16.5,
                          fontWeight: FontWeight.w600,
                          color: tokens.textPrimary,
                        ),
                      ),
                      const SizedBox(height: 6),
                      Text(
                        partnerHelp,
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
                        partnerLabel,
                        style: TextStyle(
                          fontSize: 12.5,
                          color: tokens.textSecondary,
                        ),
                      ),
                      const SizedBox(height: 8),
                      ShadInput(
                        controller: _partnerCtrl,
                        placeholder: const Text(partnerPlaceholder),
                        keyboardType: TextInputType.url,
                        autocorrect: false,
                        enableSuggestions: false,
                        textInputAction: TextInputAction.go,
                        onChanged: (_) => setState(() {}),
                        onSubmitted: submit,
                      ),
                      const SizedBox(height: 16),
                      GestureDetector(
                        onTap: canConnect
                            ? () => submit(_partnerCtrl.text)
                            : null,
                        child: AnimatedContainer(
                          duration: const Duration(milliseconds: 110),
                          height: 44,
                          alignment: Alignment.center,
                          decoration: BoxDecoration(
                            color: canConnect
                                ? tokens.brandBlue
                                : tokens.softButtonBg,
                            borderRadius: farlinkPanelRadius,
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
                      const SizedBox(height: 16),
                      Row(
                        mainAxisAlignment: MainAxisAlignment.center,
                        children: [
                          _MobileAssistTextLink(
                            label: '收藏设备',
                            color: tokens.brandBlue,
                            onTap: () => _pushSubView(_MobileSubView.favorites),
                          ),
                          Container(
                            width: 1,
                            height: 12,
                            margin: const EdgeInsets.symmetric(horizontal: 14),
                            color: tokens.separator,
                          ),
                          _MobileAssistTextLink(
                            label: '信令设置',
                            color: tokens.brandBlue,
                            onTap: () {
                              _pushSubView(
                                _MobileSubView.settings,
                                settingsTab: 3,
                              );
                            },
                          ),
                        ],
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
                      onQuickConnect: () => widget.onConnectPartner(d.id),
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
    bool isDark,
    FarlinkAppState state,
    FarlinkController ctrl,
  ) {
    final local = state.snapshot.local;
    final account = state.snapshot.account;
    final appLockEnabled = state.appLock?.enabled == true;

    return Column(
      children: [
        Container(
          height: 52,
          padding: const EdgeInsets.symmetric(horizontal: 18),
          color: _canvasBg(isDark, tokens),
          alignment: Alignment.centerLeft,
          child: Text(
            '我的',
            style: TextStyle(
              fontSize: 19,
              fontWeight: FontWeight.w700,
              color: tokens.textPrimary,
            ),
          ),
        ),
        Expanded(
          child: ListView(
            padding: const EdgeInsets.fromLTRB(16, 10, 16, 24),
            children: [
              // Account & status card
              GestureDetector(
                onTap: account.signedIn || account.busy
                    ? null
                    : widget.onOpenAccount,
                child: Container(
                  padding: const EdgeInsets.all(16),
                  decoration: BoxDecoration(
                    color: _cardSurface(isDark, tokens),
                    borderRadius: farlinkDialogRadius,
                    boxShadow: _cardShadow(isDark),
                  ),
                  child: Row(
                    children: [
                      const FarlinkAppIconBadge(size: 44, borderRadius: 12),
                      const SizedBox(width: 14),
                      Expanded(
                        child: Column(
                          crossAxisAlignment: CrossAxisAlignment.start,
                          children: [
                            Text(
                              _accountTitle(account),
                              maxLines: 1,
                              overflow: TextOverflow.ellipsis,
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
                                        : local.signalTlsError
                                        ? tokens.warning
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
                                        : local.signalTlsError
                                        ? '信令服务器证书未受信任'
                                        : (local.serverHost.isEmpty
                                              ? '尚未配置信令服务器'
                                              : '信令未连接'),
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
                      if (!account.signedIn && !account.busy)
                        Icon(
                          LucideIcons.chevronRight,
                          size: 16,
                          color: tokens.textMuted,
                        ),
                    ],
                  ),
                ),
              ),
              if (account.signedIn) const _MobileAccountActions(),
              const SizedBox(height: 14),
              Container(
                decoration: BoxDecoration(
                  color: _cardSurface(isDark, tokens),
                  borderRadius: farlinkDialogRadius,
                  boxShadow: _cardShadow(isDark),
                ),
                child: Column(
                  children: [
                    _MobileMenuRow(
                      icon: LucideIcons.history,
                      label: '连接记录',
                      onTap: _openConnectionHistory,
                    ),
                    _MobileDivider(color: tokens.separator),
                    _MobileMenuRow(
                      icon: LucideIcons.server,
                      label: '信令服务器设置',
                      trailingText: local.selfHosted ? '自建' : '默认',
                      onTap: () => _pushSubView(
                        _MobileSubView.settings,
                        settingsTab: 3,
                      ),
                    ),
                    _MobileDivider(color: tokens.separator),
                    _MobileMenuRow(
                      icon: LucideIcons.bookmark,
                      label: '收藏设备',
                      onTap: () => _pushSubView(_MobileSubView.favorites),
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
                      onTap: () => _pushSubView(
                        _MobileSubView.settings,
                        settingsTab: 0,
                      ),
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
                  child: Flexible(
                    child: Text(
                      '复制本机设备 ID (${_formatId(local.deviceId)})',
                      maxLines: 1,
                      overflow: TextOverflow.ellipsis,
                      style: const TextStyle(fontSize: 12),
                    ),
                  ),
                ),
              ],
            ],
          ),
        ),
      ],
    );
  }
}

String _accountTitle(AccountState account) {
  if (!account.signedIn) return account.busy ? '提交中…' : '点击登录账号';
  return account.username.trim().isEmpty ? '已登录' : account.username;
}

class _MobileAccountActions extends ConsumerWidget {
  const _MobileAccountActions();

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final state = ref.watch(farlinkControllerProvider);
    final snapshot = state.snapshot;
    final account = snapshot.account;
    final tokens = FarlinkTokens.of(context);
    final enabled = state.canActOnAccount(snapshot);
    final needsTrust = snapshot.accountNeedsTrust;

    void sync() {
      if (ref.read(farlinkControllerProvider).canActOnAccount(snapshot)) {
        ref.read(farlinkControllerProvider.notifier).accountSync();
      }
    }

    Future<void> inspectCertificate() async {
      final endpoint = snapshot.accountServer;
      final trusted = await showServerCertificateDialog(
        context,
        host: endpoint.host,
        port: endpoint.port,
      );
      if (context.mounted && trusted) sync();
    }

    Future<void> logout() async {
      final confirmed = await confirmAccountAction(
        context,
        title: '退出登录',
        message: account.username.trim().isEmpty
            ? '确定在本机退出当前账号吗？'
            : '确定在本机退出账号「${account.username}」吗？',
        confirmLabel: '确认退出',
      );
      if (context.mounted &&
          confirmed &&
          ref.read(farlinkControllerProvider).canActOnAccount(snapshot)) {
        ref.read(farlinkControllerProvider.notifier).accountLogout();
      }
    }

    return Padding(
      padding: const EdgeInsets.only(top: 12),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          if (needsTrust ||
              account.tlsError ||
              account.error.trim().isNotEmpty ||
              account.errorCode.trim().isNotEmpty)
            Semantics(
              liveRegion: true,
              child: Padding(
                padding: const EdgeInsets.only(bottom: 8),
                child: Row(
                  children: [
                    Expanded(
                      child: Text(
                        needsTrust
                            ? '服务器证书未受信任，无法同步设备。'
                            : '账号操作出现过错误，设备列表可能未更新。',
                        style: TextStyle(
                          fontSize: 13,
                          color: needsTrust ? tokens.warning : tokens.danger,
                        ),
                      ),
                    ),
                    if (needsTrust)
                      ShadButton.ghost(
                        size: ShadButtonSize.sm,
                        enabled: enabled,
                        onPressed: inspectCertificate,
                        child: const Text('查看证书'),
                      ),
                  ],
                ),
              ),
            ),
          Row(
            spacing: 10,
            children: [
              Expanded(
                child: ShadButton.outline(
                  enabled: enabled && !needsTrust,
                  onPressed: sync,
                  leading: const Icon(LucideIcons.refreshCw, size: 16),
                  child: Text(account.busy ? '同步中…' : '立即同步'),
                ),
              ),
              Expanded(
                child: ShadButton.outline(
                  enabled: enabled,
                  onPressed: logout,
                  leading: Icon(
                    LucideIcons.logOut,
                    size: 16,
                    color: tokens.danger,
                  ),
                  child: Text('退出登录', style: TextStyle(color: tokens.danger)),
                ),
              ),
            ],
          ),
        ],
      ),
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
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    const items = [
      (icon: LucideIcons.monitorSmartphone, label: '我的设备'),
      (icon: LucideIcons.scan, label: '远程协助'),
      (icon: LucideIcons.circleUser, label: '我的'),
    ];
    return Container(
      height: 60,
      decoration: BoxDecoration(
        color: isDark ? tokens.sidebarBg : const Color(0xFFFFFFFF),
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
                      duration: const Duration(milliseconds: 100),
                      padding: const EdgeInsets.symmetric(
                        horizontal: 14,
                        vertical: 4,
                      ),
                      decoration: BoxDecoration(
                        color: activeIndex == i
                            ? tokens.keycapBg
                            : tokens.keycapBg.withValues(alpha: 0),
                        borderRadius: farlinkPanelRadius,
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

class _MobilePullToRefresh extends StatefulWidget {
  const _MobilePullToRefresh({
    required this.accent,
    required this.textMuted,
    required this.onRefresh,
    required this.child,
  });

  final Color accent;
  final Color textMuted;
  final Future<void> Function() onRefresh;
  final Widget child;

  @override
  State<_MobilePullToRefresh> createState() => _MobilePullToRefreshState();
}

class _MobilePullToRefreshState extends State<_MobilePullToRefresh>
    with SingleTickerProviderStateMixin {
  static const double _triggerExtent = 60.0;
  double _pullExtent = 0.0;
  bool _pointerDown = false;
  bool _armed = false;
  bool _refreshing = false;
  bool _justFinished = false;
  Timer? _doneTimer;
  late final AnimationController _spin = AnimationController(
    vsync: this,
    duration: const Duration(milliseconds: 900),
  );

  @override
  void dispose() {
    _doneTimer?.cancel();
    _spin.dispose();
    super.dispose();
  }

  Future<void> _triggerRefresh() async {
    if (_refreshing) return;
    _doneTimer?.cancel();
    HapticFeedback.mediumImpact();
    setState(() {
      _refreshing = true;
      _armed = false;
      _justFinished = false;
      _pullExtent = _triggerExtent;
    });
    _spin.repeat();
    try {
      await Future.wait([
        widget.onRefresh(),
        Future<void>.delayed(const Duration(milliseconds: 420)),
      ]);
    } finally {
      if (mounted) {
        _spin.stop();
        _spin.reset();
        setState(() {
          _refreshing = false;
          _justFinished = true;
          _pullExtent = 0.0;
        });
        _doneTimer = Timer(const Duration(milliseconds: 650), () {
          if (mounted) setState(() => _justFinished = false);
        });
      }
    }
  }

  void _onPointerDown(PointerDownEvent _) {
    _pointerDown = true;
  }

  void _onPointerRelease() {
    if (!_pointerDown) return;
    _pointerDown = false;
    if (_armed && !_refreshing) {
      unawaited(_triggerRefresh());
    } else if (!_refreshing && _pullExtent > 0) {
      setState(() {
        _armed = false;
        _pullExtent = 0.0;
      });
    }
  }

  bool _onScroll(ScrollNotification notification) {
    if (notification.metrics.axis != Axis.vertical) return false;
    if (_refreshing) return false;
    // Ignore ballistic recoil once the user lifted their finger so the label
    // never flickers back to "下拉刷新状态" before refresh completes.
    if (!_pointerDown) return false;
    final pixels = notification.metrics.pixels;
    if (notification is ScrollUpdateNotification) {
      if (pixels < 0) {
        final next = (-pixels).clamp(0.0, 96.0);
        final nextArmed = next >= _triggerExtent;
        if (nextArmed && !_armed) {
          HapticFeedback.selectionClick();
        }
        if ((next - _pullExtent).abs() > 0.5 || nextArmed != _armed) {
          setState(() {
            _pullExtent = next;
            _armed = nextArmed;
          });
        }
      } else if (_pullExtent > 0 || _armed) {
        setState(() {
          _pullExtent = 0.0;
          _armed = false;
        });
      }
    } else if (notification is OverscrollNotification) {
      if (notification.overscroll < 0) {
        final next = (_pullExtent - notification.overscroll).clamp(0.0, 96.0);
        final nextArmed = next >= _triggerExtent;
        if (nextArmed && !_armed) {
          HapticFeedback.selectionClick();
        }
        if ((next - _pullExtent).abs() > 0.5 || nextArmed != _armed) {
          setState(() {
            _pullExtent = next;
            _armed = nextArmed;
          });
        }
      }
    }
    return false;
  }

  @override
  Widget build(BuildContext context) {
    final visibleHeight = _refreshing || _justFinished
        ? 44.0
        : (_pullExtent * 0.65).clamp(0.0, 52.0);
    final ready = _armed || _pullExtent >= _triggerExtent;
    return Listener(
      onPointerDown: _onPointerDown,
      onPointerUp: (_) => _onPointerRelease(),
      onPointerCancel: (_) => _onPointerRelease(),
      child: NotificationListener<ScrollNotification>(
        onNotification: _onScroll,
        child: Column(
          children: [
            AnimatedContainer(
              duration: Duration(milliseconds: _refreshing || _justFinished ? 180 : 60),
              curve: Curves.easeOutCubic,
              height: visibleHeight,
              clipBehavior: Clip.hardEdge,
              decoration: const BoxDecoration(),
              child: visibleHeight < 12
                  ? const SizedBox.shrink()
                  : Center(
                      child: Row(
                        mainAxisSize: MainAxisSize.min,
                        children: [
                          if (_refreshing)
                            RotationTransition(
                              turns: _spin,
                              child: Icon(
                                LucideIcons.loaderCircle,
                                size: 16,
                                color: widget.accent,
                              ),
                            )
                          else if (_justFinished)
                            Icon(
                              LucideIcons.check,
                              size: 15,
                              color: widget.accent,
                            )
                          else
                            Icon(
                              ready
                                  ? LucideIcons.arrowUp
                                  : LucideIcons.arrowDown,
                              size: 15,
                              color: ready ? widget.accent : widget.textMuted,
                            ),
                          const SizedBox(width: 6),
                          Text(
                            _refreshing
                                ? '正在刷新设备状态…'
                                : _justFinished
                                ? '已刷新设备状态'
                                : (ready ? '松开立即刷新' : '下拉刷新状态'),
                            style: TextStyle(
                              fontSize: 12,
                              color: ready || _refreshing || _justFinished
                                  ? widget.accent
                                  : widget.textMuted,
                            ),
                          ),
                        ],
                      ),
                    ),
            ),
            Expanded(child: widget.child),
          ],
        ),
      ),
    );
  }
}

class _MobileSubPageScaffold extends StatelessWidget {
  const _MobileSubPageScaffold({
    this.android = false,
    required this.title,
    required this.onBack,
    required this.child,
  });

  final bool android;
  final String title;
  final VoidCallback onBack;
  final Widget child;

  @override
  Widget build(BuildContext context) {
    if (android) {
      return ColoredBox(
        color: AndroidStyle.of(context).canvas,
        child: Column(
          children: [
            AndroidPageHeader(title, onBack: onBack),
            Expanded(child: child),
          ],
        ),
      );
    }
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

Widget _buildDevicePreviewImage(
  File file, {
  required DeviceEntry device,
  required bool online,
  double iconSize = 28,
}) {
  final stat = file.statSync();
  final cacheKey = '${file.path}@${stat.modified.millisecondsSinceEpoch}:${stat.size}';
  return Opacity(
    opacity: online ? 0.96 : 0.45,
    child: Image.file(
      file,
      key: ValueKey(cacheKey),
      fit: BoxFit.cover,
      gaplessPlayback: true,
      errorBuilder: (_, __, ___) => Center(
        child: PlatformRoundedTile(
          device: device,
          size: iconSize,
          active: online,
        ),
      ),
    ),
  );
}

class _MobileDeviceCard extends StatelessWidget {
  const _MobileDeviceCard({
    required this.device,
    required this.online,
    required this.onQuickConnect,
    required this.onTap,
  });

  final DeviceEntry device;
  final bool online;
  final VoidCallback onQuickConnect;
  final VoidCallback onTap;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    final thumbFile = device.thumbnailPath.isNotEmpty
        ? File(device.thumbnailPath)
        : null;
    final hasThumb = thumbFile != null && thumbFile.existsSync();

    return Padding(
      padding: const EdgeInsets.only(bottom: 10),
      child: Container(
        height: 88,
        padding: const EdgeInsets.all(10),
        decoration: BoxDecoration(
          color: isDark ? tokens.cardBg : const Color(0xFFFFFFFF),
          borderRadius: farlinkDialogRadius,
          boxShadow: isDark
              ? null
              : const [
                  BoxShadow(
                    color: Color(0x0A000000),
                    blurRadius: 10,
                    offset: Offset(0, 2),
                  ),
                ],
        ),
        child: Row(
          children: [
            Semantics(
              button: true,
              label: '进入远程控制 ${device.displayName.isNotEmpty ? device.displayName : device.id}',
              child: GestureDetector(
                key: ValueKey('mobile-preview-connect-${device.id}'),
                onTap: onQuickConnect,
                behavior: HitTestBehavior.opaque,
                child: ClipRRect(
                  borderRadius: farlinkFieldRadius,
                  child: SizedBox(
                    width: 118,
                    height: double.infinity,
                    child: Stack(
                      fit: StackFit.expand,
                      children: [
                        ColoredBox(
                          color: const Color(0xFF14171D),
                          child: hasThumb
                              ? _buildDevicePreviewImage(
                                  thumbFile,
                                  device: device,
                                  online: online,
                                )
                              : Center(
                                  child: PlatformRoundedTile(
                                    device: device,
                                    size: 28,
                                    active: online,
                                  ),
                                ),
                        ),
                        Positioned(
                          left: 5,
                          top: 5,
                          child: Container(
                            padding: const EdgeInsets.symmetric(
                              horizontal: 6,
                              vertical: 2,
                            ),
                            decoration: BoxDecoration(
                              color: const Color(0x99000000),
                              borderRadius: farlinkFieldRadius,
                            ),
                            child: Row(
                              mainAxisSize: MainAxisSize.min,
                              children: [
                                Container(
                                  width: 6,
                                  height: 6,
                                  decoration: BoxDecoration(
                                    shape: BoxShape.circle,
                                    color: online
                                        ? tokens.onlineGreen
                                        : tokens.tileGray,
                                  ),
                                ),
                                const SizedBox(width: 4),
                                Text(
                                  online ? '在线' : '离线',
                                  style: const TextStyle(
                                    fontSize: 10.5,
                                    fontWeight: FontWeight.w500,
                                    color: Color(0xFFFFFFFF),
                                  ),
                                ),
                              ],
                            ),
                          ),
                        ),
                      ],
                    ),
                  ),
                ),
              ),
            ),
            const SizedBox(width: 12),
            Expanded(
              child: GestureDetector(
                onTap: onTap,
                behavior: HitTestBehavior.opaque,
                child: Row(
                  children: [
                    Expanded(
                      child: Column(
                        mainAxisAlignment: MainAxisAlignment.center,
                        crossAxisAlignment: CrossAxisAlignment.start,
                        children: [
                          Text(
                            device.displayName.isNotEmpty
                                ? device.displayName
                                : device.id,
                            overflow: TextOverflow.ellipsis,
                            style: TextStyle(
                              fontSize: 15,
                              fontWeight: FontWeight.w600,
                              color: tokens.textPrimary,
                            ),
                          ),
                          const SizedBox(height: 6),
                          Row(
                            children: [
                              PlatformRoundedTile(
                                device: device,
                                size: 16,
                                active: online,
                              ),
                              ControlledBadge(device, mobile: true),
                              const SizedBox(width: 6),
                              Expanded(
                                child: Text(
                                  device.lan ? device.endpoint : device.id,
                                  overflow: TextOverflow.ellipsis,
                                  style: TextStyle(
                                    fontSize: 12,
                                    fontFeatures: const [
                                      FontFeature.tabularFigures(),
                                    ],
                                    color: tokens.textMuted,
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
          ],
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
    required this.canWake,
    required this.onWake,
    required this.quickItems,
    required this.onRemoveQuickItem,
    this.onDevicePreferences,
    this.onShutdown,
    this.onReboot,
    this.onLaunchQuickItem,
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
  final VoidCallback? onDevicePreferences;
  final VoidCallback? onShutdown;
  final VoidCallback? onReboot;
  final ValueChanged<QuickLaunchItem>? onLaunchQuickItem;
  final bool canWake;
  final VoidCallback onWake;
  final List<QuickLaunchItem> quickItems;
  final ValueChanged<String> onRemoveQuickItem;

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    final isOnline =
        device.online ||
        device.connected ||
        (device.lan && !device.presenceKnown);
    final thumbFile = device.thumbnailPath.isNotEmpty
        ? File(device.thumbnailPath)
        : null;
    final hasThumb = thumbFile != null && thumbFile.existsSync();
    final surface = isDark ? tokens.cardBg : const Color(0xFFFFFFFF);
    final canvas = isDark ? tokens.workspaceBg : const Color(0xFFF4F5F7);

    return Column(
      children: [
        Container(
          height: 52,
          padding: const EdgeInsets.symmetric(horizontal: 12),
          color: canvas,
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
              const SizedBox(width: 4),
              Container(
                height: 21,
                padding: const EdgeInsets.symmetric(horizontal: 7),
                decoration: BoxDecoration(
                  color: isOnline ? tokens.badgeDarkBg : tokens.softButtonBg,
                  borderRadius: BorderRadius.circular(11),
                ),
                child: Row(
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    Container(
                      width: 6,
                      height: 6,
                      decoration: BoxDecoration(
                        shape: BoxShape.circle,
                        color: isOnline ? tokens.onlineGreen : tokens.tileGray,
                      ),
                    ),
                    const SizedBox(width: 4),
                    Text(
                      isOnline ? '在线' : '离线',
                      style: TextStyle(
                        fontSize: 11,
                        fontWeight: FontWeight.w500,
                        color: isOnline
                            ? const Color(0xFFFFFFFF)
                            : tokens.textSecondary,
                      ),
                    ),
                  ],
                ),
              ),
              const SizedBox(width: 8),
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
            padding: const EdgeInsets.fromLTRB(16, 8, 16, 24),
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                DeviceControlPanel(key: ValueKey(device.id), device: device, mobile: true),
                DecoratedBox(
                  decoration: BoxDecoration(
                    color: surface,
                    borderRadius: farlinkDialogRadius,
                    boxShadow: isDark
                        ? null
                        : const [
                            BoxShadow(
                              color: Color(0x0A000000),
                              blurRadius: 12,
                              offset: Offset(0, 3),
                            ),
                          ],
                  ),
                  child: ClipRRect(
                    borderRadius: farlinkDialogRadius,
                    child: Column(
                      children: [
                        GestureDetector(
                          onTap: isOnline
                              ? onEnterDesktop
                              : (canWake ? onWake : onEnterDesktop),
                          child: SizedBox(
                            height: 186,
                            width: double.infinity,
                            child: Stack(
                              fit: StackFit.expand,
                              children: [
                                ColoredBox(
                                  color: const Color(0xFF14161A),
                                  child: hasThumb
                                      ? _buildDevicePreviewImage(
                                          thumbFile,
                                          device: device,
                                          online: isOnline,
                                          iconSize: 42,
                                        )
                                      : null,
                                ),
                                DecoratedBox(
                                  decoration: BoxDecoration(
                                    gradient: isOnline
                                        ? const LinearGradient(
                                            begin: Alignment.topCenter,
                                            end: Alignment.bottomCenter,
                                            stops: [0.0, 0.45, 1.0],
                                            colors: [
                                              Color(0x00000000),
                                              Color(0x16000000),
                                              Color(0x66000000),
                                            ],
                                          )
                                        : null,
                                    color: isOnline
                                        ? null
                                        : const Color(0x44000000),
                                  ),
                                ),
                                if (isOnline)
                                  const Align(
                                    alignment: Alignment(0, 0.7),
                                    child: Row(
                                      mainAxisSize: MainAxisSize.min,
                                      children: [
                                        Text(
                                          '进入桌面',
                                          style: TextStyle(
                                            fontSize: 15.5,
                                            fontWeight: FontWeight.w500,
                                            color: Color(0xFFFFFFFF),
                                            shadows: [
                                              Shadow(
                                                color: Color(0x66000000),
                                                blurRadius: 8,
                                                offset: Offset(0, 1),
                                              ),
                                            ],
                                          ),
                                        ),
                                        SizedBox(width: 6),
                                        Icon(
                                          LucideIcons.arrowRight,
                                          size: 15,
                                          color: Color(0xFFFFFFFF),
                                        ),
                                      ],
                                    ),
                                  )
                                else
                                  Center(
                                    child: Column(
                                      mainAxisSize: MainAxisSize.min,
                                      children: [
                                        Container(
                                          width: 50,
                                          height: 50,
                                          decoration: const BoxDecoration(
                                            shape: BoxShape.circle,
                                            color: Color(0xF5FFFFFF),
                                            boxShadow: [
                                              BoxShadow(
                                                color: Color(0x28000000),
                                                blurRadius: 10,
                                                offset: Offset(0, 3),
                                              ),
                                            ],
                                          ),
                                          child: Icon(
                                            LucideIcons.power,
                                            size: 21,
                                            color: tokens.brandBlue,
                                          ),
                                        ),
                                        if (canWake) ...[
                                          const SizedBox(height: 8),
                                          const Text(
                                            '远程开机',
                                            style: TextStyle(
                                              fontSize: 13,
                                              fontWeight: FontWeight.w500,
                                              color: Color(0xEEFFFFFF),
                                            ),
                                          ),
                                        ],
                                      ],
                                    ),
                                  ),
                              ],
                            ),
                          ),
                        ),
                        Container(
                          padding: const EdgeInsets.symmetric(vertical: 12),
                          decoration: BoxDecoration(
                            color: surface,
                            border: Border(
                              top: BorderSide(color: tokens.separator),
                            ),
                          ),
                          child: isOnline
                              ? Row(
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
                                    if (onShutdown != null)
                                      Expanded(
                                        child: _MobileQuickLink(
                                          icon: LucideIcons.power,
                                          label: '关机',
                                          onTap: onShutdown!,
                                        ),
                                      ),
                                    if (onReboot != null)
                                      Expanded(
                                        child: _MobileQuickLink(
                                          icon: LucideIcons.rotateCw,
                                          label: '重启',
                                          onTap: onReboot!,
                                        ),
                                      ),
                                    if (onDevicePreferences != null)
                                      Expanded(
                                        child: _MobileQuickLink(
                                          icon: LucideIcons.slidersHorizontal,
                                          label: '偏好设置',
                                          onTap: onDevicePreferences!,
                                        ),
                                      )
                                    else
                                      Expanded(
                                        child: _MobileQuickLink(
                                          icon: LucideIcons.info,
                                          label: '更多',
                                          onTap: onMoreTools,
                                        ),
                                      ),
                                  ],
                                )
                              : Row(
                                  children: [
                                    Expanded(
                                      child: _MobileQuickLink(
                                        icon: LucideIcons.power,
                                        label: canWake ? '远程开机' : '唤醒开机',
                                        onTap: onWake,
                                      ),
                                    ),
                                    if (onDevicePreferences != null)
                                      Expanded(
                                        child: _MobileQuickLink(
                                          icon: LucideIcons.slidersHorizontal,
                                          label: '偏好设置',
                                          onTap: onDevicePreferences!,
                                        ),
                                      ),
                                    Expanded(
                                      child: _MobileQuickLink(
                                        icon: LucideIcons.info,
                                        label: '设备信息',
                                        onTap: onShowInfo,
                                      ),
                                    ),
                                  ],
                                ),
                        ),
                      ],
                    ),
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
                        color: surface,
                        borderRadius: farlinkPanelRadius,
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
                  GridView.builder(
                    shrinkWrap: true,
                    physics: const NeverScrollableScrollPhysics(),
                    gridDelegate:
                        const SliverGridDelegateWithFixedCrossAxisCount(
                      crossAxisCount: 4,
                      mainAxisSpacing: 10,
                      crossAxisSpacing: 10,
                      childAspectRatio: 0.88,
                    ),
                    itemCount: quickItems.length + 1,
                    itemBuilder: (_, index) {
                      if (index == quickItems.length) {
                        return GestureDetector(
                          onTap: onAddQuickLaunch,
                          child: Container(
                            decoration: BoxDecoration(
                              color: surface,
                              borderRadius: farlinkPanelRadius,
                              border: Border.all(color: tokens.border),
                            ),
                            child: Column(
                              mainAxisAlignment: MainAxisAlignment.center,
                              children: [
                                Container(
                                  width: 38,
                                  height: 38,
                                  decoration: BoxDecoration(
                                    color: tokens.softButtonBg,
                                    borderRadius: farlinkPanelRadius,
                                  ),
                                  child: Icon(
                                    LucideIcons.plus,
                                    size: 18,
                                    color: tokens.textSecondary,
                                  ),
                                ),
                                const SizedBox(height: 6),
                                Text(
                                  '添加',
                                  maxLines: 1,
                                  overflow: TextOverflow.ellipsis,
                                  style: TextStyle(
                                    fontSize: 11.5,
                                    color: tokens.textSecondary,
                                  ),
                                ),
                              ],
                            ),
                          ),
                        );
                      }
                      final item = quickItems[index];
                      Uint8List? iconBytes;
                      if (item.iconBase64.isNotEmpty) {
                        try {
                          iconBytes = base64Decode(item.iconBase64);
                        } catch (_) {}
                      }
                      return GestureDetector(
                        onTap: onLaunchQuickItem != null
                            ? () => onLaunchQuickItem!(item)
                            : onEnterDesktop,
                        onLongPress: () => onRemoveQuickItem(item.id),
                        child: Container(
                          padding: const EdgeInsets.symmetric(
                            horizontal: 6,
                            vertical: 8,
                          ),
                          decoration: BoxDecoration(
                            color: surface,
                            borderRadius: farlinkPanelRadius,
                            border: Border.all(color: tokens.border),
                          ),
                          child: Column(
                            mainAxisAlignment: MainAxisAlignment.center,
                            children: [
                              ClipRRect(
                                borderRadius: farlinkPanelRadius,
                                child: iconBytes != null
                                    ? Image.memory(
                                        iconBytes,
                                        width: 38,
                                        height: 38,
                                        fit: BoxFit.contain,
                                        filterQuality: FilterQuality.medium,
                                        errorBuilder: (_, _, _) => Container(
                                          width: 38,
                                          height: 38,
                                          color: tokens.brandBlue
                                              .withValues(alpha: 0.14),
                                          child: Icon(
                                            LucideIcons.appWindow,
                                            size: 18,
                                            color: tokens.brandBlue,
                                          ),
                                        ),
                                      )
                                    : Container(
                                        width: 38,
                                        height: 38,
                                        color: tokens.brandBlue
                                            .withValues(alpha: 0.14),
                                        child: Icon(
                                          LucideIcons.appWindow,
                                          size: 18,
                                          color: tokens.brandBlue,
                                        ),
                                      ),
                              ),
                              const SizedBox(height: 6),
                              Text(
                                item.title,
                                maxLines: 1,
                                overflow: TextOverflow.ellipsis,
                                textAlign: TextAlign.center,
                                style: TextStyle(
                                  fontSize: 11.5,
                                  color: tokens.textPrimary,
                                ),
                              ),
                            ],
                          ),
                        ),
                      );
                    },
                  ),
              ],
            ),
          ),
        ),
      ],
    );
  }
}

class _MobileAssistTextLink extends StatelessWidget {
  const _MobileAssistTextLink({
    required this.label,
    required this.color,
    required this.onTap,
  });

  final String label;
  final Color color;
  final VoidCallback onTap;

  @override
  Widget build(BuildContext context) {
    return GestureDetector(
      onTap: onTap,
      behavior: HitTestBehavior.opaque,
      child: Padding(
        padding: const EdgeInsets.symmetric(horizontal: 4, vertical: 4),
        child: Text(
          label,
          style: TextStyle(
            fontSize: 13,
            fontWeight: FontWeight.w500,
            color: color,
          ),
        ),
      ),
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

import 'dart:async';

import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../core/app_access_lock.dart';
import '../../core/connection_history.dart';
import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../dialogs/device_confirmation.dart';
import 'home_devices_provider.dart';
import 'about_window.dart';
import 'incoming_sessions_button.dart';
import 'settings_page.dart';
import 'status_detail_popover.dart';

const _viewType = 'cn.farlink.app/home-toolbar';

bool _canCheck(CoreSnapshot snapshot) {
  final prefs = snapshot.local.preferences;
  return snapshot.coreLoaded &&
      prefs.updateCheckStatus != null &&
      prefs.updateCheckStatus != 'checking' &&
      prefs.updateDownloadStatus != 'downloading' &&
      prefs.updateDownloadStatus != 'verifying';
}

String _accountLabel(String username) => username.replaceFirstMapped(
  RegExp(r'^((?:\+86 ?)?\d{3})\d{6}(\d{2})$'),
  (m) => '${m[1]}******${m[2]}',
);

// Ignore media stats, timers and other high-frequency snapshot updates.
// Only display data crosses this channel. Passwords stay in StatusDetailPopover.
final _summary = farlinkControllerProvider.select((state) {
  final s = state.snapshot;
  final local = s.local;
  final prefs = local.preferences;
  final account = s.account;
  return (
    signedIn: account.signedIn,
    username: account.signedIn ? _accountLabel(account.username) : '',
    busy: account.busy,
    accountError:
        account.signedIn && (account.error.isNotEmpty || account.tlsError),
    version: local.versionLabel,
    pendingDisplays: account.devices
        .where((d) => d.displayInvitePending)
        .map((d) => d.deviceId)
        .join(','),
    activeDisplays: s.incomingSessions
        .where((s) => s.displayDeviceId.isNotEmpty && !s.dataOnly)
        .map((s) => s.displayDeviceId)
        .join(','),
    count: account.signedIn ? account.devices.length : 0,
    permissionIssue: s.permissions.requiresGuide,
    signalIssue: local.signalConnected
        ? null
        : local.signalTlsError
        ? '信令服务器证书未受信任'
        : local.serverHost.isEmpty && !local.selfHosted
        ? '尚未配置信令服务'
        : '信令服务未连接',
    incoming: s.incomingSessions.where((r) => !r.dataOnly).length,
    update: prefs.updateCheckStatus == 'available'
        ? prefs.updateReleaseTag ?? ''
        : null,
    canCheck: _canCheck(s),
  );
});

// A cached device can still carry fromAccount after switching servers.
// Require a match in the current account, both for display and on selection.
final _accountMobiles = Provider.autoDispose<List<DeviceEntry>>((ref) {
  if (!ref.watch(
    farlinkControllerProvider.select((s) => s.snapshot.account.signedIn),
  )) {
    return const [];
  }
  final devices = ref.watch(allDevicesListProvider);
  final snapshot = ref.read(farlinkControllerProvider).snapshot;
  final ids = snapshot.account.devices.map((d) => d.deviceId).toSet();
  return [
    for (final device in devices)
      if (ids.contains(device.id) &&
          device.id != snapshot.local.deviceId &&
          (device.platform == 'android' || device.platform == 'ios'))
        device,
  ];
});

class MacHomeToolbar extends ConsumerStatefulWidget {
  const MacHomeToolbar({
    super.key,
    required this.onAccount,
    this.onDeviceInfo,
    this.onShowUpdates,
  });

  final VoidCallback onAccount;
  final VoidCallback? onShowUpdates;
  final ValueChanged<DeviceEntry>? onDeviceInfo;

  @override
  ConsumerState<MacHomeToolbar> createState() => _MacHomeToolbarState();
}

class _MacHomeToolbarState extends ConsumerState<MacHomeToolbar> {
  final _status = ShadPopoverController();

  Future<void> _action(MethodCall call) async {
    if (!mounted || ModalRoute.isCurrentOf(context) == false) return;
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    ctrl.recordAppActivity();
    final state = ref.read(farlinkControllerProvider);
    if (state.appLocked) return;
    final snapshot = state.snapshot;
    final account = snapshot.account;
    if (call.method != 'status') _status.hide();
    switch (call.method) {
      case 'activity':
        return;
      case 'about':
        await showFarlinkAbout(context, snapshot.local.versionLabel);
      case 'history':
        if (!await ConnectionHistory.show() && mounted) {
          ctrl.emitToast('连接记录暂时不可用', isError: true);
        }
      case 'account':
        widget.onAccount();
      case 'sync':
        if (account.signedIn && !account.busy) ctrl.accountSync();
      case 'logout':
        if (!account.signedIn || account.busy) return;
        final confirmed = await showDeviceConfirmation(
          context: context,
          title: '退出登录',
          message: '确定要退出当前 Farlink 账号吗？',
          fallback: (dialog) => ShadDialog.alert(
            title: const Text('退出登录'),
            description: const Text('确定要退出当前 Farlink 账号吗？'),
            actions: [
              ShadButton.outline(
                onPressed: () => Navigator.pop(dialog, false),
                child: const Text('取消'),
              ),
              ShadButton(
                onPressed: () => Navigator.pop(dialog, true),
                child: const Text('确认'),
              ),
            ],
          ),
        );
        if (!mounted || !confirmed) return;
        final latest = ref.read(farlinkControllerProvider);
        final current = latest.snapshot.account;
        if (!latest.appLocked &&
            current.signedIn &&
            !current.busy &&
            current.username == account.username &&
            current.serverHost == account.serverHost &&
            current.serverPort == account.serverPort) {
          ctrl.accountLogout();
        }
      case 'devices':
        ctrl.selectSection(HomeSection.allDevices);
      case 'device':
        if (!account.signedIn) return;
        final device = ref
            .read(_accountMobiles)
            .where((d) => d.id == call.arguments)
            .firstOrNull;
        if (device != null) widget.onDeviceInfo?.call(device);
      case 'displayStart':
      case 'displayStop':
        if (!account.signedIn || call.arguments is! String) return;
        final id = call.arguments as String;
        final device = ref
            .read(_accountMobiles)
            .where((d) => d.id == id)
            .firstOrNull;
        if (device == null) return;
        final connection = snapshot.incomingSessions
            .where((s) => !s.dataOnly && s.displayDeviceId == id)
            .firstOrNull;
        if (call.method == 'displayStop') {
          if (connection != null && connection.canDisconnect) {
            ctrl.disconnectIncoming(connection.remoteId, connection.ticket);
          }
        } else if (connection == null && device.online) {
          ctrl.inviteWirelessDisplay(id);
        }
      case 'layoutError':
        ctrl.emitToast('请在系统设置中打开「显示器」', isError: true);
      case 'lock':
        final lock = state.appLock;
        if (!ctrl.supportsAppLock || lock == null) {
          ctrl.openSettings(tab: 1);
        } else if (!lock.enabled) {
          showAppLockSettings(context, ctrl, lock);
        } else {
          final result = ctrl.changeAppLock(AppLockAction.lock);
          if (result != AppLockResult.ok) {
            ctrl.emitToast(result.errorMessage, isError: true);
          }
        }
      case 'network':
        ctrl.openSettings(tab: 3);
      case 'settings':
        ctrl.openSettings();
      case 'release':
      case 'update':
        final checking = call.method == 'update';
        if (checking && !_canCheck(snapshot)) return;
        ctrl.openSettings();
        widget.onShowUpdates?.call();
        if (checking) ctrl.checkForUpdate();
      case 'status':
      case 'permissions':
        _status.show();
      case 'incoming':
        if (snapshot.incomingSessions.any((r) => !r.dataOnly)) {
          showIncomingSessions(context);
        }
      default:
        throw MissingPluginException();
    }
  }

  @override
  void dispose() {
    _status.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final summary = ref.watch(_summary);
    final mobiles = ref.watch(_accountMobiles);
    final pending = summary.pendingDisplays.split(',').toSet();
    final active = summary.activeDisplays.split(',').toSet();
    return ShadPopover(
      controller: _status,
      anchor: const ShadAnchorAuto(offset: Offset(0, 8)),
      popover: (_) => StatusDetailPopover(
        onClose: _status.hide,
        onOpenNetworkSettings: () =>
            ref.read(farlinkControllerProvider.notifier).openSettings(tab: 3),
      ),
      child: SizedBox(
        width: 168,
        height: 36,
        child: _ToolbarView(
          onAction: _action,
          data: {
            'dark': ShadTheme.of(context).brightness == Brightness.dark,
            'enabled': ModalRoute.isCurrentOf(context) != false,
            'signedIn': summary.signedIn,
            'username': summary.username,
            'busy': summary.busy,
            'count': summary.count,
            'version': summary.version,
            'accountError': summary.accountError,
            'permissions': summary.permissionIssue,
            'signalIssue': summary.signalIssue,
            'canCheck': summary.canCheck,
            'update': summary.update,
            'incoming': summary.incoming,
            'mobiles': [
              for (final d in mobiles)
                {
                  'id': d.id,
                  'name': d.displayName.isEmpty ? d.id : d.displayName,
                  'online': d.online || active.contains(d.id),
                  'pending': pending.contains(d.id),
                  'active': active.contains(d.id),
                  'ios': d.platform == 'ios',
                },
            ],
          },
        ),
      ),
    );
  }
}

// Keep the same NSButtons and popover anchors during account/presence changes.
// Each platform view owns its channel, even across preview hot restarts.
class _ToolbarView extends StatefulWidget {
  const _ToolbarView({required this.data, required this.onAction});
  final Map<String, Object?> data;
  final Future<void> Function(MethodCall) onAction;

  @override
  State<_ToolbarView> createState() => _ToolbarViewState();
}

class _ToolbarViewState extends State<_ToolbarView> {
  MethodChannel? _channel;

  void _created(int id) {
    if (!mounted) return;
    final channel = _channel = OptionalMethodChannel('$_viewType/$id');
    channel.setMethodCallHandler((call) => widget.onAction(call));
    // State may have changed while AppKit was creating the view.
    unawaited(channel.invokeMethod<void>('update', widget.data));
  }

  @override
  void didUpdateWidget(_ToolbarView oldWidget) {
    super.didUpdateWidget(oldWidget);
    unawaited(_channel?.invokeMethod<void>('update', widget.data));
  }

  @override
  void dispose() {
    _channel?.setMethodCallHandler(null);
    unawaited(_channel?.invokeMethod<void>('dispose'));
    super.dispose();
  }

  @override
  Widget build(BuildContext context) => AppKitView(
    viewType: _viewType,
    creationParams: widget.data,
    creationParamsCodec: const StandardMessageCodec(),
    onPlatformViewCreated: _created,
  );
}

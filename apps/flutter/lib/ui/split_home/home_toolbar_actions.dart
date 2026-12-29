import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter/services.dart' show MissingPluginException;

import '../../core/app_access_lock.dart';
import '../../core/connection_history.dart';
import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../dialogs/account_actions.dart';
import '../dialogs/server_certificate_dialog.dart';
import 'home_devices_provider.dart';
import 'about_window.dart';
import 'incoming_sessions_button.dart';
import 'settings_page.dart';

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
final homeToolbarSummary = farlinkControllerProvider.select((state) {
  final s = state.snapshot;
  final local = s.local;
  final prefs = local.preferences;
  final account = s.account;
  return (
    signedIn: account.signedIn,
    username: account.signedIn ? _accountLabel(account.username) : '',
    busy: account.busy,
    accountTls: s.accountNeedsTrust,
    accountError:
        account.signedIn &&
        (account.error.isNotEmpty ||
            account.errorCode.isNotEmpty ||
            s.accountNeedsTrust),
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
final homeToolbarMobiles = Provider.autoDispose<List<DeviceEntry>>((ref) {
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

abstract class DesktopHomeToolbar extends ConsumerStatefulWidget {
  const DesktopHomeToolbar({
    super.key,
    required this.onAccount,
    this.onDeviceInfo,
    this.onShowUpdates,
  });

  final VoidCallback onAccount;
  final VoidCallback? onShowUpdates;
  final ValueChanged<DeviceEntry>? onDeviceInfo;
}

abstract class DesktopHomeToolbarState<T extends DesktopHomeToolbar>
    extends ConsumerState<T> {
  void showStatus();
  void hideStatus();

  Future<void> dispatch(String action, [Object? argument]) async {
    if (!mounted || ModalRoute.isCurrentOf(context) == false) return;
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    ctrl.recordAppActivity();
    final state = ref.read(farlinkControllerProvider);
    if (state.appLocked) return;
    final snapshot = state.snapshot;
    final account = snapshot.account;
    if (action == 'activity') return;
    if (action != 'status') hideStatus();
    switch (action) {
      case 'about':
        await showFarlinkAbout(context, snapshot.local.versionLabel);
      case 'history':
        if (!await ConnectionHistory.show(context) && mounted) {
          ctrl.emitToast('连接记录暂时不可用', isError: true);
        }
      case 'account':
        if (!account.signedIn && !account.busy) widget.onAccount();
      case 'sync':
        if (account.signedIn && !account.busy) ctrl.accountSync();
      case 'certificate':
        if (!state.canActOnAccount(snapshot) || !snapshot.accountNeedsTrust) {
          return;
        }
        final endpoint = snapshot.accountServer;
        final trusted = await showServerCertificateDialog(
          context,
          host: endpoint.host,
          port: endpoint.port,
        );
        if (mounted &&
            trusted &&
            ref.read(farlinkControllerProvider).canActOnAccount(snapshot)) {
          ctrl.accountSync();
        }
      case 'logout':
        if (!state.canActOnAccount(snapshot)) return;
        final confirmed = await confirmAccountAction(
          context,
          title: '退出登录',
          message: '确定要退出当前 Farlink 账号吗？',
          confirmLabel: '确认退出',
        );
        if (mounted &&
            confirmed &&
            ref.read(farlinkControllerProvider).canActOnAccount(snapshot)) {
          ctrl.accountLogout();
        }
      case 'devices':
        ctrl.selectSection(HomeSection.allDevices);
      case 'device':
        if (!account.signedIn) return;
        final device = ref
            .read(homeToolbarMobiles)
            .where((d) => d.id == argument)
            .firstOrNull;
        if (device != null) widget.onDeviceInfo?.call(device);
      case 'displayStart':
      case 'displayStop':
        if (!account.signedIn || argument is! String) return;
        final id = argument;
        final device = ref
            .read(homeToolbarMobiles)
            .where((d) => d.id == id)
            .firstOrNull;
        if (device == null) return;
        final connection = snapshot.incomingSessions
            .where((s) => !s.dataOnly && s.displayDeviceId == id)
            .firstOrNull;
        if (action == 'displayStop') {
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
        final checking = action == 'update';
        if (checking && !_canCheck(snapshot)) return;
        ctrl.openSettings();
        widget.onShowUpdates?.call();
        if (checking) ctrl.checkForUpdate();
      case 'status':
      case 'permissions':
        showStatus();
      case 'incoming':
        if (snapshot.incomingSessions.any((r) => !r.dataOnly)) {
          showIncomingSessions(context);
        }
      default:
        throw MissingPluginException('Unknown home toolbar action');
    }
  }
}

import 'dart:async';
import 'dart:io' show InternetAddress;

import 'package:flutter/foundation.dart' show TargetPlatform, defaultTargetPlatform;
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../widgets/form_dialog.dart';
import '../widgets/home_dialog.dart';

import '../../core/farlink_controller.dart';
import '../../core/farlink_models.dart';
import '../../core/native_bridge.dart';
import '../../theme/farlink_theme.dart';
import 'home_devices_provider.dart';
import 'device_control_panel.dart';
import 'host_file_drop_prompt.dart';
import '../dialogs/account_actions.dart';
import '../dialogs/account_trusted_settings_dialogs.dart';
import '../dialogs/connect_dialogs.dart';
import '../dialogs/connect_error_dialog.dart';
import '../dialogs/device_confirmation.dart';
import '../dialogs/device_preferences_dialog.dart';
import '../dialogs/file_transfer_dialog.dart';
import '../dialogs/more_tools_dialog.dart';
import '../dialogs/macos_device_info_dialog.dart';
import '../dialogs/quick_launch_picker_dialog.dart';
import '../dialogs/permission_guide_bar.dart';
import '../widgets/home_icon.dart';
import '../widgets/mobile_page_route.dart';
import 'all_devices_page.dart';
import 'device_home_page.dart';
import 'device_tools.dart';
import '../widgets/macos_surface.dart';
import 'favorites_page.dart';
import 'macos_favorite_picker.dart';
import 'macos_incoming_sessions.dart';
import 'mobile_home_shell.dart';
import 'remote_assist_page.dart';
import 'partner_target.dart';
import 'settings_page.dart';
import 'about_window.dart';
import 'split_home_sidebar.dart';
import 'workspace_header.dart';
import 'windows_home_layout.dart';
import 'windows_incoming_sessions.dart';

/// ① 主窗口 (`SplitHomeWindowController` in 05-界面结构.md):
/// Exact two-column structure matching `01-home.png`..`09-more-tools.png`:
/// Left collapsible tree (`#F6F6F6`) + Right `#FEFEFE` workspace with
/// contextual header + DeviceHome / AllDevices / RemoteAssist / Favorites.
class SplitHomeShell extends ConsumerStatefulWidget {
  const SplitHomeShell({super.key});

  @override
  ConsumerState<SplitHomeShell> createState() => _SplitHomeShellState();
}

class _SplitHomeShellState extends ConsumerState<SplitHomeShell>
    with WidgetsBindingObserver {
  ConnectErrorReport? _shownError;
  bool _showIncoming = false;

  // The useful shortcuts differ when the target is offline. Keep both orders.
  final _toolOrders = <bool, List<DeviceTool>>{};

  Future<void> _loadTools(bool online) async {
    final value = await macInterfacePreference(online ? 'onlineTools' : 'offlineTools');
    if (mounted && value != null && value.isNotEmpty && !_toolOrders.containsKey(online)) {
      setState(() => _toolOrders[online] = DeviceTool.restore(online, value));
    }
  }

  void _saveTools(bool online, List<DeviceTool> order) {
    if (!mounted) return;
    setState(() => _toolOrders[online] = List.unmodifiable(order));
    final names = order.map((tool) => tool.name).join(',');
    if (WindowsHome.enabled) {
      ref.read(farlinkControllerProvider.notifier).saveWindowsToolOrder(online, names);
    } else if (defaultTargetPlatform == TargetPlatform.macOS) {
      unawaited(macInterfacePreference(online ? 'onlineTools' : 'offlineTools', names));
    }
  }

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    if (defaultTargetPlatform == TargetPlatform.macOS) {
      unawaited(_loadTools(true));
      unawaited(_loadTools(false));
    } else if (WindowsHome.enabled) {
      final ctrl = ref.read(farlinkControllerProvider.notifier);
      for (final online in [true, false]) {
        _toolOrders[online] = DeviceTool.restore(online, ctrl.windowsToolOrder(online));
      }
    }
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    super.dispose();
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    if (state == AppLifecycleState.resumed) {
      ref.read(farlinkControllerProvider.notifier).refreshPermissions();
    }
  }

  bool _isTrustedDevice(CoreSnapshot snapshot, DeviceEntry device) {
    if (device.fromAccount || device.autoPaired) return true;
    if (snapshot.account.signedIn &&
        snapshot.account.devices.any((a) => a.deviceId == device.id)) {
      return true;
    }
    return snapshot.trustedDevices.any(
      (t) =>
          t.deviceId.isNotEmpty &&
          (t.deviceId == device.id ||
              (device.lanDeviceId.isNotEmpty &&
                  t.deviceId == device.lanDeviceId)),
    );
  }

  bool _canConnectIdPasswordlessly(CoreSnapshot snapshot, String remoteId) {
    final cleaned = remoteId.replaceAll(' ', '').trim();
    if (cleaned.isEmpty) return false;
    if (snapshot.account.signedIn &&
        snapshot.account.devices.any((a) => a.deviceId == cleaned)) {
      return true;
    }
    if (snapshot.trustedDevices.any((t) => t.deviceId == cleaned)) {
      return true;
    }
    return snapshot.unifiedDevices.any(
      (d) =>
          !d.lan &&
          d.id == cleaned &&
          (d.fromAccount || d.autoPaired || d.hasSavedPassword),
    );
  }

  Future<void> _openDevicePreferences(DeviceEntry device) async {
    await showHomeDialog<bool>(
      context: context,
      builder: (_) => DevicePreferencesDialog(device: device),
    );
  }

  bool _rejectLocalAndroid({String? id, String? lanId, String? host}) {
    final local = ref.read(farlinkControllerProvider).snapshot.local;
    if (local.platform != 'android') return false;
    final sameId = local.deviceId.isNotEmpty &&
        (id == local.deviceId || lanId == local.deviceId);
    final sameHost = host != null &&
        (host == local.lanAddress ||
            host.toLowerCase() == 'localhost' ||
            InternetAddress.tryParse(host)?.isLoopback == true);
    if (!sameId && !sameHost) return false;
    ref
        .read(farlinkControllerProvider.notifier)
        .emitToast('不能连接本机', isError: true);
    return true;
  }

  Future<void> _openPartner(String input, {bool retryLan = false}) async {
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final PartnerTarget target;
    try {
      target = parsePartnerTarget(input);
    } on FormatException catch (error) {
      ctrl.emitToast(error.message, isError: true);
      return;
    }
    final port = target.port;
    final host = target.address;
    if (port == null) {
      if (retryLan) {
        ctrl.emitToast('直连地址无效，请重新输入 IP 地址', isError: true);
        return;
      }
      // Use the same admission decision for a typed account ID as for its
      // device card. Unknown IDs still follow the normal password flow.
      final current = ref.read(farlinkControllerProvider);
      for (final device in current.snapshot.unifiedDevices) {
        if (device.id == host && !device.lan && current.activityFor(device) != null) {
          return _connectDevice(device);
        }
      }
      return _openQuickConnect(host);
    }
    if (_rejectLocalAndroid(host: host)) return;

    // Only reuse the existing LAN authentication flow for an exact, discovered
    // endpoint. An address typed by the user does not establish device trust.
    for (final device in ref.read(farlinkControllerProvider).snapshot.devices) {
      if (!device.lan || device.lanAddress != host || device.lanPort != port) {
        continue;
      }
      if (retryLan && device.platform != 'android') continue;
      final route = ctrl.connectionPreference(device);
      if (route.address == host && route.port == port) {
        return _connectDevice(device);
      }
    }
    final credentials = await _connectionPassword(
      partnerEndpoint(host, port),
      isLan: true,
    );
    if (!mounted || credentials == null) return;
    await ctrl.connectLan(
      address: host,
      port: port,
      password: credentials.password,
      rememberPassword: credentials.remember,
      viewOnly: credentials.viewOnly,
    );
  }

  Future<({String password, bool remember, bool viewOnly})?> _connectionPassword(
    String targetLabel, {
    bool isLan = false,
    bool viewOnly = false,
    bool androidHost = false,
  }) {
    if (ref.read(farlinkControllerProvider).mobileViewer) {
      return _pushMobilePasswordPage(
        targetLabel: targetLabel,
        isLan: isLan,
        initialViewOnly: viewOnly || androidHost,
        androidHost: androidHost,
      );
    }
    return showHomeDialog<({String password, bool remember, bool viewOnly})>(
      context: context,
      barrierColor: formBackdrop,
      builder: (_) => ConnectPasswordDialog(
        targetLabel: targetLabel,
        isLan: isLan,
        initialViewOnly: viewOnly || androidHost,
        androidHost: androidHost,
      ),
    );
  }

  bool _isAndroidId(CoreSnapshot snapshot, String id) =>
      snapshot.devices.any((d) => d.id == id && d.platform == 'android') ||
      snapshot.account.devices.any(
        (d) => d.deviceId == id && d.platform == 'android',
      );

  Future<void> _openQuickConnect(
    String remoteId, {
    bool viewOnly = false,
    bool forcePasswordPrompt = false,
    bool knownAndroid = false,
  }) async {
    final cleaned = remoteId.replaceAll(' ', '').trim();
    final snapshot = ref.read(farlinkControllerProvider).snapshot;
    if (_rejectLocalAndroid(id: cleaned)) return;
    final androidHost = knownAndroid || _isAndroidId(snapshot, cleaned);
    if (!androidHost &&
        !forcePasswordPrompt &&
        _canConnectIdPasswordlessly(snapshot, cleaned)) {
      await ref
          .read(farlinkControllerProvider.notifier)
          .connectById(
            remoteId: cleaned,
            password: '',
            rememberPassword: false,
            viewOnly: viewOnly,
          );
      return;
    }
    final res = await _connectionPassword(
      cleaned,
      viewOnly: viewOnly,
      androidHost: androidHost,
    );
    if (res == null || !mounted) return;
    await ref
        .read(farlinkControllerProvider.notifier)
        .connectById(
          remoteId: cleaned,
          password: res.password,
          rememberPassword: res.remember,
          viewOnly: res.viewOnly,
        );
  }


  Future<void> _connectTool(DeviceEntry device, SessionToolIntent tool) async {
    final state = ref.read(farlinkControllerProvider);
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    if (tool == SessionToolIntent.files && ctrl.supportsAndroidFiles) {
      final session = ctrl.sessionForDevice(device);
      if (session != null && (session.watchOnly || session.viewOnlyLocked)) {
        ctrl.emitToast('仅观看连接不能传输文件', isError: true);
        return;
      }
      final credentials = await _toolCredentials(device);
      if (credentials == null || !mounted) return;
      await showAndroidFileTransfer(context, ctrl, device: device,
          password: credentials.password, remember: credentials.remember);
      return;
    }
    if (state.mobileViewer) {
      ctrl.emitToast('此工具仅支持桌面端', isError: true);
      return;
    }
    if (tool == SessionToolIntent.files && ctrl.standaloneFileTransferSupported) {
      await _openStandaloneFileTransfer(device);
      return;
    }
    final pending = ref.read(sessionToolIntentProvider.notifier);
    pending.state = tool;
    final provider = ProviderScope.containerOf(context, listen: false);
    try {
      await _connectDevice(device);
    } finally {
      if (provider.read(farlinkControllerProvider).activeSessionId == null) {
        pending.state = null;
      }
    }
  }

  Future<bool> _confirmDesktopPowerAction(
    DeviceEntry device, {
    required bool reboot,
  }) {
    final name = device.displayName.isNotEmpty ? device.displayName : device.id;
    final verb = reboot ? '重启' : '关闭';
    return confirmRemotePower(
      context: context,
      action: reboot ? '重启' : '关机',
      deviceName: name,
      fallback: (ctx) => ShadDialog(
        closeIcon: const HomeDialogClose(),
        title: Text('确认$verb设备？'),
        description: Text('将向「$name」发送远程$verb指令，未保存的工作可能会丢失。'),
        actions: [
          ShadButton.outline(
            size: ShadButtonSize.sm,
            onPressed: () => Navigator.of(ctx).pop(false),
            child: const Text('取消'),
          ),
          ShadButton.destructive(
            size: ShadButtonSize.sm,
            onPressed: () => Navigator.of(ctx).pop(true),
            child: Text('确认$verb'),
          ),
        ],
      ),
    );
  }

  // What a connection with no control window needs to sign in: nothing for a
  // device that is connected, trusted or remembered, else the typed password.
  // Null when the user cancels.
  Future<({String password, bool remember})?> _toolCredentials(
    DeviceEntry device,
  ) async {
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final appState = ref.read(farlinkControllerProvider);
    if (ctrl.sessionForDevice(device)?.isConnected == true ||
        appState.activeSessionId == device.id ||
        _isTrustedDevice(appState.snapshot, device) ||
        device.hasSavedPassword) {
      return (password: '', remember: device.hasSavedPassword);
    }
    if (appState.mobileViewer) {
      final result = await _pushMobilePasswordPage(
        targetLabel: device.displayName.isEmpty ? device.id : device.displayName,
        initialViewOnly: false,
      );
      if (result == null || !mounted) return null;
      if (result.viewOnly) {
        ctrl.emitToast('此操作需要控制权限', isError: true);
        return null;
      }
      return (password: result.password, remember: result.remember);
    }
    final res = await showHomeDialog<
      ({String password, bool remember, bool viewOnly})
    >(
      context: context,
      barrierColor: formBackdrop,
      builder: (_) => ConnectPasswordDialog(
        targetLabel: device.displayName.isNotEmpty
            ? device.displayName
            : device.id,
        initialViewOnly: false,
      ),
    );
    return res == null ? null : (password: res.password, remember: res.remember);
  }

  Future<void> _openStandaloneFileTransfer(DeviceEntry device) async {
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final credentials = await _toolCredentials(device);
    if (credentials == null || !mounted) return;
    await ctrl.openFileTransferForDevice(
      device: device,
      password: credentials.password,
      rememberPassword: credentials.remember,
    );
  }

  // A native sheet blocks only its own window. Another window or an updated
  // device list can invalidate the original target while the sheet is open.
  bool _canStillPower(DeviceEntry device) {
    if (defaultTargetPlatform != TargetPlatform.macOS &&
        defaultTargetPlatform != TargetPlatform.windows) {
      return true;
    }
    final state = ref.read(farlinkControllerProvider);
    final current = ref.read(homeSelectedDeviceProvider);
    if (state.section != HomeSection.deviceDetail ||
        current == null ||
        current.id != device.id ||
        current.lan != device.lan ||
        (device.lan && (current.endpoint != device.endpoint ||
            current.lanDeviceId != device.lanDeviceId))) {
      return false;
    }
    final session = state.windowForDevice(current);
    final online = current.online || current.connected ||
        (current.lan && !current.presenceKnown) || session?.isConnected == true;
    return online && DeviceTool.canPower(session);
  }

  // Shutting a device down needs no remote desktop on screen.
  Future<void> _powerAction(DeviceEntry device, {required bool reboot}) async {
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    if (!await _confirmDesktopPowerAction(device, reboot: reboot) ||
        !mounted || !_canStillPower(device)) {
      return;
    }
    if (ref.read(farlinkControllerProvider).mobileViewer) {
      final active = ctrl.sessionForDevice(device);
      if (active != null && active.isConnected &&
          active.remoteId == ref.read(farlinkControllerProvider).activeSessionId) {
        await ctrl.sendPowerAction(
          remoteId: active.remoteId,
          op: reboot ? 'reboot_remote_bound' : 'shutdown_remote_bound',
        );
      } else {
        ctrl.emitToast('请先进入该设备桌面后再执行远程电源操作', isError: true);
      }
      return;
    }
    final credentials = await _toolCredentials(device);
    if (credentials == null || !mounted || !_canStillPower(device)) return;
    await ctrl.sendDevicePowerAction(
      device,
      reboot: reboot,
      password: credentials.password,
      rememberPassword: credentials.remember,
    );
  }

  Future<void> _launchQuickItem(DeviceEntry device, QuickLaunchItem item) async {
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    if (item.command.trim().isEmpty) {
      await _connectDevice(device, viewOnly: false);
      return;
    }
    final appState = ref.read(farlinkControllerProvider);
    final active = appState.activeSession;
    if (active != null &&
        active.isConnected &&
        ctrl.sessionForDevice(device)?.remoteId == active.remoteId) {
      if (appState.mobileViewer) {
        unawaited(
          ctrl.launchRemoteAppWhenReady(
            active.remoteId,
            item.command,
            title: item.title,
          ),
        );
      } else {
        ctrl.launchRemoteApp(active.remoteId, item.command, title: item.title);
        unawaited(FarlinkNativeBridge.focusSessionWindow());
      }
      return;
    }
    // Launch application in parallel with opening the remote desktop session
    // on both desktop and Android. On mobile, switching to ControlDeviceView
    // unmounts SplitHomeShell while _connectDevice awaits the native texture,
    // so check ctrl.mounted rather than widget mounted (08-06).
    final container = ProviderScope.containerOf(context, listen: false);
    final previous = appState.activeSessionId;
    await _connectDevice(device, viewOnly: false);
    if (!ctrl.mounted) return;
    final remoteId = container.read(farlinkControllerProvider).activeSessionId;
    if (remoteId == null ||
        (remoteId == previous && ctrl.sessionForDevice(device)?.remoteId != remoteId)) {
      return;
    }
    unawaited(
      ctrl.launchRemoteAppWhenReady(remoteId, item.command, title: item.title),
    );

  }

  Future<void> _connectDevice(
    DeviceEntry device, {
    bool viewOnly = false,
  }) async {
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final appState = ref.read(farlinkControllerProvider);
    if (_rejectLocalAndroid(id: device.id, lanId: device.lanDeviceId)) return;
    final existing = appState.windowForDevice(device);
    if (existing != null && existing.isConnected) {
      if (viewOnly && !existing.watchOnly && !existing.viewOnlyLocked) ctrl.setWatchOnly(true);
      await ctrl.showSessionWindow(device);
      return;
    }
    if (appState.sessionViewId != null &&
        (existing?.status == 'connecting' ||
            (existing == null && appState.activeSessionId == device.id))) {
      unawaited(FarlinkNativeBridge.focusSessionWindow());
      return;
    }
    final exclusive = appState.snapshot.account.controlPolicy?.allowMultiControl == false;
    final activity = viewOnly || !exclusive ? null : appState.activityFor(device);
    if (activity != null && activity.controlHandles.isNotEmpty) {
      if (!activity.canTakeOver) {
        ctrl.emitToast('已有设备正在控制，请先断开原连接，或使用观看模式', isError: true);
        return;
      }
      if (!await confirmDeviceTakeover(context) || !mounted) return;
      await ctrl.connectForTakeover(
        device, activity, () => _beginDeviceConnection(device, viewOnly: false),
      );
      return;
    }
    await _beginDeviceConnection(device, viewOnly: viewOnly);
  }

  Future<void> _beginDeviceConnection(DeviceEntry device, {required bool viewOnly}) async {
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final snapshot = ref.read(farlinkControllerProvider).snapshot;
    // Android hosts issue per-session passwords, even for account devices.
    final androidHost = device.platform == 'android';
    final reuseCredentials =
        !androidHost &&
        (_isTrustedDevice(snapshot, device) || device.hasSavedPassword);

    final preference = ctrl.connectionPreference(device);
    final preferDirect = preference.mode == 'direct';
    final lanAddr = preference.address;
    final lanPort = preference.port;

    if ((device.lan || preferDirect) && lanAddr.isNotEmpty) {
      if (_rejectLocalAndroid(host: lanAddr)) return;
      if (reuseCredentials) {
        await ctrl.connectLan(
          address: lanAddr,
          port: lanPort,
          password: '',
          rememberPassword: device.hasSavedPassword,
          savedDeviceId: device.lanDeviceId,
          viewOnly: viewOnly,
        );
        return;
      }
      final label = device.displayName.isNotEmpty
          ? device.displayName
          : (device.endpoint.isNotEmpty ? device.endpoint : lanAddr);
      final res = await _connectionPassword(
        label,
        isLan: true,
        viewOnly: viewOnly,
        androidHost: androidHost,
      );
      if (res == null || !mounted) return;
      await ctrl.connectLan(
        address: lanAddr,
        port: lanPort,
        password: res.password,
        rememberPassword: res.remember,
        savedDeviceId: device.lanDeviceId,
        viewOnly: res.viewOnly,
      );
      return;
    }

    if (reuseCredentials && !device.lan) {
      await ctrl.connectById(
        remoteId: device.id,
        password: '',
        rememberPassword: device.hasSavedPassword,
        viewOnly: viewOnly,
      );
      return;
    }
    await _openQuickConnect(
      device.id,
      viewOnly: viewOnly,
      knownAndroid: androidHost,
    );
  }

  Future<({String password, bool remember, bool viewOnly})?>
  _pushMobilePasswordPage({
    required String targetLabel,
    bool isLan = false,
    required bool initialViewOnly,
    bool androidHost = false,
  }) async {
    final pwdCtrl = TextEditingController();
    var remember = !androidHost;
    var viewOnly = initialViewOnly;
    final res =
        await pushMobileSecondaryPage<
          ({String password, bool remember, bool viewOnly})
        >(
          context,
          title: '连接设备',
          bodyBuilder: (pageCtx) => StatefulBuilder(
            builder: (ctx, setPageState) {
              final tokens = FarlinkTokens.of(ctx);
              return Column(
                crossAxisAlignment: CrossAxisAlignment.stretch,
                children: [
                  Text(
                    '目标设备：$targetLabel',
                    style: TextStyle(
                      fontSize: 13.5,
                      fontWeight: FontWeight.w600,
                      color: tokens.textPrimary,
                    ),
                  ),
                  const SizedBox(height: 14),
                  if (androidHost) ...[
                    const Text(ConnectPasswordDialog.androidHostHint),
                    const SizedBox(height: 14),
                  ],
                  PasswordInput(
                    controller: pwdCtrl,
                    autofocus: true,
                    placeholder: Text(isLan ? '输入局域网直连密码' : '输入访问密码'),
                  ),
                  const SizedBox(height: 14),
                  ShadCheckbox(
                    value: remember,
                    onChanged: (v) => setPageState(() => remember = v),
                    label: Text(isLan ? '记住直连密码' : '记住访问密码'),
                  ),
                  const SizedBox(height: 8),
                  ShadCheckbox(
                    value: viewOnly,
                    onChanged: (v) => setPageState(() => viewOnly = v),
                    label: const Text('仅观看模式（不发送控制输入）'),
                  ),
                ],
              );
            },
          ),
          footerBuilder: (pageCtx) => Row(
            children: [
              Expanded(
                child: ShadButton.outline(
                  onPressed: () => Navigator.of(pageCtx).pop(),
                  child: const Text('取消'),
                ),
              ),
              const SizedBox(width: 10),
              Expanded(
                child: ValueListenableBuilder(
                  valueListenable: pwdCtrl,
                  builder: (_, value, _) => ShadButton(
                    onPressed: androidHost && value.text.trim().isEmpty
                        ? null
                        : () => Navigator.of(pageCtx).pop((
                            password: pwdCtrl.text,
                            remember: remember,
                            viewOnly: viewOnly,
                          )),
                    child: const Text('立即连接'),
                  ),
                ),
              ),
            ],
          ),
        );
    pwdCtrl.dispose();
    return res;
  }

  // Keep the workspace recognizable behind lightweight device dialogs.
  Color get _deviceDialogBarrier {
    if (WindowsHome.enabled) {
      return ShadTheme.of(context).brightness == Brightness.dark
          ? const Color(0x80000000)
          : const Color(0x52000000);
    }
    if (defaultTargetPlatform != TargetPlatform.macOS) {
      return const Color(0xCC000000);
    }
    return ShadTheme.of(context).brightness == Brightness.dark
        ? const Color(0x66000000)
        : const Color(0x33000000);
  }

  Future<void> _renameDevice(DeviceEntry device) async {
    final isMobile = ref.read(farlinkControllerProvider).mobileViewer;
    String? next;
    if (isMobile) {
      final nameCtrl = TextEditingController(text: device.displayName);
      next = await pushMobileSecondaryPage<String>(
        context,
        title: '修改设备名称',
        bodyBuilder: (pageCtx) => Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            ShadInput(
              controller: nameCtrl,
              autofocus: true,
              placeholder: const Text('输入新的设备名称（将按账号同步）'),
            ),
          ],
        ),
        footerBuilder: (pageCtx) => Row(
          children: [
            Expanded(
              child: ShadButton.outline(
                onPressed: () => Navigator.of(pageCtx).pop(),
                child: const Text('取消'),
              ),
            ),
            const SizedBox(width: 10),
            Expanded(
              child: ShadButton(
                onPressed: () => Navigator.of(pageCtx).pop(nameCtrl.text.trim()),
                child: const Text('保存并同步'),
              ),
            ),
          ],
        ),
      );
      nameCtrl.dispose();
    } else {
      next = await showHomeDialog<String>(
        context: context,
        barrierColor: _deviceDialogBarrier,
        builder: (_) => RenameDeviceDialog(initialName: device.displayName),
      );
    }
    if (next == null || !mounted) return;
    ref.read(farlinkControllerProvider.notifier).renameDevice(device.id, next);
  }

  Future<void> _confirmDeleteDevice(DeviceEntry device) async {
    final name = device.displayName.isNotEmpty ? device.displayName : device.id;
    final message = '确定删除「$name」的本机记录吗？此操作不会解除账号绑定。';
    final confirmed = await showDeviceConfirmation(
      context: context,
      title: '删除设备',
      confirmLabel: '删除',
      message: message,
      fallback: (ctx) => ShadDialog.alert(
        title: const Text('删除设备'),
        description: Text(message),
        actions: [
          ShadButton.outline(
            size: ShadButtonSize.sm,
            onPressed: () => Navigator.of(ctx).pop(false),
            child: const Text('取消'),
          ),
          ShadButton.destructive(
            size: ShadButtonSize.sm,
            onPressed: () => Navigator.of(ctx).pop(true),
            child: const Text('删除'),
          ),
        ],
      ),
    );
    if (confirmed && mounted) {
      ref.read(farlinkControllerProvider.notifier).deleteDevice(device.id);
    }
  }

  Future<void> _confirmRevokeDevice(
    CoreSnapshot original,
    AccountDeviceEntry device,
  ) async {
    bool stillBound() {
      final state = ref.read(farlinkControllerProvider);
      final current = state.snapshot.remoteAccountDevice(device.deviceId);
      if (state.canActOnAccount(original) &&
          current?.publicKey == device.publicKey) {
        return true;
      }
      ref
          .read(farlinkControllerProvider.notifier)
          .emitToast('账号或设备状态已变化，请重新打开设备详情', isError: true);
      return false;
    }

    if (!stillBound()) return;
    final name = device.name.isEmpty
        ? device.deviceId
        : '${device.name}（ID ${device.deviceId}）';
    final confirmed = await confirmAccountAction(
      context,
      title: '移出账号',
      message:
          '确定将「$name」从账号「${original.account.username}」中移出吗？'
          '移出后，该设备将不再与此账号同步。',
      confirmLabel: '确认移出',
    );
    if (!mounted || !confirmed || !stillBound()) return;
    ref
        .read(farlinkControllerProvider.notifier)
        .accountRevokeDevice(device.deviceId);
  }

  void _copyDeviceAddress(DeviceEntry device) {
    final target = device.lan ? device.endpoint : device.id;
    Clipboard.setData(ClipboardData(text: target));
    ref.read(farlinkControllerProvider.notifier).emitToast('已复制 $target');
  }

  void _openMoreTools(DeviceEntry device) {
    final state = ref.read(farlinkControllerProvider);
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final canWake = ctrl.canWakeDevice(device);
    if (state.mobileViewer) {
      unawaited(
        pushMobileSecondaryPage<void>(
          context,
          title: '更多工具',
          bodyBuilder: (pageCtx) {
            final tokens = FarlinkTokens.of(pageCtx);
            final isDark = ShadTheme.of(pageCtx).brightness == Brightness.dark;
            final cardBg = isDark ? tokens.cardBg : const Color(0xFFFFFFFF);
            Widget item({
              required IconData icon,
              required String label,
              required VoidCallback onTap,
              bool enabled = true,
            }) {
              return Padding(
                padding: const EdgeInsets.only(bottom: 10),
                child: GestureDetector(
                  onTap: enabled
                      ? () {
                          Navigator.of(pageCtx).pop();
                          onTap();
                        }
                      : null,
                  child: Opacity(
                    opacity: enabled ? 1.0 : 0.45,
                    child: Container(
                      padding: const EdgeInsets.symmetric(
                        horizontal: 14,
                        vertical: 14,
                      ),
                      decoration: BoxDecoration(
                        color: cardBg,
                        borderRadius: farlinkPanelRadius,
                        border: Border.all(color: tokens.border),
                      ),
                      child: Row(
                        children: [
                          Icon(icon, size: 18, color: tokens.brandBlue),
                          const SizedBox(width: 12),
                          Expanded(
                            child: Text(
                              label,
                              style: TextStyle(
                                fontSize: 14,
                                fontWeight: FontWeight.w500,
                                color: tokens.textPrimary,
                              ),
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
                ),
              );
            }

            return Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                item(
                  icon: LucideIcons.monitorPlay,
                  label: '观看模式',
                  onTap: () => _connectDevice(device, viewOnly: true),
                ),
                item(
                  icon: LucideIcons.power,
                  label: canWake ? '远程开机（路由端 / 局域网）' : '远程开机（无在线路由端或 MAC）',
                  enabled: canWake,
                  onTap: () => ctrl.wakeDevice(
                    device.wakeMac,
                    deviceId: device.id,
                  ),
                ),
                item(
                  icon: LucideIcons.copy,
                  label: '复制设备地址',
                  onTap: () {
                    final target = device.lan ? device.endpoint : device.id;
                    Clipboard.setData(ClipboardData(text: target));
                    ctrl.emitToast('已复制 $target');
                  },
                ),
              ],
            );
          },
        ),
      );
      return;
    }
    final session = state.windowForDevice(device);
    final online = session?.isConnected == true || device.online ||
        device.connected || (device.lan && !device.presenceKnown);
    showHomeDialog<void>(
      context: context,
      barrierColor: _deviceDialogBarrier,
      builder: (_) => MoreToolsDialog(
        online: online,
        order: _toolOrders[online],
        onSaveOrder: (order) => _saveTools(online, order),
        powerSupported: DeviceTool.canPower(session),
        onShutdown: () => unawaited(_powerAction(device, reboot: false)),
        onReboot: () => unawaited(_powerAction(device, reboot: true)),
        device: device,
        canWakeOverride: canWake,
        onFileTransfer: () => _connectTool(device, SessionToolIntent.files),
        onPortForward: () => _connectTool(device, SessionToolIntent.ports),
        onWatchMode: () => _connectDevice(device, viewOnly: true),
        onWake: () => ctrl.wakeDevice(device.wakeMac, deviceId: device.id),
        onCopyEndpoint: () => _copyDeviceAddress(device),
      ),
    );
  }

  Future<void> _openAddQuickLaunch(DeviceEntry device) async {
    final appState = ref.read(farlinkControllerProvider);
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final isMobile = appState.mobileViewer;
    final existingCommands = (appState.quickLaunchByDevice[device.id] ?? const [])
        .map((e) => e.command.toLowerCase())
        .where((c) => c.isNotEmpty)
        .toSet();
    final credentials = await _toolCredentials(device);
    if (credentials == null || !mounted) return;
    Stream<List<RemoteInstalledApp>> load() => ctrl
        .remoteInstalledApps(
          device,
          password: credentials.password,
          rememberPassword: credentials.remember,
        )
        .map((apps) {
          ctrl.refreshQuickLaunchIcons(device.id, apps);
          return apps;
        });
    final List<({String title, String command, String iconBase64})>? chosen;
    if (isMobile) {
      chosen = await pushMobileSecondaryPage<
        List<({String title, String command, String iconBase64})>
      >(
        context,
        title: '添加快速启动项',
        bodyBuilder: (_) => SizedBox(
          height: MediaQuery.sizeOf(context).height - 140,
          child: QuickLaunchPickerDialog(
            device: device,
            existingCommands: existingCommands,
            loadApps: load,
            embedded: true,
          ),
        ),
      );
    } else {
      chosen = await showHomeDialog<
        List<({String title, String command, String iconBase64})>
      >(
        context: context,
        barrierColor: _deviceDialogBarrier,
        builder: (_) => QuickLaunchPickerDialog(
          device: device,
          existingCommands: existingCommands,
          loadApps: load,
        ),
      );
    }
    if (chosen != null && chosen.isNotEmpty && mounted) {
      ctrl.addQuickLaunchItems(device.id, chosen);
    }
  }

  void _showDeviceInfoDialog(DeviceEntry device, bool isLocal) {
    final tokens = FarlinkTokens.of(context);
    final isDark = ShadTheme.of(context).brightness == Brightness.dark;
    final appState = ref.read(farlinkControllerProvider);
    final local = appState.snapshot.local;
    final name = device.displayName.isNotEmpty ? device.displayName : device.id;
    final member = isLocal
        ? null
        : appState.snapshot.remoteAccountDevice(device.id);
    final VoidCallback? onDelete = isLocal
        ? null
        : () => _confirmDeleteDevice(device);
    final VoidCallback? onRevoke = member == null
        ? null
        : () => _confirmRevokeDevice(appState.snapshot, member);

    List<Widget> deviceActions(BuildContext dialog) {
      Widget action(String label, VoidCallback next) {
        final button = ShadButton.outline(
          size: ShadButtonSize.sm,
          onPressed: () {
            Navigator.of(dialog).pop();
            next();
          },
          child: Text(label, style: TextStyle(color: tokens.danger)),
        );
        return appState.mobileViewer ? Expanded(child: button) : button;
      }

      return [
        if (onDelete != null) action('删除设备', onDelete),
        if (onRevoke != null) action('移出账号', onRevoke),
      ];
    }

    final rawInfo = isLocal
        ? (local.deviceInfoJson.isNotEmpty
            ? local.deviceInfoJson
            : device.deviceInfoJson)
        : device.deviceInfoJson;
    final info = decodeDeviceInfo(rawInfo);
    String strField(String key) {
      final v = info[key];
      return v is String ? v.trim() : '';
    }
    final osVersion = strField('os_version');
    final deviceModel = strField('device_model');
    final cpu = strField('cpu');
    final gpu = strField('gpu');
    final memGb = (info['memory_gb'] as num?)?.toInt();
    final appVersion = isLocal && local.version.isNotEmpty
        ? local.version
        : strField('app_version');
    final lanIp = strField('lan_ip').isNotEmpty
        ? strField('lan_ip')
        : (isLocal
            ? local.lanAddress
            : (device.lanAddress.isNotEmpty
                ? device.lanAddress
                : device.preferredLanAddress));
    final platformLabel = switch (device.platform.toLowerCase()) {
      'windows' => 'Windows',
      'macos' => 'macOS',
      'linux' => 'Linux',
      'android' => 'Android',
      'ios' => 'iOS',
      final other => other,
    };
    final systemLine = osVersion.isNotEmpty ? osVersion : platformLabel;
    final hardwareParts = <String>[
      if (deviceModel.isNotEmpty) deviceModel,
      if (cpu.isNotEmpty) cpu,
      if (memGb != null && memGb > 0) '${memGb}GB 内存',
    ];
    List<Widget> detailLines() => [
          _InfoLine('设备系统', systemLine, tokens),
          if (hardwareParts.isNotEmpty)
            _InfoLine('设备配置', hardwareParts.join(' · '), tokens),
          if (gpu.isNotEmpty) _InfoLine('显卡', gpu, tokens),
          if (lanIp.isNotEmpty) _InfoLine('局域网 IP', lanIp, tokens),
          if (device.endpoint.isNotEmpty && device.endpoint != lanIp)
            _InfoLine('直连端点', device.endpoint, tokens),
          if (appVersion.isNotEmpty) _InfoLine('客户端版本', appVersion, tokens),
          _InfoLine('设备 ID', device.id, tokens),
          if (device.wakeMac.isNotEmpty)
            _InfoLine('唤醒 MAC', device.wakeMac, tokens),
          _InfoLine(
            '连接类型',
            isLocal ? '本机' : (device.lan ? '局域网' : '远端'),
            tokens,
          ),
        ];

    if (appState.mobileViewer) {
      unawaited(
        pushMobileSecondaryPage<void>(
          context,
          title: '设备详情',
          bodyBuilder: (pageCtx) => Container(
            padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 8),
            decoration: BoxDecoration(
              color: isDark ? tokens.cardBg : const Color(0xFFFFFFFF),
              borderRadius: farlinkPanelRadius,
              border: Border.all(color: tokens.border),
            ),
            child: Column(
              mainAxisSize: MainAxisSize.min,
              children: [
                Padding(
                  padding: const EdgeInsets.symmetric(vertical: 8),
                  child: Row(
                    children: [
                      SizedBox(
                        width: 78,
                        child: Text(
                          '设备名称',
                          style: TextStyle(
                            fontSize: 12.5,
                            color: tokens.textMuted,
                          ),
                        ),
                      ),
                      Expanded(
                        child: Text(
                          name,
                          overflow: TextOverflow.ellipsis,
                          style: TextStyle(
                            fontSize: 13.5,
                            fontWeight: FontWeight.w600,
                            color: tokens.textPrimary,
                          ),
                        ),
                      ),
                      if (!isLocal)
                        ShadButton.outline(
                          size: ShadButtonSize.sm,
                          height: 28,
                          padding: const EdgeInsets.symmetric(horizontal: 10),
                          onPressed: () {
                            Navigator.of(pageCtx).pop();
                            _renameDevice(device);
                          },
                          child: const Text(
                            '修改名称',
                            style: TextStyle(fontSize: 12),
                          ),
                        ),
                    ],
                  ),
                ),
                Container(height: 1, color: tokens.separator),
                ...detailLines(),
              ],
            ),
          ),
          footerBuilder: isLocal
              ? null
              : (pageCtx) => Row(spacing: 10, children: deviceActions(pageCtx)),
        ),
      );
      return;
    }
    if (MacDeviceInfoDialog.enabled) {
      showHomeDialog<void>(
        context: context,
        barrierColor: Color(isDark ? 0x66000000 : 0x33000000),
        builder: (ctx) => MacDeviceInfoDialog(
          name: name,
          hardware: [
            if (deviceModel.isNotEmpty) ('型号', deviceModel),
            if (cpu.isNotEmpty) ('处理器', cpu),
            if (device.wakeMac.isNotEmpty) ('唤醒 MAC', device.wakeMac),
            if (memGb != null && memGb > 0) ('总内存', '$memGb GB'),
            if (systemLine.isNotEmpty) ('系统版本', systemLine),
            if (gpu.isNotEmpty) ('显卡', gpu),
          ],
          connection: [
            if (appVersion.isNotEmpty) ('客户端版本', appVersion),
            ('设备 ID', device.id),
            if (lanIp.isNotEmpty) ('局域网 IP', lanIp),
            if (device.endpoint.isNotEmpty && device.endpoint != lanIp)
              ('直连端点', device.endpoint),
            ('连接类型', isLocal ? '本机' : (device.lan ? '局域网' : '远端')),
          ],
          onRename: isLocal ? null : () => _renameDevice(device),
          onDelete: onDelete,
          onRevoke: onRevoke,
        ),
      );
      return;
    }
    showHomeDialog<void>(
      context: context,
      builder: (ctx) => ShadDialog(
        closeIcon: const HomeDialogClose(),
        title: const Text('设备详情'),
        actions: [
          ...deviceActions(ctx),
          ShadButton(
            size: ShadButtonSize.sm,
            onPressed: () => Navigator.of(ctx).pop(),
            child: const Text('完成'),
          ),
        ],
        child: Container(
          margin: const EdgeInsets.symmetric(vertical: 10),
          padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 6),
          decoration: BoxDecoration(
            color: isDark ? tokens.cardBg : const Color(0xFFF7F8FA),
            borderRadius: farlinkPanelRadius,
            border: Border.all(color: tokens.border),
          ),
          child: Column(
            mainAxisSize: MainAxisSize.min,
            children: [
              Padding(
                padding: const EdgeInsets.symmetric(vertical: 6),
                child: Row(
                  children: [
                    SizedBox(
                      width: 78,
                      child: Text(
                        '设备名称',
                        style: TextStyle(fontSize: 12, color: tokens.textMuted),
                      ),
                    ),
                    Expanded(
                      child: Text(
                        name,
                        overflow: TextOverflow.ellipsis,
                        style: TextStyle(
                          fontSize: 12.5,
                          fontWeight: FontWeight.w600,
                          color: tokens.textPrimary,
                        ),
                      ),
                    ),
                    if (!isLocal)
                      ShadButton.outline(
                        size: ShadButtonSize.sm,
                        height: 24,
                        padding: const EdgeInsets.symmetric(horizontal: 8),
                        onPressed: () {
                          Navigator.of(ctx).pop();
                          _renameDevice(device);
                        },
                        child: const Text('修改备注', style: TextStyle(fontSize: 11)),
                      ),
                  ],
                ),
              ),
              Container(height: 1, color: tokens.separator),
              ...detailLines(),
            ],
          ),
        ),
      ),
    );
  }

  void _openAddFavoriteDialog() {
    final state = ref.read(farlinkControllerProvider);
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final candidates = ref.read(homeDeviceListProvider);
    if (state.mobileViewer) {
      unawaited(
        pushMobileSecondaryPage<void>(
          context,
          title: '添加收藏设备',
          bodyBuilder: (pageCtx) {
            final tokens = FarlinkTokens.of(pageCtx);
            final isDark = ShadTheme.of(pageCtx).brightness == Brightness.dark;
            if (candidates.isEmpty) {
              return const Padding(
                padding: EdgeInsets.symmetric(vertical: 24),
                child: Center(child: Text('暂无可收藏设备')),
              );
            }
            return Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                for (final d in candidates)
                  Padding(
                    padding: const EdgeInsets.only(bottom: 10),
                    child: Container(
                      padding: const EdgeInsets.symmetric(
                        horizontal: 14,
                        vertical: 10,
                      ),
                      decoration: BoxDecoration(
                        color: isDark ? tokens.cardBg : const Color(0xFFFFFFFF),
                        borderRadius: farlinkPanelRadius,
                        border: Border.all(color: tokens.border),
                      ),
                      child: Row(
                        children: [
                          Expanded(
                            child: Text(
                              d.displayName.isNotEmpty ? d.displayName : d.id,
                              style: TextStyle(
                                fontSize: 13.5,
                                color: tokens.textPrimary,
                              ),
                            ),
                          ),
                          ShadButton.outline(
                            size: ShadButtonSize.sm,
                            onPressed: () {
                              ctrl.toggleFavorite(d.id);
                              Navigator.of(pageCtx).pop();
                            },
                            child: Text(
                              state.favoriteDeviceIds.contains(d.id)
                                  ? '取消收藏'
                                  : '收藏',
                            ),
                          ),
                        ],
                      ),
                    ),
                  ),
              ],
            );
          },
        ),
      );
      return;
    }
    if (MacFavoritePicker.enabled) {
      showHomeDialog<void>(
        context: context,
        barrierColor: ShadTheme.of(context).brightness == Brightness.dark
            ? const Color(0x66000000)
            : const Color(0x33000000),
        builder: (ctx) => MacFavoritePicker(
          candidates: candidates,
          favorites: state.favoriteDeviceIds,
          onToggle: (id) {
            ctrl.toggleFavorite(id);
            Navigator.of(ctx).pop();
          },
        ),
      );
      return;
    }
    showHomeDialog<void>(
      context: context,
      builder: (ctx) => ShadDialog(
        closeIcon: const HomeDialogClose(),
        title: const Text('添加收藏设备'),
        actions: [
          ShadButton(
            size: ShadButtonSize.sm,
            onPressed: () => Navigator.of(ctx).pop(),
            child: const Text('完成'),
          ),
        ],
        child: SizedBox(
          width: 360,
          child: candidates.isEmpty
              ? const Padding(
                  padding: EdgeInsets.symmetric(vertical: 18),
                  child: Center(child: Text('暂无可收藏设备')),
                )
              : Column(
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    for (final d in candidates)
                      Padding(
                        padding: const EdgeInsets.symmetric(vertical: 4),
                        child: Row(
                          children: [
                            Expanded(
                              child: Text(
                                d.displayName.isNotEmpty ? d.displayName : d.id,
                                style: const TextStyle(fontSize: 13),
                              ),
                            ),
                            ShadButton.outline(
                              size: ShadButtonSize.sm,
                              onPressed: () {
                                ctrl.toggleFavorite(d.id);
                                Navigator.of(ctx).pop();
                              },
                              child: Text(
                                state.favoriteDeviceIds.contains(d.id)
                                    ? '取消收藏'
                                    : '收藏',
                              ),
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

  void _openAccountLogin() {
    final state = ref.read(farlinkControllerProvider);
    if (state.appLocked ||
        state.snapshot.account.signedIn ||
        state.snapshot.account.busy) {
      return;
    }
    if (state.mobileViewer) {
      final navigator = Navigator.of(context);
      navigator.push(
        MobileSecondaryPageRoute<void>(
          builder: (_) => AccountLoginDialog(
            onConfigureServer: () => navigator.push(
              MobileSecondaryPageRoute<void>(
                builder: (_) => const MobileSecondaryPageScaffold(
                  title: '信令服务器设置',
                  scrollable: false,
                  child: SettingsPage(initialTab: 3),
                ),
              ),
            ),
          ),
        ),
      );
      return;
    }
    showHomeDialog<void>(
      context: context,
      barrierColor: formBackdrop,
      builder: (_) => const AccountLoginDialog(),
    );
  }

  void _openSettingsDialog({int initialTab = 0}) {
    ref.read(farlinkControllerProvider.notifier).openSettings(tab: initialTab);
  }

  // A one-shot anchor works both when Settings is new and when another
  // tab is already open. Normal visits retain the user's scroll position.
  GlobalKey? _updateAnchor;

  void _revealUpdates() {
    final target = GlobalKey();
    setState(() => _updateAnchor = target);
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (!mounted || _updateAnchor != target) return;
      _updateAnchor = null;
      final row = target.currentContext;
      if (row != null) Scrollable.ensureVisible(row, alignment: .2);
    });
  }

  void _openAboutDialog() {
    final local = ref.read(farlinkControllerProvider).snapshot.local;
    unawaited(showFarlinkAbout(context, local.versionLabel));
  }

  void _maybeShowErrorDialog(ConnectErrorReport? error) {
    if (error == null || identical(error, _shownError)) return;
    _shownError = error;
    WidgetsBinding.instance.addPostFrameCallback((_) async {
      if (!mounted) return;
      await showHomeDialog<void>(
        context: context,
        builder: (ctx) => ConnectErrorDialog(
          report: error,
          onDismiss: () {
            ref.read(farlinkControllerProvider.notifier).clearError();
            Navigator.of(ctx).pop();
          },
          onRetryPassword: () {
            ref.read(farlinkControllerProvider.notifier).clearError();
            Navigator.of(ctx).pop();
            if (error.isLan) {
              _openPartner(error.targetId, retryLan: true);
            } else {
              _openQuickConnect(error.targetId, forcePasswordPrompt: true);
            }
          },
          onRetryDirect: error.isLan
              ? null
              : () {
                  ref.read(farlinkControllerProvider.notifier).clearError();
                  Navigator.of(ctx).pop();
                  final snapshot = ref.read(farlinkControllerProvider).snapshot;
                  if (_isAndroidId(snapshot, error.targetId)) {
                    _openQuickConnect(error.targetId, forcePasswordPrompt: true);
                    return;
                  }
                  ref
                      .read(farlinkControllerProvider.notifier)
                      .connectById(remoteId: error.targetId, password: '');
                },
        ),
      );
      _shownError = null;
    });
  }

  @override
  Widget build(BuildContext context) {
    final state = ref.watch(
      farlinkControllerProvider.select((value) {
        final perms = value.snapshot.permissions;
        return (
          section: value.section,
          settingsTab: value.settingsTab,
          mobileViewer: value.mobileViewer,
          pendingError: value.pendingError,
          permissions: (
            platform: perms.platform,
            requiresGuide: perms.requiresGuide,
            screenRecording: perms.screenRecording,
            accessibility: perms.accessibility,
          ),
        );
      }),
    );
    final ctrl = ref.read(farlinkControllerProvider.notifier);
    final tokens = FarlinkTokens.of(context);
    final compact = MediaQuery.sizeOf(context).width < 720;
    final mac = defaultTargetPlatform == TargetPlatform.macOS;
    if ((mac || WindowsHome.enabled) && _showIncoming) {
      ref.listen(
        farlinkControllerProvider.select(
          (s) => s.snapshot.incomingSessions.any((row) => !row.dataOnly),
        ),
        (_, active) {
          if (!active) setState(() => _showIncoming = false);
        },
      );
    }

    _maybeShowErrorDialog(state.pendingError);
    if (state.pendingError != null) {
      // The dialog can be dismissed by the route without clearing the error.
      // Preserve the old recheck on the next update without rebuilding the
      // home for unrelated snapshots in the usual, error-free case.
      ref.listen(farlinkControllerProvider, (_, next) {
        final error = next.pendingError;
        if (error != null && !identical(error, _shownError)) {
          setState(() {});
        }
      });
    }

    if (state.mobileViewer || compact) {
      return Column(
        children: [
          PermissionGuideBar(
            permissions: PermissionState(
              platform: state.permissions.platform,
              requiresGuide: state.permissions.requiresGuide,
              screenRecording: state.permissions.screenRecording,
              accessibility: state.permissions.accessibility,
            ),
            onOpenScreenRecording: () => ctrl.openPermissionSettings(0),
            onOpenAccessibility: () => ctrl.openPermissionSettings(1),
            onDismiss: ctrl.dismissPermissionGuide,
          ),
          Expanded(
            child: MobileHomeShell(
              onConnectDevice: _connectDevice,
              onConnectPartner: _openPartner,
              onOpenAccount: _openAccountLogin,
              onFileTransfer: (d) => _connectTool(d, SessionToolIntent.files),
              onPortForward: (d) => _connectTool(d, SessionToolIntent.ports),
              onOpenMoreTools: _openMoreTools,
              onAddQuickLaunch: _openAddQuickLaunch,
              onShowDeviceInfo: _showDeviceInfoDialog,
              onRenameDevice: _renameDevice,
              onDeleteDevice: _confirmDeleteDevice,
              onAddFavorite: _openAddFavoriteDialog,
              onOpenAbout: _openAboutDialog,
              onDevicePreferences: _openDevicePreferences,
              onShutdown: (d) => unawaited(_powerAction(d, reboot: false)),
              onReboot: (d) => unawaited(_powerAction(d, reboot: true)),
              onLaunchQuickItem: (d, item) =>
                  unawaited(_launchQuickItem(d, item)),
            ),

          ),
        ],
      );
    }

    final sidebar = SplitHomeSidebar(
      onOpenSettings: () => _openSettingsDialog(),
      onOpenDevice: (device) => unawaited(_connectDevice(device)),
      incomingBanner: mac
          ? MacIncomingCard(onOpen: () => setState(() => _showIncoming = true))
          : WindowsHome.enabled
          ? WindowsIncomingCard(onOpen: () => setState(() => _showIncoming = true))
          : null,
    );

    final Widget body;
    final selectedDevice = state.section == HomeSection.deviceDetail
        ? ref.watch(homeSelectedDeviceProvider)
        : null;
    switch (state.section) {
      case HomeSection.deviceDetail:
        if (selectedDevice != null) {
          body = DeviceHomePage(
            device: selectedDevice,
            onEnterDesktop: () =>
                _connectDevice(selectedDevice, viewOnly: false),
            onWatchMode: () => _connectDevice(selectedDevice, viewOnly: true),
            onFileTransfer: () =>
                _connectTool(selectedDevice, SessionToolIntent.files),
            onPortForward: () =>
                _connectTool(selectedDevice, SessionToolIntent.ports),
            onOpenMoreTools: () => _openMoreTools(selectedDevice),
            onlineTools: _toolOrders[true],
            offlineTools: _toolOrders[false],
            onCopyEndpoint: () => _copyDeviceAddress(selectedDevice),
            onAddQuickLaunch: () => _openAddQuickLaunch(selectedDevice),
            onShutdown: () =>
                unawaited(_powerAction(selectedDevice, reboot: false)),
            onReboot: () =>
                unawaited(_powerAction(selectedDevice, reboot: true)),
            onLaunchQuickItem: (item) =>
                unawaited(_launchQuickItem(selectedDevice, item)),
          );
        } else {
          body = RemoteAssistPage(
            onConnectPartner: _openPartner,
            onOpenSecuritySettings: () => _openSettingsDialog(initialTab: 1),
            onOpenNetworkSettings: () => _openSettingsDialog(initialTab: 3),
          );
        }
      case HomeSection.allDevices:
        body = AllDevicesPage(
          onShowDeviceInfo: _showDeviceInfoDialog,
          onOpenDevice: (d) => ctrl.selectDevice(d.id),
          onConnectAndroid: _connectDevice,
        );
      case HomeSection.remoteAssist:
        body = RemoteAssistPage(
          onConnectPartner: _openPartner,
          onOpenSecuritySettings: () => _openSettingsDialog(initialTab: 1),
          onOpenNetworkSettings: () => _openSettingsDialog(initialTab: 3),
        );
      case HomeSection.favorites:
        body = FavoritesPage(
          addButtonInHeader: WindowsHome.enabled,
          onAddFavorite: _openAddFavoriteDialog,
          onOpenDevice: (d) => ctrl.selectDevice(d.id),
          onEditPreferences: _openDevicePreferences,
          onShowDeviceInfo: (d) => _showDeviceInfoDialog(d, false),
        );
      case HomeSection.settings:
        body = SettingsPage(initialTab: state.settingsTab, updateAnchor: _updateAnchor);
    }

    final workspace = Expanded(
      child: ColoredBox(
        color: WindowsHome.enabled
            ? WindowsHome.workspace(tokens)
            : tokens.workspaceBg,
        child: Column(
          children: [
            WorkspaceHeader(
              onShowUpdates: _revealUpdates,
              onDeviceInfo: (device) => _showDeviceInfoDialog(device, false),
              onAddFavorite: _openAddFavoriteDialog,
              onOpenAccount: _openAccountLogin,
              onRenameDevice: _renameDevice,
              onEditPreferences: _openDevicePreferences,
              onDeleteDevice: _confirmDeleteDevice,
            ),
            PermissionGuideBar(
              permissions: PermissionState(
                platform: state.permissions.platform,
                requiresGuide: state.permissions.requiresGuide,
                screenRecording: state.permissions.screenRecording,
                accessibility: state.permissions.accessibility,
              ),
              onOpenScreenRecording: () => ctrl.openPermissionSettings(0),
              onOpenAccessibility: () => ctrl.openPermissionSettings(1),
              onDismiss: ctrl.dismissPermissionGuide,
            ),
            Expanded(
              child: HostFileDropPrompt(
                child: KeyedSubtree(
                  key: ValueKey((state.section, selectedDevice?.id)),
                  child: body,
                ),
              ),
            ),
          ],
        ),
      ),
    );

    final home = Row(children: [sidebar, workspace]);
    if (mac) {
      return Stack(fit: StackFit.expand, children: [
        Offstage(offstage: _showIncoming,child: home),
        if (_showIncoming) MacIncomingPage(onClose: () => setState(() => _showIncoming = false)),
      ]);
    }
    if (!WindowsHome.enabled) return home;
    // Keep the underlying page mounted so collapsing the panel restores the
    // selected device, scroll position and any unfinished settings edits.
    return Stack(
      fit: StackFit.expand,
      children: [
        ExcludeFocus(
          excluding: _showIncoming,
          child: ExcludeSemantics(excluding: _showIncoming, child: home),
        ),
        if (_showIncoming)
          Positioned.fill(
            top: WindowsHome.caption,
            child: WindowsIncomingPage(
              onClose: () => setState(() => _showIncoming = false),
            ),
          ),
      ],
    );
  }
}

class _InfoLine extends StatelessWidget {
  const _InfoLine(this.label, this.value, this.tokens);
  final String label;
  final String value;
  final FarlinkTokens tokens;

  @override
  Widget build(BuildContext context) {
    return Padding(
      padding: const EdgeInsets.symmetric(vertical: 4),
      child: Row(
        children: [
          SizedBox(
            width: 72,
            child: Text(
              label,
              style: TextStyle(fontSize: 12, color: tokens.textMuted),
            ),
          ),
          Expanded(
            child: Text(
              value,
              style: TextStyle(
                fontSize: 12.5,
                fontWeight: FontWeight.w500,
                color: tokens.textPrimary,
              ),
            ),
          ),
        ],
      ),
    );
  }
}

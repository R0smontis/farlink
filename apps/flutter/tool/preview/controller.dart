import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/foreground_shortcuts.dart';
import 'package:farlink_app/core/incoming_session.dart';
import 'package:farlink_app/core/local_preferences.dart';
import 'package:farlink_app/core/native_bridge.dart';
import 'package:farlink_app/core/route_preferences.dart';
import 'package:farlink_app/core/session_media.dart';
import 'package:farlink_app/core/session_displays.dart';
import 'package:farlink_app/ui/split_home/partner_target.dart';
import 'package:flutter/widgets.dart';

import 'displays.dart';
import 'files.dart';

const _media = String.fromEnvironment('PREVIEW_MEDIA');
String _asset(String name) {
  if (_media.isEmpty) return '';
  final file = File('$_media/$name.png');
  return file.existsSync() ? file.path : '';
}

List<QuickLaunchItem> _apps() => [
  for (final (key, label) in const [
    ('Calculator', '计算器'),
    ('Notes', '备忘录'),
    ('Preview', '预览'),
    ('Maps', '地图'),
    ('Tools', '远程工具箱'),
    ('Explorer', '文件资源管理器'),
    ('Taskmgr', '任务管理器'),
    ('System', '系统信息'),
    ('Terminal', '终端'),
    ('Browser', '浏览器'),
  ])
    QuickLaunchItem(
      id: key,
      title: label,
      command: 'demo://$key',
      iconBase64: _asset(key).isEmpty
          ? ''
          : base64Encode(File(_asset(key)).readAsBytesSync()),
    ),
];

class PreviewController extends FarlinkController {
  PreviewController({this.windows = false, bool toolbarDemo = false, this.offlineDemo = false})
    : super(autoStartCore: false, persistLocalUiPrefs: false) {
    attachSessionWindowHandlers();
    _signedIn = windows || toolbarDemo;
    if (offlineDemo) _devices['120010001']!['online'] = false;
    if (toolbarDemo) {
      _devices['120010005']!['display_name'] = 'Xiaomi 15S Pro';
      _devices.addAll({
        '120010007': {
          'display_name': 'Xiaomi Pad 7S Pro 12.5',
          'platform': 'android',
        },
        '120010008': {'display_name': 'iPad mini', 'platform': 'ios'},
        '120010009': {
          'display_name': 'Galaxy S23 Ultra',
          'platform': 'android',
        },
      });
    }
    state = FarlinkAppState(
      selectedDeviceId: '120010001',
      quickLaunchByDevice: {
        '120010001': apps.take(5).toList(),
        '120010002': apps.take(4).toList(),
      },
      snapshot: _snapshot(),
    );
  }

  final bool windows;
  final bool offlineDemo;
  late bool _signedIn;
  Timer? _sync;
  Timer? _checking;
  final _displayRequests = <String, Timer>{};
  final _wirelessDisplays = <String, IncomingSession>{};

  @override
  void inviteWirelessDisplay(String deviceId) {
    final d = _devices[deviceId];
    if (!_signedIn || d == null || d['online'] != true ||
        !const ['android', 'ios'].contains(d['platform']) ||
        _wirelessDisplays.containsKey(deviceId) || _displayRequests.containsKey(deviceId)) {
      return;
    }
    if (!_sameAccount || !_allowAssist) {
      emitToast('请开启远程协助和同账号控制', isError: true);
      return;
    }
    _displayRequests[deviceId] = Timer(const Duration(milliseconds: 950), () {
      _displayRequests.remove(deviceId);
      if (_signedIn && _sameAccount && _allowAssist && d['online'] == true) {
        _wirelessDisplays[deviceId] = IncomingSession(
          remoteId: 'C-$deviceId',
          ticket: ++_nextTicket,
          displayDeviceId: deviceId,
          displayName: _name(deviceId),
          startedAt: DateTime.now(),
          elapsed: Duration.zero,
          canDisconnect: true,
        );
        emitToast('无线副屏已开启');
      }
      _publish();
    });
    _publish();
  }

  void _stopPreviewDisplays() {
    for (final timer in _displayRequests.values) {
      timer.cancel();
    }
    _displayRequests.clear();
    _wirelessDisplays.clear();
  }

  @override
  void accountSync() {
    if (!_signedIn || _sync != null) return;
    _sync = Timer(const Duration(milliseconds: 800), () {
      _sync = null;
      _publish();
    });
    _publish();
  }

  @override
  void accountLogout() {
    _stopPreviewDisplays();
    _signedIn = false;
    _publish();
  }

  @override
  void checkForUpdate() {
    if (_checking != null) return;
    _preferences['update_check_status'] = 'checking';
    _checking = Timer(const Duration(milliseconds: 900), () {
      _checking = null;
      _preferences['update_check_status'] = 'current';
      _publish();
    });
    _publish();
  }

  final apps = _apps();
  final app = ValueNotifier('');
  final _files = <String, PreviewFiles>{};
  final _displays = <String, PreviewDisplays>{};
  final _devices = <String, Map<String, dynamic>>{
    '120010001': {
      'display_name': '983',
      'platform': 'windows',
      'online': true,
      'thumbnail_path': _asset('Windows'),
      'device_info_json': jsonEncode({
        'device_model': 'ROG STRIX B850-G GAMING WIFI S',
        'os_version': 'Windows 11 64-bit',
        'cpu': 'AMD Ryzen 7 9800X3D 8-Core Processor',
        'gpu': 'NVIDIA GeForce RTX 5080',
        'memory_gb': 48,
        'app_version': '1.8.1',
      }),
    },
    '120010002': {
      'display_name': 'Mac mini',
      'platform': 'macos',
      'online': true,
      'thumbnail_path': _asset('Mac'),
      'device_info_json':
          '{"os_version":"macOS 27.3","cpu":"Apple M4","memory_gb":24}',
    },
    '120010003': {
      'display_name': 'DESKTOP-10',
      'platform': 'windows',
      'device_info_json': '{"os_version":"Windows 10 Pro"}',
    },
    '120010004': {'display_name': 'Ubuntu', 'platform': 'linux'},
    '120010006': {'display_name': 'DESKTOP-02', 'platform': 'windows'},
    '120010005': {
      'display_name': 'Android 手机',
      'platform': 'android',
      'online': true,
      'device_info_json':
          '{"os_version":"Android","device_model":"Xiaomi 15S Pro"}',
    },
  };

  RemoteSessionState? _desktop;
  Timer? _connecting;
  int _attempt = 0;

  bool _allowAssist = true;
  bool _sameAccount = true, _confirm = true, _filesAllowed = true, _wake = true;
  String _receivePath = '';
  bool _savePreviews = true;
  String _previewSource = 'wallpaper';
  ForegroundShortcuts _shortcuts = ForegroundShortcuts.defaults;
  IncomingSession? _incoming;
  int _nextTicket = 0;
  final _preferences = <String, Object?>{
    'open_at_login': true,
    'capture_prevent_sleep': true,
    'automatic_update_checks': true,
    'update_check_status': 'current',
    'drag_drop_prompt': true,
    'clipboard_assist_detect': false,
    'proxy': const NetworkProxy(NetworkProxyMode.direct).toJson(),
    'signal_proxy_status': 'direct',
  };

  // All settings below belong to the preview, never the host OS.
  int _changed() {
    _publish();
    return 0;
  }

  @override
  int sendLocalPreference(Map<String, Object?> patch) {
    final values = Map.of(patch);
    if (values.remove('network_proxy') case final Map proxy) {
      _preferences['proxy'] = proxy;
      _preferences['signal_proxy_status'] = NetworkProxy.fromCore(
        proxy,
      )?.mode.name;
    }
    _preferences.addAll(values);
    return _changed();
  }

  @override
  int sendRemotePreviewSourceRequest(String source) {
    _previewSource = source;
    return _changed();
  }

  @override
  int sendSaveRemotePreviewsRequest(bool enabled) {
    _savePreviews = enabled;
    return _changed();
  }

  @override
  int sendSameAccountControlRequest(bool enabled) {
    _sameAccount = enabled;
    return _changed();
  }

  @override
  int sendHostFileTransferRequest(bool allowed) {
    _filesAllowed = allowed;
    return _changed();
  }

  @override
  int sendConfirmIncomingConnectionsRequest(bool enabled) {
    _confirm = enabled;
    return _changed();
  }

  @override
  int sendReceiveDirectoryRequest(String path) {
    _receivePath = path;
    return _changed();
  }

  @override
  Future<bool> setShareLanWakeMac(bool enabled) async {
    _wake = enabled;
    _publish();
    return true;
  }

  @override
  bool setForegroundShortcuts(
    ForegroundShortcuts shortcuts, {
    required ForegroundShortcuts expected,
  }) {
    if (expected != _shortcuts) return false;
    _shortcuts = shortcuts;
    _publish();
    return true;
  }

  void toggleDemoViewer() {
    _incoming = _incoming == null
        ? IncomingSession(
            remoteId: '120010002',
            ticket: ++_nextTicket,
            displayName: 'Mac mini',
            startedAt: DateTime.now(),
            elapsed: Duration.zero,
            canDisconnect: true,
          )
        : null;
    _publish();
  }

  @override
  bool disconnectIncoming(String id, int ticket) {
    final display = _wirelessDisplays.values
        .where((r) => r.remoteId == id && r.ticket == ticket).firstOrNull;
    if (display != null) {
      _wirelessDisplays.remove(display.displayDeviceId);
      _publish();
      return true;
    }
    if (_incoming?.remoteId != id || _incoming?.ticket != ticket) return false;
    _incoming = null;
    _publish();
    return true;
  }

  String _accessCode = 'DEMO42';
  String _lanCode = 'DEMO88';
  int _codeSequence = 100;

  @override
  int sendRemoteAssistRequest(bool enabled) {
    _allowAssist = enabled;
    _publish();
    return 0;
  }

  // Keep the real form's validation and error handling. Only its in-memory
  // backend changes. Never use a saved account or a system credential.
  @override
  Map<String, dynamic>? sendHostPasswordCommand(Map<String, dynamic> request) {
    switch (request['op']) {
      case 'refresh_host_password':
        _accessCode = 'DEMO${++_codeSequence}';
      case 'refresh_lan_password':
        _lanCode = 'DEMO${++_codeSequence}';
      case 'set_host_password':
        _accessCode = request['password'] as String;
      case 'set_lan_password':
        _lanCode = request['password'] as String;
      default:
        return null;
    }
    _publish();
    return {'ok': true};
  }

  CoreSnapshot _snapshot() => CoreSnapshot(
    coreLoaded: true,
    local: LocalDeviceState(
      deviceId: '100200300',
      hostName: windows ? 'DESKTOP-DEMO' : 'MacBook Pro',
      password: _accessCode,
      platform: windows ? 'windows' : 'macos',
      version: '1.8.1',
      signalConnected: true,
      signalStatus: 'connected',
      lanAvailable: true,
      lanListening: true,
      lanAddress: '192.0.2.7',
      lanPassword: _lanCode,
      fileTransferSavePath: _receivePath,
      sameAccountControlEffective: _sameAccount,
      allowSameAccountControl: _sameAccount,
      allowRemoteAssist: _allowAssist,
      hostFileTransferAllowed: _filesAllowed,
      foregroundShortcuts: _shortcuts,
      confirmIncomingConnections: _confirm,
      incomingConfirmationUi: true,
      saveRemotePreviews: _savePreviews,
      reportedRemotePreviewSource: _previewSource,
      captureSleepProtection: CaptureSleepProtection.requestAccepted,
      shareLanWakeMac: _wake,
      preferences: LocalPreferences.fromCore(_preferences),
    ),
    permissions: PermissionState(
      platform: windows ? 'windows' : 'macos',
      screenRecording: true,
      accessibility: true,
    ),
    account: _signedIn
        ? AccountState(
            signedIn: true,
            username: 'Demo',
            busy: _sync != null,
            devices: [
              for (final id in _devices.keys)
                AccountDeviceEntry(
                  deviceId: id,
                  displayInvitePending: _displayRequests.containsKey(id),
                  name: _name(id),
                  platform: _platform(id),
                  publicKey: 'preview',
                  online: _devices[id]?['online'] == true,
                  lastSeen: 0,
                ),
            ],
          )
        : const AccountState(),
    incomingSessions: [if (_incoming case final session?) session, ..._wirelessDisplays.values],
    devices: [
      for (final item in _devices.entries)
        DeviceEntry.fromJson({
          ...item.value,
          'id': item.key,
          'presence_known': true,
          'auto_paired': true,
          if (item.value['online'] != true &&
              !const {'ios', 'android'}.contains(_platform(item.key)))
            'wake_mac': '02:00:00:00:00:${item.key.substring(7)}',
        }),
    ],
    sessions: [
      if (_desktop case final s?) s,
      if (state.fileTransferRemoteId case final id?)
        if (id != _desktop?.remoteId)
          RemoteSessionState(
            remoteId: id,
            displayName: _name(id),
            status: 'connected',
          ),
    ],
  );

  String _name(String id) => _devices[id]?['display_name'] as String? ?? id;
  String _platform(String id) =>
      _devices[id]?['platform'] as String? ?? 'windows';
  void _publish() => state = state.copyWith(snapshot: _snapshot());
  void _update(RemoteSessionState Function(RemoteSessionState) edit) {
    if (_desktop case final s?) {
      _desktop = edit(s);
      _publish();
    }
  }

  @override
  Future<void> connectLan({
    required String address,
    required int port,
    required String password,
    bool rememberPassword = false,
    String savedDeviceId = '',
    bool viewOnly = false,
  }) => connectById(
    remoteId: savedDeviceId.isEmpty ? partnerEndpoint(address, port) : savedDeviceId,
    password: '',
    viewOnly: viewOnly,
  );

  @override
  Future<void> connectById({
    required String remoteId,
    required String password,
    bool rememberPassword = false,
    bool viewOnly = false,
  }) async {
    final request = ++_attempt;
    _connecting?.cancel();
    final name = _name(remoteId);
    final newWindowIndependent =
        state.sessionViewId == null ? state.independentSessionIcon : null;
    final id = await FarlinkNativeBridge.openSessionWindow(
      title: name,
      independentIcon: state.independentSessionIcon,
      width: 1120,
      height: 663,
    );
    if (!mounted || _attempt != request) return;
    if (id == null) {
      emitToast('未能打开远控预览窗口', isError: true);
      return;
    }
    app.value = '';
    final displays = _displays.putIfAbsent(remoteId, PreviewDisplays.new);
    _desktop = RemoteSessionState(
      remoteId: remoteId,
      displayName: name,
      platform: _platform(remoteId),
      connectionPhase: 'connecting',
      connectionDetail: '正在连接模拟桌面…',
      watchOnly: viewOnly,
    );
    state = state.copyWith(
      activeSessionId: remoteId,
      sessionViewId: id,
      snapshot: _snapshot(),
      sessionOverrides: {},
      clearTextureId: true,
    );
    syncSessionPresentation(newWindowIndependent: newWindowIndependent);
    _connecting = Timer(const Duration(milliseconds: 650), () {
      if (!mounted || _attempt != request) return;
      final prefs = _devices[remoteId];
      final mode = prefs?['preferred_connection_mode'] as String? ?? 'auto';
      final device = _previewPeer(remoteId);
      final profile = deviceQuality(device, _route(mode));
      final fps = profile.fps;
      final color = profile.trueColor ?? true;
      final hdr = color && profile.hdr == true;
      _desktop = displays.apply(
        RemoteSessionState(
          remoteId: remoteId,
          displayName: _name(remoteId),
          platform: _platform(remoteId),
          status: 'connected',
          connectionMode: mode,
          traversal: _route(mode),
          qualityPreset: profile.preset,
          ipFamily: deviceIpFamily(device),
          customBitrateEnabled: profile.customBps != null,
          customBitrateMbps: profile.bitrate ~/ 1000000,
          customWidth: profile.size.$1,
          customHeight: profile.size.$2,
          watchOnly: viewOnly,
          elapsedSeconds: 0,
          targetFps: fps,
          fps: fps,
          supportsHighFps: true,
          maxFps: 240,
          supportsPowerActions: true,
          hostMuteSupported: true,
          privacyAvailable: true,
          trueColor: color,
          bitrateCapBps: profile.bitrate,
          supportsResolutionCap: true,
          supportsVideoSettings: true,
          ctrlCommandSwap: false,
          superScreen: const SessionSuperScreenState(supported: true),
          media: SessionMediaState(
            binding: 1,
            chroma: color ? '444' : '420',
            decodedBits: hdr ? 10 : 8,
            texture: hdr ? 'hdr10' : 'bgra8',
            hdrActive: hdr,
            hdrRequested: hdr,
            hdrInput: hdr,
            audioDataEncrypted: true,
            trueColorRequested: color,
          ),
          network: SessionNetworkStats(
            rttMs: 1,
            frameLatencyMs: 6.5,
            receiveFps: fps,
            rasterFps: fps,
            playoutWaitMs: 0.2,
            videoBitrateBps: (profile.bitrate * .85).round(),
            videoLoss: 0,
            encrypted: true,
            codecName: 'H.265',
            hardwareEncoder: true,
            hardwareDecoder: true,
            captureMethod: _platform(remoteId) == 'macos'
                ? 'ScreenCaptureKit'
                : 'DXGI',
            clientIp: '192.0.2.10',
            remoteIp: '192.0.2.12',
            remoteVersion: '1.8.1',
          ),
        ),
      );
      _publish();
    });
  }

  @override
  Future<void> disconnectActiveSession({
    bool keepVirtualDisplay = false,
  }) async {
    final request = ++_attempt;
    _connecting?.cancel();
    final id = state.activeSessionId;
    await super.disconnectActiveSession(keepVirtualDisplay: keepVirtualDisplay);
    if (!mounted || request != _attempt) return;
    if (!keepVirtualDisplay) _displays.remove(id);
    _desktop = null;
    app.value = '';
    _publish();
  }

  @override
  bool get standaloneFileTransferSupported => true;

  @override
  PreviewFiles fileTransferClient(String remoteId) => _files.putIfAbsent(
    remoteId,
    () => PreviewFiles(
      windows: _platform(remoteId) == 'windows',
      localWindows: windows,
      thumbnail: apps[2].iconBase64,
    ),
  );

  @override
  Future<void> openFileTransferForDevice({
    required DeviceEntry device,
    String password = '',
    bool rememberPassword = false,
  }) async {
    await openStandaloneFileTransferWindow(
      remoteId: device.id,
      displayName: device.displayName,
    );
  }

  @override
  Future<bool> openStandaloneFileTransferWindow({
    required String remoteId,
    required String displayName,
  }) async {
    if (_desktop?.remoteId == remoteId && _desktop?.watchOnly == true) {
      emitToast('仅观看模式不能传输文件', isError: true);
      return false;
    }
    final opened = await super.openStandaloneFileTransferWindow(
      remoteId: remoteId,
      displayName: displayName,
    );
    if (mounted) {
      _publish();
      if (!opened) emitToast('未能打开文件传输预览窗口', isError: true);
    }
    return opened;
  }

  @override
  Future<void> closeFileTransferWindow() async {
    await super.closeFileTransferWindow();
    if (mounted) _publish();
  }

  @override
  Stream<List<RemoteInstalledApp>> remoteInstalledApps(
    DeviceEntry device, {
    String password = '',
    bool rememberPassword = false,
  }) async* {
    await Future<void>.delayed(const Duration(milliseconds: 300));
    yield [
      for (final item in apps)
        RemoteInstalledApp(
          name: item.title,
          path: item.command,
          iconBase64: item.iconBase64,
        ),
    ];
  }

  @override
  bool launchRemoteApp(String remoteId, String application, {String? title}) {
    if (remoteId != _desktop?.remoteId) return false;
    app.value = title ?? application;
    return true;
  }

  @override
  Future<void> launchRemoteAppWhenReady(
    String remoteId,
    String application, {
    String? title,
  }) async {
    launchRemoteApp(remoteId, application, title: title);
  }

  @override
  void renameDevice(String remoteId, String alias) {
    final row = _devices[remoteId];
    if (row == null) return;
    row['host_name'] ??= row['display_name'];
    row['display_name'] = alias.trim().isEmpty
        ? row['host_name']
        : alias.trim();
    _publish();
  }

  @override
  void deleteDevice(String remoteId) {
    _devices.remove(remoteId);
    _publish();
  }

  @override
  bool updateDevicePreferences({
    required DeviceEntry device,
    required String connectionMode,
    String lanAddress = '',
    int lanPort = 52888,
    int? qualityPreset,
    int? targetFps,
  }) {
    _devices[device.id]?.addAll({
      'preferred_connection_mode': connectionMode,
      'preferred_lan_address': lanAddress,
      'preferred_lan_port': lanPort,
      'preferred_quality_preset': ?qualityPreset,
      'preferred_fps': ?targetFps,
    });
    _publish();
    return true;
  }

  @override
  Future<bool> sendDevicePowerAction(
    DeviceEntry device, {
    required bool reboot,
    String password = '',
    bool rememberPassword = false,
  }) async {
    _devices[device.id]?['online'] = false;
    _publish();
    if (_desktop?.remoteId == device.id) await disconnectActiveSession();
    if (!mounted) return false;
    emitToast(reboot ? '模拟设备重启中' : '模拟设备已关机');
    if (reboot) {
      await Future<void>.delayed(const Duration(seconds: 2));
      if (mounted) wakeDevice(device.wakeMac, deviceId: device.id);
    }
    return true;
  }

  @override
  Future<bool> sendPowerAction({
    required String remoteId,
    required String op,
    int? displayBinding,
  }) async {
    if (op == 'lock_windows_bound') {
      app.value = '已锁定';
      return true;
    }
    final device = state.snapshot.devices
        .where((d) => d.id == remoteId)
        .firstOrNull;
    return device != null &&
        await sendDevicePowerAction(
          device,
          reboot: op == 'reboot_remote_bound',
        );
  }

  @override
  void wakeDevice(String wakeMac, {String deviceId = ''}) {
    final target = state.snapshot.devices
        .where(
          (d) => deviceId.isNotEmpty
              ? d.id == deviceId
              : wakeMac.isNotEmpty && d.wakeMac == wakeMac,
        )
        .firstOrNull;
    if (target == null) return;
    if (offlineDemo && target.id == '120010001') {
      // Simulate an unplugged PC to exercise the real timeout and retry UI.
      desktopWake.start(target.id);
      return;
    }
    _devices[target.id]?['online'] = true;
    _publish();
    emitToast('模拟设备已开机');
  }

  Map<String, dynamic>? tool(String id, Map<String, dynamic> request) {
    if (id != _desktop?.remoteId) return null;
    final displays = _displays[id]!;
    return displays.handle(request, () => _update(displays.apply));
  }

  @override
  void setWatchOnly(bool watchOnly) {
    _update((s) => s.copyWith(watchOnly: watchOnly));
    emitToast(watchOnly ? '已切换至观看模式' : '已返回操作模式');
  }

  @override
  void setAudioMuted(bool muted) =>
      _update((s) => s.copyWith(audioMuted: muted));
  @override
  void setHostMute(bool muted) => _update((s) => s.copyWith(hostMute: muted));
  @override
  void setVolumePercent(int percent) =>
      _update((s) => s.copyWith(volumePercent: percent));
  @override
  void setPrivacyScreen(bool enabled) =>
      _update((s) => s.copyWith(privacyActive: enabled));
  @override
  void setCtrlCommandSwap(String remoteId, bool enabled) =>
      _update((s) => s.copyWith(ctrlCommandSwap: enabled));
  @override
  Future<void> toggleSessionMicrophone(String remoteId, int? binding) async {
    _update(
      (s) => s.copyWith(
        media: _mediaState(s, microphone: !s.media.microphoneActive),
      ),
    );
  }

  @override
  void suspendSessionMicrophone() {
    if (_desktop?.media.microphoneActive == true) {
      _update((s) => s.copyWith(media: _mediaState(s, microphone: false)));
    }
  }

  SessionMediaState _mediaState(
    RemoteSessionState s, {
    bool? hdr,
    bool? color,
    bool? microphone,
  }) {
    final h = hdr ?? s.media.hdrActive;
    final c = color ?? s.trueColor;
    return SessionMediaState(
      binding: 1,
      trueColorRequested: c,
      chroma: c ? '444' : '420',
      decodedBits: h ? 10 : 8,
      texture: h ? 'hdr10' : 'bgra8',
      hdrActive: h,
      hdrRequested: h,
      hdrInput: h,
      audioDataEncrypted: true,
      microphoneActive: microphone ?? s.media.microphoneActive,
    );
  }

  @override
  void setSessionTrueColor(RemoteSessionState expected, bool enabled) =>
      _update(
        (s) => s.copyWith(
          trueColor: enabled,
          media: _mediaState(s, color: enabled, hdr: enabled && s.media.hdrActive),
        ),
      );
  @override
  void setSessionHdr(RemoteSessionState expected, bool enabled) =>
      _update((s) => s.copyWith(
          trueColor: enabled || s.trueColor,
          media: _mediaState(s, color: enabled || s.trueColor, hdr: enabled)));

  @override
  void setSessionIpFamily(RemoteSessionState expected, int family) =>
      _update((s) => s.copyWith(ipFamily: family));

  @override
  void setSessionResolution(VideoSize size, {int? mbps}) {
    setSessionBitrate(mbps ?? _desktop?.customBitrateMbps ?? 50, custom: true);
    _update((s) => s.copyWith(customWidth: size.$1, customHeight: size.$2));
  }

  @override
  void setSessionBitrate(int mbps, {bool custom = false}) {
    final cap = custom ? mbps * 1000000 : presetBitrates[_desktop?.qualityPreset ?? 0];
    setSessionQuality(bitrateCapBps: cap, customBitrate: custom);
  }

  @override
  void setSessionQuality({
    int? qualityPreset,
    int? targetFps,
    int? bitrateCapBps,
    bool? customBitrate,
  }) => _update(
    (s) => s.copyWith(
      qualityPreset: qualityPreset,
      targetFps: targetFps,
      fps: targetFps,
      network: s.network.mergeFromJson({
        if (targetFps != null) 'receive_fps': targetFps,
        if (targetFps != null) 'raster_fps': targetFps,
        if (bitrateCapBps != null)
          'video_bitrate_bps': bitrateCapBps == 0
              ? 29600000
              : (bitrateCapBps * .85).round(),
      }),
      customBitrateEnabled: customBitrate,
      customWidth: customBitrate == false ? 0 : null,
      customHeight: customBitrate == false ? 0 : null,
      bitrateCapBps: bitrateCapBps,
      customBitrateMbps: bitrateCapBps == null
          ? null
          : bitrateCapBps ~/ 1000000,
    ),
  );

  DeviceEntry _previewPeer(String id) => DeviceEntry.fromJson({
    'preferred_fps': 120,
    ...?_devices[id],
    'id': id,
  });

  String _route(String mode) => switch (mode) {
    'p2p' => 'direct',
    'relay' => 'relay',
    _ => 'lan',
  };

  @override
  Future<String?> switchSessionConnectionMode(
    String remoteId,
    String mode, {
    String? lanAddress,
    int? lanPort,
    bool persist = false,
  }) async {
    if (remoteId != _desktop?.remoteId) return '会话已关闭';
    if (persist) _devices[remoteId]?['preferred_connection_mode'] = mode;
    final profile = deviceQuality(_previewPeer(remoteId), _route(mode));
    _update((s) {
      final color = profile.trueColor ?? s.trueColor;
      return s.copyWith(
        connectionMode: mode, traversal: _route(mode), trueColor: color,
        qualityPreset: profile.preset, fps: profile.fps, targetFps: profile.fps,
        customBitrateEnabled: profile.customBps != null, bitrateCapBps: profile.bitrate,
        customBitrateMbps: profile.bitrate ~/ 1000000, customWidth: profile.size.$1,
        customHeight: profile.size.$2, media: _mediaState(s, color: color, hdr: color && profile.hdr == true),
        network: s.network.mergeFromJson({
          'receive_fps': profile.fps, 'raster_fps': profile.fps,
          'video_bitrate_bps': (profile.bitrate * .85).round(),
        }),
      );
    });
    return null;
  }

  @override
  void setSuperScreen({
    required bool enabled,
    int width = 0,
    int height = 0,
    int fps = 0,
  }) => _update(
    (s) => s.copyWith(
      superScreen: s.superScreen.copyWith(
        enabled: enabled,
        width: width,
        height: height,
        fps: fps,
      ),
    ),
  );

  @override
  void dispose() {
    _stopPreviewDisplays();
    _checking?.cancel();
    _sync?.cancel();
    _connecting?.cancel();
    FarlinkNativeBridge.setFileTransferWindowCloseHandler(null);
    app.dispose();
    super.dispose();
  }
}

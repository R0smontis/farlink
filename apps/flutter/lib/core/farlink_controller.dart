import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:window_manager/window_manager.dart';

import '../theme/farlink_theme.dart';
import 'farlink_ffi.dart';
import 'farlink_models.dart';
import 'session_safety_capabilities.dart';
import 'native_bridge.dart';
import 'signaling_binding.dart';

enum HomeSection { deviceDetail, allDevices, remoteAssist, favorites, settings }

enum FarlinkThemeMode { system, light, dark }

enum SessionToolIntent { files, ports, privacy }

enum ReceiveDirectoryResult {
  saved,
  unavailable,
  changed,
  invalidDirectory,
  rejected,
  unconfirmed,
}

final sessionToolIntentProvider = StateProvider<SessionToolIntent?>(
  (ref) => null,
);

class QuickLaunchItem {
  const QuickLaunchItem({
    required this.id,
    required this.title,
    required this.command,
  });

  final String id;
  final String title;
  final String command;
}

class ToastMessage {
  const ToastMessage({
    required this.id,
    required this.title,
    this.detail,
    this.isError = false,
  });

  final int id;
  final String title;
  final String? detail;
  final bool isError;
}

const Map<int, int> kDefaultQualityTierBitratesMbps = {
  0: 30,
  1: 14,
  2: 8,
  3: 4,
  4: 2,
};

class FarlinkAppState {
  const FarlinkAppState({
    this.snapshot = const CoreSnapshot(),
    this.section = HomeSection.deviceDetail,
    this.settingsTab = 0,
    this.selectedDeviceId,
    this.myDevicesExpanded = true,
    this.remoteAssistExpanded = true,
    this.addDeviceBannerDismissed = false,
    this.verifyModeIndex = 0,
    this.favoriteDeviceIds = const {},
    this.quickLaunchByDevice = const {},
    this.themeMode = FarlinkThemeMode.light,
    this.accentColor = FarlinkAccent.signalOrange,
    this.qualityTierBitratesMbps = kDefaultQualityTierBitratesMbps,
    this.activeSessionId,
    this.smallWindowMode = false,
    this.smallWindowOpacity = 0.92,
    this.fullscreen = false,
    this.showStatsOverlay = false,
    this.persistStatsOverlay = false,
    this.activeTextureId,
    this.pendingError,
    this.latestToast,
    this.sessionOverrides = const {},
  });

  final CoreSnapshot snapshot;
  final HomeSection section;
  final int settingsTab;
  final String? selectedDeviceId;
  final bool myDevicesExpanded;
  final bool remoteAssistExpanded;
  final bool addDeviceBannerDismissed;
  bool get allowRemoteAssist => snapshot.local.allowRemoteAssist;
  bool get mobileViewer =>
      snapshot.local.platform == 'android' || snapshot.local.platform == 'ios';
  String? get configuredReceiveDirectory => snapshot.coreLoaded && !mobileViewer
      ? snapshot.local.fileTransferSavePath
      : null;
  bool? get configuredSaveRemotePreviews => snapshot.coreLoaded && !mobileViewer
      ? snapshot.local.savedRemotePreviews
      : null;
  final int verifyModeIndex;
  final Set<String> favoriteDeviceIds;
  final Map<String, List<QuickLaunchItem>> quickLaunchByDevice;
  final FarlinkThemeMode themeMode;
  final FarlinkAccent accentColor;
  final Map<int, int> qualityTierBitratesMbps;
  final String? activeSessionId;
  final bool smallWindowMode;
  final double smallWindowOpacity;
  final bool fullscreen;
  final bool showStatsOverlay;
  final bool persistStatsOverlay;
  final int? activeTextureId;
  final ConnectErrorReport? pendingError;
  final ToastMessage? latestToast;
  final Map<String, RemoteSessionState> sessionOverrides;

  DeviceEntry? get selectedDevice {
    final devices = snapshot.unifiedDevices;
    if (devices.isEmpty) return null;
    if (selectedDeviceId != null) {
      for (final d in devices) {
        if (d.id == selectedDeviceId) return d;
      }
    }
    return devices.first;
  }

  RemoteSessionState? get activeSession => _resolveActiveSession();

  // Input routing only uses the session ID, status and view-only flags, which
  // the native row owns. Don't copy UI preferences per input event. Keep the
  // same fallback when no native row exists (mobile or a pending desktop row).
  RemoteSessionState? get _activeInputSession =>
      _resolveActiveSession(mergeUiOverrides: false);

  RemoteSessionState? _resolveActiveSession({bool mergeUiOverrides = true}) {
    final id = activeSessionId;
    if (id == null) return null;
    for (final s in snapshot.sessions) {
      if (s.remoteId == id) {
        if (!mergeUiOverrides) return s;
        final ov = sessionOverrides[id];
        if (ov == null) return s;
        return s.copyWith(
          cursorMode: ov.cursorMode,
          useMacShortcuts: ov.useMacShortcuts,
          autoLockScreen: ov.autoLockScreen,
          resolutionMode: ov.resolutionMode,
          selectedResolution: ov.selectedResolution,
          displayScalePercent: ov.displayScalePercent,
          hdrEnabled: ov.hdrEnabled,
          autoUnlockHost: ov.autoUnlockHost,
          twoFactorUnlock: ov.twoFactorUnlock,
          restoreHostAudioOnExit: ov.restoreHostAudioOnExit,
          sendSystemShortcuts: ov.sendSystemShortcuts,
          microphoneEnabled: ov.microphoneEnabled,
        );
      }
    }
    return sessionOverrides[id];
  }

  FarlinkAppState withDesktopSnapshot(
    CoreSnapshot next, {
    required bool userNavigated,
  }) {
    final autoDeviceDetail =
        !userNavigated && section == HomeSection.deviceDetail;
    final firstId = selectedDeviceId == null || autoDeviceDetail
        ? next.firstUnifiedDeviceId
        : null;
    var nextSection = section;
    if (!userNavigated) {
      if (selectedDeviceId == null && firstId != null) {
        nextSection = HomeSection.deviceDetail;
      } else if (autoDeviceDetail && firstId == null) {
        nextSection = HomeSection.remoteAssist;
      }
    }
    return copyWith(
      snapshot: next,
      selectedDeviceId: selectedDeviceId ?? firstId,
      section: nextSection,
    );
  }

  FarlinkAppState copyWith({
    CoreSnapshot? snapshot,
    HomeSection? section,
    int? settingsTab,
    String? selectedDeviceId,
    bool? myDevicesExpanded,
    bool? remoteAssistExpanded,
    bool? addDeviceBannerDismissed,
    int? verifyModeIndex,
    Set<String>? favoriteDeviceIds,
    Map<String, List<QuickLaunchItem>>? quickLaunchByDevice,
    FarlinkThemeMode? themeMode,
    FarlinkAccent? accentColor,
    Map<int, int>? qualityTierBitratesMbps,
    String? activeSessionId,
    bool clearActiveSession = false,
    bool? smallWindowMode,
    double? smallWindowOpacity,
    bool? fullscreen,
    bool? showStatsOverlay,
    bool? persistStatsOverlay,
    int? activeTextureId,
    bool clearTextureId = false,
    ConnectErrorReport? pendingError,
    bool clearError = false,
    ToastMessage? latestToast,
    Map<String, RemoteSessionState>? sessionOverrides,
  }) {
    return FarlinkAppState(
      snapshot: snapshot ?? this.snapshot,
      section: section ?? this.section,
      settingsTab: settingsTab ?? this.settingsTab,
      selectedDeviceId: selectedDeviceId ?? this.selectedDeviceId,
      myDevicesExpanded: myDevicesExpanded ?? this.myDevicesExpanded,
      remoteAssistExpanded: remoteAssistExpanded ?? this.remoteAssistExpanded,
      addDeviceBannerDismissed:
          addDeviceBannerDismissed ?? this.addDeviceBannerDismissed,
      verifyModeIndex: verifyModeIndex ?? this.verifyModeIndex,
      favoriteDeviceIds: favoriteDeviceIds ?? this.favoriteDeviceIds,
      quickLaunchByDevice: quickLaunchByDevice ?? this.quickLaunchByDevice,
      themeMode: themeMode ?? this.themeMode,
      accentColor: accentColor ?? this.accentColor,
      qualityTierBitratesMbps:
          qualityTierBitratesMbps ?? this.qualityTierBitratesMbps,
      activeSessionId: clearActiveSession
          ? null
          : (activeSessionId ?? this.activeSessionId),
      smallWindowMode: smallWindowMode ?? this.smallWindowMode,
      smallWindowOpacity: smallWindowOpacity ?? this.smallWindowOpacity,
      fullscreen: fullscreen ?? this.fullscreen,
      showStatsOverlay: showStatsOverlay ?? this.showStatsOverlay,
      persistStatsOverlay: persistStatsOverlay ?? this.persistStatsOverlay,
      activeTextureId: clearTextureId
          ? null
          : (activeTextureId ?? this.activeTextureId),
      pendingError: clearError ? null : (pendingError ?? this.pendingError),
      latestToast: latestToast ?? this.latestToast,
      sessionOverrides: sessionOverrides ?? this.sessionOverrides,
    );
  }
}

class FarlinkController extends StateNotifier<FarlinkAppState> {
  FarlinkController({
    bool autoStartCore = true,
    @visibleForTesting String? mobilePlatformForTesting,
  }) : assert(
         mobilePlatformForTesting == null ||
             mobilePlatformForTesting == 'android' ||
             mobilePlatformForTesting == 'ios',
       ),
       _mobilePlatform =
           mobilePlatformForTesting ??
           (FarlinkNativeBridge.isMobile
               ? (Platform.isAndroid ? 'android' : 'ios')
               : null),
       super(const FarlinkAppState()) {
    if (autoStartCore) {
      if (_mobilePlatform != null) {
        FarlinkNativeBridge.setMobileEventHandler(_onMobileEvent);
        unawaited(_startMobile());
      } else {
        _initCore();
      }
    }
  }

  FarlinkCoreFfi? _ffi;
  Timer? _tickTimer;
  int _lastVersion = -1;
  int _toastSeq = 0;
  bool _userNavigated = false;

  final String? _mobilePlatform;
  bool _mobileReady = false;
  int _nextAttempt = 0;
  int? _mobileAttempt;
  String _mobileHost = '';
  int _mobilePort = 0;
  String _mobileSignal = 'connecting';
  String _mobileDeviceId = '';
  final _pressedKeys = <int>{};
  final _pressedButtons = <int>{};
  double _pointerX = 0;
  double _pointerY = 0;

  bool get hasLiveCore => _ffi != null || _mobileReady;

  Future<void> _startMobile() async {
    try {
      final settings = await FarlinkNativeBridge.startMobile();
      if (!mounted) return;
      _mobileHost = settings['host'] as String? ?? '';
      _mobilePort = (settings['port'] as num?)?.toInt() ?? 0;
      _mobileReady = true;
      _publishMobileLocal();
    } catch (_) {
      if (mounted) _publishMobileLocal(error: '无法初始化远控核心');
    }
  }

  void _publishMobileLocal({String error = ''}) {
    state = state.copyWith(
      snapshot: CoreSnapshot(
        coreLoaded: _mobileReady,
        coreError: error,
        local: LocalDeviceState(
          platform: _mobilePlatform ?? 'ios',
          deviceId: _mobileDeviceId,
          signalStatus: _mobileSignal,
          signalConnected: _mobileSignal == 'connected',
          selfHosted: _mobileHost.isNotEmpty,
          serverHost: _mobileHost,
          serverPort: _mobilePort,
          lanAvailable: _mobileReady,
        ),
      ),
    );
  }

  void _onMobileEvent(String method, Map<String, dynamic> args) {
    if (!mounted) return;
    if (method == 'mobileSignal') {
      _mobileSignal = args['status'] as String? ?? 'closed';
      _mobileDeviceId = args['deviceId'] as String? ?? '';
      _publishMobileLocal();
      return;
    }
    final attempt = _mobileAttempt;
    if (method != 'mobileSession' ||
        attempt == null ||
        args['attempt'] != attempt) {
      return;
    }
    final session = state.activeSession;
    if (session == null) return;
    // These exact native notices repeat even when their displayed values
    // haven't changed. Don't suppress connection events or mixed payloads.
    final repeatedPrivacy =
        _mobilePlatform == 'android' &&
        args.length == 3 &&
        args['privacyAvailable'] == session.privacyAvailable &&
        args['privacyActive'] == session.privacyActive;
    final repeatedFps =
        _mobilePlatform == 'ios' &&
        args.length == 2 &&
        args['fps'] == session.fps;
    if (repeatedPrivacy || repeatedFps) return;
    final status = args['status'] as String?;
    final name = (args['displayName'] as String?)?.trim() ?? '';
    if (status == 'closed' || status == 'disconnected' || status == 'failed') {
      _pressedKeys.clear();
      _pressedButtons.clear();
    }
    _updateSessionOverride(
      session.remoteId,
      (s) => s.copyWith(
        status: status,
        displayName: name.isEmpty ? null : name,
        traversal: args['traversal'] as String?,
        width: (args['width'] as num?)?.toInt(),
        height: (args['height'] as num?)?.toInt(),
        displayCount: (args['displayCount'] as num?)?.toInt(),
        platform: args['platform'] as String?,
        credentialRejected: args['credentialRejected'] as bool?,
        privacyAvailable: args['privacyAvailable'] as bool?,
        privacyActive: args['privacyActive'] as bool?,
        fps: (args['fps'] as num?)?.toInt(),
        network: args.containsKey('rtt_ms')
            ? SessionNetworkStats.fromJson(args)
            : null,
      ),
    );
  }

  Future<void> _connectMobile({
    String host = '',
    int port = 0,
    String remoteId = '',
    required String password,
    required bool rememberPassword,
    required bool viewOnly,
  }) async {
    if (!_mobileReady || _mobileAttempt != null) return;
    final attempt = ++_nextAttempt;
    _mobileAttempt = attempt;
    final id = host.isEmpty ? remoteId : 'lan/$attempt';
    final session = RemoteSessionState(
      remoteId: id,
      displayName: host.isEmpty
          ? remoteId
          : host.contains(':')
          ? '[$host]:$port'
          : '$host:$port',
      lanAddress: host,
      lanPort: port,
      watchOnly: viewOnly,
      viewOnlyLocked: viewOnly,
      qualityPreset: 2,
      audioMuted: true,
    );
    state = state.copyWith(
      activeSessionId: id,
      clearError: true,
      clearTextureId: true,
      sessionOverrides: {id: session},
    );
    try {
      final texture = await FarlinkNativeBridge.connectMobile(
        attempt: attempt,
        host: host,
        port: port,
        remoteId: remoteId,
        password: password,
        viewOnly: viewOnly,
        rememberPassword: rememberPassword,
      );
      if (mounted && _mobileAttempt == attempt) {
        state = state.copyWith(activeTextureId: texture);
      }
    } catch (_) {
      if (mounted && _mobileAttempt == attempt) {
        _updateSessionOverride(id, (s) => s.copyWith(status: 'failed'));
      }
    }
  }

  Future<bool> _runMobileCommand(
    int attempt,
    String action,
    Map<String, dynamic> args,
  ) async {
    try {
      return await FarlinkNativeBridge.mobileCommand(attempt, action, args);
    } catch (_) {
      return false;
    }
  }

  Future<void> _mobileSetting(
    RemoteSessionState session,
    String action,
    Map<String, dynamic> args,
    RemoteSessionState Function(RemoteSessionState) update,
  ) async {
    final attempt = _mobileAttempt;
    if (attempt == null || !session.isConnected) return;
    final applied = await _runMobileCommand(attempt, action, args);
    if (!mounted || attempt != _mobileAttempt) return;
    if (applied) {
      _updateSessionOverride(session.remoteId, update);
    } else {
      emitToast('无法应用此会话设置', isError: true);
    }
  }

  void _initCore() {
    try {
      final ffi = FarlinkCoreFfi.load();
      final rc = ffi.start();
      if (rc != 0) {
        state = state.copyWith(
          snapshot: CoreSnapshot(
            coreLoaded: false,
            coreError: '核心引擎启动失败 (code=$rc)',
          ),
        );
        ffi.dispose();
        return;
      }
      _ffi = ffi;
      _pullSnapshot(force: true);
      _tickTimer = Timer.periodic(
        const Duration(milliseconds: 60),
        (_) => _onTick(),
      );
    } catch (e) {
      state = state.copyWith(
        snapshot: CoreSnapshot(coreLoaded: false, coreError: '$e'),
      );
    }
  }

  void _onTick() {
    final ffi = _ffi;
    if (ffi == null) return;
    ffi.tick(lanVisible: state.section == HomeSection.allDevices);
    _pullSnapshot(force: false);
  }

  void _pullSnapshot({required bool force}) {
    final ffi = _ffi;
    if (ffi == null) return;
    final ver = ffi.stateVersion();
    if (!force && ver == _lastVersion) return;
    _lastVersion = ver;
    final raw = ffi.snapshotJson();
    if (raw.isEmpty || raw == '{}') return;
    try {
      final next = CoreSnapshot.fromJsonString(raw);
      final activeId = state.activeSessionId;
      if (activeId != null &&
          next.sessions.any((s) => s.remoteId == activeId && s.isFailed)) {
        _pressedButtons.clear();
        _pressedKeys.clear();
      }
      state = state.withDesktopSnapshot(next, userNavigated: _userNavigated);
    } catch (_) {}
  }

  void emitToast(String title, {String? detail, bool isError = false}) {
    state = state.copyWith(
      latestToast: ToastMessage(
        id: ++_toastSeq,
        title: title,
        detail: detail,
        isError: isError,
      ),
    );
  }

  // --- Navigation & Home UI state ---

  void selectDevice(String deviceId) {
    _userNavigated = true;
    state = state.copyWith(
      section: HomeSection.deviceDetail,
      selectedDeviceId: deviceId,
    );
  }

  void selectSection(HomeSection section) {
    _userNavigated = true;
    state = state.copyWith(section: section);
  }

  void openSettings({int tab = 0}) {
    _userNavigated = true;
    state = state.copyWith(section: HomeSection.settings, settingsTab: tab);
  }

  void setSettingsTab(int tab) {
    state = state.copyWith(settingsTab: tab);
  }

  void toggleMyDevicesExpanded() {
    state = state.copyWith(myDevicesExpanded: !state.myDevicesExpanded);
  }

  void toggleRemoteAssistExpanded() {
    state = state.copyWith(remoteAssistExpanded: !state.remoteAssistExpanded);
  }

  void dismissAddDeviceBanner() {
    state = state.copyWith(addDeviceBannerDismissed: true);
  }

  void setAllowRemoteAssist(bool enabled) {
    final rc =
        _ffi?.updateSettingsJson(
          jsonEncode({'allow_remote_assist': enabled}),
        ) ??
        -1;
    if (rc != 0) {
      emitToast('未能更改远程协助设置', isError: true);
      return;
    }
    _pullSnapshot(force: true);
    emitToast(enabled ? '已允许远程协助' : '已关闭远程协助');
  }

  void setVerifyMode(int idx) {
    state = state.copyWith(verifyModeIndex: idx);
  }

  void toggleFavorite(String deviceId) {
    final next = Set<String>.from(state.favoriteDeviceIds);
    final added = next.add(deviceId);
    if (!added) next.remove(deviceId);
    state = state.copyWith(favoriteDeviceIds: next);
    emitToast(added ? '已添加到收藏设备' : '已取消收藏');
  }

  void addQuickLaunch(String deviceId, String title, String command) {
    final map = Map<String, List<QuickLaunchItem>>.from(
      state.quickLaunchByDevice,
    );
    final existing = List<QuickLaunchItem>.from(map[deviceId] ?? const []);
    existing.add(
      QuickLaunchItem(
        id: '${DateTime.now().microsecondsSinceEpoch}',
        title: title,
        command: command,
      ),
    );
    map[deviceId] = existing;
    state = state.copyWith(quickLaunchByDevice: map);
    emitToast('已添加快速启动项「$title」');
  }

  void removeQuickLaunch(String deviceId, String itemId) {
    final map = Map<String, List<QuickLaunchItem>>.from(
      state.quickLaunchByDevice,
    );
    final existing = List<QuickLaunchItem>.from(map[deviceId] ?? const [])
      ..removeWhere((e) => e.id == itemId);
    map[deviceId] = existing;
    state = state.copyWith(quickLaunchByDevice: map);
  }

  void cycleThemeMode() {
    final next = switch (state.themeMode) {
      FarlinkThemeMode.light => FarlinkThemeMode.dark,
      FarlinkThemeMode.dark => FarlinkThemeMode.system,
      FarlinkThemeMode.system => FarlinkThemeMode.light,
    };
    state = state.copyWith(themeMode: next);
  }

  // TODO(backend): persist theme_mode and accent_color via updateSettingsJson.
  void setThemeMode(FarlinkThemeMode mode) {
    if (state.themeMode != mode) {
      state = state.copyWith(themeMode: mode);
    }
  }

  void setAccentColor(FarlinkAccent accent) {
    if (state.accentColor != accent) {
      state = state.copyWith(accentColor: accent);
    }
  }

  void clearError() {
    state = state.copyWith(clearError: true);
  }

  // --- Core connection & device commands ---

  Future<void> connectById({
    required String remoteId,
    required String password,
    bool rememberPassword = false,
    bool viewOnly = false,
  }) async {
    final cleaned = remoteId.replaceAll(' ', '').trim();
    if (cleaned.isEmpty) return;
    if (state.mobileViewer) {
      await _connectMobile(
        remoteId: cleaned,
        password: password,
        rememberPassword: rememberPassword,
        viewOnly: viewOnly,
      );
      return;
    }

    final ffi = _ffi;
    if (ffi == null) {
      state = state.copyWith(
        pendingError: ConnectErrorReport.forFailure(
          targetId: cleaned,
          credentialRejected: false,
          signalConnected: false,
          isLan: false,
        ),
      );
      return;
    }

    final rc = ffi.connect(
      remoteId: cleaned,
      password: password,
      rememberPassword: rememberPassword,
      viewOnly: viewOnly,
    );
    if (rc != 0) {
      state = state.copyWith(
        pendingError: ConnectErrorReport.forFailure(
          targetId: cleaned,
          credentialRejected: false,
          signalConnected: state.snapshot.local.signalConnected,
          isLan: false,
        ),
      );
      return;
    }

    await _activateSession(
      ffi,
      cleaned,
      displayName: cleaned,
      watchOnly: viewOnly,
      viewOnlyLocked: viewOnly,
    );
    if (mounted && state.activeSessionId == cleaned) emitToast('正在连接 $cleaned');
  }

  Future<void> _activateSession(
    FarlinkCoreFfi ffi,
    String sessionId, {
    required String displayName,
    required bool watchOnly,
    bool viewOnlyLocked = false,
  }) async {
    final overrides = Map<String, RemoteSessionState>.from(
      state.sessionOverrides,
    );
    overrides[sessionId] = RemoteSessionState(
      remoteId: sessionId,
      displayName: displayName,
      watchOnly: watchOnly,
      viewOnlyLocked: viewOnlyLocked,
    );
    state = state.copyWith(
      activeSessionId: sessionId,
      clearTextureId: true,
      sessionOverrides: overrides,
      clearError: true,
    );
    final handle = ffi.rawHandle;
    if (handle != null) {
      try {
        final texture = await FarlinkNativeBridge.registerVideoTexture(
          remoteId: sessionId,
          coreHandleAddress: handle.address,
          videoCallbackSetterAddress: ffi.videoCallbackSetterAddress,
        );
        if (!mounted || state.activeSessionId != sessionId) {
          await FarlinkNativeBridge.unregisterVideoTexture(sessionId);
          return;
        }
        if (texture == null) throw StateError('No video texture');
        state = state.copyWith(activeTextureId: texture);
      } catch (_) {
        if (mounted && state.activeSessionId == sessionId) {
          await disconnectActiveSession();
          if (mounted) emitToast('无法初始化远控画面', isError: true);
        }
        return;
      }
    }
    _pullSnapshot(force: true);
  }

  Future<void> connectLan({
    required String address,
    required int port,
    required String password,
    bool rememberPassword = false,
    String savedDeviceId = '',
    bool viewOnly = false,
  }) async {
    final host = address.trim();
    if (host.isEmpty || port <= 0 || port > 65535) return;
    if (state.mobileViewer) {
      await _connectMobile(
        host: host,
        port: port,
        password: password,
        rememberPassword: rememberPassword,
        viewOnly: viewOnly,
      );
      return;
    }
    final endpoint = host.contains(':') ? '[$host]:$port' : '$host:$port';

    final ffi = _ffi;
    if (ffi == null) {
      state = state.copyWith(
        pendingError: ConnectErrorReport.forFailure(
          targetId: endpoint,
          credentialRejected: false,
          signalConnected: false,
          isLan: true,
        ),
      );
      return;
    }

    final sessionId = ffi.connectLan(
      address: host,
      port: port,
      password: password,
      rememberPassword: rememberPassword,
      savedDeviceId: savedDeviceId,
      viewOnly: viewOnly,
    );
    if (sessionId == null) {
      state = state.copyWith(
        pendingError: ConnectErrorReport.forFailure(
          targetId: endpoint,
          credentialRejected: false,
          signalConnected: true,
          isLan: true,
        ),
      );
      return;
    }
    await _activateSession(
      ffi,
      sessionId,
      displayName: endpoint,
      watchOnly: viewOnly,
      viewOnlyLocked: viewOnly,
    );
  }

  Future<void> disconnectActiveSession() async {
    final id = state.activeSessionId;
    if (id == null) return;
    releaseSessionInput();
    final attempt = _mobileAttempt;
    _mobileAttempt = null;
    if (attempt != null) {
      try {
        await FarlinkNativeBridge.disconnectMobile(attempt);
      } catch (_) {
        if (mounted) emitToast('无法关闭远控会话', isError: true);
      }
    } else if (!state.mobileViewer) {
      _ffi?.disconnect(id);
      await FarlinkNativeBridge.unregisterVideoTexture(id);
    }
    // The same peer ID can belong to another mobile attempt by the time
    // this close is acknowledged. Only the retiring attempt may clear it.
    if (!mounted ||
        state.activeSessionId != id ||
        (attempt != null && _nextAttempt != attempt)) {
      return;
    }
    if (state.smallWindowMode) {
      await setSmallWindowMode(false);
    }
    if (state.fullscreen) {
      await setFullscreen(false);
    }
    final overrides = Map<String, RemoteSessionState>.from(
      state.sessionOverrides,
    )..remove(id);
    state = state.copyWith(
      clearActiveSession: true,
      clearTextureId: true,
      sessionOverrides: overrides,
      smallWindowMode: false,
      fullscreen: false,
      showStatsOverlay: state.persistStatsOverlay,
    );
    emitToast('会话已断开');
    _pullSnapshot(force: true);
  }

  void reconnectSignal() {
    if (state.mobileViewer) {
      unawaited(_configureMobile(_mobileHost, _mobilePort));
      return;
    }
    _ffi?.reconnectSignal();
    emitToast('正在重连信令服务器');
    _pullSnapshot(force: true);
  }

  void renameDevice(String remoteId, String alias) {
    final rc = _ffi?.renameDevice(remoteId, alias.trim()) ?? -1;
    if (rc == 0) {
      emitToast('设备备注已更新');
      _pullSnapshot(force: true);
    }
  }

  void deleteDevice(String remoteId) {
    final rc = _ffi?.deleteDevice(remoteId) ?? -1;
    if (rc == 0) {
      emitToast('已删除设备记录');
      _pullSnapshot(force: true);
    }
  }

  void wakeDevice(String wakeMac) {
    final rc = _ffi?.wakeDevice(wakeMac) ?? -1;
    if (rc == 0) {
      emitToast('已发送远程开机包', detail: wakeMac);
    } else {
      emitToast('远程开机发送失败', isError: true);
    }
  }

  void accountLogin(String username, String password, String totp) {
    _ffi?.accountLogin(username.trim(), password, totp.trim());
    _pullSnapshot(force: true);
  }

  void accountRegister(String invite, String username, String password) {
    _ffi?.accountRegister(invite.trim(), username.trim(), password);
    _pullSnapshot(force: true);
  }

  void accountSync() {
    _ffi?.accountSync();
    emitToast('正在同步账号设备');
    _pullSnapshot(force: true);
  }

  void accountLogout() {
    _ffi?.accountLogout();
    emitToast('已退出账号');
    _pullSnapshot(force: true);
  }

  void accountRevokeDevice(String deviceId) {
    _ffi?.accountRevokeDevice(deviceId);
    emitToast('已移除账号设备');
    _pullSnapshot(force: true);
  }

  void removeTrustedDevice(String publicKey) {
    final rc = sendLocalTrustRemoval(publicKey);
    // The local record can change before shared publication fails. Let the
    // snapshot display the authoritative list even when the result is unclear.
    _pullSnapshot(force: true);
    emitToast(rc == 0 ? '已移除本机信任记录' : '未能确认是否已移除本机信任记录', isError: rc != 0);
  }

  @protected
  int? sendLocalTrustRemoval(String publicKey) =>
      _ffi?.removeTrustedDevice(publicKey);

  void setTrustedOnly(bool enabled) {
    final rc = saveTrustedOnlyPreference(enabled);
    _pullSnapshot(force: true);
    emitToast(rc == 0 ? '已保存本机受信任设备设置' : '未能保存本机受信任设备设置', isError: rc != 0);
  }

  @protected
  int? saveTrustedOnlyPreference(bool enabled) => _ffi?.setTrustedOnly(enabled);

  void openPermissionSettings(int kind) {
    _ffi?.openPermissionSettings(kind);
  }

  /// First-use only. A guarded native operation rechecks eligibility at the
  /// write boundary, including incoming sessions not in the Flutter snapshot.
  Future<bool> bindSignalingServer(SignalingBinding endpoint) async {
    final snapshot = state.snapshot;
    final local = snapshot.local;
    if (!snapshot.canBindSignalingServer || state.mobileViewer) {
      emitToast('此客户端不支持快捷绑定，请使用手动设置', isError: true);
      return false;
    }
    if (local.selfHosted &&
        local.serverHost == endpoint.serverHost &&
        local.serverPort == endpoint.port) {
      emitToast('已绑定此服务器，无需重新连接');
      return true;
    }
    if (local.serverHost.isNotEmpty || local.selfHosted) {
      emitToast('已有服务器配置，快捷绑定不会覆盖它', isError: true);
      return false;
    }
    if (snapshot.account.signedIn ||
        snapshot.account.busy ||
        snapshot.account.totpRequired) {
      emitToast('请在账号操作结束并退出账号后绑定', isError: true);
      return false;
    }
    if (snapshot.sessions.any((s) => !s.isFailed) ||
        state.activeSession?.isFailed == false) {
      emitToast('请在远控会话结束后绑定', isError: true);
      return false;
    }
    return updateSettings({
      'bind_signaling_server': {
        'host': endpoint.serverHost,
        'port': endpoint.port,
      },
    });
  }

  Future<bool> setShareLanWakeMac(bool enabled) async {
    final snapshot = state.snapshot;
    if (state.mobileViewer ||
        !snapshot.coreLoaded ||
        snapshot.local.shareLanWakeMac == null) {
      return false;
    }
    return updateSettings({'share_lan_wake_mac': enabled});
  }

  bool setSaveRemotePreviews(bool enabled) {
    if (state.configuredSaveRemotePreviews == null) return false;
    _pullSnapshot(force: true);
    final saved = state.configuredSaveRemotePreviews;
    if (saved == null) return false;
    if (saved == enabled) return true;

    final rc = sendSaveRemotePreviewsRequest(enabled);
    if (rc != 0) {
      emitToast('无法保存预览图设置', isError: true);
      return false;
    }
    // The native return code alone cannot prove support or persistence.
    _pullSnapshot(force: true);
    if (state.configuredSaveRemotePreviews != enabled) {
      emitToast('桌面核心未确认保存预览图设置', isError: true);
      return false;
    }
    emitToast('已保存预览图设置');
    return true;
  }

  @protected
  int? sendSaveRemotePreviewsRequest(bool enabled) => _ffi?.updateSettingsJson(
    jsonEncode({'save_remote_previews': enabled}),
  );

  Future<bool> updateSettings(Map<String, dynamic> patch) async {
    if (state.mobileViewer) {
      return _configureMobile(
        patch['self_hosted'] == true ? patch['server_host'] as String : '',
        patch['server_port'] as int,
      );
    }
    final rc = _ffi?.updateSettingsJson(jsonEncode(patch)) ?? -1;
    if (rc != 0) {
      emitToast(
        rc == -3 && patch.containsKey('bind_signaling_server')
            ? '当前有会话、账号或已保存的服务器身份，无法快捷绑定'
            : '无法保存设置',
        isError: true,
      );
      return false;
    }
    emitToast('设置已保存');
    _pullSnapshot(force: true);
    return true;
  }

  Future<bool> _configureMobile(String host, int port) async {
    var ok = false;
    try {
      ok = await FarlinkNativeBridge.configureMobile(host, port);
    } catch (_) {}
    if (!mounted) return false;
    if (!ok) {
      emitToast('无法应用信令服务器设置', isError: true);
      return false;
    }
    _mobileHost = host;
    _mobilePort = port;
    _publishMobileLocal();
    emitToast('设置已保存');
    return true;
  }

  ReceiveDirectoryResult saveReceiveDirectory(
    String path, {
    required String expected,
  }) {
    if (state.configuredReceiveDirectory == null) {
      return ReceiveDirectoryResult.unavailable;
    }
    _pullSnapshot(force: true);
    final current = state.configuredReceiveDirectory;
    if (current == null) return ReceiveDirectoryResult.unavailable;
    if (current != expected) return ReceiveDirectoryResult.changed;
    if (current == path) return ReceiveDirectoryResult.saved;

    final rc = sendReceiveDirectoryRequest(path);
    if (rc == null) return ReceiveDirectoryResult.unavailable;
    if (rc == -2) return ReceiveDirectoryResult.invalidDirectory;
    if (rc != 0) return ReceiveDirectoryResult.rejected;
    // Do not use updateSettings' generic success toast: older ABIs can return 0
    // for an unrecognized field. Show success only after the core reports it.
    _pullSnapshot(force: true);
    return state.configuredReceiveDirectory == path
        ? ReceiveDirectoryResult.saved
        : ReceiveDirectoryResult.unconfirmed;
  }

  @protected
  int? sendReceiveDirectoryRequest(String path) =>
      _ffi?.updateSettingsJson(jsonEncode({'file_transfer_save_path': path}));

  // --- Session Control Center operations ---

  void setSessionQuality({
    int? qualityPreset,
    int? targetFps,
    int? bitrateCapBps,
    bool? trueColor,
    bool? customBitrate,
  }) {
    final s = state.activeSession;
    if (s == null) return;
    if (state.mobileViewer) {
      unawaited(
        _mobileSetting(
          s,
          'quality',
          {
            if (qualityPreset != null) 'preset': qualityPreset,
            if (targetFps != null) 'fps': targetFps,
            if (bitrateCapBps != null) 'bitrate': bitrateCapBps,
            if (trueColor != null) 'trueColor': trueColor,
          },
          (cur) =>
              cur.copyWith(qualityPreset: qualityPreset, targetFps: targetFps),
        ),
      );
      return;
    }
    final rc = sendSessionQualityRequest(
      remoteId: s.remoteId,
      qualityPreset: qualityPreset ?? -1,
      targetFps: targetFps ?? -1,
      bitrateCapBps: bitrateCapBps ?? -1,
      trueColor: trueColor == null ? -1 : (trueColor ? 1 : 0),
    );
    if (rc != null && rc != 0) {
      // The core also uses -2 for invalid quality/FPS, so only identify a
      // true-color rejection when no other setting was sent.
      final trueColorOnly =
          trueColor != null &&
          qualityPreset == null &&
          targetFps == null &&
          bitrateCapBps == null;
      emitToast(
        rc == -2 && trueColorOnly ? '当前连接不能切换真彩，此次未保存' : '无法应用画质设置',
        isError: true,
      );
      return;
    }
    _updateSessionOverride(
      s.remoteId,
      (cur) => cur.copyWith(
        qualityPreset: qualityPreset,
        targetFps: targetFps,
        bitrateCapBps: bitrateCapBps,
        customBitrateEnabled: customBitrate ??
            (bitrateCapBps != null
                ? bitrateCapBps > 0
                : cur.customBitrateEnabled),
        customBitrateMbps: bitrateCapBps != null && bitrateCapBps > 0
            ? (bitrateCapBps ~/ 1000000).clamp(1, 500)
            : cur.customBitrateMbps,
        trueColor: trueColor,
      ),
    );
    if (_ffi != null) _pullSnapshot(force: true);
  }

  @protected
  int? sendSessionQualityRequest({
    required String remoteId,
    required int qualityPreset,
    required int targetFps,
    required int bitrateCapBps,
    required int trueColor,
  }) => _ffi?.sessionSetQuality(
    remoteId: remoteId,
    qualityPreset: qualityPreset,
    targetFps: targetFps,
    bitrateCapBps: bitrateCapBps,
    trueColor: trueColor,
  );

  // TODO(backend): persist quality_tier_bitrates_mbps via updateSettingsJson.
  void setQualityTierBitrates(Map<int, int> tiers) {
    final next = <int, int>{};
    for (final entry in kDefaultQualityTierBitratesMbps.entries) {
      next[entry.key] = (tiers[entry.key] ?? entry.value).clamp(1, 500);
    }
    state = state.copyWith(qualityTierBitratesMbps: Map.unmodifiable(next));
    final s = state.activeSession;
    if (s != null && !s.customBitrateEnabled && s.bitrateCapBps > 0) {
      final tierMbps = next[s.qualityPreset];
      if (tierMbps != null) {
        setSessionQuality(
          qualityPreset: s.qualityPreset,
          bitrateCapBps: tierMbps * 1000000,
          customBitrate: false,
        );
      }
    }
    emitToast('已更新画质档位码率');
  }

  void selectSessionDisplay(int index) {
    final s = state.activeSession;
    if (s == null) return;
    if (state.mobileViewer) {
      unawaited(
        _mobileSetting(s, 'display', {
          'index': index,
        }, (cur) => cur.copyWith(selectedDisplay: index)),
      );
      return;
    }
    final rc = _ffi?.sessionSelectDisplay(s.remoteId, index);
    if (rc != null && rc != 0) {
      emitToast('无法切换显示屏', isError: true);
      return;
    }
    _updateSessionOverride(
      s.remoteId,
      (cur) => cur.copyWith(selectedDisplay: index),
    );
    if (_ffi != null) _pullSnapshot(force: true);
    emitToast('已切换至显示器 ${index + 1}');
  }

  void setWatchOnly(bool watchOnly) {
    final s = state.activeSession;
    if (s == null || s.viewOnlyLocked) return;
    if (watchOnly) releaseSessionInput();
    if (state.mobileViewer) {
      unawaited(
        _mobileSetting(s, 'watchOnly', {
          'enabled': watchOnly,
        }, (cur) => cur.copyWith(watchOnly: watchOnly)),
      );
      return;
    }
    _ffi?.sessionSetWatchOnly(s.remoteId, watchOnly);
    _updateSessionOverride(
      s.remoteId,
      (cur) => cur.copyWith(watchOnly: watchOnly),
    );
    emitToast(watchOnly ? '已切换至观看模式' : '已返回操作模式');
  }

  void setCursorMode(int mode) {
    final s = state.activeSession;
    if (s == null) return;
    _ffi?.sessionSetCursorMode(s.remoteId, mode);
    _updateSessionOverride(s.remoteId, (cur) => cur.copyWith(cursorMode: mode));
  }

  void setGameMouse(bool enabled) {
    final s = state.activeSession;
    if (s == null) return;
    _ffi?.sessionSetGameMouse(s.remoteId, enabled);
    _updateSessionOverride(
      s.remoteId,
      (cur) => cur.copyWith(gameMouseActive: enabled),
    );
    emitToast(enabled ? '已开启游戏鼠标模式' : '已关闭游戏鼠标模式');
  }

  void setAudioMuted(bool muted) {
    final s = state.activeSession;
    if (s == null) return;
    if (state.mobileViewer) {
      unawaited(
        _mobileSetting(s, 'audio', {
          'enabled': !muted,
        }, (cur) => cur.copyWith(audioMuted: muted)),
      );
      return;
    }
    _ffi?.sessionSetAudioMuted(s.remoteId, muted);
    _updateSessionOverride(
      s.remoteId,
      (cur) => cur.copyWith(audioMuted: muted),
    );
  }

  void setVolumePercent(int percent) {
    final s = state.activeSession;
    if (s == null) return;
    final value = percent.clamp(0, 100);
    if (_ffi?.sessionSetVolume(s.remoteId, value) case final int rc
        when rc != 0) {
      emitToast('无法更改远端音量', isError: true);
      return;
    }
    _updateSessionOverride(
      s.remoteId,
      (cur) => cur.copyWith(volumePercent: value),
    );
    if (_ffi != null) _pullSnapshot(force: true);
  }

  void setHostMute(bool muted) {
    final s = state.activeSession;
    if (s == null) return;
    final ffi = _ffi;
    if (ffi == null ||
        !s.canRequestHostMute(
          desktopCoreLoaded: state.snapshot.coreLoaded && !state.mobileViewer,
        )) {
      emitToast('当前会话不支持请求被控端静音', isError: true);
      return;
    }
    if (ffi.sessionSetHostMute(s.remoteId, muted) != 0) {
      emitToast('无法发送被控端静音请求', isError: true);
      return;
    }
    // The peer does not acknowledge the audio device state. Reflect only the
    // request published by the core, never an optimistic or confirmed mute.
    _pullSnapshot(force: true);
  }

  void setPrivacyScreen(bool enabled) {
    final s = state.activeSession;
    if (s == null) return;
    if (!s.canRequestPrivacy(coreLoaded: state.snapshot.coreLoaded)) {
      emitToast('当前会话不支持切换防窥模式', isError: true);
      return;
    }
    if (state.mobileViewer) {
      unawaited(
        _mobileSetting(s, 'privacy', {'enabled': enabled}, (cur) => cur),
      );
      return;
    }
    if (_ffi?.sessionSetPrivacy(s.remoteId, enabled) != 0) {
      emitToast('无法切换被控端防窥模式', isError: true);
    }
  }

  // TODO(backend): Wire auto-lock screen on disconnect to core session policy.
  void setAutoLockScreen(bool enabled) {
    final s = state.activeSession;
    if (s == null) return;
    _updateSessionOverride(
      s.remoteId,
      (cur) => cur.copyWith(autoLockScreen: enabled),
    );
  }

  // TODO(backend): Wire resolution/scale, HDR, auto-unlock,
  // 2FA, shortcut pass-through, and microphone to core/native channels.
  void updateSessionUiStub({
    int? resolutionMode,
    String? selectedResolution,
    int? displayScalePercent,
    bool? hdrEnabled,
    bool? autoUnlockHost,
    bool? twoFactorUnlock,
    bool? restoreHostAudioOnExit,
    bool? sendSystemShortcuts,
    bool? microphoneEnabled,
  }) {
    final s = state.activeSession;
    if (s == null) return;
    _updateSessionOverride(
      s.remoteId,
      (cur) => cur.copyWith(
        resolutionMode: resolutionMode,
        selectedResolution: selectedResolution,
        displayScalePercent: displayScalePercent,
        hdrEnabled: hdrEnabled,
        autoUnlockHost: autoUnlockHost,
        twoFactorUnlock: twoFactorUnlock,
        restoreHostAudioOnExit: restoreHostAudioOnExit,
        sendSystemShortcuts: sendSystemShortcuts,
        microphoneEnabled: microphoneEnabled,
      ),
    );
  }

  void toggleStatsOverlay() {
    state = state.copyWith(showStatsOverlay: !state.showStatsOverlay);
  }

  // TODO(backend): persist useNetInfo preference via updateSettingsJson.
  void togglePersistStatsOverlay() {
    final next = !state.persistStatsOverlay;
    state = state.copyWith(
      persistStatsOverlay: next,
      showStatsOverlay: next ? true : state.showStatsOverlay,
    );
    emitToast(next ? '已开启常驻显示网络状态' : '已关闭常驻显示网络状态');
  }

  Future<void> setFullscreen(bool enabled) async {
    state = state.copyWith(fullscreen: enabled);
    if (Platform.isMacOS || Platform.isWindows || Platform.isLinux) {
      try {
        await windowManager.setFullScreen(enabled);
      } catch (_) {}
    }
  }

  Future<void> setSmallWindowMode(bool enabled) async {
    state = state.copyWith(smallWindowMode: enabled);
    if (Platform.isMacOS) {
      await FarlinkNativeBridge.setSmallWindowMode(
        enabled: enabled,
        opacity: enabled ? state.smallWindowOpacity : 1.0,
      );
    } else if (Platform.isWindows || Platform.isLinux) {
      try {
        await windowManager.setAlwaysOnTop(enabled);
        await windowManager.setOpacity(
          enabled ? state.smallWindowOpacity : 1.0,
        );
        if (enabled) {
          await windowManager.setSize(const Size(440, 276));
        } else {
          await windowManager.setSize(const Size(920, 680));
        }
      } catch (_) {}
    }
  }

  Future<void> setSmallWindowOpacity(double opacity) async {
    final clamped = opacity.clamp(0.35, 1.0);
    state = state.copyWith(smallWindowOpacity: clamped);
    if (state.smallWindowMode) {
      if (Platform.isMacOS) {
        await FarlinkNativeBridge.setSmallWindowMode(
          enabled: true,
          opacity: clamped,
        );
      } else if (Platform.isWindows || Platform.isLinux) {
        try {
          await windowManager.setOpacity(clamped);
        } catch (_) {}
      }
    }
  }

  void sendMouse({
    required int actionFlag,
    required double normX,
    required double normY,
    double dx = 0,
    double dy = 0,
    double wheelY = 0,
  }) {
    final s = state._activeInputSession;
    if (s == null || !s.isConnected || s.watchOnly || s.viewOnlyLocked) return;
    _pointerX = normX;
    _pointerY = normY;
    switch (actionFlag) {
      case 1 || 3 || 5:
        _pressedButtons.add(actionFlag);
      case 2 || 4 || 6:
        if (!_pressedButtons.remove(actionFlag - 1)) return;
    }
    if (_mobileAttempt case final attempt?) {
      unawaited(
        _runMobileCommand(attempt, 'mouse', {
          'flag': actionFlag,
          'x': normX,
          'y': normY,
          'wheel': wheelY,
        }),
      );
      return;
    }
    _ffi?.sendMouse(
      remoteId: s.remoteId,
      actionFlag: actionFlag,
      normX: normX,
      normY: normY,
      dx: dx,
      dy: dy,
      wheelY: wheelY,
    );
  }

  void sendKey({required int keyCode, required bool isDown}) {
    final s = state._activeInputSession;
    if (s == null || !s.isConnected || s.watchOnly || s.viewOnlyLocked) return;
    if (isDown ? !_pressedKeys.add(keyCode) : !_pressedKeys.remove(keyCode)) {
      return;
    }
    if (_mobileAttempt case final attempt?) {
      unawaited(
        _runMobileCommand(attempt, 'key', {'code': keyCode, 'down': isDown}),
      );
    } else {
      _ffi?.sendKey(remoteId: s.remoteId, keyCode: keyCode, isDown: isDown);
    }
  }

  void sendText(String text) {
    final session = state.activeSession;
    if (session == null || session.watchOnly || session.viewOnlyLocked) return;
    unawaited(_mobileSetting(session, 'text', {'text': text}, (cur) => cur));
  }

  void releaseSessionInput() {
    if (_pressedKeys.isEmpty && _pressedButtons.isEmpty) return;
    if (_mobileAttempt case final attempt?) {
      unawaited(_runMobileCommand(attempt, 'releaseInput', const {}));
    } else if (state._activeInputSession case final session?) {
      for (final key in _pressedKeys) {
        _ffi?.sendKey(remoteId: session.remoteId, keyCode: key, isDown: false);
      }
      for (final button in _pressedButtons) {
        _ffi?.sendMouse(
          remoteId: session.remoteId,
          actionFlag: button + 1,
          normX: _pointerX,
          normY: _pointerY,
        );
      }
    }
    _pressedKeys.clear();
    _pressedButtons.clear();
  }

  String sessionNetworkSummary({
    double? avgRttMs,
    double? maxRttMs,
    String? durationText,
  }) {
    final s = state.activeSession;
    if (s == null) return '';
    final local = state.snapshot.local;
    final channel = s.secureRelayOnce || s.traversal == 'relay'
        ? '安全中转连接'
        : s.lanAddress.isNotEmpty
        ? '局域网直连'
        : (s.traversal == 'direct' ? 'P2P 直连' : '未知');
    final format = s.width > 0 && s.height > 0 ? '${s.width}×${s.height}' : '未知';
    final frames = s.fps > 0 ? '${s.fps} fps' : '未知';
    final rttNow = s.network.rttMs != null
        ? '${s.network.rttMs!.toStringAsFixed(0)} ms'
        : '未知';
    final rttAvg = avgRttMs != null ? '${avgRttMs.toStringAsFixed(0)} ms' : rttNow;
    final rttMax = maxRttMs != null ? '${maxRttMs.toStringAsFixed(0)} ms' : rttNow;
    final loss = s.network.videoLoss != null
        ? '${(s.network.videoLoss! * 100).toStringAsFixed(1)}%'
        : '0.0%';
    final bw = s.network.videoBitrateBps != null
        ? '${(s.network.videoBitrateBps! / 1000000).toStringAsFixed(1)} Mbps'
        : '未知';
    final qualityLabel = s.customBitrateEnabled
        ? '自定义 (${(s.bitrateCapBps / 1000000).round()} Mbps)'
        : switch (s.qualityPreset) {
            0 => '原画',
            1 => '超清',
            2 => '高清',
            3 => '标清',
            4 => '省流',
            _ => '自动',
          };
    final encMode = s.trueColor ? '真彩 4:4:4' : (s.hdrEnabled ? 'HDR' : '常规色彩');
    final codec = s.network.codecName ?? '未知';
    final encKind = switch (s.network.hardwareEncoder) {
      true => '硬编',
      false => '软编',
      null => '未知',
    };
    final decKind = switch (s.network.hardwareDecoder) {
      true => '硬解',
      false => '软解',
      null => '未知',
    };

    return [
      '控制端系统: ${local.platform} | 客户端系统: ${s.platform}',
      '控制端版本: ${local.version} | 客户端版本: ${s.network.remoteVersion ?? '未知'}',
      '控制端IP: ${s.network.clientIp ?? (local.lanAddress.isNotEmpty ? local.lanAddress : '未知')} | 被控端IP: ${s.network.remoteIp ?? (s.lanAddress.isNotEmpty ? s.lanAddress : '未知')}',
      '加密通道: ${s.network.encrypted == false ? '未加密' : channel} | 连接时间: ${durationText ?? '—'}',
      '网络延时: 当前 $rttNow / 平均 $rttAvg / 最高 $rttMax | 帧延时: ${s.network.frameLatencyMs != null ? '${s.network.frameLatencyMs!.toStringAsFixed(1)} ms' : '未知'}',
      '帧率: $frames | 丢包率: $loss | 带宽占用: $bw',
      '画质: $format · $qualityLabel | 编码模式: $encMode | 编解码器: $codec ($encKind/$decKind) | 采集方式: ${s.network.captureMethod ?? '未知'}',
    ].join('\n');
  }

  void _updateSessionOverride(
    String remoteId,
    RemoteSessionState Function(RemoteSessionState) transform,
  ) {
    final current = state.activeSession;
    if (current == null || current.remoteId != remoteId) return;
    final nextMap = Map<String, RemoteSessionState>.from(
      state.sessionOverrides,
    );
    final updated = transform(current);
    // A desktop override can outlive the native row during reconnect.
    // Keep the typed marker but get the reported phase only from native rows.
    nextMap[remoteId] =
        !state.mobileViewer && updated.privacyReport?.lastPhase != null
        ? updated.copyWith(retirePrivacyReport: true)
        : updated;
    state = state.copyWith(sessionOverrides: nextMap);
  }

  @override
  void dispose() {
    _tickTimer?.cancel();
    releaseSessionInput();
    if (_mobilePlatform != null) {
      FarlinkNativeBridge.setMobileEventHandler(null);
      unawaited(FarlinkNativeBridge.stopMobile().catchError((Object _) {}));
    }
    _ffi?.dispose();
    super.dispose();
  }
}

final farlinkControllerProvider =
    StateNotifierProvider<FarlinkController, FarlinkAppState>(
      (ref) => FarlinkController(),
    );

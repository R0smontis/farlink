import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:typed_data';

import 'package:flutter/foundation.dart' show listEquals, protected;
import 'package:flutter/services.dart' show MissingPluginException, PlatformException;
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:window_manager/window_manager.dart';

import '../theme/farlink_theme.dart';
import 'app_access_lock.dart';
import 'control_activity.dart';
import 'desktop_wake.dart';
import 'session_icon.dart';
import 'farlink_ffi.dart';
import 'farlink_models.dart';
import 'foreground_shortcuts.dart';
import 'remote_mouse_buttons.dart';
import 'incoming_session.dart';
import 'host_update.dart';
import 'local_preferences.dart';
import 'mcp/agent_session.dart';
import 'session_displays.dart';
import 'session_media.dart';
import 'session_safety_capabilities.dart';
import 'mobile_account_client.dart';
import 'native_bridge.dart';
import 'route_preferences.dart';
import 'server_certificate.dart';
import 'signaling_binding.dart';
import 'wireless_display.dart';
import 'display_panel.dart';
import 'mobile_cursor.dart';

typedef AndroidFileLink = ({
  DeviceEntry? independentDevice,
  Future<bool> Function(String, Map<String, dynamic>) command,
  Future<void> Function() close,
});

typedef SessionDisplayTool = Map<String, dynamic>? Function(
  String remoteId, Map<String, dynamic> request,
);

final sessionDisplayToolProvider = Provider<SessionDisplayTool>(
  (_) => (id, request) => FarlinkCoreFfi.activeInstance?.sessionTool(id, request),
);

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

bool isValidFarlinkAccessPassword(String value) {
  if (value.length < 6 || value.length > 64) return false;
  var hasNonSpace = false;
  for (final unit in value.codeUnits) {
    if (unit < 0x20 || unit > 0x7E || unit == 0x40) return false;
    if (unit != 0x20) hasNonSpace = true;
  }
  return hasNonSpace;
}

class QuickLaunchItem {
  const QuickLaunchItem({
    required this.id,
    required this.title,
    required this.command,
    this.iconBase64 = '',
  });

  final String id;
  final String title;
  final String command;
  final String iconBase64;

  Map<String, dynamic> toJson() => {
    'id': id,
    'title': title,
    'command': command,
    if (iconBase64.isNotEmpty) 'icon_b64': iconBase64,
  };

  static QuickLaunchItem? fromJson(Object? raw) {
    if (raw is! Map) return null;
    final id = (raw['id'] as String? ?? '').trim();
    final title = (raw['title'] as String? ?? '').trim();
    final command = (raw['command'] as String? ?? '').trim();
    final iconBase64 = (raw['icon_b64'] as String? ?? '').trim();
    if (id.isEmpty || title.isEmpty) return null;
    return QuickLaunchItem(
      id: id,
      title: title,
      command: command,
      iconBase64: iconBase64,
    );
  }
}

class RemoteInstalledApp {
  const RemoteInstalledApp({
    required this.name,
    required this.path,
    this.iconBase64 = '',
  });

  final String name;
  final String path;
  final String iconBase64;

  RemoteInstalledApp withIcon(String iconBase64) =>
      RemoteInstalledApp(name: name, path: path, iconBase64: iconBase64);
}

class MobileUpdateState {
  const MobileUpdateState({
    this.checkStatus = 'idle',
    this.tag = '',
    this.version = '',
    this.releaseUrl = '',
    this.downloadUrl = '',
    this.checksumUrl = '',
    this.fileName = '',
    this.sizeBytes = 0,
    this.downloadStatus = 'idle',
    this.downloadedBytes = 0,
    this.totalBytes = 0,
    this.error = '',
  });

  final String checkStatus;
  final String tag;
  final String version;
  final String releaseUrl;
  final String downloadUrl;
  final String checksumUrl;
  final String fileName;
  final int sizeBytes;
  final String downloadStatus;
  final int downloadedBytes;
  final int totalBytes;
  final String error;

  MobileUpdateState copyWith({
    String? checkStatus,
    String? tag,
    String? version,
    String? releaseUrl,
    String? downloadUrl,
    String? checksumUrl,
    String? fileName,
    int? sizeBytes,
    String? downloadStatus,
    int? downloadedBytes,
    int? totalBytes,
    String? error,
  }) => MobileUpdateState(
    checkStatus: checkStatus ?? this.checkStatus,
    tag: tag ?? this.tag,
    version: version ?? this.version,
    releaseUrl: releaseUrl ?? this.releaseUrl,
    downloadUrl: downloadUrl ?? this.downloadUrl,
    checksumUrl: checksumUrl ?? this.checksumUrl,
    fileName: fileName ?? this.fileName,
    sizeBytes: sizeBytes ?? this.sizeBytes,
    downloadStatus: downloadStatus ?? this.downloadStatus,
    downloadedBytes: downloadedBytes ?? this.downloadedBytes,
    totalBytes: totalBytes ?? this.totalBytes,
    error: error ?? this.error,
  );
}

enum ToastSymbol { info, watch, control, pointerLock }

class ToastMessage {
  const ToastMessage({
    required this.id,
    required this.title,
    this.detail,
    this.isError = false,
    this.symbol = ToastSymbol.info,
  });

  final ToastSymbol symbol;
  final int id;
  final String title;
  final String? detail;
  final bool isError;
}

class FarlinkAppState {
  const FarlinkAppState({
    this.snapshot = const CoreSnapshot(),
    this.section = HomeSection.deviceDetail,
    this.settingsTab = 0,
    this.selectedDeviceId,
    this.myDevicesExpanded = true,
    this.remoteAssistExpanded = true,
    this.verifyModeIndex = 0,
    this.favoriteDeviceIds = const {},
    this.quickLaunchByDevice = const {},
    this.themeMode = FarlinkThemeMode.light,
    this.accentColor = FarlinkAccent.glacierBlue,
    this.activeSessionId,
    this.preparingDisplay = false,
    this.sessionViewId,
    this.fileTransferViewId,
    this.fileTransferRemoteId,
    this.fileTransferDeviceName,
    this.macModifierOrder = const [0, 1, 2],
    this.fileTransferViewMode = 'list',
    this.fileTransferDefaultDir = '',
    this.rememberTransferPaths = true,
    this.fileTransferLastLocalPath = '',
    this.fileTransferLastRemotePathByDevice = const {},
    this.mobileUpdate = const MobileUpdateState(),
    this.smallWindowMode = false,
    this.smallWindowOpacity = 0.92,
    this.fullscreen = false,
    this.showStatsOverlay = true,
    this.statsOverlayOpacity = 0.62,
    this.statsOverlayHorizontal = false,
    this.statsOverlayShowLabels = false,
    this.skipCloseSessionConfirm = false,
    this.closeToTray = true,
    this.independentSessionIcon = false,
    this.activeTextureId,
    this.videoPullStats,
    this.pendingError,
    this.latestToast,
    this.sessionOverrides = const {},
    this.controlReports = const {},
  });

  final CoreSnapshot snapshot;
  AppLockState? get appLock => snapshot.appLock;
  bool get appLocked => appLock?.locked == true;
  final HomeSection section;
  final int settingsTab;
  final String? selectedDeviceId;
  final bool myDevicesExpanded;
  final bool remoteAssistExpanded;
  bool? get configuredRemoteAssist => snapshot.coreLoaded && !mobileViewer
      ? snapshot.local.reportedRemoteAssist
      : null;
  bool? get configuredConfirmIncomingConnections => snapshot.coreLoaded && !mobileViewer
      ? snapshot.local.confirmIncomingConnections
      : null;
  bool get mobileViewer =>
      snapshot.local.platform == 'android' || snapshot.local.platform == 'ios';
  String? get configuredReceiveDirectory => snapshot.coreLoaded && !mobileViewer
      ? snapshot.local.fileTransferSavePath
      : null;
  bool? get configuredSaveRemotePreviews =>
      snapshot.coreLoaded ? snapshot.local.savedRemotePreviews : null;
  String? get configuredRemotePreviewSource =>
      snapshot.coreLoaded ? snapshot.local.reportedRemotePreviewSource : null;
  bool? get configuredSameAccountControl => snapshot.coreLoaded && !mobileViewer
      ? snapshot.local.allowSameAccountControl
      : null;
  bool? get configuredHostFileTransfer => snapshot.coreLoaded && !mobileViewer
      ? snapshot.local.hostFileTransferAllowed
      : null;
  final int verifyModeIndex;
  final Set<String> favoriteDeviceIds;
  final Map<String, List<QuickLaunchItem>> quickLaunchByDevice;
  final FarlinkThemeMode themeMode;
  final FarlinkAccent accentColor;
  List<BitrateTier> get bitrateTiers => snapshot.local.preferences.bitrateTiers ?? defaultBitrateTiers;
  final String? activeSessionId;
  final bool preparingDisplay;
  final int? sessionViewId;
  final int? fileTransferViewId;
  final String? fileTransferRemoteId;
  final String? fileTransferDeviceName;
  final List<int> macModifierOrder;
  final String fileTransferViewMode;
  final String fileTransferDefaultDir;
  final bool rememberTransferPaths;
  final String fileTransferLastLocalPath;
  final Map<String, String> fileTransferLastRemotePathByDevice;
  final MobileUpdateState mobileUpdate;
  final bool smallWindowMode;
  final double smallWindowOpacity;
  final bool fullscreen;
  final bool showStatsOverlay;
  bool get persistStatsOverlay =>
      snapshot.local.preferences.showNetworkOverlay ?? true;
  final double statsOverlayOpacity;
  final bool statsOverlayHorizontal;
  final bool statsOverlayShowLabels;
  final bool skipCloseSessionConfirm;
  final bool closeToTray;
  final bool independentSessionIcon;
  final int? activeTextureId;
  final VideoPullStats? videoPullStats;
  final ConnectErrorReport? pendingError;
  final ToastMessage? latestToast;
  final Map<String, RemoteSessionState> sessionOverrides;
  final Map<String, ControlActivity> controlReports;

  ControlActivity? activityFor(DeviceEntry device) {
    if (controlReports.isEmpty || appLocked) return null;
    final host = device.lan ? device.lanDeviceId : device.id;
    final report = controlReports[host];
    return report != null && report.matches(snapshot) && report.viewers.isNotEmpty ? report : null;
  }

  Map<String, ControlActivity> _retainedControls(CoreSnapshot? next) {
    if (next == null || controlReports.isEmpty) return controlReports;
    if (next.account.username != snapshot.account.username ||
        next.account.serverHost != snapshot.account.serverHost ||
        next.account.serverPort != snapshot.account.serverPort) {
      return const {};
    }
    if (controlReports.values.every((r) => r.matches(next))) return controlReports;
    return {for (final e in controlReports.entries) if (e.value.matches(next)) e.key: e.value};
  }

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

  bool canWake(DeviceEntry device) {
    if (const {'android', 'ios', 'ipados'}.contains(device.platform.toLowerCase())) return false;
    if (device.wakeMac.isNotEmpty) return true;
    final acct = snapshot.account;
    return device.fromAccount &&
        acct.signedIn &&
        acct.routerOnline &&
        device.id.isNotEmpty;
  }

  RemoteSessionState? get activeSession => _resolveActiveSession();

  // A background file or tunnel session has no interactive window. Prefer
  // authenticated identifiers and only fall back to a complete LAN endpoint
  // when the peer did not supply a stable LAN ID.
  RemoteSessionState? windowForDevice(DeviceEntry device) =>
      sessionViewId == null ? null : _inputForDevice(device);

  RemoteSessionState? _inputForDevice(DeviceEntry device) {
    final row = _activeInputSession;
    if (row == null) return null;
    if (row.remoteId == device.id && device.id.isNotEmpty) return row;
    if (row.lanDeviceId.isNotEmpty) {
      return row.lanDeviceId == device.id || row.lanDeviceId == device.lanDeviceId ? row : null;
    }
    if (row.lanAddress.isNotEmpty && row.lanPort > 0 &&
        ((row.lanAddress == device.lanAddress && row.lanPort == device.lanPort) ||
         (row.lanAddress == device.preferredLanAddress && row.lanPort == device.preferredLanPort))) {
      return row;
    }
    return null;
  }

  // The first host heartbeat can race a connection from a typed ID,
  // particularly just after the viewer returns to the foreground.
  ControlActivity? get waitingControl {
    if (controlReports.isEmpty || appLocked ||
        snapshot.account.controlPolicy?.allowMultiControl != false) {
      return null;
    }
    final row = _activeInputSession;
    if (row == null || !row.isConnected || row.watchOnly || row.viewOnlyLocked) return null;
    for (final report in controlReports.values) {
      if (report.pendingHandle == null || !report.matches(snapshot)) continue;
      if (row.remoteId == report.host || row.lanDeviceId == report.host) return report;
      if (row.lanAddress.isEmpty || row.lanDeviceId.isNotEmpty) continue;
      for (final device in snapshot.unifiedDevices) {
        if (device.id == report.host && _inputForDevice(device) != null) return report;
      }
    }
    return null;
  }

  // Key events need native routing fields, not a merged UI preference copy.
  RemoteSessionState? get activeKeyboardSession => _activeInputSession;

  // Desktop input follows native rows. Mobile sessions arrive through the platform channel.
  RemoteSessionState? get _activeInputSession =>
      _resolveActiveSession(mergeUiOverrides: false);

  String _resolveUnifiedSessionName(
    RemoteSessionState s, {
    String overrideName = '',
  }) {
    // 1. Account device alias is authoritative across desktop & mobile so the
    //    connecting overlay, top bar, and OS window title never regress to the
    //    raw device ID or the target's default OS hostname.
    for (final ad in snapshot.account.devices) {
      final matched = ad.deviceId == s.remoteId ||
          (s.lanDeviceId.isNotEmpty && ad.deviceId == s.lanDeviceId);
      if (matched && ad.alias.trim().isNotEmpty) {
        return ad.alias.trim();
      }
    }
    // 2. Unified device list (merges account alias, local alias, LAN peer name).
    for (final d in snapshot.unifiedDevices) {
      final matched = d.id == s.remoteId ||
          (s.lanDeviceId.isNotEmpty &&
              (d.id == s.lanDeviceId || d.lanDeviceId == s.lanDeviceId)) ||
          (s.lanAddress.isNotEmpty &&
              ((d.lanAddress == s.lanAddress && d.lanPort == s.lanPort) ||
                  (d.preferredLanAddress == s.lanAddress &&
                      d.preferredLanPort == s.lanPort)));
      final candidate = d.displayName.trim();
      if (matched &&
          candidate.isNotEmpty &&
          candidate != d.id &&
          candidate != s.remoteId &&
          candidate != s.lanAddress) {
        return candidate;
      }
    }
    // 3. Explicit UI override name (when non-raw) or session-reported name.
    final ov = overrideName.trim();
    final cur = s.displayName.trim();
    final ovIsRaw = ov.isEmpty ||
        ov == s.remoteId ||
        ov == s.lanAddress ||
        ov.contains(':');
    final curIsRaw = cur.isEmpty ||
        cur == s.remoteId ||
        cur == s.lanAddress ||
        cur.contains(':');
    if (!ovIsRaw) return ov;
    if (!curIsRaw) return cur;
    return ov.isNotEmpty ? ov : (cur.isNotEmpty ? cur : s.remoteId);
  }

  RemoteSessionState? _resolveActiveSession({bool mergeUiOverrides = true}) {
    if (appLocked) return null;
    final id = activeSessionId;
    if (id == null) return null;
    for (final s in snapshot.sessions) {
      if (s.remoteId == id) {
        if (!mergeUiOverrides) return s;
        final ov = sessionOverrides[id];
        final resolvedName = _resolveUnifiedSessionName(
          s,
          overrideName: ov?.displayName ?? '',
        );
        return s.copyWith(
          cursorMode: ov?.cursorModePreference,
          displayName: resolvedName != s.displayName ? resolvedName : null,
        );
      }
    }
    final cached = sessionOverrides[id];
    if (mobileViewer) {
      if (cached == null || !mergeUiOverrides) return cached;
      final resolvedName = _resolveUnifiedSessionName(
        cached,
        overrideName: cached.displayName,
      );
      return resolvedName != cached.displayName
          ? cached.copyWith(displayName: resolvedName)
          : cached;
    }
    if (!mergeUiOverrides || cached == null) return null;
    final resolvedName = _resolveUnifiedSessionName(
      cached,
      overrideName: cached.displayName,
    );
    var next = resolvedName != cached.displayName
        ? cached.copyWith(displayName: resolvedName)
        : cached;
    if (next.isConnected) return next.copyWith(status: 'disconnected');
    return identical(next.media, const SessionMediaState())
        ? next
        : next.copyWith(retireMedia: true);
  }

  FarlinkAppState withDesktopSnapshot(
    CoreSnapshot next, {
    required bool userNavigated,
  }) {
    if (next.appLock?.locked == true) {
      return copyWith(snapshot: next, clearError: true, clearToast: true);
    }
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
    final preferences = next.local.preferences;
    final overlayChanged = preferences.showNetworkOverlay != snapshot.local.preferences.showNetworkOverlay;
    final previousVideo = videoPullStats == null ? null : _activeInputSession;
    // A disconnect can retire the native row before the next UI poll. Keep
    // the last authenticated route, not an early "connecting" placeholder.
    final id = activeSessionId;
    final previous = id == null ? null : _activeInputSession;
    final missing = previous != null && !next.sessions.any((s) => s.remoteId == id);
    return copyWith(
      snapshot: next,
      sessionOverrides: missing ? {
        ...sessionOverrides,
        previous.remoteId: previous.copyWith(
          displayName: activeSession?.displayName,
          cursorMode: activeSession?.cursorModePreference,
          status: previous.isFailed ? previous.status : 'disconnected',
          retireMedia: true,
        ),
      } : null,
      clearVideoPullStats: previousVideo != null && !next.sessions.any((row) =>
          row.remoteId == previousVideo.remoteId && row.isConnected &&
          row.media.binding == previousVideo.media.binding),
      selectedDeviceId: selectedDeviceId ?? firstId,
      section: nextSection,
      themeMode: FarlinkThemeMode.values.asNameMap()[preferences.themeMode],
      accentColor: FarlinkAccent.values.asNameMap()[preferences.accentColor],
      clearError: appLocked,
      clearToast: appLocked,
      showStatsOverlay: overlayChanged ? preferences.showNetworkOverlay : null,
    );
  }

  FarlinkAppState copyWith({
    CoreSnapshot? snapshot,
    HomeSection? section,
    int? settingsTab,
    String? selectedDeviceId,
    bool? myDevicesExpanded,
    bool? remoteAssistExpanded,
    int? verifyModeIndex,
    Set<String>? favoriteDeviceIds,
    Map<String, List<QuickLaunchItem>>? quickLaunchByDevice,
    FarlinkThemeMode? themeMode,
    FarlinkAccent? accentColor,
    String? activeSessionId,
    bool? preparingDisplay,
    bool clearActiveSession = false,
    int? sessionViewId,
    bool clearSessionViewId = false,
    int? fileTransferViewId,
    bool clearFileTransferViewId = false,
    String? fileTransferRemoteId,
    bool clearFileTransferRemoteId = false,
    String? fileTransferDeviceName,
    bool clearFileTransferDeviceName = false,
    List<int>? macModifierOrder,
    String? fileTransferViewMode,
    String? fileTransferDefaultDir,
    bool? rememberTransferPaths,
    String? fileTransferLastLocalPath,
    Map<String, String>? fileTransferLastRemotePathByDevice,
    MobileUpdateState? mobileUpdate,
    bool? smallWindowMode,
    double? smallWindowOpacity,
    bool? fullscreen,
    bool? showStatsOverlay,
    double? statsOverlayOpacity,
    bool? statsOverlayHorizontal,
    bool? statsOverlayShowLabels,
    bool? skipCloseSessionConfirm,
    bool? closeToTray,
    bool? independentSessionIcon,
    int? activeTextureId,
    bool clearTextureId = false,
    VideoPullStats? videoPullStats,
    bool clearVideoPullStats = false,
    ConnectErrorReport? pendingError,
    bool clearError = false,
    ToastMessage? latestToast,
    bool clearToast = false,
    Map<String, RemoteSessionState>? sessionOverrides,
    Map<String, ControlActivity>? controlReports,
  }) {
    return FarlinkAppState(
      snapshot: snapshot ?? this.snapshot,
      section: section ?? this.section,
      settingsTab: settingsTab ?? this.settingsTab,
      selectedDeviceId: selectedDeviceId ?? this.selectedDeviceId,
      myDevicesExpanded: myDevicesExpanded ?? this.myDevicesExpanded,
      remoteAssistExpanded: remoteAssistExpanded ?? this.remoteAssistExpanded,
      verifyModeIndex: verifyModeIndex ?? this.verifyModeIndex,
      favoriteDeviceIds: favoriteDeviceIds ?? this.favoriteDeviceIds,
      quickLaunchByDevice: quickLaunchByDevice ?? this.quickLaunchByDevice,
      themeMode: themeMode ?? this.themeMode,
      accentColor: accentColor ?? this.accentColor,
      preparingDisplay: !clearActiveSession && (preparingDisplay ?? this.preparingDisplay),
      activeSessionId: clearActiveSession
          ? null
          : (activeSessionId ?? this.activeSessionId),
      sessionViewId: clearSessionViewId
          ? null
          : (sessionViewId ?? this.sessionViewId),
      fileTransferViewId: clearFileTransferViewId
          ? null
          : (fileTransferViewId ?? this.fileTransferViewId),
      fileTransferRemoteId: clearFileTransferRemoteId
          ? null
          : (fileTransferRemoteId ?? this.fileTransferRemoteId),
      fileTransferDeviceName: clearFileTransferDeviceName
          ? null
          : (fileTransferDeviceName ?? this.fileTransferDeviceName),
      macModifierOrder: macModifierOrder ?? this.macModifierOrder,
      fileTransferViewMode: fileTransferViewMode ?? this.fileTransferViewMode,
      fileTransferDefaultDir:
          fileTransferDefaultDir ?? this.fileTransferDefaultDir,
      rememberTransferPaths: rememberTransferPaths ?? this.rememberTransferPaths,
      fileTransferLastLocalPath:
          fileTransferLastLocalPath ?? this.fileTransferLastLocalPath,
      fileTransferLastRemotePathByDevice:
          fileTransferLastRemotePathByDevice ??
          this.fileTransferLastRemotePathByDevice,
      mobileUpdate: mobileUpdate ?? this.mobileUpdate,
      smallWindowMode: smallWindowMode ?? this.smallWindowMode,
      smallWindowOpacity: smallWindowOpacity ?? this.smallWindowOpacity,
      fullscreen: fullscreen ?? this.fullscreen,
      showStatsOverlay: showStatsOverlay ?? this.showStatsOverlay,
      statsOverlayOpacity: statsOverlayOpacity ?? this.statsOverlayOpacity,
      statsOverlayHorizontal:
          statsOverlayHorizontal ?? this.statsOverlayHorizontal,
      statsOverlayShowLabels:
          statsOverlayShowLabels ?? this.statsOverlayShowLabels,
      skipCloseSessionConfirm:
          skipCloseSessionConfirm ?? this.skipCloseSessionConfirm,
      closeToTray: closeToTray ?? this.closeToTray,
      independentSessionIcon: independentSessionIcon ?? this.independentSessionIcon,
      activeTextureId: clearTextureId
          ? null
          : (activeTextureId ?? this.activeTextureId),
      videoPullStats: clearVideoPullStats || clearTextureId || clearActiveSession ||
              (activeTextureId != null && activeTextureId != this.activeTextureId) ||
              (activeSessionId != null && activeSessionId != this.activeSessionId)
          ? null
          : videoPullStats ?? this.videoPullStats,
      pendingError: clearError ? null : (pendingError ?? this.pendingError),
      latestToast: clearToast ? null : (latestToast ?? this.latestToast),
      sessionOverrides: sessionOverrides ?? this.sessionOverrides,
      controlReports: controlReports ?? _retainedControls(snapshot),
    );
  }
}

class FarlinkController extends StateNotifier<FarlinkAppState> {
  FarlinkController({
    bool autoStartCore = true,
    bool persistLocalUiPrefs = true,
    @visibleForTesting File? localUiPrefsForTesting,
    @visibleForTesting FarlinkCoreFfi Function()? desktopCoreForTesting,
    @visibleForTesting String? mobilePlatformForTesting,
  }) : assert(
         mobilePlatformForTesting == null ||
             mobilePlatformForTesting == 'android' ||
             mobilePlatformForTesting == 'ios',
       ),
       _persistLocalUiPrefs = persistLocalUiPrefs,
       _prefsFileOverride = localUiPrefsForTesting,
       _loadDesktopCore = desktopCoreForTesting ?? FarlinkCoreFfi.load,
       _mobilePlatform =
           mobilePlatformForTesting ??
           (FarlinkNativeBridge.isMobile
               ? (Platform.isAndroid ? 'android' : 'ios')
               : null),
       super(const FarlinkAppState()) {
    if (autoStartCore || _prefsFileOverride != null) _loadLocalUiPrefs();
    if (autoStartCore) {
      if (_mobilePlatform != null) {
        FarlinkNativeBridge.setMobileEventHandler(_onMobileEvent);
        unawaited(_startMobile());
      } else {
        if (Platform.isMacOS) {
          unawaited(FarlinkNativeBridge.setCloseToTray(state.closeToTray));
        }
        if (Platform.isMacOS || Platform.isWindows || Platform.isLinux) {
          attachSessionWindowHandlers();
        }
        _initCore();
      }
    }
  }

  final bool _persistLocalUiPrefs;
  final File? _prefsFileOverride;

  @protected
  void attachSessionWindowHandlers() {
    _sessionHandlersRegistered = true;
    FarlinkNativeBridge.setSessionWindowHandlers(
      onCloseRequested: () {
        final handler = _sessionClosePromptHandler;
        if (handler != null) {
          handler();
        } else {
          unawaited(disconnectActiveSession());
        }
      },
      onFullscreenChanged: (full) {
        if (mounted && state.fullscreen != full) {
          state = state.copyWith(fullscreen: full);
        }
      },
    );
  }

  final Map<String, ({double x, double y, double width, double height})>
      _sessionWindowFrames = {};

  VoidCallback? _sessionClosePromptHandler;

  Future<void> showSessionWindow(DeviceEntry device, {bool disconnect = false}) async {
    final session = state.windowForDevice(device);
    if (session == null || !session.isConnected) {
      emitToast('远控连接已变更', isError: true);
      return;
    }
    final viewId = state.sessionViewId;
    try {
      await FarlinkNativeBridge.focusSessionWindow();
    } catch (_) {
      if (mounted) emitToast('无法显示远控窗口', isError: true);
      return;
    }
    if (!mounted || !disconnect || viewId != state.sessionViewId) return;
    final current = state.windowForDevice(device);
    if (current == null || !current.isConnected || current.remoteId != session.remoteId ||
        current.media.binding != session.media.binding) {
      return;
    }
    // Reuse the prompt owned by the session window, including virtual displays.
    final handler = _sessionClosePromptHandler;
    if (handler != null) {
      handler();
    } else {
      emitToast('请在远控窗口断开连接', isError: true);
    }
  }

  final _controlExpiry = <String, Timer>{};
  final _pendingControlEnds = <String>{};

  void receiveControlActivity(Map<String, dynamic> event) {
    if (!mounted) return;
    final report = ControlActivity.parse(event, state.snapshot);
    if (report == null) return;
    _controlExpiry.remove(report.host)?.cancel();
    state = state.copyWith(controlReports: {...state.controlReports, report.host: report});
    _controlExpiry[report.host] = Timer(ControlActivity.ttl, () {
      _controlExpiry.remove(report.host);
      if (mounted && identical(state.controlReports[report.host], report)) {
        state = state.copyWith(controlReports: {...state.controlReports}..remove(report.host));
      }
    });
  }

  Future<bool> sendControlDisconnect(String host, Map<String, dynamic> request) async {
    if (state.mobileViewer) return FarlinkNativeBridge.disconnectDeviceControls(request);
    return _ffi?.sessionTool(host, {'op': 'disconnect_device_controls', ...request})?['ok'] == true;
  }

  Future<bool> endDeviceControls(ControlActivity report, Set<String> handles, {String? takeover}) async {
    if (!mounted || !_pendingControlEnds.add(report.host)) return false;
    try {
      final current = state.controlReports[report.host];
      if (current == null || !current.matches(state.snapshot) || !current.covers(report, handles)) {
        emitToast('远控连接已变更', isError: true);
        return false;
      }
      if (takeover != null && (state.snapshot.account.controlPolicy?.allowMultiControl != false ||
          current.pendingHandle != takeover)) {
        return false;
      }
      final sent = await sendControlDisconnect(report.host, current.disconnectRequest(handles, takeover: takeover));
      // A signal write is not proof of disconnection. Require an update
      // from this host after the request, never an expired/cleared list.
      if (sent) {
        for (var i = 0; i < 60 && mounted; i++) {
          final latest = state.controlReports[report.host];
          if (latest == null || !latest.sameAudience(report) || !latest.matches(state.snapshot)) break;
          final promoted = takeover == null || latest.viewers.any((v) =>
              v.handle == takeover && v.deviceId == report.local && !v.pending && !v.watchOnly);
          if (promoted && !identical(latest, current) &&
              !latest.viewers.any((v) => handles.contains(v.handle))) {
            return true;
          }
          await Future<void>.delayed(const Duration(milliseconds: 100));
        }
      }
      if (mounted) emitToast('未收到被控端的断开确认，请检查设备互信和连接状态', isError: true);
    } catch (_) {
      if (mounted) emitToast('断开远控失败，请检查设备连接', isError: true);
    } finally {
      _pendingControlEnds.remove(report.host);
    }
    return false;
  }

  // Only a new activation started by this action may replace the selected
  // admissions. The host must also see our authenticated control connection.
  int _sessionActivation = 0;
  int get sessionEpoch => _sessionActivation;
  Object? _pendingRetry;
  // Consumed synchronously at the next transport entry point. A new
  // connection initiated while another attempt awaits its texture is fresh.
  RemoteSessionState? _retryTarget;
  RemoteSessionState? _takeRetryTarget() {
    final retry = _retryTarget;
    _retryTarget = null;
    return retry;
  }
  bool _closingSession = false;
  bool get retryingSession => _pendingRetry != null || _closingSession;
  bool _windowHasSeparateIcon = false;
  (int, String, String?)? _windowBadge;
  (String, int, bool, int)? _videoSource;

  @protected
  void syncSessionPresentation({bool? newWindowIndependent}) {
    if (newWindowIndependent != null) {
      _windowHasSeparateIcon = newWindowIndependent;
      _windowBadge = null;
    }
    final session = state.activeSession;
    if (session == null || state.mobileViewer || state.appLocked) return;
    final id = session.remoteId;
    final viewId = state.sessionViewId;
    final texture = state.activeTextureId;
    // Trust the live host for video pacing. Device list data is only an
    // early icon hint while the handshake is still in progress.
    final platform = sessionBadge(session.platform);
    if (Platform.isMacOS && texture != null && session.isConnected && platform != null) {
      final fps = session.effectiveTargetFps ?? session.targetFps;
      final next = (id, texture, platform == 'android', fps);
      if (_videoSource != next) {
        _videoSource = next;
        unawaited(FarlinkNativeBridge.setVideoSource(
          remoteId: id, textureId: texture, android: next.$3, fps: fps,
        ));
      }
    }
    if (!_windowHasSeparateIcon || viewId == null) return;
    if (platform == null && _windowBadge?.$2 == id && _windowBadge?.$3 != null) return;
    final badge = platform ?? sessionBadge(_deviceForSession(
        id, session.lanDeviceId, session.lanAddress, session.lanPort)?.platform ?? '');
    final key = (viewId, id, badge);
    if (_windowBadge == key) return;
    _windowBadge = key;
    unawaited(_updateWindowBadge(key));
  }

  Future<void> _updateWindowBadge((int, String, String?) key) async {
    try {
      final icon = await sessionIconPng(key.$3 ?? '');
      if (!mounted || _windowBadge != key || state.activeSessionId != key.$2 ||
          state.sessionViewId != key.$1 || state.appLocked) {
        return;
      }
      await FarlinkNativeBridge.setSessionIcon(key.$1, icon);
    } catch (error) {
      debugPrint('Unable to update the session icon: $error');
    }
  }

  int? _preconfirmedActivation;
  bool get awaitingConfirmedTakeover => _sessionActivation == _preconfirmedActivation;

  Future<void> connectForTakeover(
    DeviceEntry device,
    ControlActivity report,
    Future<void> Function() connect,
  ) async {
    if (!mounted) return;
    final handles = report.controlHandles;
    if (state.snapshot.account.controlPolicy?.allowMultiControl != false ||
        state.activityFor(device)?.covers(report, handles) != true) {
      emitToast('远控连接已变更，请重新选择设备', isError: true);
      return;
    }
    final activation = _sessionActivation + 1;
    _preconfirmedActivation = activation;
    try {
      await connect();
    } finally {
      if (_preconfirmedActivation == activation && _sessionActivation != activation) {
        _preconfirmedActivation = null;
      }
    }
    if (!mounted || _sessionActivation != activation) return;
    final target = state.activeSessionId;
    if (target == null) return;
    unawaited(_finishTakeover(device, report, handles, target, activation).whenComplete(() {
      if (_preconfirmedActivation == activation) _preconfirmedActivation = null;
    }));
  }

  Future<void> _finishTakeover(
    DeviceEntry device, ControlActivity report, Set<String> handles, String target, int activation,
  ) async {
    final view = state.sessionViewId;
    for (var i = 0; i < 300 && mounted; i++) {
      if (state.activeSessionId != target || _sessionActivation != activation ||
          state.sessionViewId != view || state.appLocked) {
        return;
      }
      final viewer = state.activeKeyboardSession;
      if (viewer != null && (viewer.isFailed || viewer.watchOnly || viewer.viewOnlyLocked)) return;
      // Use the latest heartbeat, not the age of the original password prompt.
      final latest = state.activityFor(device);
      if (state.snapshot.account.controlPolicy?.allowMultiControl != false ||
          latest == null || !latest.covers(report, handles)) {
        return;
      }
      if (identical(state.waitingControl, latest) &&
          latest.pendingHandle != report.pendingHandle) {
        await endDeviceControls(report, handles, takeover: latest.pendingHandle);
        return;
      }
      await Future<void>.delayed(const Duration(milliseconds: 100));
    }
    if (mounted) emitToast('未能确认接管，已保留其他远控连接', isError: true);
  }

  void setSessionClosePromptHandler(VoidCallback? handler) {
    _sessionClosePromptHandler = handler;
  }

  final _routes = RoutePreferences();
  File? _androidPreferences;
  (String, int?, String)? _appliedRoute;
  (bool, int, bool, int)? _appliedQualityCapabilities;
  (String, int?, String)? _appliedHdrRoute;
  // ICE may first report a relay, then direct/LAN. A color change rebuilds
  // the transport; don't let a changed route trigger an endless retry.
  final _routeColorAttempts = <(String, String, bool)>{};
  String? _profileKey;
  RouteQuality? _initialQuality;

  bool _lockWindowAspect = false;
  bool get lockWindowAspect => _lockWindowAspect;

  void setLockWindowAspect(bool enabled) {
    _lockWindowAspect = enabled;
    _saveLocalUiPrefs();
  }

  File? _localUiPrefsFile() {
    if (!_persistLocalUiPrefs) return null;
    if (_prefsFileOverride != null) return _prefsFileOverride;
    try {
      if (_mobilePlatform == 'android') return _androidPreferences;
      final home = Platform.environment['HOME'] ??
          Platform.environment['LOCALAPPDATA'] ??
          Platform.environment['APPDATA'];
      if (home == null || home.isEmpty) return null;
      final dir = Platform.isMacOS
          ? Directory('$home/Library/Application Support/Farlink')
          : Platform.isWindows
          ? Directory('$home/Farlink')
          : Directory('$home/.config/Farlink');
      return File('${dir.path}/flutter_ui_prefs.json');
    } catch (_) {
      return null;
    }
  }

  // Source and destination order is Meta, Alt, Control. Always keep all
  // three keys reachable, including when importing an older preferences file.
  bool _validModifierOrder(Object? value) => value is List && value.length == 3 &&
      value.every((i) => i is int && i >= 0 && i < 3) && value.toSet().length == 3;

  void setMacModifierOrder(List<int> order) {
    if (!_validModifierOrder(order)) return;
    state = state.copyWith(macModifierOrder: List.unmodifiable(order));
    _saveLocalUiPrefs();
  }

  List<String> _androidShortcuts = const [];
  List<String> get androidShortcuts => _androidShortcuts;

  void saveAndroidShortcuts(List<String> order) {
    _androidShortcuts = List.unmodifiable(order);
    _saveLocalUiPrefs();
  }

  final _windowsTools = <bool, String>{};
  String? windowsToolOrder(bool online) => _windowsTools[online];

  void saveWindowsToolOrder(bool online, String order) {
    _windowsTools[online] = order;
    _saveLocalUiPrefs();
  }

  final _transferWidths = <String, List<double>>{};
  Map<String, List<double>> get transferWidths => Map.unmodifiable(_transferWidths);

  void setTransferWidths(String scope, List<double> widths) {
    _transferWidths[scope] = List.unmodifiable(widths);
    _saveLocalUiPrefs();
  }

  void _loadLocalUiPrefs() {
    final file = _localUiPrefsFile();
    if (file == null || !file.existsSync()) return;
    try {
      final raw = jsonDecode(file.readAsStringSync());
      if (raw is! Map) return;
      _routes.load(raw['route_preferences']);
      if (raw['windows_tools'] case final Map orders) {
        for (final online in [true, false]) {
          if (orders[online ? 'online' : 'offline'] case final String order) {
            _windowsTools[online] = order;
          }
        }
      }
      if (_mobilePlatform == 'android' && raw['android_shortcuts'] is List) {
        _androidShortcuts = List.unmodifiable(
          (raw['android_shortcuts'] as List).whereType<String>(),
        );
      }
      final skipClose = raw['skip_close_session_confirm'] == true;
      final closeToTray = raw['close_to_tray'] is bool
          ? raw['close_to_tray'] as bool
          : true;
      final showLabels = raw['hud_show_labels'] == true;
      final opacity = (raw['hud_opacity'] as num?)?.toDouble();
      final columns = raw['file_transfer_columns'];
      _transferWidths.clear();
      if (columns is Map) {
        for (final scope in ['local', 'remote', 'queue']) {
          final values = columns[scope];
          if (values is List && values.length == (scope == 'queue' ? 5 : 4) &&
              values.every((v) => v is num && v.isFinite && v > 0 && v <= 100000)) {
            _transferWidths[scope] = List.unmodifiable(values.cast<num>().map((v) => v.toDouble()));
          }
        }
      }
      final ftViewMode = switch (raw['file_transfer_view_mode']) {
        final String m when m == 'list' || m == 'grid' || m == 'large' => m,
        _ => 'list',
      };
      final ftDefaultDir = (raw['file_transfer_default_dir'] as String? ?? '').trim();
      final ftLastLocal = (raw['file_transfer_last_local_path'] as String? ?? '').trim();
      final ftLastRemote = <String, String>{};
      final rawRemotePaths = raw['file_transfer_last_remote_paths'];
      if (rawRemotePaths is Map) {
        for (final e in rawRemotePaths.entries) {
          if (e.key is String && e.value is String && (e.value as String).isNotEmpty) {
            ftLastRemote[e.key as String] = e.value as String;
          }
        }
      }
      final quickByDevice = <String, List<QuickLaunchItem>>{};
      final rawQuick = raw['quick_launch_by_device'];
      if (rawQuick is Map) {
        for (final e in rawQuick.entries) {
          if (e.key is String && e.value is List) {
            final parsed = <QuickLaunchItem>[];
            for (final item in e.value as List) {
              final q = QuickLaunchItem.fromJson(item);
              if (q != null) parsed.add(q);
            }
            if (parsed.isNotEmpty) quickByDevice[e.key as String] = parsed;
          }
        }
      }
      _lockWindowAspect = raw['lock_window_aspect'] == true;
      final frames = raw['window_frames'];
      if (frames is Map) {
        for (final entry in frames.entries) {
          final k = entry.key;
          final v = entry.value;
          if (k is String && v is Map) {
            final x = (v['x'] as num?)?.toDouble();
            final y = (v['y'] as num?)?.toDouble();
            final w = (v['width'] as num?)?.toDouble();
            final h = (v['height'] as num?)?.toDouble();
            if (x != null && y != null && w != null && h != null &&
                w >= 200 && h >= 150) {
              _sessionWindowFrames[k] = (x: x, y: y, width: w, height: h);
            }
          }
        }
      }
      state = state.copyWith(
        skipCloseSessionConfirm: skipClose,
        closeToTray: closeToTray,
        independentSessionIcon: raw['independent_session_icon'] == true,
        statsOverlayShowLabels: showLabels,
        statsOverlayOpacity: opacity?.clamp(0.35, 1.0),
        quickLaunchByDevice: quickByDevice,
        macModifierOrder: _validModifierOrder(raw['mac_modifier_order'])
            ? List<int>.unmodifiable(raw['mac_modifier_order'] as List) : const [0, 1, 2],
        fileTransferViewMode: ftViewMode,
        fileTransferDefaultDir: ftDefaultDir,
        rememberTransferPaths: raw['remember_transfer_paths'] != false,
        fileTransferLastLocalPath: ftLastLocal,
        fileTransferLastRemotePathByDevice: ftLastRemote,
      );
    } catch (_) {}
  }

  void _saveLocalUiPrefs() {
    final file = _localUiPrefsFile();
    if (file == null) return;
    try {
      file.parent.createSync(recursive: true);
      final frames = <String, Map<String, double>>{};
      for (final entry in _sessionWindowFrames.entries) {
        frames[entry.key] = {
          'x': entry.value.x,
          'y': entry.value.y,
          'width': entry.value.width,
          'height': entry.value.height,
        };
      }
      final quick = <String, List<Map<String, dynamic>>>{};
      for (final entry in state.quickLaunchByDevice.entries) {
        if (entry.value.isNotEmpty) {
          quick[entry.key] = entry.value.map((e) => e.toJson()).toList();
        }
      }
      file.writeAsStringSync(
        jsonEncode({
          'skip_close_session_confirm': state.skipCloseSessionConfirm,
          'close_to_tray': state.closeToTray,
          'independent_session_icon': state.independentSessionIcon,
          'hud_show_labels': state.statsOverlayShowLabels,
          'hud_opacity': state.statsOverlayOpacity,
          'lock_window_aspect': _lockWindowAspect,
          'window_frames': frames,
          'route_preferences': _routes,
          if (_mobilePlatform == 'android') 'android_shortcuts': _androidShortcuts,
          if (_windowsTools.isNotEmpty)
            'windows_tools': {
              for (final entry in _windowsTools.entries)
                (entry.key ? 'online' : 'offline'): entry.value,
            },
          'quick_launch_by_device': quick,
          'mac_modifier_order': state.macModifierOrder,
          'file_transfer_columns': _transferWidths,
          'file_transfer_view_mode': state.fileTransferViewMode,
          'file_transfer_default_dir': state.fileTransferDefaultDir,
          'remember_transfer_paths': state.rememberTransferPaths,
          'file_transfer_last_local_path': state.fileTransferLastLocalPath,
          'file_transfer_last_remote_paths': state.fileTransferLastRemotePathByDevice,
        }),
      );
    } catch (_) {}
  }

  void setSkipCloseSessionConfirm(bool skip) {
    state = state.copyWith(skipCloseSessionConfirm: skip);
    if (state.mobileViewer) {
      unawaited(FarlinkNativeBridge.setMobileSkipCloseSessionConfirm(skip));
    } else {
      _saveLocalUiPrefs();
    }
  }

  void setIndependentSessionIcon(bool enabled) {
    state = state.copyWith(independentSessionIcon: enabled);
    _saveLocalUiPrefs();
  }

  void setCloseToTray(bool enabled) {
    state = state.copyWith(closeToTray: enabled);
    _saveLocalUiPrefs();
    unawaited(FarlinkNativeBridge.setCloseToTray(enabled));
  }

  void setStatsOverlayShowLabels(bool show) {
    state = state.copyWith(statsOverlayShowLabels: show);
    _saveLocalUiPrefs();
  }

  String _windowFrameKey(String sessionId, {String lanDeviceId = ''}) {
    if (lanDeviceId.isNotEmpty) return lanDeviceId;
    final s = state.activeSession;
    if (s != null && s.remoteId == sessionId && s.lanDeviceId.isNotEmpty) {
      return s.lanDeviceId;
    }
    for (final d in state.snapshot.unifiedDevices) {
      if (d.id == sessionId ||
          d.lanDeviceId == sessionId ||
          d.endpoint == sessionId) {
        if (d.lanDeviceId.isNotEmpty) return d.lanDeviceId;
        if (d.id.isNotEmpty) return d.id;
      }
    }
    return sessionId;
  }

  ({double x, double y, double width, double height})? _savedFrameForSession(
    String sessionId, {
    String lanDeviceId = '',
  }) {
    final key = _windowFrameKey(sessionId, lanDeviceId: lanDeviceId);
    return _sessionWindowFrames[key] ??
        (lanDeviceId.isNotEmpty ? _sessionWindowFrames[lanDeviceId] : null) ??
        _sessionWindowFrames[sessionId];
  }

  bool hasSavedWindowFrame(String sessionId, {String lanDeviceId = ''}) =>
      _savedFrameForSession(sessionId, lanDeviceId: lanDeviceId) != null;

  Future<void> saveActiveSessionWindowFrame() async {
    final id = state.activeSessionId;
    if (id != null) await _saveCurrentSessionWindowFrame(id);
  }

  Future<void> _saveCurrentSessionWindowFrame(String sessionId) async {
    if (!(Platform.isMacOS || Platform.isWindows) || state.mobileViewer) return;
    if (state.fullscreen || state.smallWindowMode) return;
    final frame = await FarlinkNativeBridge.getSessionWindowFrame();
    if (frame == null) return;
    final key = _windowFrameKey(sessionId);
    _sessionWindowFrames[key] = frame;
    if (key != sessionId) _sessionWindowFrames[sessionId] = frame;
    _saveLocalUiPrefs();
  }

  Future<void> _restoreSessionWindowFrame(
    String sessionId, {
    String lanDeviceId = '',
  }) async {
    if (!(Platform.isMacOS || Platform.isWindows) || state.mobileViewer) return;
    final frame = _savedFrameForSession(sessionId, lanDeviceId: lanDeviceId);
    if (frame == null) return;
    await FarlinkNativeBridge.setSessionWindowFrame(
      x: frame.x,
      y: frame.y,
      width: frame.width,
      height: frame.height,
    );
  }

  String _resolvePreferredDisplayName({
    required String fallback,
    String remoteId = '',
    String lanAddress = '',
    int lanPort = 0,
    String lanDeviceId = '',
  }) {
    for (final ad in state.snapshot.account.devices) {
      final matched = (remoteId.isNotEmpty && ad.deviceId == remoteId) ||
          (lanDeviceId.isNotEmpty && ad.deviceId == lanDeviceId);
      if (matched && ad.alias.trim().isNotEmpty) {
        return ad.alias.trim();
      }
    }
    for (final d in state.snapshot.unifiedDevices) {
      final matched = (remoteId.isNotEmpty && d.id == remoteId) ||
          (lanDeviceId.isNotEmpty &&
              (d.id == lanDeviceId || d.lanDeviceId == lanDeviceId)) ||
          (lanAddress.isNotEmpty &&
              ((d.lanAddress == lanAddress && d.lanPort == lanPort) ||
                  (d.preferredLanAddress == lanAddress &&
                      d.preferredLanPort == lanPort)));
      if (matched && d.displayName.trim().isNotEmpty) {
        return d.displayName.trim();
      }
    }
    return fallback;
  }

  final FarlinkCoreFfi Function() _loadDesktopCore;
  FarlinkCoreFfi? _ffi;
  Timer? _coreRetryTimer;
  bool _sessionHandlersRegistered = false;
  Timer? _tickTimer;
  Timer? _microphoneTimer;
  int _lastVersion = -1;
  int _toastSeq = 0;
  bool _userNavigated = false;

  final String? _mobilePlatform;
  bool _mobileReady = false;
  int _nextAttempt = 0;
  int? _mobileAttempt;
  final _displayInbox = DisplayInviteInbox();
  bool _checkingInvite = false;
  int _signalEpoch = 0;
  final mobileCursor = MobileCursor();
  DisplayStartup? _displayStartup;
  int? _activeDisplayAttempt;
  Timer? _displayTimeout;
  int _fileBinding = 0;
  ValueChanged<Map<String, dynamic>>? _onFiles;
  bool get supportsAndroidFiles => _mobilePlatform == 'android';
  int? _mobileFailureNotifiedAttempt;
  Stopwatch? _mobileUpdateWatch;
  String _mobileHost = '';
  int _mobilePort = 0;
  String _mobileSignal = 'connecting';
  String _mobileDeviceId = '';
  String _mobileTrustedCertFingerprint = '';
  String _mobileTrustedCertPem = '';
  String _mobileDeviceName = '';
  String _mobileAppVersion = '';
  bool? _mobileSaveRemotePreviews;
  String? _mobileRemotePreviewSource;
  List<DeviceEntry> _mobileDevices = const [];
  MobileAccountSession? _mobileAccountSession;
  AccountState _mobileAccountState = const AccountState();
  int _mobileAccountGeneration = 0;
  Future<void>? _mobileRefreshFuture;
  final _pressedKeys = <int>{};
  String? _pressedKeyPeer;
  int _microphoneIntent = 0;
  final _pressedButtons = <int>{};
  ({String id, int? binding})? _buttonTarget;
  double _pointerX = 0;
  double _pointerY = 0;

  bool get hasLiveCore => _ffi != null || _mobileReady;

  bool get supportsAppLock => state.appLock != null && _ffi?.supportsAppLock == true;

  void recordAppActivity() {
    final lock = state.appLock;
    if (lock == null || !lock.enabled || lock.locked) return;
    if (_ffi?.appLock(AppLockAction.activity) == AppLockResult.locked) {
      _pullSnapshot(force: true);
    }
  }

  AppLockResult changeAppLock(
    AppLockAction action, {
    String? currentPassword,
    String? newPassword,
    int idleMinutes = 0,
    bool lockOnStart = false,
  }) {
    if (!supportsAppLock) return AppLockResult.unavailable;
    final result = _ffi!.appLock(
      action,
      currentPassword: currentPassword,
      newPassword: newPassword,
      idleMinutes: idleMinutes,
      lockOnStart: lockOnStart,
    );
    _pullSnapshot(force: true);
    return result;
  }

  String get localHostName => state.snapshot.local.hostName;

  Future<void> _startMobile() async {
    try {
      final settings = await FarlinkNativeBridge.startMobile();
      if (!mounted) return;
      if (settings['uiPreferencesDirectory'] case final String directory) {
        _androidPreferences = File('$directory/flutter_ui_prefs.json');
        _loadLocalUiPrefs();
      }
      _mobileAppVersion = (settings['app_version'] as String? ?? '').trim();
      _mobileHost = settings['host'] as String? ?? '';
      _mobilePort = (settings['port'] as num?)?.toInt() ?? 0;
      _mobileTrustedCertFingerprint =
          settings['trustedCertFingerprint'] as String? ?? '';
      final reportedName = (settings['device_name'] as String? ??
              settings['deviceName'] as String? ??
              '')
          .trim();
      if (!isGenericPlaceholderDeviceName(reportedName)) {
        _mobileDeviceName = reportedName;
      } else {
        final queried = await FarlinkNativeBridge.getMobileDeviceName();
        if (mounted && !isGenericPlaceholderDeviceName(queried)) {
          _mobileDeviceName = queried;
        }
      }
      final savedSkip = settings['skip_close_session_confirm'] ??
          settings['skipCloseSessionConfirm'] ??
          (settings['settings'] is Map
              ? (settings['settings'] as Map)['skip_close_session_confirm']
              : null);
      if (savedSkip is bool) {
        state = state.copyWith(skipCloseSessionConfirm: savedSkip);
      }
      _applyMobilePreviewPayload(settings);
      final savedRaw = await FarlinkNativeBridge.loadMobileAccountSession();
      if (!mounted) return;
      final restored = MobileAccountSession.tryFromJsonString(savedRaw);
      final expectedPort = _mobilePort > 0 ? _mobilePort : 9099;
      if (restored != null &&
          (_mobileHost.isEmpty ||
              (restored.host == _mobileHost && restored.port == expectedPort))) {
        _mobileAccountSession = restored;
      }
      _mobileReady = true;
      _publishMobileLocal();
      if (_mobileAccountSession != null) {
        unawaited(_mobileAccountSync(silent: true));
      }
    } catch (_) {
      if (mounted) _publishMobileLocal(error: '无法初始化远控核心');
    }
  }

  void _applyMobilePreviewPayload(Map<String, dynamic> payload) {
    final rawSettings = payload['settings'];
    if (rawSettings is Map) {
      final map = Map<String, dynamic>.from(rawSettings);
      if (map['save_remote_previews'] case final bool save) {
        _mobileSaveRemotePreviews = save;
      }
      if (map['remote_preview_source'] case final String src
          when src == 'wallpaper' || src == 'screenshot') {
        _mobileRemotePreviewSource = src;
      }
      if (map['video_quality_preset'] case final num preset) {
        _mobileSavedQualityPreset = preset.toInt().clamp(0, 4);
      } else if (payload['qualityPreset'] case final num preset) {
        _mobileSavedQualityPreset = preset.toInt().clamp(0, 4);
      }
      if (map['video_target_fps'] case final num fps when fps >= 15 && fps <= 240) {
        _mobileSavedTargetFps = fps.toInt();
      } else if (payload['targetFps'] case final num fps when fps >= 15 && fps <= 240) {
        _mobileSavedTargetFps = fps.toInt();
      }
    }
    final rawDevices = payload['devices'];
    if (rawDevices is List) {
      final parsed = <DeviceEntry>[];
      for (final item in rawDevices) {
        if (item is Map) {
          parsed.add(
            DeviceEntry.fromJson(Map<String, dynamic>.from(item)),
          );
        }
      }
      _mobileDevices = parsed;
    }
  }

  void _publishMobileLocal({String error = ''}) {
    final account = AccountState(
      signedIn: _mobileAccountSession != null,
      busy: _mobileAccountState.busy,
      username: _mobileAccountSession?.username ?? '',
      error: _mobileAccountState.error,
      errorCode: _mobileAccountState.errorCode,
      tlsError: _mobileAccountState.tlsError,
      serverHost: _mobileHost,
      serverPort: _mobilePort,
      totpRequired: _mobileAccountState.totpRequired,
      routerOnline: _mobileAccountSession?.routerOnline ?? false,
      onlineRouterCount: _mobileAccountSession?.onlineRouterCount ?? 0,
      controlPolicy: _mobileAccountSession?.controlPolicy,
      devices: _mobileAccountSession?.devices ?? const [],
    );
    final mergedQuick = _mergeAccountQuickLaunch(
      state.quickLaunchByDevice,
      account.devices,
    );
    state = state.copyWith(
      quickLaunchByDevice: mergedQuick,
      snapshot: CoreSnapshot(
        coreLoaded: _mobileReady,
        coreError: error,
        local: LocalDeviceState(
          platform: _mobilePlatform ?? 'ios',
          version: _mobileAppVersion,
          deviceId: _mobileDeviceId,
          hostName: _mobilePlatform == 'android' ? _mobileDeviceName : '',
          signalStatus: _mobileSignal,
          signalTlsError: _mobileSignal == 'tls_cert_error',
          signalConnected: _mobileSignal == 'connected',
          selfHosted: _mobileHost.isNotEmpty,
          serverHost: _mobileHost,
          serverPort: _mobilePort,
          trustedServerCertFingerprint: _mobileTrustedCertFingerprint,
          trustedServerCertManaged: _mobileTrustedCertFingerprint.isNotEmpty,
          saveRemotePreviews: _mobileSaveRemotePreviews,
          reportedRemotePreviewSource: _mobileRemotePreviewSource,
          lanAvailable: _mobileReady,
        ),
        account: account,
        devices: _mobileDevices,
      ),
    );
  }

  bool get _mobileDisplayIdle => mounted && _mobileReady && _mobileAttempt == null &&
      state.activeSessionId == null && !state.appLocked && !state.snapshot.account.busy &&
      WidgetsBinding.instance.lifecycleState == AppLifecycleState.resumed;

  Future<void> _receiveDisplayInvite(Map<String, dynamic> event) async {
    if (_checkingInvite || !_mobileDisplayIdle) return;
    int now() => DateTime.now().millisecondsSinceEpoch ~/ 1000;
    final invite = _displayInbox.take(event, state.snapshot, now());
    if (invite == null) return;
    final owner = state.snapshot.account;
    final epoch = _signalEpoch;
    final nextAttempt = _nextAttempt;
    _checkingInvite = true;
    try {
      // Never use the cached roster alone as consent to connect. It can
      // remain stale after a revocation or while the phone is suspended.
      final trusted = await loadMobileTrustedDevices().timeout(const Duration(seconds: 12));
      if (!_mobileDisplayIdle || epoch != _signalEpoch || _nextAttempt != nextAttempt ||
          !invite.eligible(state.snapshot, now()) || !invite.trustedBy(trusted)) {
        return;
      }
      final current = state.snapshot.account;
      if (current.username != owner.username || current.serverHost != owner.serverHost ||
          current.serverPort != owner.serverPort) {
        return;
      }
      unawaited(_connectMobile(remoteId: invite.from, password: '',
          rememberPassword: false, viewOnly: false, displayInvite: invite));
    } catch (_) {
      if (mounted && _mobileDisplayIdle && epoch == _signalEpoch) {
        emitToast('暂时无法验证副屏设备，请检查账号连接', isError: true);
      }
    } finally {
      _checkingInvite = false;
    }
  }

  void _clearDisplayStartup() {
    _displayTimeout?.cancel();
    _displayTimeout = null;
    _displayStartup = null;
  }

  void _abortDisplay(DisplayStartup startup, String message) {
    if (!mounted || _displayStartup != startup || _mobileAttempt != startup.attempt) return;
    _clearDisplayStartup();
    // Do not fall through to an ordinary primary-display session.
    unawaited(disconnectActiveSession());
    emitToast(message, isError: true);
  }

  Future<void> _advanceDisplay(DisplayStartup startup, Map<String, dynamic> event) async {
    final session = state.activeSession;
    if (session == null || _mobileAttempt != startup.attempt || _displayStartup != startup) return;
    final view = WidgetsBinding.instance.platformDispatcher.implicitView;
    final panel = view == null ? null : DisplayPanel.of(view).size;
    switch (startup.advance(session, event,
        panel: panel, viewRefreshHz: view?.display.refreshRate)) {
      case null:
        return;
      case DisplayFailed(:final message):
        _abortDisplay(startup, message);
      case DisplayCommand(:final action, :final args):
        if (WidgetsBinding.instance.lifecycleState != AppLifecycleState.resumed ||
            !await _runMobileCommand(startup.attempt, action, args)) {
          _abortDisplay(startup, '无法启用无线副屏，请保持 Farlink 在前台并重试');
        }
      case DisplayReady():
        _activeDisplayAttempt = startup.attempt;
        _clearDisplayStartup();
        state = state.copyWith(preparingDisplay: false);
        // The final route may have arrived while the virtual output was
        // being bound. A frame event need not contain another route update.
        syncRouteQuality(state.activeSession);
    }
  }

  void _onMobileEvent(String method, Map<String, dynamic> args) {
    if (!mounted) return;
    if (method == 'mobileControlPolicyChanged') {
      if (_mobileAccountSession != null) unawaited(_mobileAccountSync(silent: true));
      return;
    }
    if (method == 'mobileControlActivity') {
      final payload = args['report'];
      if (payload is String && payload.length <= 16384) {
        try {
          final message = jsonDecode(payload);
          if (message is Map<String, dynamic>) receiveControlActivity(message);
        } on FormatException {
          // A bad update never changes a valid viewer list.
        }
      } else if (payload == null) {
        receiveControlActivity(args);
      }
      return;
    }
    if (method == 'mobileDisplayInvite') {
      unawaited(_receiveDisplayInvite(args));
      return;
    }
    if (method == 'mobileFiles') {
      if (args['binding'] == _fileBinding) _onFiles?.call(args);
      return;
    }
    if (method == 'mobileEvent' && args['automation_result'] is String) {
      try {
        final decoded = jsonDecode(args['automation_result'] as String);
        if (decoded is Map<String, dynamic>) {
          final id = (decoded['id'] as num?)?.toInt();
          if (id != null) {
            final waiter = _mobileAutomationWaiters.remove(id);
            if (waiter != null && !waiter.isCompleted) {
              final ok = decoded['ok'] == true;
              final body = decoded['result'];
              final entry = ok && body is Map<String, dynamic>
                  ? Map<String, dynamic>.from(body)
                  : <String, dynamic>{};
              entry['ok'] = ok;
              if (!ok) entry['error'] = decoded['error'];
              waiter.complete(entry);
            }
          }
        }
      } catch (_) {}
      return;
    }
    if (method == 'mobileSignal') {
      final prevSignal = _mobileSignal;
      if (args['status'] != prevSignal || args['deviceId'] != _mobileDeviceId) ++_signalEpoch;
      _mobileSignal = args['status'] as String? ?? 'closed';
      _mobileDeviceId = args['deviceId'] as String? ?? '';
      if (args['trustedCertFingerprint'] case final String fp) {
        _mobileTrustedCertFingerprint = fp;
      }
      _publishMobileLocal();
      if (_mobileSignal == 'connected' &&
          prevSignal != 'connected' &&
          _mobileAccountSession != null) {
        unawaited(_mobileAccountSync(silent: true));
      }
      return;
    }
    if (method == 'mobilePreviewState') {
      _applyMobilePreviewPayload(args);
      _publishMobileLocal();
      return;
    }
    if (method == 'mobileUpdateProgress') {
      final dlStatus = (args['status'] as String? ?? 'idle').trim();
      final downloaded = (args['downloadedBytes'] as num?)?.toInt() ?? 0;
      final total = (args['totalBytes'] as num?)?.toInt() ?? 0;
      final err = (args['error'] as String? ?? '').trim();
      state = state.copyWith(
        mobileUpdate: state.mobileUpdate.copyWith(
          downloadStatus: dlStatus,
          downloadedBytes: downloaded,
          totalBytes: total > 0 ? total : state.mobileUpdate.totalBytes,
          error: err,
        ),
      );
      if (dlStatus == 'failed' && err.isNotEmpty) {
        emitToast('下载更新失败', detail: err, isError: true);
      } else if (dlStatus == 'needs_permission') {
        emitToast('请允许「安装未知应用」权限后返回继续安装');
      }
      return;
    }
    final attempt = _mobileAttempt;
    if (method == 'mobileCursor') {
      final viewer = state.activeSession;
      final packet = args['packet'];
      final slot = args['slot'];
      if (viewer != null && viewer.isConnected && !viewer.hostDisconnected &&
          attempt != null && args['attempt'] == attempt && packet is Uint8List &&
          slot is int && slot == (viewer.displays.received ?? viewer.selectedDisplay) &&
          viewer.displays.showingVirtual(slot)) {
        mobileCursor.receive(packet, slot);
      }
      return;
    }
    if (method != 'mobileSession' ||
        attempt == null ||
        args['attempt'] != attempt) {
      return;
    }
    final session = state.activeSession;
    if (session == null) return;
    final update = hostUpdateNotice(args['host_update']);
    if (update != null && session.isConnected && session.hostUpdate == null) {
      _mobileUpdateWatch = Stopwatch()..start();
    }
    // If installation was dismissed, release the still only on a fresh
    // frame-rate report from the same live stream. ICE can look connected
    // for several seconds after a real shutdown.
    final survived = session.hostUpdate != null && session.isConnected &&
        (_mobileUpdateWatch?.elapsed.inSeconds ?? 0) >= 10 &&
        ((args['fps'] as num?) ?? 0) > 0;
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
    if (repeatedPrivacy || (repeatedFps && !survived)) return;
    final status = args['status'] as String?;
    final errorDetail = (args['error'] as String?)?.trim() ?? '';
    final rejected = args['credentialRejected'] as bool?;
    final name = (args['displayName'] as String?)?.trim() ?? '';
    // A desktop-initiated display has no mobile reconnect screen. Retire
    // this attempt so the next invitation can open a fresh virtual screen.
    if (_activeDisplayAttempt == attempt &&
        (status == 'closed' || status == 'failed' || status == 'disconnected' ||
            args['host_disconnected'] == true)) {
      unawaited(disconnectActiveSession());
      return;
    }
    if (status == 'closed' || status == 'disconnected' || status == 'failed') {
      _pressedKeys.clear();
      _pressedKeyPeer = null;
      _pressedButtons.clear();
      _buttonTarget = null;
    }
    final trustReason =
        ((args['trust_reject_reason'] as String?) ??
                (args['trustRejectReason'] as String?) ??
                ((status == 'failed' || status == 'disconnected') &&
                        errorDetail.isNotEmpty
                    ? errorDetail
                    : null))
            ?.trim();
    if ((status == 'failed' || status == 'disconnected') &&
        errorDetail.isNotEmpty &&
        session.hostUpdate == null && _mobileFailureNotifiedAttempt != attempt) {
      _mobileFailureNotifiedAttempt = attempt;
      emitToast(
        rejected == true ? '身份验证失败' : '连接失败',
        detail: errorDetail,
        isError: true,
      );
    }
    final hasNetworkUpdate = SessionNetworkStats.hasAnyKey(args);
    final hdrError = args['hdrError'] as String?;
    if (hdrError != null && hdrError.isNotEmpty) {
      emitToast(sessionMediaReason(hdrError), isError: true);
    }
    final hasMediaUpdate =
        args.containsKey('hdrUnavailable') || args.containsKey('hdrRequested') ||
        args.containsKey('audio_data_encrypted') ||
        args.containsKey('video_chroma') ||
        args.containsKey('video_decoded_bits') ||
        args.containsKey('video_texture');
    final hasDisplayCaps =
        args.containsKey('display_sources') ||
        args.containsKey('can_create_virtual_display') ||
        args.containsKey('owned_virtual_key') ||
        args.containsKey('owned_virtual_keys') ||
        args.containsKey('virtual_display_pending') ||
        args.containsKey('virtual_display_error');
    final hasSuperScreen = args['super_screen'] is Map;
    _updateSessionOverride(
      session.remoteId,
      (s) => s.copyWith(
        status: status,
        hostDisconnected: args['host_update_cancelled'] == true ||
            (args['host_disconnected'] == true && s.hostUpdate == null) ? true : null,
        hostUpdate: session.isConnected ? update : null,
        clearHostUpdate: survived || args['host_update_cancelled'] == true,
        connectionPhase: (args['connection_phase'] as String?) ??
            (args['connectionPhase'] as String?),
        connectionDetail: (args['connection_detail'] as String?) ??
            (args['connectionDetail'] as String?),
        displayName: _resolvePreferredDisplayName(
          fallback: name.isNotEmpty ? name : s.displayName,
          remoteId: s.remoteId,
          lanAddress: s.lanAddress,
          lanPort: s.lanPort,
          lanDeviceId: s.lanDeviceId,
        ),
        traversal: args['traversal'] as String?,
        supportsPowerActions: args['supports_power_actions'] as bool? ??
            args['supportsPowerActions'] as bool?,
        width: (args['width'] as num?)?.toInt(),
        height: (args['height'] as num?)?.toInt(),
        displayCount: (args['displayCount'] as num?)?.toInt(),
        selectedDisplay: (args['selectedDisplay'] as num?)?.toInt(),
        displays: hasDisplayCaps
            ? SessionDisplays.mergeMobile(s.displays, args,
                (args['selectedDisplay'] as num?)?.toInt() ?? s.selectedDisplay)
            : null,
        superScreen: hasSuperScreen
            ? SessionSuperScreenState.fromJson(args['super_screen'])
            : null,
        platform: args['platform'] as String?,
        credentialRejected: args['credentialRejected'] as bool?,
        trustRejectReason: (trustReason != null && trustReason.isNotEmpty)
            ? trustReason
            : null,
        privacyAvailable: args['privacyAvailable'] as bool?,
        privacyActive: args['privacyActive'] as bool?,
        fps: (args['fps'] as num?)?.toInt(),
        targetFps: (args['targetFps'] as num?)?.toInt(),
        qualityPreset: (args['qualityPreset'] as num?)?.toInt(),
        supportsHighFps: args['supportsHighFps'] as bool?,
        maxFps: (args['maxFps'] as num?)?.toInt(),
        supportsVideoSettings: args['supportsVideoSettings'] as bool?,
        supportsResolutionCap: args['supportsResolutionCap'] as bool?,
        maxCustomBitrateMbps: (args['maxCustomBitrateMbps'] as num?)?.toInt().clamp(0, 500),
        network: hasNetworkUpdate ? s.network.mergeFromJson(args) : null,
        media: hasMediaUpdate
            ? s.media.copyWith(
                chroma: args['video_chroma'] as String?,
                decodedBits: (args['video_decoded_bits'] as num?)?.toInt(),
                texture: args['video_texture'] as String?,
                hdrRequested: args['hdrRequested'] as bool?,
                hdrActive: args['hdrActive'] as bool?,
                hdrInput: args['hdrInput'] as bool?,
                hdrUnavailable: args['hdrUnavailable'] as String?,
                audioDataEncrypted: args['audio_data_encrypted'] as bool?,
              )
            : null,
      ),
    );
    final currentViewer = state.activeSession;
    if (currentViewer == null || !currentViewer.isConnected || currentViewer.hostDisconnected ||
        currentViewer.displays.received != session.displays.received ||
        !currentViewer.displays.showingVirtual(currentViewer.selectedDisplay)) {
      mobileCursor.reset();
    }
    if (_displayStartup case final startup?) {
      unawaited(_advanceDisplay(startup, args));
    }
    if (!state.preparingDisplay && (args.containsKey('traversal') ||
        args.containsKey('supportsVideoSettings') || status != null)) {
      syncRouteQuality(state.activeSession);
    }
  }

  Future<Uint8List?> takeMobileUpdateFrame() async {
    final attempt = _mobileAttempt;
    if (attempt == null || state.activeSession?.hostUpdate == null) return null;
    final picture = await FarlinkNativeBridge.takeMobileUpdateFrame(attempt);
    return mounted && _mobileAttempt == attempt && !state.appLocked ? picture : null;
  }

  Future<void> _connectMobile({
    String host = '',
    int port = 0,
    String remoteId = '',
    String savedDeviceId = '',
    required String password,
    required bool rememberPassword,
    required bool viewOnly,
    DisplayInvite? displayInvite,
    int? retryIpFamily,
  }) async {
    final retry = retryIpFamily != null;
    if (!_mobileReady || _mobileAttempt != null) return;
    final device = _deviceForSession(remoteId, savedDeviceId, host, port);
    final key = _routeKey(device?.id ?? (host.isEmpty ? remoteId : 'lan:$host:$port'));
    final family = retryIpFamily ?? _routes.ipFamily(key);
    if (host.isNotEmpty && !matchesIpFamily(host, family)) {
      emitToast(sessionMediaReason('ip_family_mismatch'), isError: true);
      return;
    }
    final attempt = ++_nextAttempt;
    if (!retry) ++_sessionActivation;
    // The in-window reconnect state already explains transient errors.
    // Suppress duplicate native error events and registration failures.
    if (retry) _mobileFailureNotifiedAttempt = attempt;
    _mobileUpdateWatch = null;
    mobileCursor.reset();
    _mobileAttempt = attempt;
    if (displayInvite != null) {
      final startup = _displayStartup = DisplayStartup(attempt, displayInvite);
      _displayTimeout = Timer(const Duration(seconds: 40),
          () => _abortDisplay(startup, '无线副屏连接超时，请在电脑上检查权限与连接确认'));
    }
    final id = host.isEmpty ? remoteId : 'lan/$attempt';
    final mode = displayInvite != null ? 'auto' : host.isNotEmpty ? 'direct' : device != null
        ? connectionPreference(device).mode : _routes.connection(key)?.mode ?? 'auto';
    final fallback = RouteQuality(_mobileSavedQualityPreset, _mobileSavedTargetFps);
    final firstRoute = host.isNotEmpty ? 'lan' : mode == 'p2p' ? 'direct' : 'relay';
    final profile = _routes.quality(key, firstRoute, fallback);
    _profileKey = key;
    _initialQuality = fallback;
    _appliedRoute = null;
    _appliedHdrRoute = null;
    final fallbackTitle = host.isEmpty
        ? remoteId
        : host.contains(':')
        ? '[$host]:$port'
        : '$host:$port';
    final resolvedTitle = _resolvePreferredDisplayName(
      fallback: fallbackTitle,
      remoteId: host.isEmpty ? remoteId : '',
      lanAddress: host,
      lanPort: port,
      lanDeviceId: savedDeviceId,
    );
    final session = RemoteSessionState(
      remoteId: id,
      displayName: resolvedTitle,
      lanAddress: host,
      lanPort: port,
      lanDeviceId: savedDeviceId,
      watchOnly: viewOnly,
      viewOnlyLocked: retry && (state.activeSession?.viewOnlyLocked ?? false),
      connectionMode: mode,
      ipFamily: family,
      qualityPreset: profile.preset,
      targetFps: profile.fps,
      supportsVideoSettings: false,
      audioMuted: false,
    );
    state = state.copyWith(
      activeSessionId: id,
      preparingDisplay: displayInvite != null,
      clearError: true,
      clearTextureId: true,
      sessionOverrides: {id: session},
    );
    try {
      final texture = await FarlinkNativeBridge.connectMobile(
        accountTrustOnly: displayInvite != null,
        connectionMode: mode,
        ipFamily: family,
        preset: profile.preset,
        fps: profile.fps,
        attempt: attempt,
        host: host,
        port: port,
        remoteId: remoteId,
        password: password,
        viewOnly: viewOnly,
        rememberPassword: rememberPassword,
        savedDeviceId: savedDeviceId,
      );
      if (mounted && _mobileAttempt == attempt) {
        state = state.copyWith(activeTextureId: texture);
      }
    } catch (error) {
      if (mounted && _mobileAttempt == attempt) {
        if (_displayStartup case final startup?) {
          _abortDisplay(startup, '无法连接无线副屏，请检查电脑的同账号控制设置');
          return;
        }
        _updateSessionOverride(id, (s) => s.copyWith(status: 'failed'));
        if (_mobileFailureNotifiedAttempt != attempt) {
          _mobileFailureNotifiedAttempt = attempt;
          if (error is PlatformException) {
            final msg = error.message?.trim() ?? '';
            if (msg.isNotEmpty) {
              emitToast('连接失败', detail: msg, isError: true);
            }
          }
        }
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

  // The update installer and the Windows service can both be releasing a
  // profile. Retry on the event loop, with no native handles held between tries.
  static const _profileRetryMs = [200, 600, 1500, 3000];

  void retryDesktopCore() {
    if (state.snapshot.coreError.isEmpty || _coreRetryTimer != null) return;
    _initCore();
  }

  void _initCore([int retry = 0]) {
    if (!mounted || _mobilePlatform != null || _ffi != null) return;
    FarlinkCoreFfi? ffi;
    int? rc;
    try {
      ffi = _loadDesktopCore();
      rc = ffi.start();
      if (rc == 0) {
        _ffi = ffi;
        _pullSnapshot(force: true);
        if (state.snapshot.coreLoaded) {
          _tickTimer = Timer.periodic(
            const Duration(milliseconds: 60),
            (_) => _onTick(),
          );
          return;
        }
      }
    } catch (_) {
      // Loader errors can contain local paths. Keep them out of the UI.
    }
    _ffi = null;
    ffi?.dispose();
    final busy = rc == FarlinkCoreFfi.startProfileBusy;
    final pending = busy && retry < _profileRetryMs.length;
    if (pending) {
      _coreRetryTimer = Timer(Duration(milliseconds: _profileRetryMs[retry]), () {
        _coreRetryTimer = null;
        _initCore(retry + 1);
      });
    }
    state = state.copyWith(
      snapshot: CoreSnapshot(
        coreRetryPending: pending,
        coreError: pending
            ? '正在等待设备配置可用，稍后将自动重试。'
            : busy
            ? '设备配置仍被占用。请稍后重试，无需重新登录。'
            : rc == FarlinkCoreFfi.startProfileUnavailable
            ? '无法读取本机的设备配置。请检查配置文件和访问权限后重试。'
            : '无法启动 Farlink 核心服务。请重试或检查客户端安装。',
      ),
    );
  }

  void _onTick() {
    final ffi = _ffi;
    if (ffi == null) return;
    final homeVisible =
        state.activeSessionId == null || state.sessionViewId != null;
    ffi.tick(
      lanVisible:
          homeVisible &&
          (state.section == HomeSection.allDevices ||
              state.section == HomeSection.deviceDetail ||
              state.section == HomeSection.remoteAssist),
    );
    _pullSnapshot(force: false);
  }

  void _pullSnapshot({required bool force}) {
    final ffi = _ffi;
    if (ffi == null) return;
    final ver = ffi.stateVersion();
    if (!force && ver == _lastVersion) return;
    final raw = ffi.snapshotJson();
    if (raw.isEmpty || raw == '{}') return;
    try {
      final next = CoreSnapshot.fromJsonString(raw);
      _lastVersion = next.stateVersion;
      final active = state._activeInputSession;
      if (active != null && active.isConnected &&
          !next.sessions.any((s) => s.remoteId == active.remoteId &&
              s.media.binding == active.media.binding &&
              s.isConnected && !s.watchOnly && !s.viewOnlyLocked)) {
        releaseSessionInput();
      }
      final before = state;
      final locking = next.appLock?.locked == true && !before.appLocked;
      final mergedQuick = _mergeAccountQuickLaunch(
        before.quickLaunchByDevice,
        next.account.devices,
      );
      final updated = before
          .copyWith(quickLaunchByDevice: mergedQuick)
          .withDesktopSnapshot(next, userNavigated: _userNavigated);

      if (locking) {
        ++_sessionActivation;
        _windowBadge = null;
        ++_microphoneIntent;
        state = updated.copyWith(
          clearActiveSession: true,
          clearSessionViewId: true,
          clearTextureId: true,
          smallWindowMode: false,
          fullscreen: false,
          sessionOverrides: const {},
        );
        if (before.activeSessionId case final id?) {
          unawaited(
            FarlinkNativeBridge.unregisterVideoTexture(id).catchError((Object _) {}),
          );
        }
        if (before.smallWindowMode) {
          unawaited(setSmallWindowMode(false).catchError((Object _) {}));
        }
        if (before.fullscreen && before.sessionViewId == null) {
          unawaited(setFullscreen(false));
        }
        if (before.sessionViewId != null) {
          unawaited(
            Future.any([
              WidgetsBinding.instance.endOfFrame,
              Future<void>.delayed(const Duration(milliseconds: 50)),
            ]).then((_) {
              return FarlinkNativeBridge.closeSessionWindow().catchError((
                Object _,
              ) {});
            }),
          );
        }
      } else {
        state = updated;
      }
      desktopWake.reconcile(before.snapshot, next);
      for (final event in next.controlEvents) {
        receiveControlActivity(event);
      }
      final activeNext = updated.activeSession;
      syncSessionPresentation();
      syncRouteQuality(activeNext);
      if (activeNext != null) {
        final micError = activeNext.media.microphoneError;
        if (micError != null && micError.startsWith('host_cable_') &&
            before.activeSession?.media.microphoneError != micError) {
          emitToast(sessionMediaReason(micError), isError: true);
        }
        final clipState = activeNext.clipboardFileState;
        if (clipState != _lastClipboardFileState) {
          _lastClipboardFileState = clipState;
          if (clipState == 'receiving') {
            emitToast(
              '正在同步剪贴板文件…',
              detail: activeNext.clipboardFileCount > 0
                  ? '${activeNext.clipboardFileCount} 个文件'
                  : null,
            );
          } else if (clipState == 'completed') {
            emitToast(
              '剪贴板文件已就绪',
              detail: activeNext.clipboardFileCount > 0
                  ? '已同步 ${activeNext.clipboardFileCount} 个文件'
                  : null,
            );
          } else if (clipState == 'failed') {
            emitToast(
              '剪贴板文件同步失败',
              detail: activeNext.clipboardFileError.isNotEmpty
                  ? activeNext.clipboardFileError
                  : null,
              isError: true,
            );
          }
        }
      }
      for (final notice in next.shellDragNotices) {
        final msg = (notice['message'] as String? ?? '').trim();
        final fileName = (notice['file_name'] as String? ?? '').trim();
        final code = (notice['code'] as String? ?? '').trim();
        final isError = code.isNotEmpty &&
            code != 'sent' &&
            code != 'completed' &&
            code != 'ok' &&
            code != 'queued';
        if (msg.isNotEmpty) {
          emitToast(
            msg,
            detail: fileName.isNotEmpty ? fileName : null,
            isError: isError,
          );
        }
      }
      for (final res in next.deviceActionResults) {
        final op = (res['op'] as String? ?? '').trim();
        final ok = res['ok'] == true;
        final route = (res['route'] as String? ?? '').trim();
        final routerName = (res['router_name'] as String? ?? '').trim();
        final message = (res['message'] as String? ?? '').trim();
        final error = (res['error'] as String? ?? '').trim();
        if (op == 'wireless_display') {
          if (ok) {
            emitToast('无线副屏已开启');
          } else {
            emitToast(switch (error) {
              'offline' => '移动设备已离线',
              'rate_limited' => '请求过于频繁，请稍后重试',
              'timeout' => '副屏连接超时，请在移动设备上打开新版 Farlink 并保持前台运行',
              _ => '无法连接副屏，请检查账号同步和同账号控制设置',
            }, isError: true);
          }
        } else if (op == 'wake_device') {
          final id = (res['device_id'] as String? ?? '').trim();
          if (desktopWake[id] != null) {
            if (!ok) {
              desktopWake.fail(id);
            } else if (route == 'lan' || route == 'router') {
              desktopWake.sent(id, routed: route == 'router');
            }
            continue;
          }
          if (ok) {
            final title = route == 'router'
                ? '已通过路由端发送远程开机包'
                : '已在当前局域网广播唤醒包';
            final detail = routerName.isNotEmpty
                ? routerName
                : (message.isNotEmpty ? message : null);
            emitToast(title, detail: detail);
          } else {
            emitToast(
              '远程开机发送失败',
              detail: error.isNotEmpty ? error : (message.isNotEmpty ? message : null),
              isError: true,
            );
          }
        } else if (op == 'rename_device') {
          if (!ok && error.isNotEmpty) {
            emitToast('同步设备名称失败', detail: error, isError: true);
          }
        }
      }
    } catch (_) {}
  }

  void emitToast(String title, {
    String? detail,
    bool isError = false,
    ToastSymbol symbol = ToastSymbol.info,
  }) {
    if (state.appLocked) return;
    state = state.copyWith(
      latestToast: ToastMessage(
        id: ++_toastSeq,
        symbol: symbol,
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

  void setAllowRemoteAssist(bool enabled) {
    if (state.configuredRemoteAssist == null) return;
    _pullSnapshot(force: true);
    final current = state.configuredRemoteAssist;
    if (current == null || current == enabled) return;
    final rc = sendRemoteAssistRequest(enabled);
    _pullSnapshot(force: true);
    if (rc != 0 || state.configuredRemoteAssist != enabled) {
      emitToast('本机未确认远程协助设置已生效', isError: true);
      return;
    }
    emitToast(enabled ? '已允许远程协助' : '已关闭远程协助');
  }

  @protected
  int? sendRemoteAssistRequest(bool enabled) => _ffi?.updateSettingsJson(
    jsonEncode({'allow_remote_assist': enabled}),
  );

  void setConfirmIncomingConnections(bool enabled) {
    if (state.configuredConfirmIncomingConnections == null) return;
    _pullSnapshot(force: true);
    final current = state.configuredConfirmIncomingConnections;
    if (current == null || current == enabled) return;
    final rc = sendConfirmIncomingConnectionsRequest(enabled);
    _pullSnapshot(force: true);
    if (rc != 0 || state.configuredConfirmIncomingConnections != enabled) {
      emitToast('本机未确认入站弹窗设置已生效', isError: true);
      return;
    }
    emitToast(enabled ? '已开启连接前本机弹窗确认' : '已关闭连接前本机弹窗确认');
  }

  @protected
  int? sendConfirmIncomingConnectionsRequest(bool enabled) =>
      _ffi?.updateSettingsJson(
        jsonEncode({'confirm_incoming_connections': enabled}),
      );

  void setIncomingConfirmationUi(bool enabled, {bool refresh = true}) {
    if (!state.snapshot.coreLoaded || state.mobileViewer) return;
    sendIncomingConfirmationUiRequest(enabled);
    if (refresh) _pullSnapshot(force: true);
  }

  @protected
  Map<String, dynamic>? sendIncomingConfirmationUiRequest(bool enabled) =>
      _ffi?.sessionTool('', {
        'op': 'incoming_confirmation_ui',
        'enabled': enabled,
      });

  bool decideIncomingRequest(
    String remoteId,
    int ticket, {
    required bool allow,
  }) {
    if (!state.snapshot.coreLoaded || state.mobileViewer || state.appLocked) {
      return false;
    }
    final rows = state.snapshot.incomingConfirmationRequests;
    if (!rows.any((row) => row.remoteId == remoteId && row.ticket == ticket)) {
      emitToast('该连接请求已过期或变更', isError: true);
      return false;
    }
    final result = sendIncomingConfirmationDecision(
      remoteId,
      ticket,
      allow: allow,
    );
    if (result?['ok'] != true) {
      emitToast(switch (result?['error']) {
        'session_replaced' => '该连接请求已过期或变更',
        'app_locked' => '客户端已锁定',
        _ => '无法处理该连接请求',
      }, isError: true);
    }
    _pullSnapshot(force: true);
    return result?['ok'] == true;
  }

  @protected
  Map<String, dynamic>? sendIncomingConfirmationDecision(
    String remoteId,
    int ticket, {
    required bool allow,
  }) => _ffi?.sessionTool(remoteId, {
    'op': 'decide_incoming_request',
    'ticket': ticket,
    'allow': allow,
  });

  void setVerifyMode(int idx) {
    state = state.copyWith(verifyModeIndex: idx);
  }

  @protected
  Map<String, dynamic>? sendHostPasswordCommand(Map<String, dynamic> request) =>
      _ffi?.sessionTool('', request);

  String _hostPasswordErrorMessage(Object? code, {bool lan = false}) =>
      switch (code) {
        'app_locked' => '客户端已锁定，请先解锁',
        'signal_disconnected' => '信令服务未连接，无法更新访问密码',
        'password_pending' => '密码正在更新中，请稍候',
        'invalid_password' => '密码须为 6–64 位可见 ASCII 字符且不含 @',
        'six_only' => '当前信令服务器仅允许 6 位访问密码',
        'lan_unavailable' => '局域网直连未启用',
        'stage_failed' || 'send_failed' => '发送修改密码请求失败，请检查网络',
        'unsupported' || null =>
          lan ? '当前核心不支持修改局域网直连密码' : '当前核心不支持修改访问密码',
        _ => lan ? '修改局域网直连密码失败' : '修改访问密码失败',
      };

  bool refreshHostPassword() {
    if (state.mobileViewer) return false;
    final result = sendHostPasswordCommand({'op': 'refresh_host_password'});
    _pullSnapshot(force: true);
    if (result?['ok'] == true) {
      emitToast('已发起随机刷新访问密码');
      return true;
    }
    emitToast(_hostPasswordErrorMessage(result?['error']), isError: true);
    return false;
  }

  bool setHostPassword(String password) {
    if (state.mobileViewer) return false;
    if (!isValidFarlinkAccessPassword(password)) {
      emitToast(_hostPasswordErrorMessage('invalid_password'), isError: true);
      return false;
    }
    final result = sendHostPasswordCommand({
      'op': 'set_host_password',
      'password': password,
    });
    _pullSnapshot(force: true);
    if (result?['ok'] == true) {
      emitToast('已提交自定义访问密码');
      return true;
    }
    emitToast(_hostPasswordErrorMessage(result?['error']), isError: true);
    return false;
  }

  bool refreshLanPassword() {
    if (state.mobileViewer) return false;
    final result = sendHostPasswordCommand({'op': 'refresh_lan_password'});
    _pullSnapshot(force: true);
    if (result?['ok'] == true) {
      emitToast('已生成新的局域网直连密码');
      return true;
    }
    emitToast(
      _hostPasswordErrorMessage(result?['error'], lan: true),
      isError: true,
    );
    return false;
  }

  bool setLanPassword(String password) {
    if (state.mobileViewer) return false;
    if (!isValidFarlinkAccessPassword(password)) {
      emitToast(
        _hostPasswordErrorMessage('invalid_password', lan: true),
        isError: true,
      );
      return false;
    }
    final result = sendHostPasswordCommand({
      'op': 'set_lan_password',
      'password': password,
    });
    _pullSnapshot(force: true);
    if (result?['ok'] == true) {
      emitToast('已更新局域网直连密码');
      return true;
    }
    emitToast(
      _hostPasswordErrorMessage(result?['error'], lan: true),
      isError: true,
    );
    return false;
  }

  void toggleFavorite(String deviceId) {
    final next = Set<String>.from(state.favoriteDeviceIds);
    final added = next.add(deviceId);
    if (!added) next.remove(deviceId);
    state = state.copyWith(favoriteDeviceIds: next);
    emitToast(added ? '已添加到收藏设备' : '已取消收藏');
  }

  int _mobileSavedQualityPreset = 2;
  int _mobileSavedTargetFps = 60;
  String _lastClipboardFileState = 'idle';
  // Data-only connections opened for a home page tool, by number of users.
  final _toolConnections = <String, int>{};
  int _mobileAutomationReqSeq = 1000;
  final Map<int, Completer<Map<String, dynamic>?>> _mobileAutomationWaiters = {};
  int _mobileProbeSeq = 0;

  Map<String, List<QuickLaunchItem>> _mergeAccountQuickLaunch(
    Map<String, List<QuickLaunchItem>> current,
    List<AccountDeviceEntry> accountDevices,
  ) {
    Map<String, List<QuickLaunchItem>>? updated;
    for (final ad in accountDevices) {
      if (ad.quickLaunchJson.trim().isEmpty) continue;
      final existing = (updated ?? current)[ad.deviceId];
      try {
        final decoded = jsonDecode(ad.quickLaunchJson);
        if (decoded is! List || decoded.isEmpty) continue;
        final existingIcons = <String, String>{
          if (existing != null)
            for (final e in existing)
              if (e.iconBase64.isNotEmpty && e.command.isNotEmpty)
                e.command.toLowerCase(): e.iconBase64,
        };
        final parsed = <QuickLaunchItem>[];
        for (final row in decoded) {
          if (row is! Map) continue;
          final title = (row['title'] as String? ?? '').trim();
          final cmd = (row['command'] as String? ?? '').trim();
          if (title.isEmpty && cmd.isEmpty) continue;
          final syncedIcon = (row['icon_b64'] as String? ?? '').trim();
          final icon = syncedIcon.isNotEmpty
              ? syncedIcon
              : (existingIcons[cmd.toLowerCase()] ?? '');
          parsed.add(
            QuickLaunchItem(
              id: (row['id']?.toString() ?? '${parsed.length}'),
              title: title.isNotEmpty ? title : cmd,
              command: cmd,
              iconBase64: icon,
            ),
          );
        }
        if (parsed.isEmpty) continue;
        if (existing != null && existing.isNotEmpty) {
          // Fill in any missing thumbnails on existing local entries from synced icons.
          final syncedByCmd = <String, String>{
            for (final p in parsed)
              if (p.iconBase64.isNotEmpty && p.command.isNotEmpty)
                p.command.toLowerCase(): p.iconBase64,
          };
          var filled = false;
          final merged = <QuickLaunchItem>[];
          for (final item in existing) {
            final replacement = item.iconBase64.isEmpty
                ? syncedByCmd[item.command.toLowerCase()]
                : null;
            if (replacement != null && replacement.isNotEmpty) {
              filled = true;
              merged.add(
                QuickLaunchItem(
                  id: item.id,
                  title: item.title,
                  command: item.command,
                  iconBase64: replacement,
                ),
              );
            } else {
              merged.add(item);
            }
          }
          if (filled) {
            updated ??= Map<String, List<QuickLaunchItem>>.from(current);
            updated[ad.deviceId] = merged;
          }
          continue;
        }
        updated ??= Map<String, List<QuickLaunchItem>>.from(current);
        updated[ad.deviceId] = parsed;
      } catch (_) {}
    }
    return updated ?? current;
  }

  void _syncQuickLaunchToAccount(String deviceId, List<QuickLaunchItem> items) {
    final payload = jsonEncode([
      for (final item in items)
        {
          'id': item.id,
          'title': item.title,
          'command': item.command,
          // Preserve thumbnails across desktop and Android devices (bounded).
          if (item.iconBase64.isNotEmpty && item.iconBase64.length <= 48000)
            'icon_b64': item.iconBase64,
        },
    ]);
    if (state.mobileViewer) {
      final session = _mobileAccountSession;
      if (session == null || session.accessToken.isEmpty) return;
      unawaited(
        MobileAccountClient.updateDevice(
          session: session,
          deviceId: deviceId,
          quickLaunchJson: payload,
          trustedPem: _mobileTrustedCertPem,
          trustedFingerprint: _mobileTrustedCertFingerprint,
        ),
      );
      return;
    }
    final ffi = _ffi;
    if (ffi == null || !state.snapshot.account.signedIn) return;
    ffi.updateSettingsJson(
      jsonEncode({
        'device_quick_launch': {
          'device_id': deviceId,
          'quick_launch_json': payload,
        },
      }),
    );
  }

  void addQuickLaunch(
    String deviceId,
    String title,
    String command, {
    String iconBase64 = '',
  }) {
    final map = Map<String, List<QuickLaunchItem>>.from(
      state.quickLaunchByDevice,
    );
    final existing = List<QuickLaunchItem>.from(map[deviceId] ?? const []);
    existing.add(
      QuickLaunchItem(
        id: '${DateTime.now().microsecondsSinceEpoch}',
        title: title,
        command: command,
        iconBase64: iconBase64,
      ),
    );
    map[deviceId] = existing;
    state = state.copyWith(quickLaunchByDevice: map);
    _saveLocalUiPrefs();
    _syncQuickLaunchToAccount(deviceId, existing);
    emitToast('已添加快速启动项「$title」');
  }

  void addQuickLaunchItems(
    String deviceId,
    List<({String title, String command, String iconBase64})> items,
  ) {
    if (items.isEmpty) return;
    final map = Map<String, List<QuickLaunchItem>>.from(
      state.quickLaunchByDevice,
    );
    final existing = List<QuickLaunchItem>.from(map[deviceId] ?? const []);
    final existingPaths = existing
        .map((e) => e.command.toLowerCase())
        .where((c) => c.isNotEmpty)
        .toSet();
    var added = 0;
    final baseTs = DateTime.now().microsecondsSinceEpoch;
    for (var i = 0; i < items.length; i++) {
      final item = items[i];
      if (item.command.isNotEmpty &&
          existingPaths.contains(item.command.toLowerCase())) {
        continue;
      }
      existing.add(
        QuickLaunchItem(
          id: '${baseTs + i}',
          title: item.title,
          command: item.command,
          iconBase64: item.iconBase64,
        ),
      );
      if (item.command.isNotEmpty) {
        existingPaths.add(item.command.toLowerCase());
      }
      added++;
    }
    map[deviceId] = existing;
    state = state.copyWith(quickLaunchByDevice: map);
    _saveLocalUiPrefs();
    _syncQuickLaunchToAccount(deviceId, existing);
    if (added > 0) {
      emitToast('已添加 $added 个快速启动应用');
    }
  }

  void removeQuickLaunch(String deviceId, String itemId) {
    final map = Map<String, List<QuickLaunchItem>>.from(
      state.quickLaunchByDevice,
    );
    final existing = List<QuickLaunchItem>.from(map[deviceId] ?? const [])
      ..removeWhere((e) => e.id == itemId);
    map[deviceId] = existing;
    state = state.copyWith(quickLaunchByDevice: map);
    _saveLocalUiPrefs();
    _syncQuickLaunchToAccount(deviceId, existing);
  }

  /// Adopts the icons the host now sends for applications that were added
  /// earlier, such as the sharper ones a newer host renders.
  void refreshQuickLaunchIcons(String deviceId, List<RemoteInstalledApp> apps) {
    final existing = state.quickLaunchByDevice[deviceId];
    if (existing == null || existing.isEmpty) return;
    final icons = {
      for (final app in apps)
        if (app.iconBase64.isNotEmpty) app.path.toLowerCase(): app.iconBase64,
    };
    var changed = false;
    final updated = <QuickLaunchItem>[];
    for (final item in existing) {
      final icon = icons[item.command.toLowerCase()];
      if (icon == null || icon == item.iconBase64) {
        updated.add(item);
        continue;
      }
      changed = true;
      updated.add(
        QuickLaunchItem(
          id: item.id,
          title: item.title,
          command: item.command,
          iconBase64: icon,
        ),
      );
    }
    if (!changed) return;
    state = state.copyWith(
      quickLaunchByDevice: {...state.quickLaunchByDevice, deviceId: updated},
    );
    _saveLocalUiPrefs();
  }

  /// The session of [device], whichever route its connection took.
  RemoteSessionState? sessionForDevice(DeviceEntry device) {
    if (state.mobileViewer) {
      final active = state.activeSession;
      if (active != null && (active.remoteId == device.id ||
          (active.lanDeviceId.isNotEmpty && active.lanDeviceId == device.lanDeviceId) ||
          (active.lanAddress.isNotEmpty && active.lanAddress == device.lanAddress &&
              active.lanPort == device.lanPort))) {
        return active;
      }
    }
    for (final s in state.snapshot.sessions) {
      if (s.remoteId == device.id) return s;
      final lan = s.lanDeviceId;
      if (lan.isNotEmpty && (lan == device.lanDeviceId || lan == device.id)) {
        return s;
      }
    }
    return null;
  }

  // A connection with no control window. Its media stays paused, so the host
  // captures and encodes nothing for it.
  String? _openDataConnection(
    FarlinkCoreFfi ffi,
    DeviceEntry device, {
    String password = '',
    bool rememberPassword = false,
  }) {
    final preferDirect = device.preferredConnectionMode == 'direct';
    final lanAddr = device.preferredLanAddress.isNotEmpty
        ? device.preferredLanAddress
        : device.lanAddress;
    final lanPort = device.preferredLanAddress.isNotEmpty
        ? device.preferredLanPort
        : device.lanPort;
    final direct = (device.lan || preferDirect) && lanAddr.isNotEmpty;
    return _connectData(
      ffi,
      direct ? device.lanDeviceId : device.id.replaceAll(RegExp(r'\s+'), ''),
      password: password,
      remember: rememberPassword,
      address: direct ? lanAddr : '',
      port: lanPort > 0 ? lanPort : 52888,
    );
  }

  String? _connectData(
    FarlinkCoreFfi ffi,
    String id, {
    required String password,
    required bool remember,
    String address = '',
    int port = 0,
  }) {
    final response = ffi.sessionTool(id, {
      'op': 'connect_data',
      'password': password,
      'remember': remember,
      if (address.isNotEmpty) ...{'address': address, 'port': port},
    });
    return response?['ok'] == true ? response!['remote_id'] as String : null;
  }

  RemoteSessionState? _sessionById(String remoteId) =>
      state.snapshot.sessions.where((s) => s.remoteId == remoteId).firstOrNull;

  Future<bool> _awaitSessionConnected(String remoteId) async {
    final started = DateTime.now();
    var seen = false;
    while (mounted) {
      _pullSnapshot(force: true);
      final session = _sessionById(remoteId);
      final elapsed = DateTime.now().difference(started);
      if (session != null) {
        seen = true;
        if (session.isConnected) return true;
        if (session.isFailed) return false;
      } else if (seen || elapsed > const Duration(seconds: 3)) {
        return false;
      }
      if (elapsed > const Duration(seconds: 25)) return false;
      await Future<void>.delayed(const Duration(milliseconds: 80));
    }
    return false;
  }

  /// Runs [action] over a connection to [device] without opening a control
  /// window. An open session is shared and left as it was.
  Future<T?> withDeviceConnection<T>(
    DeviceEntry device, {
    String password = '',
    bool rememberPassword = false,
    required Future<T?> Function(String remoteId) action,
  }) async {
    final ffi = _ffi;
    if (ffi == null || state.mobileViewer) return null;
    final name = device.displayName.isNotEmpty ? device.displayName : device.id;
    final existing = sessionForDevice(device);
    var remoteId = existing != null && !existing.isFailed
        ? existing.remoteId
        : null;
    if (remoteId == null) {
      remoteId = _openDataConnection(
        ffi,
        device,
        password: password,
        rememberPassword: rememberPassword,
      );
      if (remoteId == null) {
        emitToast('无法连接「$name」', isError: true);
        return null;
      }
      _toolConnections[remoteId] = 1;
    } else if (_toolConnections.containsKey(remoteId)) {
      _toolConnections[remoteId] = _toolConnections[remoteId]! + 1;
    }
    String activeId = remoteId;
    try {
      var connected = await _awaitSessionConnected(activeId);
      // If a LAN direct attempt failed on an auto-routed cloud device (e.g.
      // Win->Mac stale LAN port/IP), fall back cleanly to cloud signaling so
      // headless Quick Launch discovery never silently fails (08-03).
      if (!connected &&
          activeId.startsWith('lan/') &&
          device.preferredConnectionMode != 'direct' &&
          RegExp(r'^\d{6,12}$').hasMatch(device.id.replaceAll(RegExp(r'\s+'), ''))) {
        ffi.disconnect(activeId);
        _toolConnections.remove(activeId);
        final cleaned = device.id.replaceAll(RegExp(r'\s+'), '');
        if (_connectData(ffi, cleaned, password: password, remember: rememberPassword) != null) {
          activeId = cleaned;
          _toolConnections[activeId] = 1;
          connected = await _awaitSessionConnected(activeId);
        }
      }
      if (!connected) {
        emitToast('无法连接「$name」', isError: true);
        return null;
      }
      return await action(activeId);
    } finally {
      final users = _toolConnections[activeId];
      if (users != null && users > 1) {
        _toolConnections[activeId] = users - 1;
      } else if (users != null) {
        _toolConnections.remove(activeId);
        // A window opened in the meantime has taken the connection over.
        if (mounted &&
            state.activeSessionId != activeId &&
            state.fileTransferRemoteId != activeId) {
          ffi.disconnect(activeId);
          _pullSnapshot(force: true);
        }
      }
    }
  }

  /// Shuts [device] down or restarts it without opening a control session.
  Future<bool> sendDevicePowerAction(
    DeviceEntry device, {
    required bool reboot,
    String password = '',
    bool rememberPassword = false,
  }) async {
    final name = device.displayName.isNotEmpty ? device.displayName : device.id;
    final verb = reboot ? '重启' : '关机';
    if (sessionForDevice(device)?.isConnected != true) {
      emitToast('正在连接「$name」以发送$verb指令…');
    }
    final sent = await withDeviceConnection<bool>(
      device,
      password: password,
      rememberPassword: rememberPassword,
      action: (remoteId) async {
        // The host announces its power support once the data channel is up.
        final deadline = DateTime.now().add(const Duration(seconds: 6));
        while (mounted) {
          _pullSnapshot(force: true);
          final session = _sessionById(remoteId);
          if (session == null || !session.isConnected) break;
          if (session.supportsPowerActions) {
            final reply = _ffi?.sessionTool(remoteId, {
              'op': reboot ? 'reboot_remote_bound' : 'shutdown_remote_bound',
              'display_binding': session.displays.binding,
            });
            if (reply?['ok'] == true) {
              emitToast('已向「$name」发送$verb指令');
              // The reliable channel still has to carry the command.
              await Future<void>.delayed(const Duration(milliseconds: 800));
              return true;
            }
          }
          if (!DateTime.now().isBefore(deadline)) {
            emitToast(
              session.supportsPowerActions
                  ? '$verb指令发送失败'
                  : '「$name」不支持远程$verb',
              isError: true,
            );
            return false;
          }
          await Future<void>.delayed(const Duration(milliseconds: 100));
        }
        emitToast('$verb指令发送失败', isError: true);
        return false;
      },
    );
    return sent == true;
  }

  Future<Map<String, dynamic>?> _automationRequest(
    String remoteId,
    Map<String, Object?> command,
  ) async {
    final ffi = _ffi;
    if (ffi == null) return null;
    // Newly connected headless data sessions (especially Win->Mac) may need a
    // brief window for DataAllowed() / control stream readiness before sending.
    Map<String, dynamic>? sent;
    int? id;
    final sendDeadline = DateTime.now().add(const Duration(seconds: 5));
    while (mounted && DateTime.now().isBefore(sendDeadline)) {
      sent = ffi.sessionTool(remoteId, command);
      id = (sent?['request_id'] as num?)?.toInt();
      if (sent?['ok'] == true && id != null) break;
      final session = _sessionById(remoteId);
      if (session == null || session.isFailed) return null;
      await Future<void>.delayed(const Duration(milliseconds: 100));
    }
    if (sent?['ok'] != true || id == null) return null;
    final deadline = DateTime.now().add(const Duration(seconds: 12));
    while (mounted && DateTime.now().isBefore(deadline)) {
      await Future<void>.delayed(const Duration(milliseconds: 30));
      final results = ffi.sessionTool(remoteId, {
        'op': 'poll_automation_results',
      })?['results'];
      if (results is! List) return null;
      for (final item in results) {
        if (item is Map && (item['request_id'] as num?)?.toInt() == id) {
          return Map<String, dynamic>.from(item);
        }
      }
    }
    return null;
  }

  // Every page of the host's list. Without icons a few frames hold the whole
  // Start menu. With them a frame holds a handful of applications.
  Stream<List<RemoteInstalledApp>> _installedAppPages(
    String remoteId, {
    required bool icons,
  }) async* {
    var offset = 0;
    while (true) {
      final reply = await _automationRequest(remoteId, {
        'op': 'list_installed_apps',
        'offset': offset,
        'limit': 200,
        'include_icons': icons,
        if (icons) 'icon_size': 96,
      });
      if (reply == null || reply['ok'] != true) return;
      final page = <RemoteInstalledApp>[];
      if (reply['apps'] case final List rows) {
        for (final row in rows) {
          if (row is! Map) continue;
          final name = (row['name'] as String? ?? '').trim();
          final path = (row['path'] as String? ?? '').trim();
          if (name.isEmpty || path.isEmpty) continue;
          page.add(
            RemoteInstalledApp(
              name: name,
              path: path,
              iconBase64: (row['icon_b64'] as String? ?? '').trim(),
            ),
          );
        }
      }
      yield page;
      final next = (reply['next_offset'] as num?)?.toInt();
      if (reply['truncated'] != true || next == null || next <= offset) return;
      offset = next;
    }
  }

  /// The applications installed on [device]: first all of them by name, then
  /// the same list again each time more icons have arrived. Needs no control
  /// session.
  Future<Map<String, dynamic>?> _mobileAutomationRequest(
    int attempt,
    String command,
    Map<String, Object?> args,
    {bool probe = false}
  ) async {
    final reqId = ++_mobileAutomationReqSeq;
    final completer = Completer<Map<String, dynamic>?>();
    _mobileAutomationWaiters[reqId] = completer;
    final ok = probe
        ? await FarlinkNativeBridge.mobileProbeCommand(attempt, command, {
            ...args,
            'request_id': reqId,
          })
        : await FarlinkNativeBridge.mobileCommand(attempt, command, {
            ...args,
            'request_id': reqId,
          });
    if (!ok) {
      _mobileAutomationWaiters.remove(reqId);
      return null;
    }
    return completer.future.timeout(
      const Duration(seconds: 12),
      onTimeout: () {
        _mobileAutomationWaiters.remove(reqId);
        return null;
      },
    );
  }

  Stream<List<RemoteInstalledApp>> _mobileInstalledApps(
    DeviceEntry device, {
    required String password,
    required bool rememberPassword,
  }) {
    final updates = StreamController<List<RemoteInstalledApp>>();
    var cancelled = false;
    updates.onCancel = () => cancelled = true;
    unawaited(() async {
      int? probeAttempt;
      try {
        // Reuse an already-connected viewer session only if it belongs to this
        // exact device; otherwise open a headless probe session so Android
        // stays on the portrait Home screen without launching a control view (08-05).
        final active = state.activeSession;
        final reuseViewer = _mobileAttempt != null &&
            active != null &&
            active.isConnected &&
            (active.remoteId == device.id ||
                (device.lanDeviceId.isNotEmpty &&
                    active.lanDeviceId == device.lanDeviceId));
        final int attempt;
        if (reuseViewer) {
          attempt = _mobileAttempt!;
        } else {
          probeAttempt = ++_mobileProbeSeq;
          final preference = connectionPreference(device);
          final lanAddr = preference.address;
          final lanPort = preference.port;
          final useLan = (device.lan || preference.mode == 'direct') && lanAddr.isNotEmpty;
          final ok = await FarlinkNativeBridge.connectMobileProbe(
            connectionMode: preference.mode,
            attempt: probeAttempt,
            host: useLan ? lanAddr : '',
            port: useLan ? (lanPort > 0 ? lanPort : 52888) : 0,
            remoteId: useLan ? '' : device.id.replaceAll(RegExp(r'\s+'), ''),
            password: password,
            rememberPassword: rememberPassword,
          );
          if (!ok || !mounted || cancelled) return;
          attempt = probeAttempt;
        }
        await Future<void>.delayed(const Duration(milliseconds: 250));

        final apps = <RemoteInstalledApp>[];
        final index = <String, int>{};
        Future<void> fetchPass({required bool icons}) async {
          var offset = 0;
          while (mounted && !cancelled) {
            if (!reuseViewer && probeAttempt == null) return;
            if (reuseViewer && _mobileAttempt != attempt) return;
            final reply = await _mobileAutomationRequest(
              attempt,
              'listInstalledApps',
              {
                'offset': offset,
                'limit': 200,
                'include_icons': icons,
                'icon_size': 96,
              },
              probe: !reuseViewer,
            );
            if (reply == null || reply['ok'] != true) return;
            if (reply['apps'] case final List rows) {
              for (final row in rows) {
                if (row is! Map) continue;
                final name = (row['name'] as String? ?? '').trim();
                final path = (row['path'] as String? ?? '').trim();
                if (name.isEmpty || path.isEmpty) continue;
                final icon = (row['icon_b64'] as String? ?? '').trim();
                if (!icons) {
                  if (index.containsKey(path)) continue;
                  index[path] = apps.length;
                  apps.add(RemoteInstalledApp(name: name, path: path, iconBase64: icon));
                } else {
                  final at = index[path];
                  if (at != null && icon.isNotEmpty) {
                    apps[at] = apps[at].withIcon(icon);
                  }
                }
              }
            }
            if (icons && apps.isNotEmpty) updates.add(List.of(apps));
            final next = (reply['next_offset'] as num?)?.toInt();
            if (reply['truncated'] != true || next == null || next <= offset) return;
            offset = next;
          }
        }

        await fetchPass(icons: false);
        if (cancelled || apps.isEmpty) return;
        updates.add(List.of(apps));
        await fetchPass(icons: true);
      } finally {
        if (probeAttempt != null) {
          unawaited(FarlinkNativeBridge.disconnectMobileProbe(probeAttempt));
        }
        await updates.close();
      }
    }());
    return updates.stream;
  }

  Stream<List<RemoteInstalledApp>> remoteInstalledApps(
    DeviceEntry device, {
    String password = '',
    bool rememberPassword = false,
  }) {
    if (state.mobileViewer) {
      return _mobileInstalledApps(
        device,
        password: password,
        rememberPassword: rememberPassword,
      );
    }
    final updates = StreamController<List<RemoteInstalledApp>>();
    var cancelled = false;
    updates.onCancel = () => cancelled = true;
    unawaited(
      withDeviceConnection<bool>(
        device,
        password: password,
        rememberPassword: rememberPassword,
        action: (remoteId) async {
          final apps = <RemoteInstalledApp>[];
          final index = <String, int>{};
          await for (final page in _installedAppPages(remoteId, icons: false)) {
            if (cancelled) return false;
            for (final app in page) {
              if (index.containsKey(app.path)) continue;
              index[app.path] = apps.length;
              apps.add(app);
            }
          }
          if (cancelled || apps.isEmpty) return false;
          updates.add(List.of(apps));
          await for (final page in _installedAppPages(remoteId, icons: true)) {
            if (cancelled) return false;
            for (final app in page) {
              final at = index[app.path];
              if (at != null && app.iconBase64.isNotEmpty) {
                apps[at] = apps[at].withIcon(app.iconBase64);
              }
            }
            updates.add(List.of(apps));
          }
          return true;
        },
      ).whenComplete(updates.close),
    );
    return updates.stream;
  }

  Future<bool> _awaitAutomationLaunchResult(
    String remoteId,
    String requestId,
    String label,
  ) async {
    final deadline = DateTime.now().add(const Duration(seconds: 8));
    while (mounted && DateTime.now().isBefore(deadline)) {
      final polled = _ffi?.sessionTool(remoteId, const {
        'op': 'poll_automation_results',
      });
      final results = polled?['results'];
      if (results is List) {
        for (final entry in results) {
          if (entry is! Map) continue;
          if ((entry['request_id']?.toString() ?? '') != requestId) continue;
          if (entry['ok'] == true) {
            emitToast('已启动应用', detail: label);
            return true;
          }
          final err = (entry['error'] as String? ?? '').trim();
          emitToast(
            '启动应用失败',
            detail: err.isNotEmpty ? '$label ($err)' : label,
            isError: true,
          );
          return false;
        }
      }
      await Future<void>.delayed(const Duration(milliseconds: 60));
    }
    emitToast('已发送启动请求（等待超时）', detail: label);
    return true;
  }

  bool launchRemoteApp(String remoteId, String application, {String? title}) {
    final trimmed = application.trim();
    if (trimmed.isEmpty) return false;
    final label = (title != null && title.trim().isNotEmpty)
        ? title.trim()
        : trimmed;
    final res = _ffi?.sessionTool(remoteId, {
      'op': 'launch_app',
      'application': trimmed,
    });
    final ok = res?['ok'] == true;
    if (!ok) {
      emitToast('启动应用失败', detail: label, isError: true);
      return false;
    }
    final reqId = (res?['request_id']?.toString() ?? '').trim();
    if (reqId.isNotEmpty) {
      unawaited(_awaitAutomationLaunchResult(remoteId, reqId, label));
    } else {
      emitToast('已启动应用', detail: label);
    }
    return true;
  }

  /// Headlessly launches [application] on [device] over a data-only session
  /// without opening a full remote-desktop video window; multiple launches run
  /// concurrently on the host worker pool.
  Future<bool> launchDeviceAppHeadless(
    DeviceEntry device,
    String application, {
    String? title,
    String password = '',
    bool rememberPassword = false,
  }) async {
    final trimmed = application.trim();
    if (trimmed.isEmpty) return false;
    final label = (title != null && title.trim().isNotEmpty)
        ? title.trim()
        : trimmed;
    final res = await withDeviceConnection<bool>(
      device,
      password: password,
      rememberPassword: rememberPassword,
      action: (remoteId) async {
        final deadline = DateTime.now().add(const Duration(seconds: 8));
        while (mounted && DateTime.now().isBefore(deadline)) {
          final reply = _ffi?.sessionTool(remoteId, {
            'op': 'launch_app',
            'application': trimmed,
          });
          if (reply?['ok'] == true) {
            final reqId = (reply?['request_id']?.toString() ?? '').trim();
            if (reqId.isEmpty) {
              emitToast('已启动应用', detail: label);
              return true;
            }
            return _awaitAutomationLaunchResult(remoteId, reqId, label);
          }
          await Future<void>.delayed(const Duration(milliseconds: 100));
        }
        emitToast('启动应用失败', detail: label, isError: true);
        return false;
      },
    );
    return res == true;
  }

  void sendTrackpadFrame(String remote, int binding, int phase, List<Object?> points) {
    final s = state._activeInputSession;
    if (s == null || s.remoteId != remote || s.media.binding != binding ||
        !s.isConnected || s.watchOnly || s.viewOnlyLocked || !s.mouseControl ||
        state.mobileViewer || s.platform != 'windows') {
      return;
    }
    if (phase == 5 || phase == 6) {
      if (_pressedButtons.isNotEmpty) return;
      final button = phase == 5 ? 1 : 3;
      sendMouse(actionFlag: button, normX: _pointerX, normY: _pointerY);
      sendMouse(actionFlag: button + 1, normX: _pointerX, normY: _pointerY);
      return;
    }
    if (s.trackpadBackend == 0) return;
    _ffi?.sessionTool(remote, {
      'op': 'trackpad_contacts',
      'media_binding': binding,
      'phase': phase,
      'points': points,
    });
  }

  void sendTrackpadGesture({
    required String kind,
    required int phase,
    required double normX,
    required double normY,
    double delta = 0.0,
    double dx = 0.0,
    double dy = 0.0,
  }) {
    final s = state._activeInputSession;
    if (s == null ||
        !s.mouseControl ||
        !s.isConnected ||
        s.watchOnly ||
        s.viewOnlyLocked ||
        state.mobileViewer) {
      return;
    }
    _ffi?.sessionTool(s.remoteId, {
      'op': 'trackpad_gesture',
      'kind': kind,
      'phase': phase,
      'display_id': s.displays.received ?? s.selectedDisplay,
      'x': normX.clamp(0.0, 1.0),
      'y': normY.clamp(0.0, 1.0),
      'delta': delta,
      'dx': dx,
      'dy': dy,
    });
  }

  void sendRemoteAnnotation({
    required String action,
    int? displayId,
    int color = 0xFFFF3B30,
    double width = 3.5,
    List<Offset> points = const [],
  }) {
    final s = state.activeSession;
    if (s == null || !s.isConnected) return;
    final targetDisplay = displayId ?? s.displays.received ?? s.selectedDisplay;
    final wirePoints = [
      for (final p in points)
        [
          (p.dx * 10000).round() / 10000.0,
          (p.dy * 10000).round() / 10000.0,
        ],
    ];
    if (state.mobileViewer) {
      final attempt = _mobileAttempt;
      if (attempt == null) return;
      unawaited(
        _runMobileCommand(attempt, 'annotation', {
          'action': action,
          'display_id': targetDisplay,
          'color': color,
          'width': width,
          if (wirePoints.isNotEmpty) 'points': wirePoints,
        }),
      );
      return;
    }
    _ffi?.sessionTool(s.remoteId, {
      'op': 'send_annotation',
      'action': action,
      'display_id': targetDisplay,
      'color': color,
      'width': width,
      if (wirePoints.isNotEmpty) 'points': wirePoints,
    });
  }

  /// Starts [application] as soon as the session [remoteId], which is still
  /// connecting, can carry the request. The control window opens meanwhile.
  Future<void> launchRemoteAppWhenReady(
    String remoteId,
    String application, {
    String? title,
  }) async {
    final trimmed = application.trim();
    if (trimmed.isEmpty) return;
    final label = (title != null && title.trim().isNotEmpty)
        ? title.trim()
        : trimmed;
    if (state.mobileViewer) {
      final deadline = DateTime.now().add(const Duration(seconds: 60));
      while (mounted && DateTime.now().isBefore(deadline)) {
        final session = state.activeSession;
        final attempt = _mobileAttempt;
        if (session == null || session.remoteId != remoteId || attempt == null || session.isFailed) return;
        if (session.isConnected && session.platform.isNotEmpty && session.platform != 'unknown') {
          final reply = await _mobileAutomationRequest(
            attempt,
            'launchApp',
            {'application': trimmed},
          );
          if (!mounted || _mobileAttempt != attempt) return;
          // A missing acknowledgement does not mean the launch was not executed.
          final ok = reply?['ok'] == true;
          emitToast(ok ? '已启动应用' : '未能确认应用启动', detail: label, isError: !ok);
          return;
        }
        await Future<void>.delayed(const Duration(milliseconds: 150));
      }
      if (mounted) emitToast('启动应用失败', detail: label, isError: true);
      return;
    }
    if (_ffi == null) return;
    final deadline = DateTime.now().add(const Duration(seconds: 60));
    var seen = false;
    while (mounted && DateTime.now().isBefore(deadline)) {
      final session = _sessionById(remoteId);
      if (session == null) {
        if (seen) return;
      } else {
        seen = true;
        if (session.isFailed) return;
        // The data channel may open a moment after the connection reports in.
        if (session.isConnected) {
          final reply = _ffi?.sessionTool(remoteId, {
            'op': 'launch_app',
            'application': trimmed,
          });
          if (reply?['ok'] == true) {
            final reqId = (reply?['request_id']?.toString() ?? '').trim();
            if (reqId.isNotEmpty) {
              await _awaitAutomationLaunchResult(remoteId, reqId, label);
            } else {
              emitToast('已启动应用', detail: label);
            }
            return;
          }
        }
      }
      await Future<void>.delayed(const Duration(milliseconds: 100));
    }
    if (seen && mounted) emitToast('启动应用失败', detail: label, isError: true);
  }


  void setFileTransferViewMode(String mode) {
    if (mode != 'list' && mode != 'grid' && mode != 'large') return;
    if (state.fileTransferViewMode == mode) return;
    state = state.copyWith(fileTransferViewMode: mode);
    _saveLocalUiPrefs();
  }

  void setFileTransferDefaultDir(String dir) {
    final trimmed = dir.trim();
    if (state.fileTransferDefaultDir == trimmed) return;
    state = state.copyWith(fileTransferDefaultDir: trimmed);
    _saveLocalUiPrefs();
  }

  void setRememberTransferPaths(bool enabled) {
    if (state.rememberTransferPaths == enabled) return;
    state = state.copyWith(
      rememberTransferPaths: enabled,
      fileTransferLastLocalPath: '',
      fileTransferLastRemotePathByDevice: const {},
    );
    _saveLocalUiPrefs();
  }

  void rememberFileTransferPaths({
    String? localPath,
    String? remoteId,
    String? remotePath,
  }) {
    if (!state.rememberTransferPaths) return;
    var changed = false;
    var nextLocal = state.fileTransferLastLocalPath;
    if (localPath != null &&
        localPath.isNotEmpty &&
        localPath != '@roots' &&
        localPath != '@quick_access' &&
        localPath != nextLocal) {
      nextLocal = localPath;
      changed = true;
    }
    var nextRemoteMap = state.fileTransferLastRemotePathByDevice;
    if (remoteId != null &&
        remoteId.isNotEmpty &&
        remotePath != null &&
        remotePath.isNotEmpty &&
        remotePath != '@roots' &&
        remotePath != '@quick_access' &&
        nextRemoteMap[remoteId] != remotePath) {
      nextRemoteMap = Map<String, String>.from(nextRemoteMap)
        ..[remoteId] = remotePath;
      changed = true;
    }
    if (changed) {
      state = state.copyWith(
        fileTransferLastLocalPath: nextLocal,
        fileTransferLastRemotePathByDevice: nextRemoteMap,
      );
      _saveLocalUiPrefs();
    }
  }

  void setSessionMediaPaused(String remoteId, bool paused) {
    _ffi?.sessionTool(remoteId, {
      'op': 'set_media_paused',
      'paused': paused,
    });
  }

  Future<AndroidFileLink?> openAndroidFiles({
    DeviceEntry? device,
    RemoteSessionState? session,
    required String password,
    required bool remember,
    required ValueChanged<Map<String, dynamic>> onEvent,
  }) async {
    if (!supportsAndroidFiles || !_mobileReady || _onFiles != null) return null;
    final active = device == null ? state.activeSession : sessionForDevice(device);
    if (session != null && active?.remoteId != session.remoteId) return null;
    final reuse = active != null && active.isConnected &&
        active.remoteId == state.activeSessionId && _mobileAttempt != null;
    if (reuse && (active.watchOnly || active.viewOnlyLocked)) return null;
    if (!reuse && device == null) return null;
    final attempt = reuse ? _mobileAttempt! : ++_mobileProbeSeq;
    final binding = ++_fileBinding;
    _onFiles = onEvent;
    Future<bool> send(String action, Map<String, dynamic> args) async {
      if (binding != _fileBinding || _onFiles == null) return false;
      final command = reuse ? FarlinkNativeBridge.mobileCommand : FarlinkNativeBridge.mobileProbeCommand;
      try {
        return await command(attempt, action, {...args, 'binding': binding});
      } on PlatformException {
        return false;
      }
    }
    Future<void> close() async {
      if (binding != _fileBinding || _onFiles == null) return;
      final closing = send('filesClose', const {});
      _onFiles = null;
      await closing;
      if (!reuse) await FarlinkNativeBridge.disconnectMobileProbe(attempt);
    }
    if (!reuse) {
      final route = connectionPreference(device!);
      final lan = (device.lan || route.mode == 'direct') && route.address.isNotEmpty;
      final ok = await FarlinkNativeBridge.connectMobileProbe(
        attempt: attempt,
        connectionMode: route.mode,
        host: lan ? route.address : '',
        port: lan ? (route.port > 0 ? route.port : 52888) : 0,
        remoteId: lan ? '' : device.id.replaceAll(RegExp(r'\s+'), ''),
        password: password,
        rememberPassword: remember,
      ).timeout(const Duration(seconds: 30), onTimeout: () => false);
      if (!ok || !mounted) {
        await close();
        return null;
      }
    }
    if (!await send('filesOpen', const {})) {
      await close();
      return null;
    }
    return (command: send, close: close, independentDevice: reuse ? null : device);
  }

  /// The independent native window exists only in the macOS/Windows runners.
  bool get standaloneFileTransferSupported =>
      !state.mobileViewer &&
      hasLiveCore &&
      (Platform.isMacOS || Platform.isWindows);

  FarlinkFileTransferClient? fileTransferClient(String remoteId) =>
      _ffi?.fileTransfers(remoteId);

  bool canOpenStandaloneFileTransfer(RemoteSessionState session) =>
      standaloneFileTransferSupported &&
      session.isConnected &&
      !session.watchOnly &&
      !session.viewOnlyLocked &&
      fileTransferClient(session.remoteId) != null;

  Future<bool> openStandaloneFileTransferWindow({
    required String remoteId,
    required String displayName,
  }) async {
    if (!standaloneFileTransferSupported) return false;
    if (state.fileTransferViewId != null &&
        state.fileTransferRemoteId == remoteId) {
      unawaited(FarlinkNativeBridge.focusFileTransferWindow());
      return true;
    }
    FarlinkNativeBridge.setFileTransferWindowCloseHandler(
      () => unawaited(closeFileTransferWindow()),
    );
    final viewId = await FarlinkNativeBridge.openFileTransferWindow(
      title: '文件传输 · $displayName',
    );
    if (!mounted || viewId == null) return false;
    state = state.copyWith(
      fileTransferViewId: viewId,
      fileTransferRemoteId: remoteId,
      fileTransferDeviceName: displayName,
    );
    return true;
  }

  Future<void> openFileTransferForDevice({
    required DeviceEntry device,
    String password = '',
    bool rememberPassword = false,
  }) async {
    if (state.mobileViewer) {
      emitToast('文件传输仅支持桌面端', isError: true);
      return;
    }
    final ffi = _ffi;
    if (ffi == null) return;
    final existing = sessionForDevice(device);
    if (existing != null && !existing.isFailed &&
        (existing.watchOnly || existing.viewOnlyLocked)) {
      emitToast('仅观看连接不能传输文件', isError: true);
      return;
    }
    final existingRemoteId = existing != null && !existing.isFailed
        ? existing.remoteId
        : null;
    String targetId = existingRemoteId ?? '';
    if (targetId.isEmpty) {
      final opened = _openDataConnection(
        ffi,
        device,
        password: password,
        rememberPassword: rememberPassword,
      );
      if (opened == null) {
        emitToast('无法建立文件传输连接', isError: true);
        return;
      }
      targetId = opened;
    }
    final name = device.displayName.isNotEmpty ? device.displayName : device.id;
    final opened = await openStandaloneFileTransferWindow(
      remoteId: targetId,
      displayName: name,
    );
    if (!opened && existingRemoteId == null) {
      // Never leave a windowless, media-paused connection behind.
      ffi.disconnect(targetId);
      emitToast('无法打开文件传输窗口', isError: true);
    }
    _pullSnapshot(force: true);
  }

  Future<void> closeFileTransferWindow() async {
    final ftRemoteId = state.fileTransferRemoteId;
    final hadView = state.fileTransferViewId != null;
    if (!hadView && ftRemoteId == null) return;
    state = state.copyWith(
      clearFileTransferViewId: true,
      clearFileTransferRemoteId: true,
      clearFileTransferDeviceName: true,
    );
    if (hadView) {
      await Future.any([
        WidgetsBinding.instance.endOfFrame,
        Future<void>.delayed(const Duration(milliseconds: 50)),
      ]);
      await FarlinkNativeBridge.closeFileTransferWindow();
    }
    // If no remote control session is open for this peer, disconnect cleanly.
    if (ftRemoteId != null && state.activeSessionId != ftRemoteId) {
      _ffi?.disconnect(ftRemoteId);
      _pullSnapshot(force: true);
    }
  }

  void cycleThemeMode() {
    final next = switch (state.themeMode) {
      FarlinkThemeMode.light => FarlinkThemeMode.dark,
      FarlinkThemeMode.dark => FarlinkThemeMode.system,
      FarlinkThemeMode.system => FarlinkThemeMode.light,
    };
    setThemeMode(next);
  }

  void setThemeMode(FarlinkThemeMode mode) {
    if (state.snapshot.local.preferences.themeMode == null) {
      state = state.copyWith(themeMode: mode);
      return;
    }
    _savePreference('theme_mode', mode.name, (p) => p.themeMode);
  }

  void setAccentColor(FarlinkAccent accent) {
    if (state.snapshot.local.preferences.accentColor == null) {
      state = state.copyWith(accentColor: accent);
      return;
    }
    _savePreference('accent_color', accent.name, (p) => p.accentColor);
  }

  bool setAutomaticUpdateChecks(bool enabled) =>
      _savePreference('automatic_update_checks', enabled, (p) => p.automaticUpdateChecks);

  bool setDragDropPrompt(bool enabled) =>
      _savePreference('drag_drop_prompt', enabled, (p) => p.dragDropPrompt);

  Future<bool> hostDropWindow(String op, int token, {int? id}) async {
    final handle = _ffi?.rawHandle;
    final address = _ffi?.shellDragCommandAddress;
    if (handle == null || address == null) return false;
    return FarlinkNativeBridge.shellDragView(
      coreHandleAddress: handle.address, commandAddress: address,
      request: {'op': op, 'token': token, 'id': ?id},
    );
  }

  void confirmHostDrop(IncomingSession target, HostFileDropOffer offer) {
    final snapshot = state.snapshot;
    final current = snapshot.local.preferences.hostFileDrop;
    if (snapshot.local.preferences.dragDropPrompt != true ||
        current?.id != offer.id || current?.token != offer.token ||
        !snapshot.incomingSessions.any((s) => s.canSendFiles &&
            s.remoteId == target.remoteId && s.ticket == target.ticket)) {
      unawaited(hostDropWindow('dismiss_host_drop', offer.token, id: offer.id));
      emitToast('发送提示已过期，或对方已断开。', isError: true);
      return;
    }
    try {
      final client = _ffi?.fileTransfers(target.remoteId);
      if (client == null) throw const FarlinkFileTransferException('core_unavailable');
      client.confirmHostDrop(ticket: target.ticket, token: offer.token, id: offer.id);
      emitToast('文件已加入发送队列');
    } on FarlinkFileTransferException catch (error) {
      unawaited(hostDropWindow('dismiss_host_drop', offer.token, id: offer.id));
      emitToast(switch (error.code) {
        'file_unreadable' => '只能发送可读的普通文件。',
        'drop_expired' => '发送提示已过期，请重新拖入文件。',
        'host_file_transfer_disabled' || 'session_not_allowed' => '该会话已不能接收文件。',
        _ => '无法加入文件发送队列。',
      }, isError: true);
    }
    _pullSnapshot(force: true);
  }

  bool setClipboardAssistDetect(bool enabled) =>
      _savePreference('clipboard_assist_detect', enabled, (p) => p.clipboardAssistDetect);

  bool setOpenAtLogin(bool enabled) =>
      _savePreference('open_at_login', enabled, (p) => p.openAtLogin);

  bool setCapturePreventSleep(bool enabled) =>
      _savePreference('capture_prevent_sleep', enabled, (p) => p.capturePreventSleep);

  bool setNetworkProxy(NetworkProxy proxy) => _savePreference(
      'network_proxy', proxy, (p) => p.proxy, wire: proxy.toJson());

  void checkForUpdate() {
    if (state.mobileViewer && (Platform.isAndroid || Platform.isIOS)) {
      unawaited(checkMobileUpdate());
      return;
    }
    _runUpdateCommand('check_for_update');
  }

  void openUpdateRelease() => _runUpdateCommand('open_update_release');

  void downloadUpdate() => _runUpdateCommand('download_update');

  void cancelUpdateDownload() => _runUpdateCommand('cancel_update_download');

  Future<void> installDownloadedUpdate() async {
    if (!state.snapshot.coreLoaded) return;
    if (sendLocalPreference({'install_update': true}) != 0) {
      emitToast('无法启动自动更新安装程序，请尝试手动下载', isError: true);
      return;
    }
    _pullSnapshot(force: true);
    emitToast('正在自动更新并重启 FarLink…');
    // Keep the reliable control stream alive for the notice before quitting.
    await Future<void>.delayed(Duration(
      milliseconds: state.snapshot.incomingSessions.isEmpty ? 250 : 900,
    ));
    await FarlinkNativeBridge.quitApplication();
  }

  Future<void> checkMobileUpdate() async {
    if (!FarlinkNativeBridge.isMobile) return;
    final previous = state.mobileUpdate;
    if (previous.checkStatus == 'checking' ||
        previous.downloadStatus == 'downloading' ||
        previous.downloadStatus == 'verifying') {
      return;
    }
    state = state.copyWith(
      mobileUpdate: const MobileUpdateState(checkStatus: 'checking'),
    );
    final res = await FarlinkNativeBridge.mobileCheckUpdate();
    if (!mounted) return;
    final status = (res['status'] as String? ?? 'failed').trim();
    final downloadUrl = (res['downloadUrl'] as String? ?? '').trim();
    final fileName = Uri.tryParse(downloadUrl)?.pathSegments.lastOrNull ?? '';
    state = state.copyWith(
      mobileUpdate: MobileUpdateState(
        checkStatus: status,
        tag: (res['tag'] as String? ?? '').trim(),
        version: (res['version'] as String? ?? '').trim(),
        releaseUrl: (res['releaseUrl'] as String? ?? '').trim(),
        downloadUrl: downloadUrl,
        checksumUrl: (res['checksumUrl'] as String? ?? '').trim(),
        fileName: fileName,
        sizeBytes: (res['sizeBytes'] as num?)?.toInt() ?? 0,
        error: (res['error'] as String? ?? '').trim(),
      ),
    );
  }

  Future<void> openMobileUpdateRelease() async {
    if (state.mobileUpdate.checkStatus != 'available') return;
    final opened = await FarlinkNativeBridge.mobileOpenUpdateRelease();
    if (mounted && !opened) emitToast('无法打开发布页', isError: true);
  }

  Future<void> downloadAndInstallMobileUpdate() async {
    final info = state.mobileUpdate;
    if (!Platform.isAndroid || info.checkStatus != 'available' || info.downloadUrl.isEmpty) return;
    state = state.copyWith(
      mobileUpdate: info.copyWith(
        downloadStatus: 'downloading',
        downloadedBytes: 0,
        totalBytes: info.sizeBytes,
        error: '',
      ),
    );
    final accepted = await FarlinkNativeBridge.mobileDownloadAndInstallUpdate(
      downloadUrl: info.downloadUrl,
      checksumUrl: info.checksumUrl,
      fileName: info.fileName,
    );
    if (!mounted) return;
    if (!accepted) {
      state = state.copyWith(
        mobileUpdate: state.mobileUpdate.copyWith(
          downloadStatus: 'failed',
          error: '无法启动更新下载',
        ),
      );
      emitToast('无法启动更新下载', isError: true);
    }
  }

  Future<void> cancelMobileUpdateDownload() async {
    await FarlinkNativeBridge.mobileCancelUpdateDownload();
  }

  Future<void> installPendingMobileUpdate() async {
    await FarlinkNativeBridge.mobileInstallPendingUpdate();
  }

  void _runUpdateCommand(String key) {
    if (!state.snapshot.coreLoaded || state.snapshot.local.preferences.updateCheckStatus == null) return;
    if (sendLocalPreference({key: true}) != 0) {
      emitToast(
        switch (key) {
          'check_for_update' => '无法开始检查更新',
          'download_update' => '无法开始下载更新包',
          'cancel_update_download' => '无法取消下载',
          _ => '无法打开发布页',
        },
        isError: true,
      );
      return;
    }
    _pullSnapshot(force: true);
  }

  bool _savePreference<T>(String key, T value, T? Function(LocalPreferences) read,
      {Object? wire, bool Function(T, T?)? matches}) {
    final saved = read(state.snapshot.local.preferences);
    if (!state.snapshot.coreLoaded || state.mobileViewer || saved == null) return false;
    final rc = sendLocalPreference({key: wire ?? value});
    _pullSnapshot(force: true);
    final actual = read(state.snapshot.local.preferences);
    if (rc == 0 && (matches?.call(value, actual) ?? value == actual)) return true;
    emitToast(rc == -2 ? '设置值无效，未保存' : '未能确认保存设置', isError: true);
    return false;
  }

  @protected
  int? sendLocalPreference(Map<String, Object?> patch) => _ffi?.updateSettingsJson(jsonEncode(patch));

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
    final retry = _takeRetryTarget();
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

    final device = _deviceForSession(cleaned, '', '', 0);
    final route = device != null && connectionPreference(device).mode == 'relay' ? 'relay' : 'direct';
    final key = _routeKey(cleaned);
    final rc = ffi.connect(
      remoteId: cleaned,
      ipFamily: retry?.ipFamily ?? _routes.ipFamily(key),
      trueColor: _routes.quality(key, route, const RouteQuality(0, 60)).trueColor,
      password: password,
      rememberPassword: rememberPassword,
      viewOnly: viewOnly,
    );
    if (rc != 0) {
      if (retry != null) {
        _pullSnapshot(force: true);
        return;
      }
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

    final resolvedTitle = _resolvePreferredDisplayName(
      fallback: cleaned,
      remoteId: cleaned,
    );
    await _activateSession(
      ffi,
      cleaned,
      displayName: retry?.displayName ?? resolvedTitle,
      watchOnly: viewOnly,
      viewOnlyLocked: retry?.viewOnlyLocked ?? false,
      retry: retry != null,
    );
    if (retry == null && mounted && state.activeSessionId == cleaned) {
      emitToast('正在连接 $resolvedTitle');
    }
  }

  Future<void> _activateSession(
    FarlinkCoreFfi ffi,
    String sessionId, {
    required String displayName,
    required bool watchOnly,
    bool viewOnlyLocked = false,
    bool disconnectPrevious = true,
    String lanDeviceId = '',
    String lanAddress = '',
    int lanPort = 0,
    bool retry = false,
  }) async {
    suspendSessionMicrophone();
    releaseSessionInput();
    final previousId = state.activeSessionId;
    if (disconnectPrevious && previousId != null && previousId != sessionId) {
      await _saveCurrentSessionWindowFrame(previousId);
      if (state.fileTransferRemoteId == previousId) {
        setSessionMediaPaused(previousId, true);
      } else {
        _ffi?.disconnect(previousId);
      }
      await FarlinkNativeBridge.unregisterVideoTexture(previousId);
      if (!mounted) return;
    }
    // Unpause media if this peer was previously running in file-only mode.
    setSessionMediaPaused(sessionId, false);
    int? sessionViewId = state.sessionViewId;
    final newWindowIndependent =
        !retry && sessionViewId == null ? state.independentSessionIcon : null;
    // Linux keeps the inline workspace in shared mode. Once created, retain
    // the current window until it closes even if preferences change mid-call.
    if (!retry && !state.mobileViewer && (Platform.isMacOS || Platform.isWindows ||
        (Platform.isLinux && (state.independentSessionIcon || sessionViewId != null)))) {
      final savedFrame = _savedFrameForSession(
        sessionId,
        lanDeviceId: lanDeviceId,
      );
      try {
        sessionViewId = await FarlinkNativeBridge.openSessionWindow(
          title: displayName,
          independentIcon: newWindowIndependent ?? _windowHasSeparateIcon,
          width: savedFrame?.width ?? 1120,
          height: savedFrame?.height ?? 700,
          x: savedFrame?.x,
          y: savedFrame?.y,
        );
        if (savedFrame != null) {
          unawaited(
            _restoreSessionWindowFrame(sessionId, lanDeviceId: lanDeviceId),
          );
        }
      } catch (_) {
        sessionViewId = null;
      }
      if (!mounted) return;
    }
    final overrides = Map<String, RemoteSessionState>.from(
      state.sessionOverrides,
    );
    _appliedRoute = null;
    _appliedHdrRoute = null;
    _initialQuality = null;
    _profileKey = null;
    if (!retry) _routeColorAttempts.clear();
    if (retry) overrides.remove(previousId);
    overrides[sessionId] = RemoteSessionState(
      remoteId: sessionId,
      lanAddress: lanAddress,
      lanPort: lanPort,
      lanDeviceId: lanDeviceId,
      displayName: displayName,
      watchOnly: watchOnly,
      viewOnlyLocked: viewOnlyLocked,
    );
    if (!retry) ++_sessionActivation;
    final reuseTexture = retry && previousId == sessionId && state.activeTextureId != null;
    _videoSource = null;
    if (!retry || previousId != sessionId) _windowBadge = null;
    state = state.copyWith(
      activeSessionId: sessionId,
      sessionViewId: sessionViewId,
      clearSessionViewId: sessionViewId == null,
      clearTextureId: !reuseTexture,
      sessionOverrides: overrides,
      clearError: true,
    );
    syncSessionPresentation(newWindowIndependent: newWindowIndependent);
    final handle = ffi.rawHandle;
    if (handle != null && !reuseTexture) {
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
          if (retry) {
            ffi.disconnect(sessionId);
            _updateSessionOverride(sessionId, (s) => s.copyWith(status: 'failed'));
            return;
          }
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
        savedDeviceId: savedDeviceId,
        password: password,
        rememberPassword: rememberPassword,
        viewOnly: viewOnly,
      );
      return;
    }
    final endpoint = host.contains(':') ? '[$host]:$port' : '$host:$port';
    final retry = _takeRetryTarget();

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

    final device = _deviceForSession('', savedDeviceId, host, port);
    final key = _routeKey(device?.id ?? 'lan:$host:$port');
    final family = retry?.ipFamily ?? _routes.ipFamily(key);
    if (!matchesIpFamily(host, family)) {
      emitToast(sessionMediaReason('ip_family_mismatch'), isError: true);
      return;
    }
    final sessionId = ffi.connectLan(
      address: host,
      ipFamily: family,
      trueColor: _routes.quality(key, 'lan', const RouteQuality(0, 60)).trueColor,
      port: port,
      password: password,
      rememberPassword: rememberPassword,
      savedDeviceId: savedDeviceId,
      viewOnly: viewOnly,
    );
    if (sessionId == null) {
      if (retry != null) {
        _pullSnapshot(force: true);
        return;
      }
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
    final resolvedTitle = _resolvePreferredDisplayName(
      fallback: endpoint,
      remoteId: sessionId,
      lanAddress: host,
      lanPort: port,
      lanDeviceId: savedDeviceId,
    );
    await _activateSession(
      ffi,
      sessionId,
      displayName: retry?.displayName ?? resolvedTitle,
      watchOnly: viewOnly,
      viewOnlyLocked: retry?.viewOnlyLocked ?? false,
      retry: retry != null,
      disconnectPrevious: retry == null,
      lanDeviceId: savedDeviceId,
      lanAddress: host,
      lanPort: port,
    );
    if (retry != null && retry.remoteId != sessionId &&
        mounted && state.activeSessionId != retry.remoteId) {
      await FarlinkNativeBridge.unregisterVideoTexture(retry.remoteId);
    }
  }

  /// Replace only the transport. The current window, fullscreen state, Dock
  /// helper and placement belong to the logical session, not an ICE attempt.
  Future<bool> retryActiveSession(
    RemoteSessionState expected, {
    String password = '',
    bool rememberPassword = false,
    bool? viewOnly,
  }) async {
    final id = expected.remoteId;
    final epoch = _sessionActivation;
    bool current() => mounted && !_closingSession && !state.appLocked &&
        state.activeSessionId == id && epoch == _sessionActivation;
    if (retryingSession || !current() || _activeDisplayAttempt != null) return false;
    final live = state.activeSession;
    if (live == null || live.lanAddress != expected.lanAddress ||
        live.lanPort != expected.lanPort || live.lanDeviceId != expected.lanDeviceId ||
        live.media.binding != expected.media.binding) {
      return false;
    }
    final watch = live.viewOnlyLocked || (viewOnly ?? live.watchOnly);
    final lan = live.lanAddress.isNotEmpty;
    final token = _pendingRetry = Object();
    try {
      suspendSessionMicrophone();
      releaseSessionInput();
      if (state.mobileViewer) {
        final old = _mobileAttempt;
        _mobileAttempt = null;
        if (old != null) {
          try {
            await FarlinkNativeBridge.disconnectMobile(old);
          } on PlatformException {
            // A terminal mobile event may have already released the surface.
          }
        }
        if (_pendingRetry != token || !current()) return false;
        await _connectMobile(
          retryIpFamily: live.ipFamily,
          host: live.lanAddress, port: live.lanPort,
          remoteId: lan ? '' : id, savedDeviceId: live.lanDeviceId,
          password: password, rememberPassword: rememberPassword, viewOnly: watch,
        );
        return mounted && _pendingRetry == token && _mobileAttempt != null &&
            epoch == _sessionActivation;
      }
      if (!lan && !state.snapshot.local.signalConnected) return false;
      // The view and original texture remain intact until activation. A
      // rejected dial never needs to reopen or tear down an OS window.
      _ffi?.disconnect(id);
      _retryTarget = live;
      if (lan) {
        await connectLan(
          address: live.lanAddress, port: live.lanPort,
          savedDeviceId: live.lanDeviceId, password: password,
          rememberPassword: rememberPassword, viewOnly: watch,
        );
      } else {
        await connectById(
          remoteId: id, password: password,
          rememberPassword: rememberPassword, viewOnly: watch,
        );
      }
      return mounted && _pendingRetry == token && epoch == _sessionActivation &&
          state.activeSession?.isFailed == false;
    } finally {
      if (_pendingRetry == token) {
        _retryTarget = null;
        _pendingRetry = null;
      }
    }
  }

  // A slow mobile close or texture registration must not restart an expired
  // recovery. Retire only its dial, keeping the logical window available.
  void expireUpdateRetry(int epoch) {
    if (!mounted || _closingSession || epoch != _sessionActivation) return;
    final session = state.activeSession;
    if (session == null) return;
    _pendingRetry = null;
    _retryTarget = null;
    if (!session.isConnecting) return;
    if (state.mobileViewer) {
      final attempt = _mobileAttempt;
      _mobileAttempt = null;
      if (attempt != null) {
        unawaited(FarlinkNativeBridge.disconnectMobile(attempt).catchError((Object _) {}));
      }
      state = state.copyWith(clearTextureId: true);
    } else {
      _ffi?.disconnect(session.remoteId);
      _pullSnapshot(force: true);
    }
    _updateSessionOverride(session.remoteId, (s) => s.copyWith(
      status: 'failed', clearHostUpdate: true, retireMedia: true,
    ));
  }

  Future<void> disconnectActiveSession({bool keepVirtualDisplay = false}) async {
    // Mobile close acknowledgements can arrive after a second close or a
    // new connection. _mobileAttempt already scopes those acknowledgements.
    if (state.mobileViewer) {
      await _closeSession(keepVirtualDisplay);
      return;
    }
    if (_closingSession) return;
    _closingSession = true;
    try {
      await _closeSession(keepVirtualDisplay);
    } finally {
      _closingSession = false;
    }
  }

  Future<void> _closeSession(bool keepVirtualDisplay) async {
    final id = state.activeSessionId;
    if (id == null) return;
    mobileCursor.reset();
    _activeDisplayAttempt = null;
    _clearDisplayStartup();
    if (keepVirtualDisplay) {
      if (state.mobileViewer) {
        final attempt = _mobileAttempt;
        if (attempt != null) {
          try {
            await FarlinkNativeBridge.mobileCommand(
              attempt,
              'superScreenDisconnect',
              {'keep': true},
            );
          } catch (_) {}
        }
      } else if (_ffi != null) {
        final reply = _ffi!.sessionTool(id, {
          'op': 'set_super_screen_keep_on_disconnect',
          'keep': true,
        });
        if (reply?['ok'] != true) {
          if (mounted) {
            emitToast('无法保持远端虚拟显示器，请重试或选择恢复物理显示器', isError: true);
          }
          return;
        }
      }
    }
    ++_sessionActivation;
    _windowBadge = null;
    _pendingRetry = null;
    _retryTarget = null;
    if (!state.mobileViewer && _ffi != null) {
      unawaited(FarlinkNativeBridge.setPointerLock(false));
      unawaited(
        FarlinkNativeBridge.setRemoteCursor(
          active: false,
          shape: 'default',
          visible: true,
        ),
      );
    }
    await _saveCurrentSessionWindowFrame(id);
    suspendSessionMicrophone();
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
      // Keep the transport alive (with media paused) if a standalone File
      // Transfer window is open for this same peer.
      if (state.fileTransferRemoteId == id && state.fileTransferViewId != null) {
        setSessionMediaPaused(id, true);
      } else {
        _ffi?.disconnect(id);
      }
      await FarlinkNativeBridge.unregisterVideoTexture(id);
    }
    // The same peer ID can belong to another mobile attempt by the time
    // this close is acknowledged. Only the retiring attempt may clear it.
    if (!mounted ||
        state.activeSessionId != id ||
        (attempt != null && _nextAttempt != attempt)) {
      return;
    }
    final hadSessionWindow = state.sessionViewId != null;
    if (state.smallWindowMode) {
      await setSmallWindowMode(false);
    }
    if (state.fullscreen && !hadSessionWindow) {
      await setFullscreen(false);
    }
    final overrides = Map<String, RemoteSessionState>.from(
      state.sessionOverrides,
    )..remove(id);
    state = state.copyWith(
      clearActiveSession: true,
      clearTextureId: true,
      clearSessionViewId: true,
      sessionOverrides: overrides,
      smallWindowMode: false,
      fullscreen: false,
      showStatsOverlay: state.persistStatsOverlay,
    );
    emitToast('会话已断开');
    _pullSnapshot(force: true);
    if (hadSessionWindow) {
      await Future.any([
        WidgetsBinding.instance.endOfFrame,
        Future<void>.delayed(const Duration(milliseconds: 50)),
      ]);
      await FarlinkNativeBridge.closeSessionWindow();
    } else if (!state.mobileViewer && attempt == null && _ffi != null) {
      await FarlinkNativeBridge.restorePreSessionWindowFrame();
    }
  }

  Future<void> _resumeMobileSignal() async {
    try {
      if (await FarlinkNativeBridge.resumeMobileSignal()) return;
    } on MissingPluginException {
      // Older debug hosts cannot wake the existing connection.
    } on PlatformException {
      // A foreground recovery hint must never fall back to reconfiguring
      // a live account or resetting the trusted certificate path.
    }
    if (mounted) emitToast('当前无法重连，请检查信令设置或被控状态', isError: true);
  }

  void reconnectSignal() {
    if (state.mobileViewer && Platform.isAndroid) {
      unawaited(_resumeMobileSignal());
      return;
    }
    if (state.mobileViewer) {
      unawaited(_configureMobile(_mobileHost, _mobilePort));
      return;
    }
    _ffi?.reconnectSignal();
    emitToast('正在重连信令服务器');
    _pullSnapshot(force: true);
  }

  void renameDevice(String remoteId, String alias) {
    final trimmed = alias.trim();
    if (state.mobileViewer) {
      unawaited(_mobileRenameDevice(remoteId, trimmed));
      return;
    }
    final rc = _ffi?.renameDevice(remoteId, trimmed) ?? -1;
    if (rc == 0) {
      if (trimmed.isNotEmpty) {
        final active = state.activeSession;
        if (active != null &&
            (active.remoteId == remoteId || active.lanDeviceId == remoteId)) {
          _updateSessionOverride(
            active.remoteId,
            (s) => s.copyWith(displayName: trimmed),
          );
          if (state.sessionViewId != null) {
            unawaited(FarlinkNativeBridge.setSessionWindowTitle(trimmed));
          }
        }
      }
      emitToast('设备名称已更新并同步');
      _pullSnapshot(force: true);
    }
  }

  Future<void> _mobileRenameDevice(String remoteId, String alias) async {
    var session = _mobileAccountSession;
    if (session == null || session.accessToken.isEmpty) {
      emitToast('请先登录账号以同步设备名称', isError: true);
      return;
    }
    var res = await MobileAccountClient.updateDevice(
      session: session,
      deviceId: remoteId,
      alias: alias,
      trustedPem: _mobileTrustedCertPem,
      trustedFingerprint: _mobileTrustedCertFingerprint,
    );
    if (!mounted) return;
    if (!res.ok &&
        (res.errorCode == 'http_401' ||
            res.errorCode == 'unauthorized' ||
            res.errorCode == 'invalid_token') &&
        session.refreshToken.isNotEmpty) {
      final refreshed = await MobileAccountClient.refreshSession(
        session: session,
        trustedPem: _mobileTrustedCertPem,
        trustedFingerprint: _mobileTrustedCertFingerprint,
      );
      if (!mounted) return;
      if (refreshed.ok && refreshed.data != null) {
        session = refreshed.data!;
        _mobileAccountSession = session;
        unawaited(
          FarlinkNativeBridge.saveMobileAccountSession(session.toJsonString()),
        );
        res = await MobileAccountClient.updateDevice(
          session: session,
          deviceId: remoteId,
          alias: alias,
          trustedPem: _mobileTrustedCertPem,
          trustedFingerprint: _mobileTrustedCertFingerprint,
        );
        if (!mounted) return;
      }
    }
    if (res.ok) {
      emitToast('设备名称已更新并同步');
      await _mobileAccountSync(silent: true);
    } else {
      emitToast(
        '更新设备名称失败',
        detail: res.error.isNotEmpty ? res.error : res.errorCode,
        isError: true,
      );
    }
  }

  void deleteDevice(String remoteId) {
    final rc = _ffi?.deleteDevice(remoteId) ?? -1;
    if (rc == 0) {
      emitToast('已删除设备记录');
      _pullSnapshot(force: true);
    }
  }

  final desktopWake = DesktopWakeRequests();

  bool canWakeDevice(DeviceEntry device) => state.canWake(device);

  void wakeDevice(String wakeMac, {String deviceId = ''}) {
    final mac = wakeMac.trim();
    final id = deviceId.trim();
    final canUseRouterById =
        id.isNotEmpty &&
        state.snapshot.account.signedIn &&
        state.snapshot.account.routerOnline;
    if (mac.isEmpty && !canUseRouterById) {
      emitToast('未记录该设备 MAC 地址，且无在线路由端，无法远程开机', isError: true);
      return;
    }
    if (state.mobileViewer) {
      unawaited(_mobileWakeDeviceViaRouter(mac: mac, deviceId: id));
      return;
    }
    // Track an offline device by its stable id, not by the selected row.
    // A second click (including from More Tools) must not send a second packet.
    final track = id.isNotEmpty && !state.snapshot.unifiedDevices.any(
      (d) => d.id == id && (d.online || d.connected),
    );
    if (track && !desktopWake.start(id)) return;

    void failed([String? detail]) {
      if (track) {
        desktopWake.fail(id);
      } else {
        emitToast('远程开机发送失败', detail: detail, isError: true);
      }
    }

    void sent({required bool pending, bool routed = false}) {
      if (track && !pending) desktopWake.sent(id, routed: routed);
      if (!track) {
        emitToast(
          pending ? '正在通过路由端发送远程开机包…'
              : routed ? '已通过路由端发送远程开机包' : '已在当前局域网广播唤醒包',
          detail: pending ? null : (mac.isNotEmpty ? mac : id),
        );
      }
      _pullSnapshot(force: true);
    }

    if (id.isNotEmpty && _ffi != null) {
      final result = _ffi!.sessionTool(id, {
        'op': 'wake_device',
        if (mac.isNotEmpty) 'wake_mac': mac,
      });
      if (result != null) {
        if (result['ok'] == true) {
          sent(pending: result['pending'] == true, routed: result['route'] == 'router');
          return;
        }
        final err = (result['error'] as String? ?? '').trim();
        if (err.isNotEmpty) {
          failed(err);
          return;
        }
      }
    }
    final rc = _ffi?.wakeDevice(mac) ?? -1;
    if (rc == 0 || rc == 1) {
      sent(pending: rc == 1);
    } else {
      failed();
    }
  }

  Future<void> _mobileWakeDeviceViaRouter({
    required String mac,
    required String deviceId,
  }) async {
    var session = _mobileAccountSession;
    if (session == null || session.accessToken.isEmpty) {
      emitToast('请先登录账号并绑定 OpenWrt 路由端后再远程开机', isError: true);
      return;
    }
    var res = await MobileAccountClient.wakeViaRouter(
      session: session,
      mac: mac,
      deviceId: deviceId,
      trustedPem: _mobileTrustedCertPem,
      trustedFingerprint: _mobileTrustedCertFingerprint,
    );
    if (!mounted) return;
    if (!res.ok &&
        (res.errorCode == 'http_401' ||
            res.errorCode == 'unauthorized' ||
            res.errorCode == 'invalid_token') &&
        session.refreshToken.isNotEmpty) {
      final refreshed = await MobileAccountClient.refreshSession(
        session: session,
        trustedPem: _mobileTrustedCertPem,
        trustedFingerprint: _mobileTrustedCertFingerprint,
      );
      if (!mounted) return;
      if (refreshed.ok && refreshed.data != null) {
        session = refreshed.data!;
        _mobileAccountSession = session;
        unawaited(
          FarlinkNativeBridge.saveMobileAccountSession(session.toJsonString()),
        );
        res = await MobileAccountClient.wakeViaRouter(
          session: session,
          mac: mac,
          deviceId: deviceId,
          trustedPem: _mobileTrustedCertPem,
          trustedFingerprint: _mobileTrustedCertFingerprint,
        );
        if (!mounted) return;
      }
    }
    if (res.ok) {
      final routerName = (res.data?['router_name'] as String? ?? '').trim();
      final routerId = (res.data?['router_id'] as String? ?? '').trim();
      final via = routerName.isNotEmpty ? routerName : routerId;
      final target = mac.isNotEmpty ? mac : deviceId;
      emitToast(
        '已通过路由端发送远程开机包',
        detail: via.isNotEmpty ? '$target ($via)' : target,
      );
    } else {
      final detail = wakeFailureHint(res.errorCode) ??
          (res.error.isNotEmpty ? res.error : res.errorCode);
      emitToast(
        '远程开机发送失败',
        detail: detail.isNotEmpty ? detail : '未找到在线路由端',
        isError: true,
      );
    }
  }

  Future<void> refreshMobileDevices() {
    if (!state.mobileViewer) return Future.value();
    final inFlight = _mobileRefreshFuture;
    if (inFlight != null) return inFlight;
    final fut = () async {
      try {
        final localPayload = await FarlinkNativeBridge.mobileLocalState();
        if (mounted && localPayload != null) {
          _applyMobilePreviewPayload(localPayload);
        }
        if (_mobileAccountSession != null) {
          await _mobileAccountSync(silent: true);
        }
        if (mounted) _publishMobileLocal();
      } finally {
        _mobileRefreshFuture = null;
      }
    }();
    _mobileRefreshFuture = fut;
    return fut;
  }

  Future<bool> sendPowerAction({
    required String remoteId,
    required String op,
    int? displayBinding,
  }) async {
    if (state.mobileViewer) {
      final attempt = _mobileAttempt;
      if (attempt == null) return false;
      final action = switch (op) {
        'shutdown_remote_bound' => 'shutdown',
        'reboot_remote_bound' => 'reboot',
        _ => 'lock',
      };
      if (state.activeSession?.remoteId != remoteId) return false;
      final ok = await FarlinkNativeBridge.mobileCommand(
        attempt,
        'power',
        {'op': action},
      );
      emitToast(
        ok
            ? (op == 'shutdown_remote_bound'
                ? '已发送远端关机指令'
                : op == 'reboot_remote_bound'
                ? '已发送远端重启指令'
                : '已发送锁屏请求')
            : '远端电源操作发送失败',
        isError: !ok,
      );
      return ok;
    }
    final result = _ffi?.sessionTool(remoteId, {
      'op': op,
      if (displayBinding != null) 'display_binding': displayBinding,
    });
    final ok = result?['ok'] == true;
    emitToast(
      ok
          ? (op == 'shutdown_remote_bound'
              ? '已发送远端关机指令'
              : op == 'reboot_remote_bound'
              ? '已发送远端重启指令'
              : '已发送锁屏请求')
          : '远端电源操作发送失败',
      isError: !ok,
    );
    return ok;
  }

  void accountLogin(String username, String password, String totp) {
    if (state.mobileViewer) {
      unawaited(_mobileAccountLogin(username, password, totp));
      return;
    }
    _ffi?.accountLogin(username.trim(), password, totp.trim());
    _pullSnapshot(force: true);
  }

  void accountRegister(String invite, String username, String password) {
    if (state.mobileViewer) {
      unawaited(_mobileAccountRegister(invite, username, password));
      return;
    }
    _ffi?.accountRegister(invite.trim(), username.trim(), password);
    _pullSnapshot(force: true);
  }

  void accountSync() {
    if (state.mobileViewer) {
      unawaited(_mobileAccountSync());
      return;
    }
    _ffi?.accountSync();
    emitToast('正在同步账号设备');
    _pullSnapshot(force: true);
  }

  void accountLogout() {
    if (state.mobileViewer) {
      unawaited(_mobileAccountLogout());
      return;
    }
    _ffi?.accountLogout();
    emitToast('已退出账号');
    _pullSnapshot(force: true);
  }

  void accountRevokeDevice(String deviceId) {
    if (state.mobileViewer) {
      unawaited(_mobileAccountRevokeDevice(deviceId));
      return;
    }
    _ffi?.accountRevokeDevice(deviceId);
    emitToast('已移除账号设备');
    _pullSnapshot(force: true);
  }

  Future<void> _mobileAccountLogin(
    String username,
    String password,
    String totp,
  ) async {
    final gen = ++_mobileAccountGeneration;
    final targetHost = _mobileHost;
    final targetPort = _mobilePort > 0 ? _mobilePort : 9099;
    _mobileAccountState = const AccountState(busy: true);
    _publishMobileLocal();

    final timestamp = DateTime.now().toUtc().millisecondsSinceEpoch ~/ 1000;
    final signed = await FarlinkNativeBridge.signMobileAccountBind(
      username: username.trim(),
      deviceId: _mobileDeviceId,
      timestamp: timestamp,
    );
    if (!mounted || gen != _mobileAccountGeneration) return;
    if (signed == null || signed['ok'] != true) {
      _mobileAccountState = AccountState(
        error:
            signed?['error'] as String? ?? '设备身份尚未就绪，请先等待信令连接或重启后再登录',
        errorCode: 'invalid_device_binding',
      );
      _publishMobileLocal();
      return;
    }
    var hostName = _mobileDeviceName;
    if (isGenericPlaceholderDeviceName(hostName)) {
      hostName = await FarlinkNativeBridge.getMobileDeviceName();
      if (!mounted || gen != _mobileAccountGeneration) return;
      if (!isGenericPlaceholderDeviceName(hostName)) {
        _mobileDeviceName = hostName;
      } else {
        hostName = Platform.isIOS ? 'iPhone' : 'Android';
      }
    }
    final deviceBinding = <String, dynamic>{
      'device_id': signed['device_id'] as String? ?? _mobileDeviceId,
      'public_key': signed['public_key'] as String? ?? '',
      'timestamp': (signed['timestamp'] as num?)?.toInt() ?? timestamp,
      'signature': signed['signature'] as String? ?? '',
      'platform': Platform.isIOS ? 'ios' : 'android',
      'host_name': hostName,
      'auto_trust_enabled': true,
    };


    final res = await MobileAccountClient.login(
      host: targetHost,
      port: targetPort,
      username: username,
      password: password,
      totpCode: totp,
      deviceBinding: deviceBinding,
      trustedPem: _mobileTrustedCertPem,
      trustedFingerprint: _mobileTrustedCertFingerprint,
    );
    if (!mounted ||
        gen != _mobileAccountGeneration ||
        _mobileHost != targetHost ||
        (_mobilePort > 0 ? _mobilePort : 9099) != targetPort) {
      return;
    }
    if (res.ok && res.data != null) {
      _mobileAccountSession = res.data;
      _mobileAccountState = const AccountState();
      unawaited(
        FarlinkNativeBridge.saveMobileAccountSession(res.data!.toJsonString()),
      );
      _syncMobileDeviceInfo(res.data!);
      emitToast('已登录账号 ${res.data!.username}');
    } else {
      _mobileAccountState = AccountState(
        error: res.error,
        errorCode: res.errorCode,
        tlsError: res.tlsError,
        totpRequired: res.totpRequired,
      );
    }
    _publishMobileLocal();
  }

  Future<void> _mobileAccountRegister(
    String invite,
    String username,
    String password,
  ) async {
    final gen = ++_mobileAccountGeneration;
    final targetHost = _mobileHost;
    final targetPort = _mobilePort > 0 ? _mobilePort : 9099;
    _mobileAccountState = const AccountState(busy: true);
    _publishMobileLocal();
    final res = await MobileAccountClient.register(
      host: targetHost,
      port: targetPort,
      inviteCode: invite,
      username: username,
      password: password,
      trustedPem: _mobileTrustedCertPem,
      trustedFingerprint: _mobileTrustedCertFingerprint,
    );
    if (!mounted ||
        gen != _mobileAccountGeneration ||
        _mobileHost != targetHost ||
        (_mobilePort > 0 ? _mobilePort : 9099) != targetPort) {
      return;
    }
    if (res.ok) {
      _mobileAccountState = const AccountState();
      emitToast('账号注册成功，请登录');
    } else {
      _mobileAccountState = AccountState(
        error: res.error,
        errorCode: res.errorCode,
        tlsError: res.tlsError,
      );
    }
    _publishMobileLocal();
  }

  Future<List<TrustedDeviceEntry>> loadMobileTrustedDevices() async {
    final session = _mobileAccountSession;
    if (session == null || !state.mobileViewer) return const [];
    Future<MobileAccountResult<List<TrustedDeviceEntry>>> fetch(
      MobileAccountSession current,
    ) => MobileAccountClient.listTrustedPeers(
      session: current,
      trustedPem: _mobileTrustedCertPem,
      trustedFingerprint: _mobileTrustedCertFingerprint,
    );

    var result = await fetch(session);
    if (!mounted || _mobileAccountSession != session) {
      throw StateError('Account session changed');
    }
    if (const {'http_401', 'unauthorized', 'invalid_token'}
        .contains(result.errorCode)) {
      await _mobileAccountSync(silent: true);
      final current = _mobileAccountSession;
      if (!mounted || current == null || current.username != session.username ||
          current.host != session.host || current.port != session.port) {
        throw StateError('Account session changed');
      }
      result = await fetch(current);
      if (!mounted || _mobileAccountSession != current) {
        throw StateError('Account session changed');
      }
    }
    if (!result.ok || result.data == null) throw StateError(result.errorCode);
    return result.data!;
  }

  void _syncMobileDeviceInfo(MobileAccountSession session, {bool repairHostName = false}) {
    if (_mobileDeviceId.isEmpty) return;
    final info = session.versionPatch(_mobileDeviceId, _mobileAppVersion);
    // Keep the existing repair for legacy 'localhost' names in the same PUT.
    final repairName = repairHostName &&
        !isGenericPlaceholderDeviceName(_mobileDeviceName) &&
        session.devices.any((d) => d.deviceId == _mobileDeviceId &&
            isGenericPlaceholderDeviceName(d.hostName));
    if (info == null && !repairName) return;
    unawaited(
      MobileAccountClient.updateDevice(
        session: session,
        deviceId: _mobileDeviceId,
        hostName: repairName ? _mobileDeviceName : null,
        deviceInfoJson: info,
        trustedPem: _mobileTrustedCertPem,
        trustedFingerprint: _mobileTrustedCertFingerprint,
      ),
    );
  }

  bool _savingControlPolicy = false;
  bool _policyRefreshPending = false;

  Future<void> _mobileAccountSync({bool silent = false}) async {
    if (_savingControlPolicy) {
      _policyRefreshPending = true;
      return;
    }
    var session = _mobileAccountSession;
    if (session == null) return;
    final gen = ++_mobileAccountGeneration;
    if (!silent) {
      _mobileAccountState = const AccountState(busy: true);
      _publishMobileLocal();
      emitToast('正在同步账号设备');
    }
    var res = await MobileAccountClient.listDevices(
      session: session,
      trustedPem: _mobileTrustedCertPem,
      trustedFingerprint: _mobileTrustedCertFingerprint,
    );
    if (!mounted || gen != _mobileAccountGeneration) return;
    if (!res.ok &&
        (res.errorCode == 'http_401' ||
            res.errorCode == 'unauthorized' ||
            res.errorCode == 'invalid_token') &&
        session.refreshToken.isNotEmpty) {
      final refreshed = await MobileAccountClient.refreshSession(
        session: session,
        trustedPem: _mobileTrustedCertPem,
        trustedFingerprint: _mobileTrustedCertFingerprint,
      );
      if (!mounted || gen != _mobileAccountGeneration) return;
      if (refreshed.ok && refreshed.data != null) {
        session = refreshed.data!;
        _mobileAccountSession = session;
        unawaited(
          FarlinkNativeBridge.saveMobileAccountSession(session.toJsonString()),
        );
        res = await MobileAccountClient.listDevices(
          session: session,
          trustedPem: _mobileTrustedCertPem,
          trustedFingerprint: _mobileTrustedCertFingerprint,
        );
        if (!mounted || gen != _mobileAccountGeneration) return;
      } else if (refreshed.errorCode == 'invalid_refresh_token' ||
          refreshed.errorCode == 'http_401') {
        _mobileAccountSession = null;
        _mobileAccountState = AccountState(
          error: '登录已过期，请重新登录',
          errorCode: refreshed.errorCode,
        );
        unawaited(FarlinkNativeBridge.clearMobileAccountSession());
        _publishMobileLocal();
        return;
      }
    }
    if (res.ok && res.data != null) {
      final sync = res.data!;
      final updated = session.copyWith(
        devices: sync.devices,
        routerOnline: sync.routerOnline,
        onlineRouterCount: sync.onlineRouterCount,
        controlPolicy: sync.controlPolicy,
        replacePolicy: true,
      );
      _mobileAccountSession = updated;
      _mobileAccountState = const AccountState();
      unawaited(
        FarlinkNativeBridge.saveMobileAccountSession(updated.toJsonString()),
      );
      _syncMobileDeviceInfo(updated, repairHostName: true);
    } else if (!silent || res.tlsError) {
      _mobileAccountState = AccountState(
        error: res.error,
        errorCode: res.errorCode,
        tlsError: res.tlsError,
      );
    }
    _publishMobileLocal();
  }

  Future<void> _mobileAccountLogout() async {
    _mobileAccountGeneration++;
    final session = _mobileAccountSession;
    _mobileAccountSession = null;
    _mobileAccountState = const AccountState();
    unawaited(FarlinkNativeBridge.clearMobileAccountSession());
    _publishMobileLocal();
    emitToast('已退出账号');
    if (session != null) {
      await MobileAccountClient.logout(
        session: session,
        trustedPem: _mobileTrustedCertPem,
        trustedFingerprint: _mobileTrustedCertFingerprint,
      );
    }
  }

  Future<void> _mobileAccountRevokeDevice(String deviceId) async {
    final session = _mobileAccountSession;
    if (session == null) return;
    final gen = ++_mobileAccountGeneration;
    final res = await MobileAccountClient.revokeDevice(
      session: session,
      deviceId: deviceId,
      trustedPem: _mobileTrustedCertPem,
      trustedFingerprint: _mobileTrustedCertFingerprint,
    );
    if (!mounted || gen != _mobileAccountGeneration) return;
    if (res.ok) {
      final updated = session.copyWith(
        devices: session.devices.where((d) => d.deviceId != deviceId).toList(),
      );
      _mobileAccountSession = updated;
      unawaited(
        FarlinkNativeBridge.saveMobileAccountSession(updated.toJsonString()),
      );
      emitToast('已移除账号设备');
    } else {
      _mobileAccountState = AccountState(
        error: res.error,
        errorCode: res.errorCode,
        tlsError: res.tlsError,
      );
    }
    _publishMobileLocal();
  }

  bool get supportsAutoServerCertInspect =>
      (_ffi != null && _ffi!.supportsServerCertInspection) ||
      state.mobileViewer;

  Future<ServerCertificateInfo> inspectServerCertificate({
    String? host,
    int? port,
  }) async {
    final local = state.snapshot.local;
    final targetHost = (host ?? local.serverHost).trim();
    final targetPort = (port != null && port > 0)
        ? port
        : (local.serverPort > 0 ? local.serverPort : 9099);
    if (targetHost.isEmpty) {
      return ServerCertificateInfo.failure(
        host: '',
        port: targetPort,
        code: 'invalid_endpoint',
        detail: '尚未配置服务器地址',
      );
    }

    if (state.mobileViewer) {
      final raw = await FarlinkNativeBridge.inspectMobileServerCert(
        targetHost,
        targetPort,
      );
      if (raw != null && raw.trim().isNotEmpty) {
        return ServerCertificateInfo.fromJsonString(
          raw,
          fallbackHost: targetHost,
          fallbackPort: targetPort,
        );
      }
      return inspectServerCertificateViaDart(
        targetHost,
        targetPort,
        trustedFingerprint:
            targetHost == _mobileHost && targetPort == _mobilePort
            ? _mobileTrustedCertFingerprint
            : '',
      );
    }

    final ffi = _ffi;
    if (ffi != null && ffi.supportsServerCertInspection) {
      final raw = await ffi.inspectServerCertJsonAsync(targetHost, targetPort);
      if (raw != null) {
        return ServerCertificateInfo.fromJsonString(
          raw,
          fallbackHost: targetHost,
          fallbackPort: targetPort,
        );
      }
    }

    return inspectServerCertificateViaDart(
      targetHost,
      targetPort,
      trustedFingerprint: local.trustedServerCertFingerprint,
    );
  }

  Future<({bool ok, String error})> trustServerCertificate(
    ServerCertificateInfo cert,
  ) async {
    if (!cert.ok || cert.sha256Fingerprint.isEmpty || cert.trustPem.isEmpty) {
      return (ok: false, error: '证书信息不完整，无法保存信任。');
    }
    if (state.mobileViewer) {
      final nativeRes = await FarlinkNativeBridge.trustMobileServerCert(
        host: cert.host,
        port: cert.port,
        sha256Fingerprint: cert.sha256Fingerprint,
        pem: cert.trustPem,
      );
      if (nativeRes != null && nativeRes['ok'] != true) {
        return (
          ok: false,
          error: nativeRes['error'] as String? ?? '保存受信任证书失败',
        );
      }
      if (_mobileHost != cert.host || _mobilePort != cert.port) {
        _mobileAccountGeneration++;
        _mobileAccountSession = null;
      }
      _mobileHost = cert.host;
      _mobilePort = cert.port;
      _mobileTrustedCertFingerprint = cert.sha256Fingerprint;
      _mobileTrustedCertPem = cert.trustPem;
      _mobileAccountState = const AccountState();
      _publishMobileLocal();
      emitToast('已信任服务器证书并重新连接');
      return (ok: true, error: '');
    }

    final ffi = _ffi;
    if (ffi == null) {
      return (ok: false, error: '核心引擎尚未就绪');
    }
    final res = ffi.trustServerCertJson({
      'host': cert.host,
      'port': cert.port,
      'sha256_fingerprint': cert.sha256Fingerprint,
      'pem': cert.trustPem,
    });
    if (res == null || res['ok'] != true) {
      final err = res?['error'] as String? ?? '保存受信任证书失败';
      emitToast('无法信任此证书', detail: err, isError: true);
      return (ok: false, error: err);
    }
    _pullSnapshot(force: true);
    emitToast('已信任服务器证书并重新连接');
    return (ok: true, error: '');
  }

  Future<bool> clearTrustedServerCertificate() async {
    if (state.mobileViewer) {
      final cleared = await FarlinkNativeBridge.clearMobileTrustedServerCert();
      if (!cleared) {
        emitToast('无法移除受信任证书', isError: true);
        return false;
      }
      _mobileTrustedCertFingerprint = '';
      _mobileTrustedCertPem = '';
      _publishMobileLocal();
      emitToast('已移除受信任证书');
      return true;
    }
    final rc = _ffi?.clearTrustedServerCert() ?? -1;
    _pullSnapshot(force: true);
    if (rc == 0) {
      emitToast('已移除受信任证书');
      return true;
    }
    emitToast('无法移除受信任证书', isError: true);
    return false;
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
    _pullSnapshot(force: true);
  }

  void refreshPermissions() {
    if (_ffi == null) return;
    _ffi!.updateSettingsJson('{"refresh_permissions":true}');
    _pullSnapshot(force: true);
  }

  void dismissPermissionGuide() {
    if (_ffi == null) return;
    _ffi!.updateSettingsJson('{"dismiss_permission_guide":true}');
    _pullSnapshot(force: true);
  }

  void setSessionIpFamily(RemoteSessionState expected, int family) {
    if (!ipFamilyLabels.containsKey(family) || expected.ipFamily == family) return;
    if (expected.lanAddress.isNotEmpty && !matchesIpFamily(expected.lanAddress, family)) {
      emitToast(sessionMediaReason('ip_family_mismatch'), isError: true);
      return;
    }
    _reconnectSessionMedia(expected, {'op': 'set_ip_family', 'ip_family': family});
  }

  Future<String?> switchSessionConnectionMode(
    String remoteId,
    String mode, {
    String? lanAddress,
    int? lanPort,
    bool persist = false,
  }) async {
    final ffi = _ffi;
    final session = state.activeSession;
    if (ffi == null || session == null || session.remoteId != remoteId) {
      return '当前无可用远控会话';
    }
    String signalDeviceId = '';
    if (session.lanAddress.isNotEmpty) {
      for (final d in state.snapshot.unifiedDevices) {
        if (!d.lan &&
            (d.displayName == session.displayName ||
                (session.lanDeviceId.isNotEmpty &&
                    d.lanDeviceId == session.lanDeviceId))) {
          signalDeviceId = d.id;
          break;
        }
      }
    }
    String? effectiveLanAddr = lanAddress;
    int? effectiveLanPort = lanPort;
    if ((effectiveLanAddr == null || effectiveLanAddr.isEmpty) &&
        session.lanAddress.isEmpty) {
      for (final d in state.snapshot.unifiedDevices) {
        if (d.id == remoteId) {
          if (d.preferredLanAddress.isNotEmpty) {
            effectiveLanAddr = d.preferredLanAddress;
            effectiveLanPort ??= d.preferredLanPort;
          } else if (d.lanAddress.isNotEmpty) {
            effectiveLanAddr = d.lanAddress;
            effectiveLanPort ??= d.lanPort;
          }
          break;
        }
      }
    }
    final cmd = <String, dynamic>{
      'op': 'switch_connection_mode',
      'mode': mode,
      'persist': persist,
      if (effectiveLanAddr != null && effectiveLanAddr.isNotEmpty)
        'lan_address': effectiveLanAddr,
      if (effectiveLanPort != null && effectiveLanPort > 0)
        'lan_port': effectiveLanPort,
      if (signalDeviceId.isNotEmpty) 'signal_device_id': signalDeviceId,
    };
    final res = ffi.sessionTool(remoteId, cmd);
    if (res == null || res['ok'] != true) {
      final err = res?['error'] as String? ?? 'unknown';
      final msg = switch (err) {
        'no_signal_id' => '该局域网设备未关联信令 ID，无法切换至打洞或中继',
        'signal_disconnected' => '信令服务器未连接，无法切换连接方式',
        'session_not_ready' => '当前会话尚未就绪',
        'ip_family_mismatch' => sessionMediaReason('ip_family_mismatch'),
        _ => '切换连接方式失败 ($err)',
      };
      emitToast('切换连接方式失败', detail: msg, isError: true);
      return msg;
    }
    final nextId = (res['remote_id'] as String?) ?? remoteId;
    if (nextId != remoteId) {
      await FarlinkNativeBridge.unregisterVideoTexture(remoteId);
      await _activateSession(
        ffi,
        nextId,
        displayName: session.displayName,
        watchOnly: session.watchOnly,
        viewOnlyLocked: session.viewOnlyLocked,
        disconnectPrevious: false,
      );
    }
    _updateSessionOverride(nextId, (s) => s.copyWith(connectionMode: mode));
    _pullSnapshot(force: true);
    final label = switch (mode) {
      'direct' => '直连',
      'p2p' => '打洞',
      'relay' => '中继',
      _ => '自动',
    };
    emitToast('正在通过「$label」模式重新建立连接');
    return null;
  }

  String _routeKey(String id) => RoutePreferences.key(state.snapshot.local, id);

  ConnectionPreference connectionPreference(DeviceEntry device) {
    final saved = _routes.connection(_routeKey(device.id));
    if (saved != null) return saved;
    final hasPreferred = device.preferredLanAddress.isNotEmpty;
    return (
      mode: device.preferredConnectionMode,
      address: hasPreferred ? device.preferredLanAddress : device.lanAddress,
      port: hasPreferred ? device.preferredLanPort : device.lanPort,
    );
  }

  DeviceEntry? _deviceForSession(String id, String lanId, String host, int port) {
    for (final d in state.snapshot.unifiedDevices) {
      if (id.isNotEmpty && d.id == id) return d;
      if (lanId.isNotEmpty && (d.lanDeviceId == lanId || d.id == lanId)) return d;
      if (host.isNotEmpty) {
        final pref = connectionPreference(d);
        if (pref.address == host && pref.port == port) return d;
      }
    }
    return null;
  }

  RouteQuality deviceQuality(DeviceEntry device, String route) {
    final preset = state.mobileViewer ? _mobileSavedQualityPreset : device.preferredQualityPreset;
    final fps = state.mobileViewer ? _mobileSavedTargetFps : device.preferredFps;
    return _routes.quality(_routeKey(device.id), route,
        RouteQuality(preset.clamp(0, 4), fps >= 15 && fps <= 240 ? fps : 60));
  }

  int deviceIpFamily(DeviceEntry device) => _routes.ipFamily(_routeKey(device.id));

  void _persistRoutePreferences() {
    if (_ffi != null || _mobileReady || _prefsFileOverride != null || _androidPreferences != null) {
      _saveLocalUiPrefs();
    }
  }

  void setDeviceIpFamily(DeviceEntry device, int family) {
    _routes.setIpFamily(_routeKey(device.id), family);
    _persistRoutePreferences();
  }

  void saveRouteProfiles(DeviceEntry device, Map<String, RouteQuality> profiles) {
    final key = _routeKey(device.id);
    for (final entry in profiles.entries) {
      _routes.save(key, entry.key, entry.value);
    }
    _persistRoutePreferences();
    if (_profileKey == key) {
      _routeColorAttempts.clear();
      _appliedRoute = null;
      _appliedHdrRoute = null;
      syncRouteQuality(state.activeSession);
    }
  }

  @protected
  void syncRouteQuality(RemoteSessionState? s) {
    if (s == null || !s.isConnected) {
      _appliedRoute = null;
      _appliedHdrRoute = null;
      return;
    }
    if (state.mobileViewer && !s.supportsVideoSettings) return;
    final route = s.lanAddress.isNotEmpty ? 'lan' : s.traversal;
    if (!routeNames.containsKey(route)) return;
    final binding = (s.remoteId, s.media.binding, route);
    // A route can become usable before host_info advertises the v2 bounds.
    // Reconcile the saved choice once when those capabilities arrive.
    final capabilities = (s.supportsResolutionCap, s.maxCustomBitrateMbps, s.supportsHighFps, s.maxFps);
    if (binding == _appliedRoute && capabilities == _appliedQualityCapabilities) {
      if (_profileKey != null) _restoreRouteHdr(s, binding, _profileKey!);
      return;
    }
    final device = _deviceForSession(s.remoteId, s.lanDeviceId, s.lanAddress, s.lanPort);
    final key = _routeKey(device?.id ?? (s.lanAddress.isEmpty ? s.remoteId : 'lan:${s.lanAddress}:${s.lanPort}'));
    if (key != _profileKey) _initialQuality = null;
    _profileKey = key;
    _initialQuality ??= RouteQuality(s.qualityPreset.clamp(0, 4), s.targetFps,
        size: (s.customWidth, s.customHeight),
        customBps: s.customBitrateEnabled && s.bitrateCapBps > 0 ? s.bitrateCapBps : null);
    final target = _routes.quality(key, route, _initialQuality!);
    final sameSize = !s.supportsResolutionCap || (s.customWidth, s.customHeight) == target.size;
    _appliedRoute = binding;
    _appliedQualityCapabilities = capabilities;
    if (state.mobileViewer) {
      final currentBps = s.bitrateCapBps > 0 ? s.bitrateCapBps : presetBitrates[s.qualityPreset.clamp(0, 4)];
      // Android sends its initial selection during native negotiation. On
      // iOS the first route event must also send a matching default.
      if ((_mobilePlatform != 'ios' || s.bitrateCapBps > 0) &&
          s.qualityPreset == target.preset && s.targetFps == target.fps &&
          currentBps == target.bitrate && sameSize && s.customBitrateEnabled == (target.customBps != null)) {
        _restoreRouteHdr(s, binding, key);
      } else {
        unawaited(_applyMobileQuality(s, target, remember: false).then((_) {
          if (!mounted || binding != _appliedRoute) return;
          final current = state.activeSession;
          if (current != null) _restoreRouteHdr(current, binding, key);
        }));
      }
    } else {
      _restoreRouteHdr(s, binding, key);
      if (!s.relayQualityThrottled && s.qualityPreset == target.preset &&
          s.targetFps == target.fps && sameSize && s.bitrateCapBps == target.bitrate &&
          s.customBitrateEnabled == (target.customBps != null)) {
        return;
      }
      final rc = sendSessionQualityRequest(remoteId: s.remoteId, qualityPreset: target.preset,
          targetFps: target.fps, bitrateCapBps: target.bitrate);
      if (rc != 0) {
        emitToast('无法应用线路画质', isError: true);
      } else if (target.customBps != null) {
        _sendBitrate(s, target);
      }
    }
  }

  void _restoreRouteHdr(RemoteSessionState session, (String, int?, String) binding, String key) {
    if (_appliedHdrRoute == binding || !session.isConnected) return;
    if (state.mobileViewer) {
      if (session.media.hdrUnavailable == null) return;
    } else if (session.media.binding == null || !session.supportsVideoSettings) {
      return;
    }
    final profile = _initialQuality;
    if (profile == null) return;
    final target = _routes.quality(key, binding.$3, profile);
    final desired = target.hdr;
    final color = target.trueColor;
    if (!state.mobileViewer && color != null && desired != true &&
        color != session.media.trueColorRequested && !session.relayQualityThrottled &&
        (color ? session.media.canSelectTrueColor : session.media.canSelectStandardColor) &&
        !_routeColorAttempts.contains((key, binding.$3, color))) {
      _appliedHdrRoute = binding;
      scheduleMicrotask(() {
        if (!mounted || _appliedRoute != binding || _appliedHdrRoute != binding ||
            _profileKey != key || _routes.quality(key, binding.$3, profile).trueColor != color) {
          return;
        }
        final current = state.activeSession;
        if (current == null || !current.isConnected || current.remoteId != binding.$1 ||
            current.media.binding != binding.$2 || current.relayQualityThrottled ||
            current.media.trueColorRequested == color ||
            !(color ? current.media.canSelectTrueColor : current.media.canSelectStandardColor) ||
            !_routeColorAttempts.add((key, binding.$3, color))) {
          return;
        }
        _reconnectSessionMedia(current, {'op': 'set_true_color', 'enabled': color});
      });
      return;
    }
    if (desired == true && !state.mobileViewer && session.media.trueColorUnavailable != null) return;
    _appliedHdrRoute = binding;
    if (desired == null || desired == session.media.hdrRequested ||
        (desired && state.mobileViewer && session.media.hdrUnavailable != '')) {
      return;
    }
    // Never retry a rejected display automatically on every snapshot.
    scheduleMicrotask(() {
      if (!mounted || binding != _appliedRoute || binding != _appliedHdrRoute) return;
      final current = state.activeSession;
      if (current == null || !current.isConnected || current.remoteId != binding.$1 ||
          current.media.binding != binding.$2 || current.media.hdrRequested == desired ||
          _profileKey != key || _routes.quality(key, binding.$3, profile).hdr != desired) {
        return;
      }
      _requestHdr(current, desired);
    });
  }

  void _rememberQuality(RouteQuality value) {
    final key = _profileKey;
    final route = _appliedRoute?.$3;
    if (key == null || route == null) return;
    final old = _routes.quality(key, route, value);
    _routes.save(key, route, RouteQuality(value.preset, value.fps,
        size: value.size, customBps: value.customBps, hdr: value.hdr ?? old.hdr,
        trueColor: value.trueColor ?? old.trueColor));
    _saveLocalUiPrefs();
  }

  int _qualitySequence = 0;
  Future<void> _applyMobileQuality(RemoteSessionState s, RouteQuality target, {required bool remember}) async {
    final attempt = _mobileAttempt;
    if (attempt == null || !s.isConnected) return;
    final sequence = ++_qualitySequence;
    final binding = _appliedRoute;
    final maxBps = s.maxCustomBitrateMbps * 1000000;
    final cap = maxBps > 0 ? target.customBps?.clamp(1000000, maxBps) : null;
    final high = s.supportsHighFps || s.maxFps > 60;
    final size = s.supportsResolutionCap && cap != null ? target.size : nativeVideoSize;
    // A legacy host accepts fixed tiers only. Preserve the desired value
    // in the saved profile, but show the rate actually requested this time.
    final requestedFps = high && s.supportsResolutionCap ? target.fps :
        routeFrameRates.where((v) => v <= (high ? s.maxFps : 60)).reduce(
            (a, b) => (target.fps - a).abs() < (target.fps - b).abs() ? a : b);
    final ok = await _runMobileCommand(attempt, 'quality', {
      'preset': target.preset, 'fps': requestedFps,
      if (maxBps > 0) 'bitrate': cap ?? 0,
      if (s.supportsResolutionCap) ...{'width': size.$1, 'height': size.$2},
    });
    if (!mounted || attempt != _mobileAttempt || sequence != _qualitySequence || binding != _appliedRoute) return;
    if (!ok) {
      emitToast('无法应用此会话设置', isError: true);
      return;
    }
    if (remember) _rememberQuality(target);
    _updateSessionOverride(s.remoteId, (cur) => cur.copyWith(
        qualityPreset: target.preset, targetFps: requestedFps,
        bitrateCapBps: cap ?? presetBitrates[target.preset],
        customWidth: size.$1, customHeight: size.$2,
        customBitrateEnabled: cap != null,
        customBitrateMbps: cap == null ? null : cap ~/ 1000000));
  }

  bool updateDevicePreferences({
    required DeviceEntry device,
    required String connectionMode,
    String lanAddress = '',
    int lanPort = 52888,
    int? qualityPreset,
    int? targetFps,
  }) {
    if (state.mobileViewer) {
      _routes.setConnection(_routeKey(device.id),
          (mode: connectionMode, address: lanAddress.trim(), port: lanPort));
      _persistRoutePreferences();
      emitToast('设备偏好设置已保存');
      return true;
    }
    final ffi = _ffi;
    if (ffi == null) return false;
    final rc = ffi.updateSettingsJson(
      jsonEncode({
        'device_preferences': {
          'device_id': device.id,
          'lan': device.lan,
          'lan_device_id': device.lanDeviceId,
          'connection_mode': connectionMode,
          'lan_address': lanAddress.trim(),
          'lan_port': lanPort,
          if (qualityPreset != null) 'quality_preset': qualityPreset,
          if (targetFps != null) 'target_fps': targetFps,
        },
      }),
    );
    if (rc == 0) {
      _pullSnapshot(force: true);
      emitToast('设备偏好设置已保存');
      return true;
    }
    emitToast('保存设备偏好设置失败', isError: true);
    return false;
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

  Future<void> setAllowMultiControl(bool enabled) async {
    final account = state.snapshot.account;
    final previous = account.controlPolicy;
    if (_savingControlPolicy || !account.signedIn || previous == null ||
        account.busy || state.appLocked || enabled == previous.allowMultiControl) {
      return;
    }
    final change = AccountControlPolicy(allowMultiControl: enabled, revision: previous.revision);
    final mobile = state.mobileViewer;
    _savingControlPolicy = true;
    try {
      if (mobile) {
        await _saveMobileControlPolicy(change);
      } else {
        final rc = sendControlPolicyRequest(change);
        _pullSnapshot(force: true);
        if (rc != 0) {
          emitToast('设置已变更，请同步后重试', isError: true);
          return;
        }
      }
      if (!mounted || mobile) return;
      // Device settings are synchronous, account settings require a server
      // acknowledgement. Never show success for an enqueued write.
      for (var i = 0; i < 200 && mounted; ++i) {
        final now = state.snapshot.account;
        if (!now.signedIn || now.username != account.username ||
            now.serverHost != account.serverHost || now.serverPort != account.serverPort) {
          return;
        }
        final saved = now.controlPolicy;
        if (saved != null && saved.revision > previous.revision && saved.allowMultiControl == enabled) {
          emitToast('已同步到本账号的所有设备');
          return;
        }
        if (now.errorCode.isNotEmpty && !now.busy) break;
        await Future<void>.delayed(const Duration(milliseconds: 100));
      }
      if (mounted) emitToast('多控设置未能同步，请检查账号和网络后重试', isError: true);
    } finally {
      _savingControlPolicy = false;
      if (_policyRefreshPending && mounted) {
        _policyRefreshPending = false;
        unawaited(_mobileAccountSync(silent: true));
      }
    }
  }

  @protected
  int? sendControlPolicyRequest(AccountControlPolicy policy) => _ffi?.updateSettingsJson(
    jsonEncode({'control_policy': policy.toJson()}),
  );

  Future<void> _saveMobileControlPolicy(AccountControlPolicy change) async {
    var current = _mobileAccountSession;
    if (current == null) return;
    final gen = ++_mobileAccountGeneration;
    _mobileAccountState = const AccountState(busy: true);
    _publishMobileLocal();
    Future<MobileAccountResult<AccountControlPolicy>> save(MobileAccountSession session) =>
        MobileAccountClient.setControlPolicy(
          session: session, change: change, trustedPem: _mobileTrustedCertPem,
          trustedFingerprint: _mobileTrustedCertFingerprint,
        );
    var result = await save(current);
    if (!mounted || gen != _mobileAccountGeneration) return;
    if (!result.ok && const {'http_401', 'unauthorized', 'invalid_token'}.contains(result.errorCode) &&
        current.refreshToken.isNotEmpty) {
      final refreshed = await MobileAccountClient.refreshSession(
        session: current, trustedPem: _mobileTrustedCertPem,
        trustedFingerprint: _mobileTrustedCertFingerprint,
      );
      if (!mounted || gen != _mobileAccountGeneration) return;
      if (refreshed.ok && refreshed.data != null) {
        current = refreshed.data!;
        _mobileAccountSession = current;
        unawaited(FarlinkNativeBridge.saveMobileAccountSession(current.toJsonString()));
        result = await save(current);
        if (!mounted || gen != _mobileAccountGeneration) return;
      }
    }
    _mobileAccountState = const AccountState();
    if (result.ok && result.data != null) {
      final updated = current.copyWith(controlPolicy: result.data);
      _mobileAccountSession = updated;
      unawaited(FarlinkNativeBridge.saveMobileAccountSession(updated.toJsonString()));
      emitToast('已同步到本账号的所有设备');
    } else {
      _policyRefreshPending = true;
      emitToast('多控设置未能同步，请刷新后重试', isError: true);
    }
    _publishMobileLocal();
  }

  bool setAllowSameAccountControl(bool enabled) {
    if (state.configuredSameAccountControl == null) return false;
    _pullSnapshot(force: true);
    final current = state.configuredSameAccountControl;
    if (current == null) return false;
    if (current == enabled) return true;
    final rc = sendSameAccountControlRequest(enabled);
    _pullSnapshot(force: true);
    if (rc != 0 || state.configuredSameAccountControl != enabled) {
      emitToast('未能确认同账号控制设置，请检查本机设置', isError: true);
      return false;
    }
    emitToast('已保存同账号控制设置');
    return true;
  }

  @protected
  int? sendSameAccountControlRequest(bool enabled) => _ffi?.updateSettingsJson(
    jsonEncode({'allow_same_account_control': enabled}),
  );

  bool setHostFileTransferAllowed(bool allowed) {
    if (state.configuredHostFileTransfer == null) return false;
    _pullSnapshot(force: true);
    final current = state.configuredHostFileTransfer;
    if (current == null) return false;
    if (current == allowed) return true;
    final rc = sendHostFileTransferRequest(allowed);
    _pullSnapshot(force: true);
    if (rc != 0 || state.configuredHostFileTransfer != allowed) {
      emitToast('本机未确认文件互传设置已生效', isError: true);
      return false;
    }
    emitToast('已保存文件互传设置');
    return true;
  }

  @protected
  int? sendHostFileTransferRequest(bool allowed) => _ffi?.updateSettingsJson(
    jsonEncode({'host_file_transfer_allowed': allowed}),
  );

  bool unmuteVirtualCableInput() {
    final local = state.snapshot.local;
    if (state.appLocked || local.platform != 'windows' || local.microphonePlaybackAllowed != true ||
        local.microphoneCableWarning != 'host_cable_input_muted') {
      return false;
    }
    final result = sendLocalPreference({'unmute_cable_input': true});
    _pullSnapshot(force: true);
    final ok = result == 0 && state.snapshot.local.microphoneCableWarning == null;
    emitToast(ok ? '已解除 CABLE Input 静音，请在主控端重新打开麦克风' : '请检查 Windows 的 CABLE Input 音量', isError: !ok);
    return ok;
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
    if (state.mobileViewer) {
      if (_mobileSaveRemotePreviews == enabled) return true;
      unawaited(_setMobileSaveRemotePreviews(enabled));
      return true;
    }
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

  Future<bool> _setMobileSaveRemotePreviews(bool enabled) async {
    final ok = await FarlinkNativeBridge.setMobileSaveRemotePreviews(enabled);
    if (!mounted) return false;
    if (!ok) {
      emitToast('无法保存预览图设置', isError: true);
      return false;
    }
    _mobileSaveRemotePreviews = enabled;
    if (!enabled) {
      _mobileDevices = [
        for (final d in _mobileDevices)
          DeviceEntry(
            id: d.id,
            displayName: d.displayName,
            hostName: d.hostName,
            lan: d.lan,
            endpoint: d.endpoint,
            lanAddress: d.lanAddress,
            lanPort: d.lanPort,
            lanDeviceId: d.lanDeviceId,
            online: d.online,
            presenceKnown: d.presenceKnown,
            connected: d.connected,
            platform: d.platform,
            wakeMac: d.wakeMac,
            hasSavedPassword: d.hasSavedPassword,
            autoPaired: d.autoPaired,
            thumbnailPath: '',
            fromAccount: d.fromAccount,
          ),
      ];
    }
    _publishMobileLocal();
    emitToast('已保存预览图设置');
    return true;
  }

  bool setRemotePreviewSource(String source) {
    if (source != 'wallpaper' && source != 'screenshot') return false;
    if (state.configuredRemotePreviewSource == null) return false;
    if (state.mobileViewer) {
      if (_mobileRemotePreviewSource == source) return true;
      unawaited(_setMobileRemotePreviewSource(source));
      return true;
    }
    _pullSnapshot(force: true);
    final saved = state.configuredRemotePreviewSource;
    if (saved == null) return false;
    if (saved == source) return true;

    final rc = sendRemotePreviewSourceRequest(source);
    if (rc != 0) {
      emitToast('无法保存预览图来源设置', isError: true);
      return false;
    }
    _pullSnapshot(force: true);
    if (state.configuredRemotePreviewSource != source) {
      emitToast('桌面核心未确认保存预览图来源', isError: true);
      return false;
    }
    emitToast(source == 'wallpaper' ? '预览图已设为远端桌面壁纸' : '预览图已设为实时画面截图');
    return true;
  }

  Future<bool> _setMobileRemotePreviewSource(String source) async {
    final ok = await FarlinkNativeBridge.setMobileRemotePreviewSource(source);
    if (!mounted) return false;
    if (!ok) {
      emitToast('无法保存预览图来源设置', isError: true);
      return false;
    }
    _mobileRemotePreviewSource = source;
    _publishMobileLocal();
    emitToast(source == 'wallpaper' ? '预览图已设为远端桌面壁纸' : '预览图已设为实时画面截图');
    return true;
  }

  @protected
  int? sendSaveRemotePreviewsRequest(bool enabled) => _ffi?.updateSettingsJson(
    jsonEncode({'save_remote_previews': enabled}),
  );

  @protected
  int? sendRemotePreviewSourceRequest(String source) =>
      _ffi?.updateSettingsJson(
        jsonEncode({'remote_preview_source': source}),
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
    if (host != _mobileHost || port != _mobilePort) {
      _mobileTrustedCertFingerprint = '';
      _mobileTrustedCertPem = '';
      _mobileAccountGeneration++;
      _mobileAccountSession = null;
      _mobileAccountState = const AccountState();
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

  bool setForegroundShortcuts(
    ForegroundShortcuts shortcuts, {
    required ForegroundShortcuts expected,
  }) {
    _pullSnapshot(force: true);
    final current = state.snapshot.local.foregroundShortcuts;
    if (current == null || current != expected) return false;
    if (current == shortcuts) return true;
    final result = _ffi?.updateSettingsJson(jsonEncode({
      'foreground_shortcuts': shortcuts.toJson(),
    }));
    _pullSnapshot(force: true);
    return result == 0 && state.snapshot.local.foregroundShortcuts == shortcuts;
  }

  void setCtrlCommandSwap(String remoteId, bool enabled) {
    final session = state._activeInputSession;
    if (session == null || session.remoteId != remoteId || !session.isConnected ||
        session.watchOnly || session.viewOnlyLocked || session.ctrlCommandSwap == null) {
      return;
    }
    final result = _ffi?.updateSettingsJson(jsonEncode({
      'ctrl_command_swap': {'remote_id': remoteId, 'enabled': enabled},
    }));
    _pullSnapshot(force: true);
    if (result != 0 || state._activeInputSession?.remoteId != remoteId ||
        state._activeInputSession?.ctrlCommandSwap != enabled) {
      emitToast('无法确认 Ctrl / Command 互换设置已保存', isError: true);
    }
  }

  // --- Session Control Center operations ---

  void setSessionQuality({
    int? qualityPreset,
    int? targetFps,
    int? bitrateCapBps,
    bool? customBitrate,
  }) {
    final s = state.activeSession;
    if (s == null) return;
    final index = qualityPreset ?? s.qualityPreset;
    if (index < 0 || index >= presetBitrates.length ||
        (targetFps != null && (targetFps < 15 || targetFps > 240))) {
      return;
    }
    final useCustom = customBitrate ?? (qualityPreset == null && s.customBitrateEnabled);
    final profile = RouteQuality(index, targetFps ?? s.targetFps,
        size: useCustom ? (s.customWidth, s.customHeight) : nativeVideoSize,
        customBps: useCustom ? bitrateCapBps ?? s.bitrateCapBps : null);
    if (state.mobileViewer) {
      unawaited(_applyMobileQuality(s, profile, remember: true));
      return;
    }
    final changePreset = qualityPreset != null || customBitrate == false;
    final rc = sendSessionQualityRequest(
      remoteId: s.remoteId,
      qualityPreset: changePreset ? index : -1,
      targetFps: targetFps ?? -1,
      bitrateCapBps: changePreset ? profile.bitrate : bitrateCapBps ?? -1,
    );
    if (rc != 0) {
      emitToast('无法应用画质设置', isError: true);
      return;
    }
    _rememberQuality(profile);
    _updateSessionOverride(s.remoteId, (cur) => cur.copyWith(
        qualityPreset: profile.preset, targetFps: profile.fps,
        customWidth: profile.size.$1, customHeight: profile.size.$2,
        bitrateCapBps: profile.bitrate, customBitrateEnabled: useCustom,
        customBitrateMbps: useCustom ? profile.bitrate ~/ 1000000 : cur.customBitrateMbps));
    if (_ffi != null) _pullSnapshot(force: true);
  }

  @protected
  int? sendSessionQualityRequest({
    required String remoteId,
    required int qualityPreset,
    required int targetFps,
    required int bitrateCapBps,
  }) => _ffi?.sessionSetQuality(
    remoteId: remoteId,
    qualityPreset: qualityPreset,
    targetFps: targetFps,
    bitrateCapBps: bitrateCapBps,
    trueColor: -1,
  );

  bool setBitrateTiers(List<BitrateTier> tiers) => _savePreference(
      'bitrate_tiers', tiers, (p) => p.bitrateTiers,
      wire: tiers.map((tier) => tier.toJson()).toList(), matches: listEquals);

  void setSessionBitrate(int mbps, {bool custom = false}) {
    final session = state.activeSession;
    if (session == null) return;
    if (!custom || mbps <= 0) {
      setSessionQuality(qualityPreset: session.qualityPreset, customBitrate: false);
      return;
    }
    _sendBitrate(session, RouteQuality(session.qualityPreset, session.targetFps,
        customBps: mbps * 1000000, size: (session.customWidth, session.customHeight)),
        remember: true);
  }

  void setSessionResolution(VideoSize size, {int? mbps}) {
    final session = state.activeSession;
    if (session == null || !session.supportsResolutionCap || !validVideoSize(size)) return;
    final cap = mbps ?? (session.customBitrateEnabled ? session.bitrateCapBps ~/ 1000000
        : session.customBitrateMbps);
    _sendBitrate(session, RouteQuality(session.qualityPreset, session.targetFps,
        customBps: cap.clamp(1, 500) * 1000000, size: size), remember: true);
  }

  void _sendBitrate(RemoteSessionState session, RouteQuality profile, {bool remember = false}) {
    if (state.mobileViewer) {
      unawaited(_applyMobileQuality(session, profile, remember: remember));
      return;
    }
    final result = sendSessionMediaRequest(session.remoteId, {
      'op': 'set_bitrate', 'bps': profile.bitrate, 'custom': true,
      if (session.supportsResolutionCap) ...{
        'width': profile.size.$1, 'height': profile.size.$2, 'media_binding': session.media.binding,
      },
    });
    if (result?['ok'] != true) {
      emitToast('无法应用此会话的码率或分辨率上限', isError: true);
      return;
    }
    if (remember) {
      _rememberQuality(profile);
      _updateSessionOverride(session.remoteId, (cur) => cur.copyWith(
          customBitrateEnabled: true, customBitrateMbps: profile.bitrate ~/ 1000000,
          bitrateCapBps: profile.bitrate, customWidth: profile.size.$1, customHeight: profile.size.$2));
      if (_ffi != null) _pullSnapshot(force: true);
    }
  }

  void selectMobileSessionDisplay(int index) {
    final s = state.activeSession;
    if (!state.mobileViewer || s == null || !s.isConnected ||
        s.watchOnly || s.viewOnlyLocked || index < 0 || index >= s.displayCount) {
      return;
    }
    unawaited(_mobileSetting(s, 'display', {'index': index},
        (cur) => cur.copyWith(selectedDisplay: index)));
  }

  void selectSessionDisplay(RemoteSessionState expected,
      SessionDisplaySource target, SessionDisplayTool tool) {
    final key = target.key;
    if (key == null) return;
    _sendSessionDisplayAction(expected, tool, 'select_display_source',
        expected.displays.target(target, key));
  }

  void changeSessionVirtualDisplay(
    RemoteSessionState expected,
    SessionDisplayTool tool, {
    required bool create,
    String? displayKey,
    SessionVirtualMode? mode,
  }) {
    bool allowed(RemoteSessionState viewer, SessionVirtualMode requested) {
      if (viewer.displays.virtualModes.contains(requested)) return true;
      if (!state.mobileViewer) return false;
      final view = WidgetsBinding.instance.platformDispatcher.implicitView;
      if (view == null) return false;
      final size = DisplayPanel.of(view).size;
      return requested == viewer.displays.panelMode(
          size.width, size.height, viewer.targetFps, viewer.platform);
    }
    if (mode != null && (!create || !allowed(expected, mode))) {
      emitToast(sessionDisplayActionError('virtual_unavailable'), isError: true);
      return;
    }
    if (state.mobileViewer) {
      final s = state.activeSession;
      if (s == null || s.remoteId != expected.remoteId || !s.isConnected ||
          s.watchOnly || s.viewOnlyLocked || s.displays.virtualPending ||
          (create && !s.displays.canCreateMoreVirtual) ||
          (mode != null && !allowed(s, mode))) {
        emitToast(sessionDisplayActionError('session_not_allowed'), isError: true);
        return;
      }
      final key = displayKey ?? s.displays.ownedVirtualKey;
      unawaited(
        _mobileSetting(
          s,
          'virtualDisplay',
          {
            'create': create,
            if (mode != null) 'mode': mode.values,
            if (!create && key != null && key.isNotEmpty) 'display_key': key,
          },
          // Native publishes pending and completion in order. A delayed
          // method result must not overwrite an already acknowledged screen.
          (cur) => cur,
        ),
      );
      return;
    }
    final key = displayKey ?? expected.displays.ownedVirtualKey;
    _sendSessionDisplayAction(expected, tool,
        create ? 'create_virtual_display' : 'release_virtual_display', {
      'display_binding': expected.displays.binding,
      if (mode != null) 'mode': mode.values,
      if (!create && key != null && key.isNotEmpty) 'display_key': key,
    });
  }


  void setSuperScreen({
    required bool enabled,
    int width = 0,
    int height = 0,
    int fps = 0,
  }) {
    final s = state.activeSession;
    if (s == null || !s.isConnected || s.watchOnly || s.viewOnlyLocked) {
      emitToast(sessionSuperScreenError('session_not_allowed'), isError: true);
      return;
    }
    final reqW = enabled && width > 0 ? width : 0;
    final reqH = enabled && height > 0 ? height : 0;
    final reqFps = enabled ? (fps > 0 ? fps : (s.targetFps > 0 ? s.targetFps : 60)) : 0;
    if (state.mobileViewer) {
      unawaited(
        _mobileSetting(
          s,
          'superScreen',
          {'enabled': enabled, 'width': reqW, 'height': reqH, 'fps': reqFps},
          (cur) => cur.copyWith(
            superScreen: cur.superScreen.copyWith(pending: true, error: ''),
          ),
        ),
      );
      return;
    }
    final rc = _ffi?.sessionSetSuperScreen(
      s.remoteId,
      enabled: enabled,
      width: reqW,
      height: reqH,
      fps: reqFps,
    );
    _pullSnapshot(force: true);
    if (rc != 0) {
      emitToast(sessionSuperScreenError('super_screen_unsupported'), isError: true);
      return;
    }
    emitToast(
      enabled
          ? '正在启用超级屏（$reqW × $reqH @ ${reqFps}Hz）…'
          : '正在关闭超级屏并恢复物理显示器…',
    );
  }

  void _sendSessionDisplayAction(RemoteSessionState expected,
      SessionDisplayTool tool, String op, Map<String, dynamic> fields) {
    final current = state.activeSession;
    if (state.mobileViewer || !state.snapshot.coreLoaded || current == null ||
        !current.isConnected || current.watchOnly || current.viewOnlyLocked ||
        current.remoteId != expected.remoteId || !expected.displays.available ||
        current.displays.binding != expected.displays.binding ||
        current.displays.revision != expected.displays.revision) {
      emitToast(sessionDisplayActionError('display_replaced'), isError: true);
      return;
    }
    final response = tool(expected.remoteId, {'op': op, ...fields});
    if (_ffi != null) _pullSnapshot(force: true);
    if (response?['ok'] != true) {
      emitToast(sessionDisplayActionError(response?['error']), isError: true);
    }
  }

  void setWatchOnly(bool watchOnly) {
    final s = state.activeSession;
    if (s == null || s.viewOnlyLocked) return;
    if (watchOnly) {
      suspendSessionMicrophone();
      releaseSessionInput();
    }
    if (state.mobileViewer) {
      unawaited(
        _mobileSetting(s, 'watchOnly', {
          'enabled': watchOnly,
        }, (cur) => cur.copyWith(watchOnly: watchOnly)),
      );
      return;
    }
    final result = _ffi?.sessionSetWatchOnly(s.remoteId, watchOnly);
    _pullSnapshot(force: true);
    if (result != 0 || state._activeInputSession?.watchOnly != watchOnly) {
      emitToast('无法切换观看模式', isError: true);
      return;
    }
    emitToast(
      watchOnly ? '已切换至观看模式' : '已返回操作模式',
      symbol: watchOnly ? ToastSymbol.watch : ToastSymbol.control,
    );
  }

  void setCursorMode(int mode) {
    final s = state.activeSession;
    if (s == null) return;
    _ffi?.sessionSetCursorMode(s.remoteId, mode);
    _updateSessionOverride(s.remoteId, (cur) => cur.copyWith(cursorMode: mode));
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

  bool _isSameMediaSession(String remoteId, int? binding) {
    final current = state._activeInputSession;
    return !state.mobileViewer && state.snapshot.coreLoaded && binding != null &&
        current?.isConnected == true && current?.remoteId == remoteId &&
        current?.media.binding == binding;
  }

  Future<void> toggleSessionMicrophone(String remoteId, int? binding) async {
    if (!_isSameMediaSession(remoteId, binding)) return;
    final media = state._activeInputSession!.media;
    if (media.microphoneRequested) {
      suspendSessionMicrophone();
      _pullSnapshot(force: true);
      return;
    }
    if (!media.canToggleMicrophone) return;
    final intent = ++_microphoneIntent;
    final allowed = await requestSessionMicrophonePermission();
    if (!mounted || intent != _microphoneIntent ||
        !_isSameMediaSession(remoteId, binding)) {
      return;
    }
    if (!allowed) {
      emitToast(sessionMediaReason('microphone_permission'), isError: true);
      return;
    }
    final response = sendSessionMediaRequest(remoteId, {
      'op': 'set_microphone', 'media_binding': binding, 'enabled': true,
    });
    // Input is 10 ms PCM. Do not bundle six frames behind a snapshot or
    // increase the polling frequency of unrelated core operations.
    if (response?['ok'] == true && _ffi != null) {
      _microphoneTimer?.cancel();
      _microphoneTimer = Timer.periodic(const Duration(milliseconds: 10), (timer) {
        if (_ffi?.pumpMicrophone() != true) timer.cancel();
      });
    }
    _pullSnapshot(force: true);
    if (response?['ok'] != true) {
      emitToast(sessionMediaReason(response?['error']), isError: true);
    }
  }

  @protected
  Future<bool> requestSessionMicrophonePermission() async {
    try {
      return await FarlinkNativeBridge.requestMicrophonePermission();
    } on Exception {
      return false;
    }
  }

  void suspendSessionMicrophone() {
    ++_microphoneIntent;
    final session = state._activeInputSession;
    if (session == null || !session.media.microphoneRequested) return;
    sendSessionMediaRequest(session.remoteId, {
      'op': 'set_microphone', 'media_binding': session.media.binding, 'enabled': false,
    });
    // The regular snapshot pull reflects teardown; this also runs during disposal.
  }

  void setSessionTrueColor(RemoteSessionState expected, bool enabled) {
    _reconnectSessionMedia(
      expected,
      {'op': 'set_true_color', 'enabled': enabled},
      onAccepted: () {
        final route = _appliedRoute;
        final key = _profileKey;
        if (key == null || route == null || route.$1 != expected.remoteId ||
            route.$2 != expected.media.binding) {
          return;
        }
        // Don't make a color-only choice override future bitrate/FPS defaults.
        final quality = _routes.savedQuality(key, route.$3);
        _appliedHdrRoute = route;
        if (quality != null) {
          _rememberQuality(quality.withColor(enabled));
        } else {
          _routes.setColor(key, route.$3, enabled);
          _saveLocalUiPrefs();
        }
      },
    );
  }

  void _rememberHdr(RemoteSessionState session, bool enabled) {
    final route = _appliedRoute;
    final key = _profileKey;
    if (key == null || route == null || route.$1 != session.remoteId || route.$2 != session.media.binding) return;
    _appliedHdrRoute = route;
    final quality = _routes.quality(key, route.$3, _initialQuality!);
    _rememberQuality(quality.withHdr(enabled));
  }

  void setSessionHdr(RemoteSessionState expected, bool enabled) {
    _rememberHdr(expected, enabled);
    _requestHdr(expected, enabled);
  }

  void _requestHdr(RemoteSessionState expected, bool enabled) {
    if (_mobilePlatform == 'android') {
      if (expected.remoteId != state.activeSessionId) return;
      unawaited(_mobileSetting(expected, 'hdr', {'enabled': enabled}, (s) => s));
      return;
    }
    _reconnectSessionMedia(expected, {'op': 'set_hdr', 'enabled': enabled});
  }

  void reportHdrOutput(String id, int binding, bool presented) {
    if (!_isSameMediaSession(id, binding) || state.activeSession?.media.hdrRequested != true) return;
    sendSessionMediaRequest(id, {
      'op': 'hdr_output', 'media_binding': binding, 'presented': presented,
    });
    _pullSnapshot(force: true);
  }

  void useSessionTurnOnce(RemoteSessionState expected, String transport) {
    _reconnectSessionMedia(expected, {'op': 'turn_once', 'transport': transport});
  }

  void _reconnectSessionMedia(
    RemoteSessionState expected,
    Map<String, dynamic> request, {
    VoidCallback? onAccepted,
  }) {
    final remoteId = expected.remoteId;
    final binding = expected.media.binding;
    if (!_isSameMediaSession(remoteId, binding)) {
      emitToast(sessionMediaReason('session_replaced'), isError: true);
      return;
    }
    releaseSessionInput();
    final response = sendSessionMediaRequest(remoteId, {...request, 'media_binding': binding});
    if (response?['ok'] != true) {
      _pullSnapshot(force: true);
      emitToast(sessionMediaReason(response?['error']), isError: true);
      return;
    }
    onAccepted?.call();
    if (response?['reconnecting'] == true) ++_microphoneIntent;
    final nextId = response?['remote_id'];
    final ffi = _ffi;
    if (ffi != null && nextId is String && nextId.isNotEmpty && nextId != remoteId) {
      unawaited(_activateSession(
        ffi, nextId, displayName: expected.displayName, watchOnly: expected.watchOnly,
        viewOnlyLocked: expected.viewOnlyLocked, disconnectPrevious: false,
      ).whenComplete(() => FarlinkNativeBridge.unregisterVideoTexture(remoteId)));
      return;
    }
    _pullSnapshot(force: true);
  }

  @protected
  Map<String, dynamic>? sendSessionMediaRequest(String remoteId, Map<String, dynamic> request) =>
      _ffi?.sessionTool(remoteId, request);

  void toggleStatsOverlay() {
    state = state.copyWith(showStatsOverlay: !state.showStatsOverlay);
  }

  void togglePersistStatsOverlay() {
    setPersistStatsOverlay(!state.persistStatsOverlay);
  }

  bool setPersistStatsOverlay(bool enabled) => _savePreference(
      'show_network_overlay', enabled, (p) => p.showNetworkOverlay);

  void setStatsOverlayOpacity(double opacity) {
    state = state.copyWith(statsOverlayOpacity: opacity.clamp(0.4, 1.0));
  }

  void setStatsOverlayHorizontal(bool horizontal) {
    state = state.copyWith(statsOverlayHorizontal: horizontal);
  }

  Future<void> setFullscreen(bool enabled) async {
    state = state.copyWith(fullscreen: enabled);
    if ((Platform.isMacOS || Platform.isWindows || Platform.isLinux) &&
        state.sessionViewId != null) {
      await FarlinkNativeBridge.setSessionFullscreen(enabled);
    } else if (Platform.isMacOS) {
      await FarlinkNativeBridge.setMainFullscreen(enabled);
    } else if (Platform.isWindows || Platform.isLinux) {
      try {
        await windowManager.setFullScreen(enabled);
      } catch (_) {}
    }
  }

  Future<void> setSmallWindowMode(bool enabled) async {
    state = state.copyWith(smallWindowMode: enabled);
    if (Platform.isMacOS ||
        ((Platform.isWindows || Platform.isLinux) && state.sessionViewId != null)) {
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
      if (Platform.isMacOS ||
          ((Platform.isWindows || Platform.isLinux) && state.sessionViewId != null)) {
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

  void sendRelativeMouse({required double dx, required double dy}) {
    final s = state._activeInputSession;
    if (s == null || !s.isConnected || s.watchOnly || s.viewOnlyLocked) return;
    if (state.mobileViewer) return;
    if (dx == 0 && dy == 0) return;
    _ffi?.sendRelativeMouse(remoteId: s.remoteId, dx: dx, dy: dy);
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
    final held = _buttonTarget;
    if (held != null && (held.id != s.remoteId || held.binding != s.media.binding)) {
      releaseSessionInput();
    }
    if (isRemoteButtonDown(actionFlag)) {
      if (!_pressedButtons.add(actionFlag)) return;
      _buttonTarget ??= (id: s.remoteId, binding: s.media.binding);
    } else if (isRemoteButtonDown(actionFlag - 1)) {
      if (!_pressedButtons.remove(actionFlag - 1)) return;
      if (_pressedButtons.isEmpty) _buttonTarget = null;
    }
    _pointerX = normX;
    _pointerY = normY;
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
    sendDesktopMouse(
      remoteId: s.remoteId,
      actionFlag: actionFlag,
      normX: normX,
      normY: normY,
      dx: dx,
      dy: dy,
      wheelY: wheelY,
    );
  }

  @protected
  void sendDesktopMouse({
    required String remoteId,
    required int actionFlag,
    required double normX,
    required double normY,
    double dx = 0,
    double dy = 0,
    double wheelY = 0,
  }) => _ffi?.sendMouse(
    remoteId: remoteId,
    actionFlag: actionFlag,
    normX: normX,
    normY: normY,
    dx: dx,
    dy: dy,
    wheelY: wheelY,
  );

  void sendKey({required int keyCode, required bool isDown}) {
    final s = state._activeInputSession;
    if (s == null || !s.isConnected || s.watchOnly || s.viewOnlyLocked) return;
    if (_pressedKeyPeer != null && _pressedKeyPeer != s.remoteId) {
      if (!isDown) return;
      releaseSessionInput();
    }
    if (isDown ? !_pressedKeys.add(keyCode) : !_pressedKeys.remove(keyCode)) {
      return;
    }
    _pressedKeyPeer = _pressedKeys.isEmpty ? null : s.remoteId;
    if (_mobileAttempt case final attempt?) {
      unawaited(
        _runMobileCommand(attempt, 'key', {'code': keyCode, 'down': isDown}),
      );
    } else {
      sendDesktopKeyEdge(s.remoteId, keyCode, isDown);
    }
  }

  // A repeat belongs to the original down. Never recreate a released key
  // after blur, a local shortcut, a viewer switch or a reconnect.
  void repeatKey(int keyCode) {
    final s = state._activeInputSession;
    if (s == null || s.remoteId != _pressedKeyPeer || !_pressedKeys.contains(keyCode) ||
        !s.isConnected || s.watchOnly || s.viewOnlyLocked || state.mobileViewer) {
      return;
    }
    if (keyCode == 0x10 || keyCode == 0x11 || keyCode == 0x12 ||
        keyCode == 0x14 || keyCode == 0x5b || keyCode == 0x5c ||
        keyCode == 0x90 || keyCode == 0x91 || (keyCode >= 0xa0 && keyCode <= 0xa5)) {
      return;
    }
    sendDesktopKeyEdge(s.remoteId, keyCode, true);
  }

  @protected
  void sendDesktopKeyEdge(String remoteId, int keyCode, bool isDown) =>
      _ffi?.sendKey(remoteId: remoteId, keyCode: keyCode, isDown: isDown);

  /// Lets go of keys the user still holds, such as the modifiers of a chord
  /// that stays on this machine.
  void releaseHeldKeys(Set<int> keys) {
    final held = keys.where(_pressedKeys.contains).toList();
    if (held.isEmpty) return;
    final peer = _pressedKeyPeer;
    _pressedKeys.removeAll(held);
    if (_pressedKeys.isEmpty) _pressedKeyPeer = null;
    if (_mobileAttempt case final attempt?) {
      for (final key in held) {
        unawaited(_runMobileCommand(attempt, 'key', {'code': key, 'down': false}));
      }
    } else if (peer != null) {
      _releaseDesktopKeys(peer, held);
    }
  }

  // The user did not tap these keys. A Windows host would still open the Start
  // menu or the menu bar when Win or Alt go up alone, so an unassigned virtual
  // key goes down in between.
  void _releaseDesktopKeys(String peer, Iterable<int> keys) {
    const tapKeys = {0x12, 0xa4, 0xa5, 0x5b, 0x5c};
    const maskKey = 0xe8;
    if (keys.any(tapKeys.contains) &&
        state.snapshot.sessions.any(
          (s) => s.remoteId == peer && s.platform == 'windows',
        )) {
      sendDesktopKeyEdge(peer, maskKey, true);
      sendDesktopKeyEdge(peer, maskKey, false);
    }
    for (final key in keys) {
      sendDesktopKeyEdge(peer, key, false);
    }
  }

  bool setPointerCapture(RemoteSessionState session, bool captured) {
    final binding = session.media.binding;
    if (binding == null || !_isSameMediaSession(session.remoteId, binding)) return false;
    final reply = sendSessionMediaRequest(session.remoteId, {
      'op': 'pointer_capture',
      'media_binding': binding,
      'enabled': captured,
    });
    return reply?['ok'] == true;
  }

  void setSessionViewportFocused(String remoteId, bool focused) {
    _ffi?.sessionTool(remoteId, {'op': 'viewport_focus', 'enabled': focused});
  }

  void setIncomingClipboard(String remoteId, int ticket, bool enabled) {
    _setClipboardSharing(remoteId, {'op': 'incoming_clipboard', 'ticket': ticket, 'enabled': enabled});
  }

  void setSessionClipboard(String remoteId, bool enabled) {
    _setClipboardSharing(remoteId, {'op': 'share_clipboard', 'enabled': enabled});
  }

  void _setClipboardSharing(String remoteId, Map<String, dynamic> command) {
    final result = _ffi?.sessionTool(remoteId, command);
    if (result?['ok'] != true) emitToast('无法更改该连接的剪贴板共享', isError: true);
    _pullSnapshot(force: true);
  }

  void inviteWirelessDisplay(String deviceId) {
    final snapshot = state.snapshot;
    if (state.appLocked || !snapshot.account.signedIn ||
        !const {'macos', 'windows'}.contains(snapshot.local.platform)) {
      return;
    }
    final device = snapshot.account.devices.where((d) =>
        d.deviceId == deviceId && d.deviceId != snapshot.local.deviceId &&
        (d.platform == 'android' || d.platform == 'ios')).firstOrNull;
    if (device == null || device.displayInvitePending ||
        snapshot.incomingSessions.any((s) => s.displayDeviceId == deviceId)) {
      return;
    }
    final rc = _ffi?.updateSettingsJson(jsonEncode({'wireless_display': deviceId}));
    if (rc != 0) {
      emitToast(switch (rc) {
        -4 => '请开启远程协助和同账号控制，并确认移动设备已受信任',
        -5 => '请在系统设置中允许 Farlink 录制屏幕',
        -6 => '已达到本机的虚拟屏幕上限',
        -7 => '设备已连接或正在连接',
        -8 => '暂时无法创建副屏，请检查 Windows 虚拟显示驱动并退出隐私屏或超级屏',
        _ => '移动设备不可用，请检查信令连接并刷新列表',
      }, isError: true);
    }
    _pullSnapshot(force: true);
  }

  bool disconnectIncoming(String id, int ticket) {
    final rows = state.snapshot.incomingSessions;
    if (!rows.any((row) => row.remoteId == id && row.ticket == ticket && row.canDisconnect)) {
      emitToast('该连接已变更', isError: true);
      return false;
    }
    final result = _ffi?.sessionTool(id, {'op': 'disconnect_incoming', 'ticket': ticket});
    if (result?['ok'] != true) {
      emitToast(result?['error'] == 'session_replaced' ? '该连接已变更' : '无法断开连接', isError: true);
    }
    _pullSnapshot(force: true);
    return result?['ok'] == true;
  }

  /// The raw core row and the registered texture must both belong to the
  /// current window. UI preferences are never evidence of host permission.
  AgentTarget? agentTarget() {
    if (!mounted || state.mobileViewer || state.appLocked) return null;
    final session = state.activeKeyboardSession;
    final texture = state.activeTextureId;
    final binding = session?.media.binding;
    if (session == null || !session.isConnected || texture == null ||
        binding == null || session.width < 1 || session.height < 1 ||
        session.displays.busy || session.hostDisconnected) {
      return null;
    }
    final access = sendSessionMediaRequest(session.remoteId, {
      'op': 'check_agent_access',
      'media_binding': binding,
    });
    if (access?['ok'] != true) return null;
    final control = access?['control'] == true &&
        !session.watchOnly && !session.viewOnlyLocked;
    final alias = state.activeSession?.displayName ?? '';
    return (
      name: alias.trim().isEmpty ? session.remoteId : alias,
      binding: (
        remote: session.remoteId,
        texture: texture,
        media: binding,
        displayBinding: session.displays.binding,
        display: session.displays.received ?? session.selectedDisplay,
        displayKey: session.displays.active?.key,
      ),
      width: session.width,
      height: session.height,
      mouse: control && access?['mouse'] == true,
      keyboard: control && access?['keyboard'] == true,
    );
  }

  Map<String, dynamic>? agentWorkspaceCommand(
    AgentBinding binding,
    Map<String, dynamic> command,
  ) {
    if (!mounted || state.mobileViewer) return null;
    if (command['op'] != 'agent_discard') {
      if (state.appLocked ||
          !const {'agent_automation', 'agent_files', 'agent_result'}.contains(command['op'])) {
        return null;
      }
      final target = agentTarget();
      if (target == null || target.binding != binding || !target.keyboard) return null;
    }
    return sendSessionMediaRequest(binding.remote, {
      ...command,
      'media_binding': binding.media,
    });
  }

  Map<String, dynamic> agentSessionInfo() {
    final session = state.activeKeyboardSession;
    if (session == null) return {};
    final network = session.network;
    return {
      'platform': session.platform,
      'version': network.remoteVersion,
      'fps': session.fps,
      'receive_fps': network.receiveFps,
      'raster_fps': network.rasterFps,
      'rtt_ms': network.rttMs,
      'frame_latency_ms': network.frameLatencyMs,
      'bitrate_bps': network.videoBitrateBps,
      'codec': network.codecName,
      'encrypted': network.encrypted,
    };
  }

  bool sendAgentText(AgentBinding binding, String text) {
    final target = agentTarget();
    if (target == null || target.binding != binding || !target.keyboard) {
      return false;
    }
    return sendSessionMediaRequest(binding.remote, {
      'op': 'session_text',
      'media_binding': binding.media,
      'text': text,
    })?['ok'] == true;
  }

  bool commitAndroidText(String remote, int binding, int editor, String text) {
    if (!mounted || state.mobileViewer || state.appLocked || editor <= 0 ||
        text.isEmpty || utf8.encode(text).length > 4000) {
      return false;
    }
    final session = state.activeKeyboardSession;
    if (session == null || !session.isConnected || session.watchOnly ||
        session.viewOnlyLocked || session.hostDisconnected ||
        session.platform != 'android' || session.remoteId != remote ||
        session.media.binding != binding || session.androidEditor != editor) {
      return false;
    }
    return sendSessionMediaRequest(remote, {
      'op': 'session_text',
      'media_binding': binding,
      'editor': editor,
      'text': text,
    })?['ok'] == true;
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
    } else {
      if (_pressedKeyPeer case final peer?) {
        _releaseDesktopKeys(peer, _pressedKeys);
      }
      // Selection can already have changed when the old surface loses focus.
      // A replacement connection can even reuse the original remote ID.
      final target = _buttonTarget;
      if (target != null && state.snapshot.sessions.any(
          (s) => s.remoteId == target.id && s.media.binding == target.binding)) {
        for (final button in _pressedButtons) {
          sendDesktopMouse(
            remoteId: target.id,
            actionFlag: button + 1,
            normX: _pointerX,
            normY: _pointerY,
          );
        }
      }
    }
    _pressedKeys.clear();
    _pressedKeyPeer = null;
    _pressedButtons.clear();
    _buttonTarget = null;
  }

  bool _readingVideoStats = false;

  Future<void> refreshVideoPullStats() async {
    if (_readingVideoStats || !mounted) return;
    final texture = state.activeTextureId;
    final session = state.activeSession;
    if (texture == null || session == null || !session.isConnected) return;
    _readingVideoStats = true;
    try {
      final data = await FarlinkNativeBridge.videoPullStats(session.remoteId, texture);
      if (!mounted || state.activeTextureId != texture) return;
      final active = state.activeSession;
      if (active == null || !active.isConnected || active.remoteId != session.remoteId ||
          active.media.binding != session.media.binding) {
        return;
      }
      final VideoPullStats? stats = data == null ? null : (
        fps: data['fps'] as int,
        presentedFps: data['presentedFps'] as int?,
        skipped: data['skipped'] as int,
        waitMs: (data['waitMs'] as num?)?.toDouble(),
        maxGapMs: (data['maxGapMs'] as num?)?.toDouble(),
      );
      if (stats != state.videoPullStats) {
        state = state.copyWith(videoPullStats: stats, clearVideoPullStats: stats == null);
      }
    } finally {
      _readingVideoStats = false;
    }
  }

  String sessionNetworkSummary({
    double? avgRttMs,
    double? maxRttMs,
    String? durationText,
  }) {
    final s = state.activeSession;
    if (s == null) return '';
    final local = state.snapshot.local;
    final audioDataEncrypted = s.media.audioDataEncrypted;
    final channel = sessionRouteLabel(
      traversal: s.traversal, lan: s.lanAddress.isNotEmpty,
      encrypted: audioDataEncrypted ?? s.network.encrypted,
    );
    final format = s.width > 0 && s.height > 0 ? '${s.width}×${s.height}' : '未知';
    final frames = formatVideoRates(
      s.network.receiveFps, s.fps, state.videoPullStats?.fps ?? s.network.rasterFps, s.network.playoutWaitMs,
    );
    final rttNow = s.network.rttMs != null
        ? '${s.network.rttMs!.toStringAsFixed(0)} ms'
        : '未知';
    final rttAvg = avgRttMs != null ? '${avgRttMs.toStringAsFixed(0)} ms' : rttNow;
    final rttMax = maxRttMs != null ? '${maxRttMs.toStringAsFixed(0)} ms' : rttNow;
    final loss = s.network.videoLoss != null
        ? '${(s.network.videoLoss! * 100).toStringAsFixed(1)}%'
        : '0.0%';
    final bw = formatBitrateBps(s.network.videoBitrateBps, empty: '未知');
    final qualityLabel = s.customBitrateEnabled
        ? '自定义 (${(s.bitrateCapBps / 1000000).round()} Mbps)'
        : presetLabel(s.qualityPreset);
    final encMode = s.media.videoFormatLabel;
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
      '控制端版本: ${local.versionLabel} | 客户端版本: ${s.network.remoteVersion ?? '未知'}',
      '控制端IP: ${s.network.clientIp ?? (local.lanAddress.isNotEmpty ? local.lanAddress : '未知')} | 被控端IP: ${s.network.remoteIp ?? (s.lanAddress.isNotEmpty ? s.lanAddress : '未知')}',
      '实际路由: $channel | 加密: ${sessionEncryptionLabel(s.network.encrypted, audioDataEncrypted)} | 连接时间: ${durationText ?? '—'}',
      if (s.media.turnDetail case final turn?) '单次中转: $turn',
      '网络延时: 当前 $rttNow / 平均 $rttAvg / 最高 $rttMax | 帧延时: ${s.network.frameLatencyMs != null ? '${s.network.frameLatencyMs!.toStringAsFixed(1)} ms' : '未知'}',
      if (s.negotiatedFrameRateLabel case final rate?) '帧率协商: $rate',
      '帧率: $frames | 丢包率: $loss | 带宽占用: $bw',
      if (state.videoPullStats case final stats?) formatVideoPullStats(stats),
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
    // Keep live reports exclusively in the native snapshot.
    nextMap[remoteId] = state.mobileViewer
        ? updated
        : updated.copyWith(retirePrivacyReport: true, retireDisplays: true, retireMedia: true);
    state = state.copyWith(sessionOverrides: nextMap);
  }

  @override
  void dispose() {
    _coreRetryTimer?.cancel();
    mobileCursor.dispose();
    desktopWake.dispose();
    for (final timer in _controlExpiry.values) {
      timer.cancel();
    }
    _controlExpiry.clear();
    _clearDisplayStartup();
    _tickTimer?.cancel();
    _microphoneTimer?.cancel();
    final closingId = state.activeSessionId;
    if (closingId != null && state.sessionViewId != null) {
      unawaited(_saveCurrentSessionWindowFrame(closingId));
    }
    releaseSessionInput();
    if (_sessionHandlersRegistered) {
      FarlinkNativeBridge.setSessionWindowHandlers();
      if (state.sessionViewId != null) {
        unawaited(FarlinkNativeBridge.closeSessionWindow());
      }
    }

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

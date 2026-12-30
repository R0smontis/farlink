import 'dart:convert';

import 'app_access_lock.dart';
import 'foreground_shortcuts.dart';
import 'incoming_session.dart';
import 'host_update.dart';
import 'local_preferences.dart';
import 'session_displays.dart';
import 'session_media.dart';

enum CaptureSleepProtection {
  unsupported,
  notRequested,
  requestAccepted,
  requestUnconfirmed;

  static CaptureSleepProtection fromCore(Object? raw) => switch (raw) {
    'not_requested' => notRequested,
    'request_accepted' => requestAccepted,
    'request_unconfirmed' => requestUnconfirmed,
    _ => unsupported,
  };
}

class LocalDeviceState {
  const LocalDeviceState({
    this.deviceId = '',
    this.hostName = '',
    this.password = '',
    this.passwordChangePending = false,
    this.passwordChangeError = '',
    this.platform = 'unknown',
    this.version = '',
    this.signalConnected = false,
    this.signalStatus = 'closed',
    this.signalStatusText = '',
    this.signalTlsError = false,
    this.selfHosted = false,
    this.serverHost = '',
    this.serverPort = 0,
    this.serverCaCertPath = '',
    this.trustedServerCertFingerprint = '',
    this.trustedServerCertManaged = false,
    this.trustedDevicesOnly = false,
    this.allowSameAccountControl,
    this.sameAccountControlEffective,
    bool? allowRemoteAssist,
    this.confirmIncomingConnections,
    this.incomingConfirmationUi,
    bool? saveRemotePreviews,
    this.reportedRemotePreviewSource,
    this.privacyOnConnect = false,
    this.hostFileTransferAllowed,
    this.microphonePlaybackAllowed,
    this.microphoneCableWarning,
    this.fileTransferSavePath,
    this.lanAvailable = false,
    bool? lanListening,
    this.lanAddress = '',
    this.lanPort = 52888,
    this.lanPassword = '',
    this.lanPasswordPending = false,
    this.shareLanWakeMac,
    this.foregroundShortcuts,
    this.fingerprint = '',
    this.deviceInfoJson = '',
    this.captureSleepProtection = CaptureSleepProtection.unsupported,
    this.preferences = const LocalPreferences(),
  }) : reportedRemoteAssist = allowRemoteAssist,
       savedRemotePreviews = saveRemotePreviews,
       reportedLanListening = lanListening;

  final String deviceId;
  final String hostName;
  final String password;
  final bool passwordChangePending;
  final String passwordChangeError;
  final String platform;
  final String version;
  String get versionLabel => version.isEmpty ? '未知' : version;
  final String deviceInfoJson;
  final bool signalConnected;
  final String signalStatus;
  final String signalStatusText;
  final bool signalTlsError;
  final bool selfHosted;
  final String serverHost;
  final int serverPort;
  final String serverCaCertPath;
  final String trustedServerCertFingerprint;
  final bool trustedServerCertManaged;
  final bool trustedDevicesOnly;
  final bool? allowSameAccountControl;
  final bool? sameAccountControlEffective;
  final bool? reportedRemoteAssist;
  bool get allowRemoteAssist => reportedRemoteAssist ?? false;
  final bool? confirmIncomingConnections;
  final bool? incomingConfirmationUi;
  // Keep the effective legacy default distinct from a reported preference.
  final bool? savedRemotePreviews;
  bool get saveRemotePreviews => savedRemotePreviews ?? true;
  // 'wallpaper' (default) or 'screenshot'. Null means unsupported/unreported.
  final String? reportedRemotePreviewSource;
  String get remotePreviewSource =>
      reportedRemotePreviewSource == 'screenshot' ? 'screenshot' : 'wallpaper';
  final bool privacyOnConnect;
  final bool? hostFileTransferAllowed;
  final bool? microphonePlaybackAllowed;
  final String? microphoneCableWarning;
  // An empty path requests the native default. An absent field is unsupported.
  final String? fileTransferSavePath;
  final bool lanAvailable;
  // Only the listener state is observed; legacy address/port are settings.
  final bool? reportedLanListening;
  bool get lanListening => reportedLanListening ?? false;
  final String lanAddress;
  final int lanPort;
  final String lanPassword;
  final bool lanPasswordPending;
  // Null is an unsupported or older native core, not a disabled preference.
  final bool? shareLanWakeMac;
  final ForegroundShortcuts? foregroundShortcuts;
  final String fingerprint;
  final CaptureSleepProtection captureSleepProtection;
  final LocalPreferences preferences;

  factory LocalDeviceState.fromJson(Map<String, dynamic> j) {
    final receivePath = j['file_transfer_save_path'];
    return LocalDeviceState(
      deviceId: j['device_id'] as String? ?? '',
      hostName: j['host_name'] as String? ?? '',
      password: j['password'] as String? ?? '',
      passwordChangePending: j['password_change_pending'] as bool? ?? false,
      passwordChangeError: j['password_change_error'] as String? ?? '',
      platform: j['platform'] as String? ?? 'unknown',
      version: (j['version'] as String? ?? '').trim(),
      signalConnected: j['signal_connected'] as bool? ?? false,
      signalStatus: j['signal_status'] as String? ?? 'closed',
      signalStatusText: j['signal_status_text'] as String? ?? '',
      signalTlsError:
          j['signal_tls_error'] == true ||
          j['signal_status'] == 'tls_cert_error',
      selfHosted: j['self_hosted'] as bool? ?? false,
      serverHost: j['server_host'] as String? ?? '',
      serverPort: (j['server_port'] as num?)?.toInt() ?? 0,
      serverCaCertPath: j['server_ca_cert_path'] as String? ?? '',
      trustedServerCertFingerprint:
          j['trusted_server_cert_fingerprint'] as String? ?? '',
      trustedServerCertManaged: j['trusted_server_cert_managed'] == true,
      trustedDevicesOnly: j['trusted_devices_only'] as bool? ?? false,
      allowSameAccountControl: switch (j['allow_same_account_control']) {
        final bool allowed => allowed,
        _ => null,
      },
      sameAccountControlEffective: switch (j['same_account_control_effective']) {
        final bool effective => effective,
        _ => null,
      },
      allowRemoteAssist: switch (j['allow_remote_assist']) {
        final bool allowed => allowed,
        _ => null,
      },
      confirmIncomingConnections: switch (j['confirm_incoming_connections']) {
        final bool value => value,
        _ => null,
      },
      incomingConfirmationUi: switch (j['incoming_confirmation_ui']) {
        final bool value => value,
        _ => null,
      },
      saveRemotePreviews: switch (j['save_remote_previews']) {
        final bool value => value,
        _ => null,
      },
      reportedRemotePreviewSource: switch (j['remote_preview_source']) {
        final String value
            when value == 'wallpaper' || value == 'screenshot' =>
          value,
        _ => null,
      },
      privacyOnConnect: j['privacy_on_connect'] as bool? ?? false,
      hostFileTransferAllowed: switch (j['host_file_transfer_allowed']) {
        final bool value => value,
        _ => null,
      },
      microphonePlaybackAllowed: j['microphone_playback_allowed'] as bool?,
      microphoneCableWarning: j['microphone_cable_warning'] as String?,
      fileTransferSavePath: receivePath is String ? receivePath : null,
      lanAvailable: j['lan_available'] as bool? ?? false,
      lanListening: switch (j['lan_listening']) {
        final bool value => value,
        _ => null,
      },
      lanAddress: j['lan_address'] as String? ?? '',
      lanPort: (j['lan_port'] as num?)?.toInt() ?? 52888,
      lanPassword: j['lan_password'] as String? ?? '',
      lanPasswordPending: j['lan_password_pending'] as bool? ?? false,
      foregroundShortcuts: ForegroundShortcuts.fromCore(j['foreground_shortcuts']),
      shareLanWakeMac: switch (j['share_lan_wake_mac']) {
        final bool value => value,
        _ => null,
      },
      fingerprint: j['fingerprint'] as String? ?? '',
      deviceInfoJson: j['device_info_json'] as String? ?? '',
      preferences: LocalPreferences.fromCore(j['preferences']),
      captureSleepProtection: CaptureSleepProtection.fromCore(
        j['capture_sleep_protection'],
      ),
    );
  }
}

class PermissionState {
  const PermissionState({
    this.platform = 'unknown',
    this.screenRecording = true,
    this.accessibility = true,
    this.requiresGuide = false,
  });

  final String platform;
  final bool screenRecording;
  final bool accessibility;
  final bool requiresGuide;
  bool get allGranted => screenRecording && accessibility;

  factory PermissionState.fromJson(Map<String, dynamic> j) {
    final sr = j['screen_recording'] as bool? ?? true;
    final ax = j['accessibility'] as bool? ?? true;
    final guide = j['requires_permission_guide'] as bool? ?? false;
    return PermissionState(
      platform: j['platform'] as String? ?? 'unknown',
      screenRecording: sr,
      accessibility: ax,
      requiresGuide: guide && !(sr && ax),
    );
  }
}

bool isGenericPlaceholderDeviceName(String? value) {
  final lower = (value ?? '').trim().toLowerCase();
  return lower.isEmpty ||
      lower == 'localhost' ||
      lower == 'localhost.localdomain' ||
      lower == 'unknown' ||
      lower == 'android' ||
      lower == 'crossdesk android' ||
      lower == 'crossdesk for android' ||
      lower == 'farlink android' ||
      lower == 'farlink for android';
}

class AccountDeviceEntry {
  const AccountDeviceEntry({
    this.displayInvitePending = false,
    required this.deviceId,
    required this.name,
    this.alias = '',
    this.hostName = '',
    this.wakeMac = '',
    required this.platform,
    required this.publicKey,
    required this.online,
    this.presenceKnown = false,
    required this.lastSeen,
    this.preferredConnectionMode = 'auto',
    this.preferredLanAddress = '',
    this.preferredLanPort = 52888,
    this.preferredQualityPreset = 0,
    this.preferredFps = 60,
    this.quickLaunchJson = '',
    this.deviceInfoJson = '',
  });

  final String deviceId;
  final bool displayInvitePending;
  final String name;
  final String alias;
  final String hostName;
  final String wakeMac;
  final String platform;
  final String publicKey;
  final bool online;
  final bool presenceKnown;
  final int lastSeen;
  final String preferredConnectionMode;
  final String preferredLanAddress;
  final int preferredLanPort;
  final int preferredQualityPreset;
  final int preferredFps;
  final String quickLaunchJson;
  final String deviceInfoJson;

  factory AccountDeviceEntry.fromJson(Map<String, dynamic> j) {
    final alias = (j['alias'] as String? ?? '').trim();
    final hostName = (j['host_name'] as String? ?? '').trim();
    final rawName = (j['name'] as String? ?? '').trim();
    final resolvedName = !isGenericPlaceholderDeviceName(alias)
        ? alias
        : !isGenericPlaceholderDeviceName(rawName)
        ? rawName
        : !isGenericPlaceholderDeviceName(hostName)
        ? hostName
        : '';
    return AccountDeviceEntry(
      displayInvitePending: j['display_invite_pending'] == true,
      deviceId: j['device_id'] as String? ?? '',
      name: resolvedName,
      alias: alias,
      hostName: hostName,
      wakeMac: (j['wake_mac'] as String? ?? '').trim(),
      platform: j['platform'] as String? ?? 'unknown',
      publicKey: j['public_key'] as String? ?? '',
      online: j['online'] as bool? ?? false,
      presenceKnown: j['presence_known'] as bool? ?? false,
      lastSeen: (j['last_seen'] as num?)?.toInt() ?? 0,
      preferredConnectionMode:
          j['preferred_connection_mode'] as String? ?? 'auto',
      preferredLanAddress: j['preferred_lan_address'] as String? ?? '',
      preferredLanPort: (j['preferred_lan_port'] as num?)?.toInt() ?? 52888,
      preferredQualityPreset:
          (j['preferred_quality_preset'] as num?)?.toInt() ?? 0,
      preferredFps: (j['preferred_fps'] as num?)?.toInt() ?? 60,
      quickLaunchJson: j['quick_launch_json'] as String? ?? '',
      deviceInfoJson: j['device_info_json'] as String? ?? '',
    );
  }
}

class AccountGroupEntry {

  const AccountGroupEntry({required this.id, required this.name});

  final String id;
  final String name;

  factory AccountGroupEntry.fromJson(Map<String, dynamic> j) {
    return AccountGroupEntry(
      id: j['id'] as String? ?? '',
      name: j['name'] as String? ?? '',
    );
  }
}

class AccountControlPolicy {
  const AccountControlPolicy({required this.allowMultiControl, required this.revision});
  final bool allowMultiControl;
  final int revision;

  static AccountControlPolicy? parse(Object? raw) {
    if (raw case {'allow_multi_control': final bool enabled, 'revision': final int revision}
        when revision >= 0 && revision <= 1 << 53) {
      return AccountControlPolicy(allowMultiControl: enabled, revision: revision);
    }
    return null;
  }

  Map<String, Object> toJson() => {
    'allow_multi_control': allowMultiControl, 'revision': revision,
  };
}

class AccountState {
  const AccountState({
    this.signedIn = false,
    this.busy = false,
    this.username = '',
    this.error = '',
    this.errorCode = '',
    this.tlsError = false,
    this.serverHost = '',
    this.serverPort = 0,
    this.totpRequired = false,
    this.routerOnline = false,
    this.onlineRouterCount = 0,
    this.controlPolicy,
    this.devices = const [],
    this.groups = const [],
  });

  final bool signedIn;
  final bool busy;
  final String username;
  final String error;
  final String errorCode;
  final bool tlsError;
  final String serverHost;
  final int serverPort;
  final bool totpRequired;
  final bool routerOnline;
  final int onlineRouterCount;
  final AccountControlPolicy? controlPolicy;
  final List<AccountDeviceEntry> devices;
  final List<AccountGroupEntry> groups;

  factory AccountState.fromJson(Map<String, dynamic> j) {
    final onlineCount = (j['online_router_count'] as num?)?.toInt() ?? 0;
    return AccountState(
      signedIn: j['signed_in'] as bool? ?? false,
      busy: j['busy'] as bool? ?? false,
      username: j['username'] as String? ?? '',
      error: switch (j['error']) {
        final String message => message,
        _ => '',
      },
      errorCode: j['error_code'] as String? ?? '',
      tlsError:
          j['tls_error'] == true || j['error_code'] == 'tls_cert_error',
      serverHost: j['server_host'] as String? ?? '',
      serverPort: (j['server_port'] as num?)?.toInt() ?? 0,
      totpRequired: j['totp_required'] as bool? ?? false,
      routerOnline: j['router_online'] == true || onlineCount > 0,
      onlineRouterCount: onlineCount,
      controlPolicy: AccountControlPolicy.parse(j['control_policy']),
      devices: (j['devices'] as List<dynamic>? ?? const [])
          .whereType<Map<String, dynamic>>()
          .map(AccountDeviceEntry.fromJson)
          .toList(),
      groups: (j['groups'] as List<dynamic>? ?? const [])
          .whereType<Map<String, dynamic>>()
          .map(AccountGroupEntry.fromJson)
          .toList(),
    );
  }
}

class TrustedDeviceEntry {
  const TrustedDeviceEntry({
    required this.publicKey,
    required this.fingerprint,
    required this.name,
    required this.deviceId,
    required this.source,
  });

  final String publicKey;
  final String fingerprint;
  final String name;
  final String deviceId;
  final String source;

  factory TrustedDeviceEntry.fromJson(Map<String, dynamic> j) {
    return TrustedDeviceEntry(
      publicKey: j['public_key'] as String? ?? '',
      fingerprint: j['fingerprint'] as String? ?? '',
      name: j['name'] as String? ?? '',
      deviceId: j['device_id'] as String? ?? '',
      source: j['source'] as String? ?? 'manual',
    );
  }
}

Map<String, dynamic> decodeDeviceInfo(String raw) {
  if (raw.isEmpty) return const {};
  try {
    final info = jsonDecode(raw);
    if (info is Map<String, dynamic>) return info;
  } on FormatException {
    // Old clients can sync incomplete device information.
  }
  return const {};
}

class DeviceEntry {
  const DeviceEntry({
    required this.id,
    required this.displayName,
    this.hostName = '',
    this.lan = false,
    this.endpoint = '',
    this.lanAddress = '',
    this.lanPort = 52888,
    this.lanDeviceId = '',
    this.online = false,
    this.presenceKnown = false,
    this.connected = false,
    this.platform = 'unknown',
    this.wakeMac = '',
    this.hasSavedPassword = false,
    this.autoPaired = false,
    this.thumbnailPath = '',
    this.thumbnailVersion = '',
    this.fromAccount = false,
    this.preferredConnectionMode = 'auto',
    this.preferredLanAddress = '',
    this.preferredLanPort = 52888,
    this.preferredQualityPreset = 0,
    this.preferredFps = 60,
    this.deviceInfoJson = '',
  });

  final String id;
  final String displayName;
  final String hostName;
  final bool lan;
  final String endpoint;
  final String lanAddress;
  final int lanPort;
  final String lanDeviceId;
  final bool online;
  final bool presenceKnown;
  final bool connected;
  final String platform;
  final String wakeMac;
  final bool hasSavedPassword;
  final bool autoPaired;
  final String thumbnailPath;
  final String thumbnailVersion;
  final bool fromAccount;
  final String preferredConnectionMode;
  final String preferredLanAddress;
  final int preferredLanPort;
  final int preferredQualityPreset;
  final int preferredFps;
  final String deviceInfoJson;

  String get osVersion {
    final version = decodeDeviceInfo(deviceInfoJson)['os_version'];
    return version is String ? version.trim() : '';
  }

  factory DeviceEntry.fromJson(Map<String, dynamic> j) {
    return DeviceEntry(
      id: j['id'] as String? ?? '',
      displayName: j['display_name'] as String? ?? '',
      hostName: j['host_name'] as String? ?? '',
      lan: j['lan'] as bool? ?? false,
      endpoint: j['endpoint'] as String? ?? '',
      lanAddress: j['lan_address'] as String? ?? '',
      lanPort: (j['lan_port'] as num?)?.toInt() ?? 52888,
      lanDeviceId: j['lan_device_id'] as String? ?? '',
      online: j['online'] as bool? ?? false,
      presenceKnown: j['presence_known'] as bool? ?? false,
      connected: j['connected'] as bool? ?? false,
      platform: j['platform'] as String? ?? 'unknown',
      wakeMac: j['wake_mac'] as String? ?? '',
      hasSavedPassword: j['has_saved_password'] as bool? ?? false,
      autoPaired: j['auto_paired'] as bool? ?? false,
      thumbnailPath: j['thumbnail_path'] as String? ?? '',
      thumbnailVersion: j['thumbnail_version'] as String? ?? '',
      preferredConnectionMode:
          j['preferred_connection_mode'] as String? ?? 'auto',
      preferredLanAddress: j['preferred_lan_address'] as String? ?? '',
      preferredLanPort: (j['preferred_lan_port'] as num?)?.toInt() ?? 52888,
      preferredQualityPreset:
          (j['preferred_quality_preset'] as num?)?.toInt() ?? 0,
      preferredFps: (j['preferred_fps'] as num?)?.toInt() ?? 60,
      deviceInfoJson: j['device_info_json'] as String? ?? '',
    );
  }
}

enum PrivacyReportFreshness { absent, recent, stale }

enum PrivacyReportPhase {
  unsupported,
  off,
  starting,
  on,
  stopping,
  failed,
  unknown,
}

/// An optional ABI 2 observation. Recent means a receipt, not a live cover.
class SessionPrivacyReport {
  const SessionPrivacyReport._(this.freshness, this.lastPhase);
  static const absent = SessionPrivacyReport._(
    PrivacyReportFreshness.absent,
    null,
  );

  final PrivacyReportFreshness freshness;
  final PrivacyReportPhase? lastPhase;

  static SessionPrivacyReport? tryParse(Object? value) {
    if (value is! Map<Object?, Object?>) return null;
    final freshness = switch (value['freshness']) {
      'absent' => PrivacyReportFreshness.absent,
      'recent' => PrivacyReportFreshness.recent,
      'stale' => PrivacyReportFreshness.stale,
      _ => null,
    };
    if (freshness == null) return null;
    if (freshness == PrivacyReportFreshness.absent) {
      return value.containsKey('last_state') ? null : absent;
    }
    final phase = switch (value['last_state']) {
      'unsupported' => PrivacyReportPhase.unsupported,
      'off' => PrivacyReportPhase.off,
      'starting' => PrivacyReportPhase.starting,
      'on' => PrivacyReportPhase.on,
      'stopping' => PrivacyReportPhase.stopping,
      'failed' => PrivacyReportPhase.failed,
      'unknown' => PrivacyReportPhase.unknown,
      _ => null,
    };
    if (phase == null) return null;
    return SessionPrivacyReport._(freshness, phase);
  }
}

class RemoteCursorState {
  const RemoteCursorState({
    this.shape = 'default',
    this.visible = true,
    this.renderMode = 'separate',
    this.embedded = false,
    this.hiddenByHost = false,
    this.imageSeq = 0,
    this.imageBase64 = '',
    this.imageWidth = 0,
    this.imageHeight = 0,
    this.imageScale = 1.0,
    this.hotspotX = 0,
    this.hotspotY = 0,
  });

  static const initial = RemoteCursorState();

  final String shape;
  final bool visible;
  final String renderMode;
  final bool embedded;
  final bool hiddenByHost;
  final int imageSeq;
  final String imageBase64;
  final int imageWidth;
  final int imageHeight;
  final double imageScale;
  final int hotspotX;
  final int hotspotY;

  bool get hasCustomImage =>
      shape == 'custom' &&
      imageBase64.isNotEmpty &&
      imageWidth > 0 &&
      imageHeight > 0;

  factory RemoteCursorState.fromJson(Object? raw) {
    if (raw is! Map) return initial;
    return RemoteCursorState(
      shape: raw['shape'] as String? ?? 'default',
      visible: raw['visible'] as bool? ?? true,
      renderMode: raw['render_mode'] as String? ?? 'separate',
      embedded: raw['embedded'] as bool? ?? false,
      hiddenByHost: raw['hidden_by_host'] as bool? ?? false,
      imageSeq: (raw['image_seq'] as num?)?.toInt() ?? 0,
      imageBase64: raw['image_b64'] as String? ?? '',
      imageWidth: (raw['image_width'] as num?)?.toInt() ?? 0,
      imageHeight: (raw['image_height'] as num?)?.toInt() ?? 0,
      imageScale: (raw['image_scale'] as num?)?.toDouble() ?? 1.0,
      hotspotX: (raw['hotspot_x'] as num?)?.toInt() ?? 0,
      hotspotY: (raw['hotspot_y'] as num?)?.toInt() ?? 0,
    );
  }

  @override
  bool operator ==(Object other) =>
      identical(this, other) ||
      other is RemoteCursorState &&
          shape == other.shape &&
          visible == other.visible &&
          renderMode == other.renderMode &&
          embedded == other.embedded &&
          hiddenByHost == other.hiddenByHost &&
          imageSeq == other.imageSeq &&
          imageWidth == other.imageWidth &&
          imageHeight == other.imageHeight &&
          imageScale == other.imageScale &&
          hotspotX == other.hotspotX &&
          hotspotY == other.hotspotY &&
          imageBase64 == other.imageBase64;

  @override
  int get hashCode => Object.hash(
    shape,
    visible,
    renderMode,
    embedded,
    hiddenByHost,
    imageSeq,
    imageWidth,
    imageHeight,
    imageScale,
    hotspotX,
    hotspotY,
    imageBase64,
  );
}

class RemoteSessionState {
  const RemoteSessionState({
    required this.remoteId,
    required this.displayName,
    this.lanAddress = '',
    this.lanPort = 0,
    this.lanDeviceId = '',
    this.status = 'connecting',
    this.connectionPhase = '',
    this.elapsedSeconds,
    this.connectionDetail = '',
    this.traversal = 'unknown',
    this.connectionMode = 'auto',
    this.supportsPowerActions = false,
    this.width = 0,
    this.height = 0,
    this.fps = 0,
    this.network = const SessionNetworkStats(),
    this.watchOnly = false,
    this.viewOnlyLocked = false,
    this.mouseControl = true,
    this.gameMouseAvailable = false,
    this.supportsRelativeMouse = false,
    this.trackpadBackend = 0,
    this.cursor = RemoteCursorState.initial,
    this.audioMuted = false,
    this.hostMute = false,
    this.hostMuteSupported = false,
    this.hostOutputMuted,
    this.shellFileDragSupported = false,
    this.clipboardRequested,
    this.trueColor = false,
    this.qualityPreset = 0,
    this.bitrateCapBps = 0,
    this.customBitrateEnabled = false,
    this.customWidth = 0,
    this.customHeight = 0,
    this.supportsResolutionCap = false,
    this.ipFamily = 0,
    this.customBitrateMbps = 50,
    this.selectedDisplay = 0,
    this.displayCount = 1,
    this.displays = SessionDisplays.unavailable,
    this.superScreen = SessionSuperScreenState.unsupported,
    this.targetFps = 60,
    this.supportsHighFps = false,
    this.androidEditor = 0,
    this.maxFps = 60,
    this.supportsVideoSettings = true,
    this.maxCustomBitrateMbps = 0,
    this.privacyActive = false,
    this.privacyAvailable = false,
    this.privacyReport,
    this.credentialRejected = false,
    this.hostDisconnected = false,
    this.hostUpdate,
    this.trustRejectReason,
    this.platform = 'unknown',
    int? cursorMode,
    this.relayQualityThrottled = false,
    this.effectiveQualityPreset,
    this.effectiveTargetFps,
    this.clipboardFileState = 'idle',
    this.clipboardFileCount = 0,
    this.clipboardFileError = '',
    this.volumePercent = 100,
    this.smallWindowOpacity = 1.0,
    this.ctrlCommandSwap,
    this.media = const SessionMediaState(),
  }) : cursorModePreference = cursorMode;

  final String remoteId;
  final String displayName;
  final String lanAddress;
  final int lanPort;
  final String lanDeviceId;
  final String status;
  final String connectionPhase;
  final int? elapsedSeconds;
  final String connectionDetail;
  final String traversal;
  final String connectionMode;
  final bool supportsPowerActions;
  final int width;
  final int height;
  final int fps;
  final SessionNetworkStats network;
  final bool watchOnly;
  final bool viewOnlyLocked;
  final bool mouseControl;
  final bool gameMouseAvailable;
  final bool supportsRelativeMouse;
  final int trackpadBackend;
  final RemoteCursorState cursor;
  final bool audioMuted;
  final bool hostMute;
  final bool hostMuteSupported;
  final bool? hostOutputMuted;
  final bool shellFileDragSupported;
  final bool? clipboardRequested;
  final bool trueColor;
  final int qualityPreset;
  final int bitrateCapBps;
  final bool customBitrateEnabled;
  final int customWidth;
  final int customHeight;
  final bool supportsResolutionCap;
  final int ipFamily;
  final int customBitrateMbps;
  final int selectedDisplay;
  final int displayCount;
  final SessionDisplays displays;
  final SessionSuperScreenState superScreen;
  final int targetFps;
  final bool supportsHighFps;
  final int androidEditor;
  final int maxFps;
  final bool supportsVideoSettings;
  final int maxCustomBitrateMbps;
  final bool privacyActive;
  final bool privacyAvailable;
  final SessionPrivacyReport? privacyReport;
  final bool credentialRejected;
  final bool hostDisconnected;
  final HostUpdateNotice? hostUpdate;
  final String? trustRejectReason;
  final String platform;

  // Mobile transport failures can include free-form error details in this
  // field. Only an explicit denial should stop unattended retries.
  bool get authenticationRejected => credentialRejected || switch (trustRejectReason) {
    'remote_assistance_disabled' || 'public_key_not_trusted' ||
    'confirmation_denied' || 'confirmation_timeout' || 'invalid_proof' ||
    'proof_timeout' || 'rejected' => true,
    _ => false,
  };

  String? get trustRejectMessage => switch (trustRejectReason) {
    'remote_assistance_disabled' => '对方未开启「允许他人远程协助」',
    'public_key_not_trusted' => '对方未开启「允许同账号控制本设备」或当前设备未受信任',
    'confirmation_denied' => '对方拒绝了远程连接请求',
    'confirmation_timeout' => '等待对方确认连接超时',
    'invalid_proof' || 'proof_timeout' => '设备信任验证失败',
    final String other when other.isNotEmpty => other,
    _ => null,
  };
  // A connecting UI placeholder has no preference. An explicit selection
  // of smart (0) must still override a saved per-device mode.
  final int? cursorModePreference;
  int get cursorMode => cursorModePreference ?? 0;
  final bool relayQualityThrottled;
  final int? effectiveQualityPreset;
  final int? effectiveTargetFps;

  String? get negotiatedFrameRateLabel {
    if (platform != 'android' || effectiveTargetFps == null) return null;
    return '请求 $targetFps / 已确认 $effectiveTargetFps fps';
  }

  final String clipboardFileState;
  final int clipboardFileCount;
  final String clipboardFileError;
  final int volumePercent;
  final double smallWindowOpacity;
  // Null means the core or current platform pair does not offer the swap.
  final bool? ctrlCommandSwap;
  final SessionMediaState media;

  bool get isConnected => status == 'connected';
  bool get isConnecting => status == 'connecting';
  bool get isFailed =>
      status == 'failed' || status == 'disconnected' || status == 'closed';

  RemoteSessionState copyWith({
    String? displayName,
    String? status,
    String? connectionPhase,
    String? connectionDetail,
    String? traversal,
    String? connectionMode,
    bool? supportsPowerActions,
    int? width,
    int? height,
    int? fps,
    SessionNetworkStats? network,
    int? displayCount,
    bool? privacyAvailable,
    bool? credentialRejected,
    bool? hostDisconnected,
    HostUpdateNotice? hostUpdate,
    bool clearHostUpdate = false,
    String? trustRejectReason,
    String? platform,
    SessionMediaState? media,
    bool? watchOnly,
    bool? audioMuted,
    bool? hostMute,
    bool? trueColor,
    int? qualityPreset,
    int? bitrateCapBps,
    bool? customBitrateEnabled,
    int? customWidth,
    int? customHeight,
    bool? supportsResolutionCap,
    int? ipFamily,
    int? customBitrateMbps,
    int? selectedDisplay,
    SessionDisplays? displays,
    SessionSuperScreenState? superScreen,
    int? targetFps,
    bool? supportsHighFps,
    int? androidEditor,
    int? maxFps,
    bool? supportsVideoSettings,
    int? maxCustomBitrateMbps,
    bool? privacyActive,
    bool retirePrivacyReport = false,
    bool retireDisplays = false,
    int? cursorMode,
    bool? relayQualityThrottled,
    int? effectiveQualityPreset,
    int? effectiveTargetFps,
    String? clipboardFileState,
    int? clipboardFileCount,
    String? clipboardFileError,
    int? volumePercent,
    double? smallWindowOpacity,
    bool? ctrlCommandSwap,
    bool retireMedia = false,
  }) {
    return RemoteSessionState(
      remoteId: remoteId,
      displayName: displayName ?? this.displayName,
      lanAddress: lanAddress,
      lanPort: lanPort,
      lanDeviceId: lanDeviceId,
      status: status ?? this.status,
      connectionPhase: connectionPhase ?? this.connectionPhase,
      elapsedSeconds: elapsedSeconds,
      connectionDetail: connectionDetail ?? this.connectionDetail,
      traversal: traversal ?? this.traversal,
      connectionMode: connectionMode ?? this.connectionMode,
      supportsPowerActions: supportsPowerActions ?? this.supportsPowerActions,
      width: width ?? this.width,
      height: height ?? this.height,
      fps: fps ?? this.fps,
      network: network ?? this.network,
      watchOnly: watchOnly ?? this.watchOnly,
      viewOnlyLocked: viewOnlyLocked,
      mouseControl: mouseControl,
      gameMouseAvailable: gameMouseAvailable,
      supportsRelativeMouse: supportsRelativeMouse,
      trackpadBackend: trackpadBackend,
      cursor: status != null && status != this.status
          ? RemoteCursorState.initial
          : cursor,
      audioMuted: audioMuted ?? this.audioMuted,
      hostMute: hostMute ?? this.hostMute,
      hostMuteSupported: hostMuteSupported,
      hostOutputMuted: hostOutputMuted,
      shellFileDragSupported: shellFileDragSupported,
      clipboardRequested: clipboardRequested,
      trueColor: trueColor ?? this.trueColor,
      qualityPreset: qualityPreset ?? this.qualityPreset,
      bitrateCapBps: bitrateCapBps ?? this.bitrateCapBps,
      customBitrateEnabled: customBitrateEnabled ?? this.customBitrateEnabled,
      customWidth: customWidth ?? this.customWidth,
      customHeight: customHeight ?? this.customHeight,
      supportsResolutionCap: supportsResolutionCap ?? this.supportsResolutionCap,
      ipFamily: ipFamily ?? this.ipFamily,
      customBitrateMbps: customBitrateMbps ?? this.customBitrateMbps,
      selectedDisplay: selectedDisplay ?? this.selectedDisplay,
      displayCount: displayCount ?? this.displayCount,
      displays: displays ??
          (retireDisplays || (status != null && status != this.status)
              ? SessionDisplays.unavailable
              : this.displays),
      superScreen: superScreen ??
          (retireDisplays || (status != null && status != this.status)
              ? SessionSuperScreenState.unsupported
              : this.superScreen),
      targetFps: targetFps ?? this.targetFps,
      supportsHighFps: supportsHighFps ?? this.supportsHighFps,
      androidEditor: androidEditor ?? this.androidEditor,
      maxFps: maxFps ?? this.maxFps,
      supportsVideoSettings: supportsVideoSettings ?? this.supportsVideoSettings,
      maxCustomBitrateMbps: maxCustomBitrateMbps ?? this.maxCustomBitrateMbps,
      privacyActive: privacyActive ?? this.privacyActive,
      privacyAvailable: privacyAvailable ?? this.privacyAvailable,
      // Keep the typed marker, but never reuse its phase after a lifecycle
      // transition or when this row is retained only as a UI fallback.
      privacyReport:
          privacyReport != null &&
              (retirePrivacyReport || (status != null && status != this.status))
          ? SessionPrivacyReport.absent
          : privacyReport,
      credentialRejected: credentialRejected ?? this.credentialRejected,
      hostDisconnected: hostDisconnected ?? this.hostDisconnected,
      hostUpdate: clearHostUpdate ? null : hostUpdate ?? this.hostUpdate,
      trustRejectReason: trustRejectReason ?? this.trustRejectReason,
      platform: platform ?? this.platform,
      cursorMode: cursorMode ?? cursorModePreference,
      relayQualityThrottled:
          relayQualityThrottled ?? this.relayQualityThrottled,
      effectiveQualityPreset:
          effectiveQualityPreset ?? this.effectiveQualityPreset,
      effectiveTargetFps: effectiveTargetFps ?? this.effectiveTargetFps,
      clipboardFileState: clipboardFileState ?? this.clipboardFileState,
      clipboardFileCount: clipboardFileCount ?? this.clipboardFileCount,
      clipboardFileError: clipboardFileError ?? this.clipboardFileError,
      volumePercent: volumePercent ?? this.volumePercent,
      smallWindowOpacity: smallWindowOpacity ?? this.smallWindowOpacity,
      ctrlCommandSwap: ctrlCommandSwap ?? this.ctrlCommandSwap,
      media: media ??
          (retireMedia || (status != null && status != this.status)
              ? const SessionMediaState()
              : this.media),
    );
  }

  factory RemoteSessionState.fromJson(Map<String, dynamic> j) {
    return RemoteSessionState(
      remoteId: j['remote_id'] as String? ?? '',
      displayName: j['display_name'] as String? ?? '',
      lanAddress: j['lan_address'] as String? ?? '',
      lanPort: (j['lan_port'] as num?)?.toInt() ?? 0,
      lanDeviceId: j['lan_device_id'] as String? ?? '',
      status: j['status'] as String? ?? 'connecting',
      connectionPhase: (j['connection_phase'] as String? ?? '').trim(),
      elapsedSeconds: (j['elapsed_seconds'] as num?)?.toInt(),
      connectionDetail: (j['connection_detail'] as String? ?? '').trim(),
      traversal: j['traversal'] as String? ?? 'unknown',
      connectionMode: j['connection_mode'] as String? ?? 'auto',
      supportsPowerActions: j['supports_power_actions'] == true,
      width: (j['width'] as num?)?.toInt() ?? 0,
      height: (j['height'] as num?)?.toInt() ?? 0,
      fps: (j['fps'] as num?)?.toInt() ?? 0,
      network: SessionNetworkStats.fromJson(j),
      watchOnly: j['watch_only'] as bool? ?? false,
      viewOnlyLocked: j['view_only_locked'] as bool? ?? false,
      mouseControl: j['mouse_control'] as bool? ?? true,
      gameMouseAvailable: j['game_mouse_available'] as bool? ?? false,
      trackpadBackend: switch (j['trackpad_backend']) {
        1 => 1,
        2 => 2,
        _ => 0,
      },
      supportsRelativeMouse:
          j['supports_relative_mouse'] as bool? ??
          (j['game_mouse_available'] as bool? ?? false),
      cursor: RemoteCursorState.fromJson(j['cursor']),
      audioMuted: j['audio_muted'] as bool? ?? false,
      volumePercent: (j['volume_percent'] as num?)?.toInt() ?? 100,
      hostMute: j['host_mute'] as bool? ?? false,
      hostMuteSupported: j['host_mute_supported'] as bool? ?? false,
      hostOutputMuted: j['host_output_muted'] is bool ? j['host_output_muted'] as bool : null,
      shellFileDragSupported: j['shell_file_drag_supported'] == true,
      clipboardRequested: j['clipboard_requested'] is bool ? j['clipboard_requested'] as bool : null,
      trueColor: j['true_color'] as bool? ?? false,
      media: SessionMediaState.fromCore(j['media']),
      qualityPreset: (j['quality_preset'] as num?)?.toInt() ?? 0,
      bitrateCapBps: (j['bitrate_cap_bps'] as num?)?.toInt() ?? 0,
      customBitrateEnabled: j['custom_bitrate_enabled'] as bool? ?? false,
      customWidth: (j['custom_width'] as num?)?.toInt() ?? 0,
      customHeight: (j['custom_height'] as num?)?.toInt() ?? 0,
      supportsResolutionCap: j['supports_resolution_cap'] as bool? ?? false,
      ipFamily: (j['ip_family'] as num?)?.toInt() ?? 0,
      customBitrateMbps: (j['custom_bitrate_mbps'] as num?)?.toInt() ?? 50,
      selectedDisplay: (j['selected_display'] as num?)?.toInt() ?? 0,
      displayCount: (j['display_count'] as num?)?.toInt() ?? 1,
      displays: SessionDisplays.parse(j),
      superScreen: SessionSuperScreenState.fromJson(j['super_screen']),
      targetFps: (j['target_fps'] as num?)?.toInt() ?? 60,
      supportsHighFps: j['supports_high_fps'] as bool? ?? false,
      androidEditor: j['android_editor'] as int? ?? 0,
      maxFps: (j['max_fps'] as num?)?.toInt() ??
          ((j['supports_high_fps'] as bool? ?? false) ? 144 : 60),
      supportsVideoSettings: j['supports_video_settings'] as bool? ?? true,
      privacyActive: j['privacy_active'] as bool? ?? false,
      privacyAvailable: j['privacy_available'] as bool? ?? false,
      privacyReport: SessionPrivacyReport.tryParse(j['privacy_report']),
      credentialRejected: j['credential_rejected'] as bool? ?? false,
      hostDisconnected: j['host_disconnected'] == true,
      hostUpdate: hostUpdateNotice(j['host_update']),
      trustRejectReason: switch (j['trust_reject_reason']) {
        final String s when s.trim().isNotEmpty => s.trim(),
        _ => null,
      },
      platform: j['platform'] as String? ?? 'unknown',
      cursorMode: (j['cursor_mode'] as num?)?.toInt() ?? 0,
      relayQualityThrottled: j['relay_quality_throttled'] == true,
      effectiveQualityPreset: (j['effective_quality_preset'] as num?)?.toInt(),
      effectiveTargetFps: (j['effective_target_fps'] as num?)?.toInt(),
      clipboardFileState: switch (j['clipboard_file_transfer']) {
        final Map m => m['state'] as String? ?? 'idle',
        _ => 'idle',
      },
      clipboardFileCount: switch (j['clipboard_file_transfer']) {
        final Map m => (m['file_count'] as num?)?.toInt() ?? 0,
        _ => 0,
      },
      clipboardFileError: switch (j['clipboard_file_transfer']) {
        final Map m => m['error'] as String? ?? '',
        _ => '',
      },
      ctrlCommandSwap: switch (j['ctrl_command_swap']) {
        final bool value => value,
        _ => null,
      },
    );
  }
}

typedef VideoPullStats = ({
  int fps,
  int? presentedFps,
  int skipped,
  double? waitMs,
  double? maxGapMs,
});

String formatVideoPullStats(VideoPullStats stats) => [
  if (stats.presentedFps case final fps?) '系统呈现 $fps fps',
  if (stats.waitMs case final wait?) '平均等待取帧 ${wait.toStringAsFixed(1)} ms',
  if (stats.maxGapMs case final gap?) '最长取帧间隔 ${gap.toStringAsFixed(1)} ms',
  '取帧前跳过 ${stats.skipped} 帧',
].join(' / ');

class SessionNetworkStats {
  const SessionNetworkStats({
    this.rttMs,
    this.videoBitrateBps,
    this.videoLoss,
    this.encrypted,
    this.frameLatencyMs,
    this.receiveFps,
    this.rasterFps,
    this.playoutWaitMs,
    this.decodeTimeMs,
    this.codecName,
    this.hardwareEncoder,
    this.hardwareDecoder,
    this.captureMethod,
    this.clientIp,
    this.remoteIp,
    this.remoteVersion,
  });

  factory SessionNetworkStats.fromJson(Map<String, dynamic> json) {
    double? nonNegative(String key) {
      final value = (json[key] as num?)?.toDouble();
      return value != null && value.isFinite && value >= 0 ? value : null;
    }

    String? nonEmptyStr(String key) {
      final v = (json[key] as String?)?.trim();
      return (v == null || v.isEmpty) ? null : v;
    }

    final loss = nonNegative('video_loss');
    return SessionNetworkStats(
      rttMs: nonNegative('rtt_ms'),
      videoBitrateBps: nonNegative('video_bitrate_bps')?.toInt(),
      videoLoss: loss != null && loss <= 1 ? loss : null,
      encrypted: json['encrypted'] as bool?,
      frameLatencyMs: nonNegative('frame_latency_ms'),
      receiveFps: nonNegative('receive_fps')?.toInt(),
      rasterFps: nonNegative('raster_fps')?.toInt(),
      playoutWaitMs: nonNegative('playout_wait_ms'),
      decodeTimeMs: nonNegative('decode_time_ms'),
      codecName: nonEmptyStr('codec'),
      hardwareEncoder: json['hardware_encoder'] as bool?,
      hardwareDecoder: json['hardware_decoder'] as bool?,
      captureMethod: nonEmptyStr('capture_method'),
      clientIp: nonEmptyStr('client_ip'),
      remoteIp: nonEmptyStr('remote_ip'),
      remoteVersion: nonEmptyStr('remote_version'),
    );
  }

  SessionNetworkStats mergeFromJson(Map<String, dynamic> json) {
    final parsed = SessionNetworkStats.fromJson(json);
    return SessionNetworkStats(
      rttMs: json.containsKey('rtt_ms') ? parsed.rttMs : rttMs,
      videoBitrateBps: json.containsKey('video_bitrate_bps')
          ? parsed.videoBitrateBps
          : videoBitrateBps,
      videoLoss: json.containsKey('video_loss') ? parsed.videoLoss : videoLoss,
      encrypted: json.containsKey('encrypted') ? parsed.encrypted : encrypted,
      frameLatencyMs: json.containsKey('frame_latency_ms')
          ? parsed.frameLatencyMs
          : frameLatencyMs,
      receiveFps: json.containsKey('receive_fps') ? parsed.receiveFps : receiveFps,
      rasterFps: json.containsKey('raster_fps') ? parsed.rasterFps : rasterFps,
      playoutWaitMs: json.containsKey('playout_wait_ms')
          ? parsed.playoutWaitMs
          : playoutWaitMs,
      decodeTimeMs: json.containsKey('decode_time_ms')
          ? parsed.decodeTimeMs
          : decodeTimeMs,
      codecName: parsed.codecName ?? codecName,
      hardwareEncoder: json.containsKey('hardware_encoder')
          ? parsed.hardwareEncoder
          : hardwareEncoder,
      hardwareDecoder: json.containsKey('hardware_decoder')
          ? parsed.hardwareDecoder
          : hardwareDecoder,
      captureMethod: parsed.captureMethod ?? captureMethod,
      clientIp: parsed.clientIp ?? clientIp,
      remoteIp: parsed.remoteIp ?? remoteIp,
      remoteVersion: parsed.remoteVersion ?? remoteVersion,
    );
  }

  static bool hasAnyKey(Map<String, dynamic> json) =>
      json.containsKey('rtt_ms') ||
      json.containsKey('video_bitrate_bps') ||
      json.containsKey('video_loss') ||
      json.containsKey('encrypted') ||
      json.containsKey('frame_latency_ms') ||
      json.containsKey('receive_fps') ||
      json.containsKey('raster_fps') ||
      json.containsKey('playout_wait_ms') ||
      json.containsKey('decode_time_ms') ||
      json.containsKey('codec') ||
      json.containsKey('hardware_encoder') ||
      json.containsKey('hardware_decoder') ||
      json.containsKey('capture_method') ||
      json.containsKey('client_ip') ||
      json.containsKey('remote_ip') ||
      json.containsKey('remote_version');

  final double? rttMs;
  final int? videoBitrateBps;
  final double? videoLoss;
  final bool? encrypted;
  final double? frameLatencyMs;
  final int? receiveFps;
  final int? rasterFps;
  final double? playoutWaitMs;
  final double? decodeTimeMs;
  final String? codecName;
  final bool? hardwareEncoder;
  final bool? hardwareDecoder;
  final String? captureMethod;
  final String? clientIp;
  final String? remoteIp;
  final String? remoteVersion;
}

String formatVideoRates(int? receive, int decoded, int? raster, double? wait) {
  return [
    if (receive != null) '接收 $receive fps',
    '解码输出 ${decoded > 0 || receive != null ? '$decoded fps' : '未知'}',
    if (raster != null) '渲染取帧 $raster fps',
    if (wait != null) '解码前排队 ${wait.toStringAsFixed(1)} ms',
  ].join(' / ');
}

String formatBitrateBps(int? bps, {String empty = '—'}) {
  if (bps == null || bps < 0) return empty;
  if (bps >= 1000000) return '${(bps / 1000000).toStringAsFixed(1)} Mbps';
  if (bps >= 1000) return '${(bps / 1000).round()} Kbps';
  return '$bps bps';
}

class CoreSnapshot {
  const CoreSnapshot({
    this.abiVersion = 1,
    this.stateVersion = 0,
    this.coreLoaded = false,
    this.canBindSignalingServer = false,
    this.appLock,
    this.coreError = '',
    this.coreRetryPending = false,
    this.local = const LocalDeviceState(),
    this.permissions = const PermissionState(),
    this.account = const AccountState(),
    this.trustedDevices = const [],
    this.devices = const [],
    this.sessions = const [],
    this.incomingSessions = const [],
    this.incomingConfirmationRequests = const [],
    this.shellDragNotices = const [],
    this.deviceActionResults = const [],
    this.controlEvents = const [],
  });

  final int abiVersion;
  final int stateVersion;
  final bool coreLoaded;
  final bool canBindSignalingServer;
  final AppLockState? appLock;
  final String coreError;
  final bool coreRetryPending;
  final LocalDeviceState local;
  final PermissionState permissions;
  final AccountState account;
  final List<IncomingSession> incomingSessions;
  final List<IncomingConfirmationRequest> incomingConfirmationRequests;
  final List<TrustedDeviceEntry> trustedDevices;
  final List<DeviceEntry> devices;
  final List<RemoteSessionState> sessions;
  final List<Map<String, dynamic>> shellDragNotices;
  final List<Map<String, dynamic>> deviceActionResults;
  final List<Map<String, dynamic>> controlEvents;

  bool _includesAccountDevice(AccountDeviceEntry entry) =>
      entry.deviceId.isNotEmpty && entry.deviceId != local.deviceId;

  static String _normHostKey(String host) {
    final h = host.trim().toLowerCase();
    if (h.isEmpty || h == 'localhost' || h == 'unknown') return '';
    return h;
  }

  static String _normMac(String mac) => mac.trim().toUpperCase();

  static String _normLanEndpoint(String address, int port) {
    final a = address.trim().toLowerCase();
    if (a.isEmpty) return '';
    return '$a:${port > 0 ? port : 52888}';
  }

  static bool _samePhysicalDevice(DeviceEntry a, DeviceEntry b) {
    if (a.id == b.id) return true;
    final macA = _normMac(a.wakeMac);
    final macB = _normMac(b.wakeMac);
    if (macA.isNotEmpty && macA == macB) return true;

    final lanIdA = a.lanDeviceId.trim();
    final lanIdB = b.lanDeviceId.trim();
    if (lanIdA.isNotEmpty && lanIdA == lanIdB) return true;

    final compatiblePlatform =
        a.platform == 'unknown' ||
        b.platform == 'unknown' ||
        a.platform == b.platform;
    if (!compatiblePlatform) return false;

    final hostA = _normHostKey(a.hostName.isNotEmpty ? a.hostName : a.displayName);
    final hostB = _normHostKey(b.hostName.isNotEmpty ? b.hostName : b.displayName);

    final epA = _normLanEndpoint(
      a.lanAddress.isNotEmpty ? a.lanAddress : a.preferredLanAddress,
      a.lanAddress.isNotEmpty ? a.lanPort : a.preferredLanPort,
    );
    final epB = _normLanEndpoint(
      b.lanAddress.isNotEmpty ? b.lanAddress : b.preferredLanAddress,
      b.lanAddress.isNotEmpty ? b.lanPort : b.preferredLanPort,
    );
    if (epA.isNotEmpty && epA == epB) {
      if (hostA.isEmpty || hostB.isEmpty || hostA == hostB) return true;
    }

    // Collapse a LAN-direct-only record with its matching cloud/account record
    // when they share the exact same hostName and platform (e.g. DESKTOP-RC43HCL).
    if (a.lan != b.lan && hostA.isNotEmpty && hostA == hostB) {
      if (a.platform != 'unknown' && a.platform == b.platform) return true;
    }
    return false;
  }

  static DeviceEntry _mergeDeviceEntries(DeviceEntry a, DeviceEntry b) {
    // Prefer cloud/account device as canonical primary (so id is the signaling
    // deviceId rather than an ephemeral lan-... hash); among two LAN entries,
    // prefer connected > online > has thumbnail > has saved password.
    int rank(DeviceEntry d) {
      var score = 0;
      if (!d.lan) score += 100;
      if (d.fromAccount) score += 50;
      if (d.connected) score += 20;
      if (d.online) score += 10;
      if (d.thumbnailPath.isNotEmpty) score += 4;
      if (d.hasSavedPassword) score += 2;
      return score;
    }

    final primary = rank(b) > rank(a) ? b : a;
    final secondary = identical(primary, a) ? b : a;
    final lanAddr = primary.lanAddress.isNotEmpty
        ? primary.lanAddress
        : secondary.lanAddress;
    final lanPort = primary.lanAddress.isNotEmpty
        ? primary.lanPort
        : (secondary.lanAddress.isNotEmpty ? secondary.lanPort : primary.lanPort);
    final prefLanAddr = primary.preferredLanAddress.isNotEmpty
        ? primary.preferredLanAddress
        : (secondary.preferredLanAddress.isNotEmpty
              ? secondary.preferredLanAddress
              : lanAddr);
    final prefLanPort = primary.preferredLanAddress.isNotEmpty
        ? primary.preferredLanPort
        : (secondary.preferredLanAddress.isNotEmpty
              ? secondary.preferredLanPort
              : lanPort);
    final displayName =
        (primary.displayName.isNotEmpty && primary.displayName != primary.id)
        ? primary.displayName
        : (secondary.displayName.isNotEmpty
              ? secondary.displayName
              : primary.displayName);
    return DeviceEntry(
      id: primary.id,
      displayName: displayName,
      hostName: primary.hostName.isNotEmpty
          ? primary.hostName
          : secondary.hostName,
      lan: primary.lan && secondary.lan,
      endpoint: primary.endpoint.isNotEmpty
          ? primary.endpoint
          : secondary.endpoint,
      lanAddress: lanAddr,
      lanPort: lanPort,
      lanDeviceId: primary.lanDeviceId.isNotEmpty
          ? primary.lanDeviceId
          : secondary.lanDeviceId,
      online: primary.online || secondary.online,
      presenceKnown: primary.presenceKnown || secondary.presenceKnown,
      connected: primary.connected || secondary.connected,
      platform: primary.platform != 'unknown'
          ? primary.platform
          : secondary.platform,
      wakeMac: primary.wakeMac.isNotEmpty ? primary.wakeMac : secondary.wakeMac,
      hasSavedPassword:
          primary.hasSavedPassword || secondary.hasSavedPassword,
      autoPaired: primary.autoPaired || secondary.autoPaired,
          thumbnailPath: primary.thumbnailPath.isNotEmpty
              ? primary.thumbnailPath
              : secondary.thumbnailPath,
          thumbnailVersion: primary.thumbnailPath.isNotEmpty
              ? primary.thumbnailVersion
              : secondary.thumbnailVersion,
      fromAccount: primary.fromAccount || secondary.fromAccount,
      preferredConnectionMode: primary.preferredConnectionMode != 'auto'
          ? primary.preferredConnectionMode
          : secondary.preferredConnectionMode,
      preferredLanAddress: prefLanAddr,
      preferredLanPort: prefLanPort,
      preferredQualityPreset: primary.preferredQualityPreset != 0
          ? primary.preferredQualityPreset
          : secondary.preferredQualityPreset,
      preferredFps: primary.preferredFps != 0
          ? primary.preferredFps
          : secondary.preferredFps,
      deviceInfoJson: primary.deviceInfoJson.isNotEmpty
          ? primary.deviceInfoJson
          : secondary.deviceInfoJson,
    );
  }

  /// First unified device ID in display order.
  String? get firstUnifiedDeviceId {
    if (devices.isNotEmpty && !devices.first.lan) return devices.first.id;
    final unified = unifiedDevices;
    return unified.isEmpty ? null : unified.first.id;
  }

  /// Merged unified list combining recent/LAN records and signed-in account devices.
  ///
  /// Phase 1 preserves exact same-ID merge semantics (later local entries update
  /// earlier ones in place; account entries enrich matching local IDs without
  /// overwriting user/local display aliases).
  /// Phase 2 collapses distinct records referring to the same physical host
  /// (e.g. a cloud/account ID plus one or more LAN-direct records sharing the
  /// same wake MAC, LAN device ID, LAN endpoint, or hostName + platform).
  List<DeviceEntry> get unifiedDevices {
    final byId = <String, DeviceEntry>{};
    for (final d in devices) {
      byId[d.id] = d;
    }
    for (final ad in account.devices) {
      if (!_includesAccountDevice(ad)) continue;
      final existing = byId[ad.deviceId];
      if (existing != null) {
        final mergedDisplayName = !isGenericPlaceholderDeviceName(ad.alias)
            ? ad.alias
            : (!isGenericPlaceholderDeviceName(existing.displayName) &&
                  existing.displayName != existing.id)
            ? existing.displayName
            : (ad.name.isNotEmpty ? ad.name : existing.displayName);
        final mergedHostName = !isGenericPlaceholderDeviceName(ad.hostName)
            ? ad.hostName
            : !isGenericPlaceholderDeviceName(existing.hostName)
            ? existing.hostName
            : ad.name;
        byId[ad.deviceId] = DeviceEntry(
          id: existing.id,
          displayName: mergedDisplayName,
          hostName: mergedHostName,
          lan: existing.lan,
          endpoint: existing.endpoint,
          lanAddress: existing.lanAddress,
          lanPort: existing.lanPort,
          lanDeviceId: existing.lanDeviceId,
          online: ad.presenceKnown
              ? ad.online
              : (existing.online || ad.online),
          presenceKnown: existing.presenceKnown || ad.presenceKnown,
          connected: existing.connected,
          platform: existing.platform != 'unknown'
              ? existing.platform
              : ad.platform,
          wakeMac: existing.wakeMac.isNotEmpty ? existing.wakeMac : ad.wakeMac,
          hasSavedPassword: existing.hasSavedPassword,
          autoPaired: existing.autoPaired,
          thumbnailPath: existing.thumbnailPath,
          thumbnailVersion: existing.thumbnailVersion,
          fromAccount: true,
          preferredConnectionMode: existing.preferredConnectionMode != 'auto'
              ? existing.preferredConnectionMode
              : ad.preferredConnectionMode,
          preferredLanAddress: existing.preferredLanAddress.isNotEmpty
              ? existing.preferredLanAddress
              : ad.preferredLanAddress,
          preferredLanPort: existing.preferredLanPort,
          preferredQualityPreset: existing.preferredQualityPreset,
          preferredFps: existing.preferredFps,
          deviceInfoJson: ad.deviceInfoJson.isNotEmpty
              ? ad.deviceInfoJson
              : existing.deviceInfoJson,
        );
      } else {
        byId[ad.deviceId] = DeviceEntry(
          id: ad.deviceId,
          displayName: ad.name.isNotEmpty ? ad.name : ad.deviceId,
          hostName: !isGenericPlaceholderDeviceName(ad.hostName)
              ? ad.hostName
              : ad.name,
          online: ad.online,
          presenceKnown: ad.presenceKnown,
          platform: ad.platform,
          wakeMac: ad.wakeMac,
          fromAccount: true,
          preferredConnectionMode: ad.preferredConnectionMode,
          preferredLanAddress: ad.preferredLanAddress,
          preferredLanPort: ad.preferredLanPort,
          preferredQualityPreset: ad.preferredQualityPreset,
          preferredFps: ad.preferredFps,
          deviceInfoJson: ad.deviceInfoJson,
        );
      }
    }

    final merged = <DeviceEntry>[];
    for (final entry in byId.values) {
      final matches = <int>[];
      for (var i = 0; i < merged.length; i++) {
        if (_samePhysicalDevice(merged[i], entry)) {
          matches.add(i);
        }
      }
      if (matches.isEmpty) {
        merged.add(entry);
        continue;
      }
      var combined = entry;
      for (final idx in matches) {
        combined = _mergeDeviceEntries(merged[idx], combined);
      }
      merged[matches.first] = combined;
      for (var i = matches.length - 1; i >= 1; i--) {
        merged.removeAt(matches[i]);
      }
    }
    return merged;
  }

  factory CoreSnapshot.fromJsonString(String raw) {
    final j = jsonDecode(raw) as Map<String, dynamic>;
    final appLock = AppLockState.fromCore(j['app_lock']);
    if (appLock?.locked == true) {
      return CoreSnapshot(
        abiVersion: (j['abi_version'] as num?)?.toInt() ?? 1,
        stateVersion: (j['state_version'] as num?)?.toInt() ?? 0,
        coreLoaded: true,
        appLock: appLock,
        incomingSessions: IncomingSession.decode(j['incoming_sessions']),
      incomingConfirmationRequests: IncomingConfirmationRequest.decode(
        j['incoming_confirmation_requests'],
      ),
      );
    }
    return CoreSnapshot(
      abiVersion: (j['abi_version'] as num?)?.toInt() ?? 1,
      stateVersion: (j['state_version'] as num?)?.toInt() ?? 0,
      coreLoaded: true,
      canBindSignalingServer: j['can_bind_signaling_server'] == true,
      appLock: appLock,
      local: LocalDeviceState.fromJson(
        j['local'] as Map<String, dynamic>? ?? const {},
      ),
      permissions: PermissionState.fromJson(
        j['permissions'] as Map<String, dynamic>? ?? const {},
      ),
      account: AccountState.fromJson(
        j['account'] as Map<String, dynamic>? ?? const {},
      ),
      trustedDevices: (j['trusted_devices'] as List<dynamic>? ?? const [])
          .whereType<Map<String, dynamic>>()
          .map(TrustedDeviceEntry.fromJson)
          .toList(),
      devices: (j['devices'] as List<dynamic>? ?? const [])
          .whereType<Map<String, dynamic>>()
          .map(DeviceEntry.fromJson)
          .toList(),
      incomingSessions: IncomingSession.decode(j['incoming_sessions']),
      incomingConfirmationRequests: IncomingConfirmationRequest.decode(
        j['incoming_confirmation_requests'],
      ),
      sessions: (j['sessions'] as List<dynamic>? ?? const [])
          .whereType<Map<String, dynamic>>()
          .map(RemoteSessionState.fromJson)
          .toList(),
      shellDragNotices: (j['shell_drag_notices'] as List<dynamic>? ?? const [])
          .whereType<Map<String, dynamic>>()
          .toList(),
      controlEvents: (j['control_events'] as List<dynamic>? ?? const [])
          .whereType<Map<String, dynamic>>()
          .toList(),
      deviceActionResults:
          (j['device_action_results'] as List<dynamic>? ?? const [])
              .whereType<Map<String, dynamic>>()
              .toList(),
    );
  }
}

/// Structured connect failure report (ConnectErrorAlertView in 05-界面结构.md).
class ConnectErrorReport {
  const ConnectErrorReport({
    required this.targetId,
    required this.title,
    required this.summary,
    required this.reasons,
    this.isLan = false,
    this.canRetryWithPassword = true,
    this.canTrySecureRelay = true,
  });

  final String targetId;
  final String title;
  final String summary;
  final bool isLan;
  final List<String> reasons;
  final bool canRetryWithPassword;
  final bool canTrySecureRelay;

  factory ConnectErrorReport.forFailure({
    required String targetId,
    required bool credentialRejected,
    required bool signalConnected,
    required bool isLan,
  }) {
    if (credentialRejected) {
      return ConnectErrorReport(
        targetId: targetId,
        isLan: isLan,
        title: '身份验证失败',
        summary: '无法通过访问密码连接到 $targetId，可能由以下因素导致：',
        reasons: const [
          '被控端已刷新临时密码或修改了固定访问密码',
          '被控端已开启「仅允许受信任设备」且当前设备尚未配对',
          '输入的访问密码包含多余空格或大小写错误',
        ],
        canRetryWithPassword: true,
        canTrySecureRelay: false,
      );
    }
    if (isLan) {
      return ConnectErrorReport(
        targetId: targetId,
        title: '局域网直连失败',
        isLan: true,
        summary: '无法连接到局域网端点 $targetId，可能由以下因素导致：',
        reasons: const [
          '被控端未开启局域网直连监听或端口已变更',
          '主控与被控不在同一子网，或系统防火墙拦截了直连端口',
          '被控设备处于休眠状态（可尝试发送局域网唤醒）',
        ],
        canRetryWithPassword: true,
        canTrySecureRelay: false,
      );
    }
    if (!signalConnected) {
      return ConnectErrorReport(
        targetId: targetId,
        title: '信令服务未连接',
        summary: '当前无法与信令服务器通信，可能由以下因素导致：',
        reasons: const [
          '本机网络连接中断、代理异常或 DNS 解析失败',
          '自建信令服务器地址、端口或 TLS 证书配置有误',
          '服务端正在维护或防火墙拦截了信令连接',
        ],
        canRetryWithPassword: false,
        canTrySecureRelay: false,
      );
    }
    return ConnectErrorReport(
      targetId: targetId,
      title: '连接建立失败',
      summary: '无法连接到设备 $targetId，可能由以下因素导致：',
      reasons: const [
        '被控设备当前离线、休眠或 Farlink 未运行',
        '双端处于严格对称 NAT / 企业防火墙环境导致 P2P 打洞超时',
        '设备 ID 输入错误或双方连接到了不同的自建信令服务器',
      ],
      canRetryWithPassword: true,
      canTrySecureRelay: true,
    );
  }
}

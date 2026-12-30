import 'dart:convert';
import 'dart:io';
import 'dart:typed_data';
import 'dart:ui' show PlatformDispatcher;

import 'package:flutter/foundation.dart' show TargetPlatform, defaultTargetPlatform, ValueNotifier;
import 'package:flutter/services.dart';

import 'mcp/agent_session.dart';

class FarlinkNativeBridge {
  static const _channel = MethodChannel('cn.farlink.app/native');

  static Future<bool> disconnectDeviceControls(Map<String, dynamic> request) async =>
      await _channel.invokeMethod<bool>('disconnectDeviceControls', request) == true;
  static final aboutView = ValueNotifier<int?>(null);
  static Future<bool> openAboutWindow(String version) async {
    final engine = PlatformDispatcher.instance.engineId;
    try {
      final id = await _channel.invokeMethod<int>('openAboutWindow', {
        if (engine != null) 'engineId': engine,
        'title': '关于 Farlink', 'version': version, 'width': 316.0, 'height': 396.0,
      });
      if (id == null) return false;
      if (id >= 0) aboutView.value = id;
      return true;
    } on MissingPluginException { return false; }
      on PlatformException { return false; }
  }

  static Future<void> closeAboutWindow() => _channel.invokeMethod<void>('closeAboutWindow');

  static int _nextShellToken = 0;
  static int allocateShellToken() => ++_nextShellToken;

  static bool get isMobile => Platform.isAndroid || Platform.isIOS;

  static Future<Map<String, dynamic>?> videoPullStats(String remoteId, int textureId) async {
    try {
      return await _channel.invokeMapMethod<String, dynamic>(
        'videoPullStats',
        {'remoteId': remoteId, 'textureId': textureId},
      );
    } on MissingPluginException {
      return null;
    } on PlatformException {
      return null;
    }
  }

  static Future<bool> isSessionWindowOrdered(int viewId) async {
    try {
      return await _channel.invokeMethod<bool>(
        'isSessionWindowOrdered',
        {'viewId': viewId},
      ) == true;
    } on MissingPluginException {
      return false;
    } on PlatformException {
      return false;
    }
  }

  static void Function(String method, Map<String, dynamic> args)?
  _mobileHandler;
  static VoidCallback? _onSessionWindowCloseRequested;
  static ValueChanged<bool>? _onSessionFullscreenChanged;
  static double lastMacNotchHeight = 0.0;
  static double lastMacNotchWidth = 0.0;
  static ValueChanged<bool>? _onSessionMaximizedChanged;
  static ValueChanged<bool>? _onSessionWindowFocusChanged;
  static VoidCallback? _onFileTransferWindowCloseRequested;
  static void Function(double dx, double dy)? _onRelativeMouseDelta;
  static ValueChanged<bool>? _onPointerLockChanged;
  static void Function(int token, int phase, List<Object?> points)? _onTrackpad;
  static int _trackpadToken = 0;
  static int setTrackpadCapture(
    void Function(int token, int phase, List<Object?> points)? listener, {
    bool contacts = false,
  }) {
    _onTrackpad = listener;
    _syncMethodCallHandler();
    final token = ++_trackpadToken;
    if (Platform.isMacOS) {
      _configureTrackpad(listener == null ? 0 : token, contacts);
    }
    return token;
  }

  static Future<void> _configureTrackpad(int token, bool contacts) async {
    try {
      await _channel.invokeMethod<bool>('setTrackpadCapture', {
        'token': token,
        'contacts': contacts,
      });
    } on MissingPluginException {
      // Older runners still forward Flutter's pan/zoom gestures.
    } on PlatformException {
      // AppKit has already removed the window.
    }
  }
  static void Function(
    int vk,
    bool down,
    bool alt,
    bool ctrl,
    bool shift,
    bool win,
    bool forced,
  )? _onInterceptedKey;
  static ValueChanged<int>? _onNotchBarSelectDisplay;

  static void _syncMethodCallHandler() {
    if (_onTrackpad == null &&
        _mobileHandler == null &&
        _onSessionWindowCloseRequested == null &&
        _onSessionFullscreenChanged == null &&
        _onSessionMaximizedChanged == null &&
        _onSessionWindowFocusChanged == null &&
        _onFileTransferWindowCloseRequested == null &&
        _onRelativeMouseDelta == null &&
        _onPointerLockChanged == null &&
        _onInterceptedKey == null &&
        _onNotchBarSelectDisplay == null) {
      _channel.setMethodCallHandler(null);
      return;
    }
    _channel.setMethodCallHandler((call) async {
      switch (call.method) {
        case 'onSessionWindowCloseRequested':
          _onSessionWindowCloseRequested?.call();
        case 'onAboutWindowClosed':
          if (call.arguments == aboutView.value) aboutView.value = null;
        case 'onFileTransferWindowCloseRequested':
          _onFileTransferWindowCloseRequested?.call();
        case 'onSessionFullscreenChanged':
          if (call.arguments case final Map args) {
            final full = args['fullscreen'] == true;
            lastMacNotchHeight =
                full ? ((args['notchHeight'] as num?)?.toDouble() ?? 0.0) : 0.0;
            lastMacNotchWidth =
                full ? ((args['notchWidth'] as num?)?.toDouble() ?? 0.0) : 0.0;
            _onSessionFullscreenChanged?.call(full);
          }
        case 'onSessionMaximizedChanged':
          if (call.arguments case final Map args) {
            _onSessionMaximizedChanged?.call(args['maximized'] == true);
          }
        case 'onSessionWindowFocusChanged':
          if (call.arguments case final Map args) {
            _onSessionWindowFocusChanged?.call(args['focused'] == true);
          }
        case 'onTrackpadFrame':
          if (call.arguments case {
            'token': final int token,
            'phase': final int phase,
            'points': final List<Object?> points,
          } when token == _trackpadToken && _onTrackpad != null) {
            _onTrackpad!(token, phase, points);
          }
        case 'onRelativeMouseDelta':
          if (call.arguments case {'dx': final num dx, 'dy': final num dy}) {
            _onRelativeMouseDelta?.call(dx.toDouble(), dy.toDouble());
          }
        case 'onPointerLockChanged':
          if (call.arguments case {'locked': final bool locked}) {
            _onPointerLockChanged?.call(locked);
          }
        case 'onNotchBarSelectDisplay':
          if (call.arguments case {'displayId': final num displayId}) {
            _onNotchBarSelectDisplay?.call(displayId.toInt());
          }
        case 'onInterceptedKey':
          if (call.arguments case final Map args) {
            final vk = (args['vk'] as num?)?.toInt();
            if (vk != null) {
              _onInterceptedKey?.call(
                vk,
                args['down'] == true,
                args['alt'] == true,
                args['ctrl'] == true,
                args['shift'] == true,
                args['win'] == true,
                args['forced'] == true,
              );
            }
          }
        default:
          if (_mobileHandler != null && call.arguments is Map) {
            _mobileHandler!(
              call.method,
              Map<String, dynamic>.from(call.arguments as Map),
            );
          }
      }
    });
  }

  static void setMobileEventHandler(
    void Function(String method, Map<String, dynamic> args)? handler,
  ) {
    _mobileHandler = handler;
    _syncMethodCallHandler();
  }

  static void setSessionWindowHandlers({
    VoidCallback? onCloseRequested,
    ValueChanged<bool>? onFullscreenChanged,
  }) {
    _onSessionWindowCloseRequested = onCloseRequested;
    _onSessionFullscreenChanged = onFullscreenChanged;
    _syncMethodCallHandler();
  }

  static void setSessionWindowFocusListener(ValueChanged<bool>? listener) {
    _onSessionWindowFocusChanged = listener;
    _syncMethodCallHandler();
  }

  static void setSessionWindowMaximizedListener(ValueChanged<bool>? listener) {
    _onSessionMaximizedChanged = listener;
    _syncMethodCallHandler();
  }

  static void setNotchBarSelectDisplayListener(ValueChanged<int>? listener) {
    _onNotchBarSelectDisplay = listener;
    _syncMethodCallHandler();
  }

  static void setFileTransferWindowCloseHandler(VoidCallback? handler) {
    _onFileTransferWindowCloseRequested = handler;
    _syncMethodCallHandler();
  }

  static void setPointerLockHandlers({
    void Function(double dx, double dy)? onRelativeMouseDelta,
    ValueChanged<bool>? onPointerLockChanged,
  }) {
    _onRelativeMouseDelta = onRelativeMouseDelta;
    _onPointerLockChanged = onPointerLockChanged;
    _syncMethodCallHandler();
  }

  static void setSystemKeyCaptureHandler(
    void Function(
      int vk,
      bool down,
      bool alt,
      bool ctrl,
      bool shift,
      bool win,
      bool forced,
    )? handler,
  ) {
    _onInterceptedKey = handler;
    _syncMethodCallHandler();
  }

  static Future<Map<String, dynamic>> startMobile() async =>
      await _channel.invokeMapMethod<String, dynamic>('mobileStart') ??
      const {};

  static Future<bool> resumeMobileSignal() async =>
      await _channel.invokeMethod<bool>('mobileResumeSignal') == true;

  static Future<bool> configureMobile(
    String host,
    int port, {
    String caCertPath = '',
  }) async =>
      await _channel.invokeMethod<bool>('mobileConfigure', {
        'host': host,
        'port': port,
        if (caCertPath.isNotEmpty) 'caCertPath': caCertPath,
      }) ==
      true;

  static Future<String?> inspectMobileServerCert(
    String host,
    int port,
  ) async {
    try {
      return await _channel.invokeMethod<String>('mobileInspectServerCert', {
        'host': host,
        'port': port,
      });
    } on MissingPluginException {
      return null;
    } on PlatformException {
      return null;
    }
  }

  static Future<Map<String, dynamic>?> trustMobileServerCert({
    required String host,
    required int port,
    required String sha256Fingerprint,
    required String pem,
  }) async {
    try {
      return await _channel.invokeMapMethod<String, dynamic>(
        'mobileTrustServerCert',
        {
          'host': host,
          'port': port,
          'sha256_fingerprint': sha256Fingerprint,
          'pem': pem,
        },
      );
    } on MissingPluginException {
      return null;
    } on PlatformException catch (e) {
      return {'ok': false, 'error': e.message ?? e.code};
    }
  }

  static Future<bool> clearMobileTrustedServerCert() async {
    try {
      return await _channel.invokeMethod<bool>(
            'mobileClearTrustedServerCert',
          ) ==
          true;
    } on MissingPluginException {
      return false;
    } on PlatformException {
      return false;
    }
  }

  static Future<Map<String, dynamic>?> signMobileAccountBind({
    required String username,
    required String deviceId,
    required int timestamp,
  }) async {
    try {
      final raw = await _channel.invokeMethod<Map<dynamic, dynamic>>(
        'mobileSignAccountBind',
        {'username': username, 'deviceId': deviceId, 'timestamp': timestamp},
      );
      return raw?.map((k, v) => MapEntry(k.toString(), v));
    } on MissingPluginException {
      return null;
    } on PlatformException catch (e) {
      return {'ok': false, 'error': e.message ?? e.code};
    }
  }

  static Future<int> connectMobile({
    required int attempt,
    required String host,
    required int port,
    required String remoteId,
    required String password,
    required bool viewOnly,
    required bool rememberPassword,
    required String connectionMode,
    required int preset,
    required int fps,
    int ipFamily = 0,
    String savedDeviceId = '',
    bool accountTrustOnly = false,
  }) async =>
      (await _channel.invokeMethod<int>('mobileConnect', {
        if (accountTrustOnly) 'accountTrustOnly': true,
        'connectionMode': connectionMode,
        'ipFamily': ipFamily,
        'preset': preset,
        'fps': fps,
        'attempt': attempt,
        'host': host,
        'port': port,
        'remoteId': remoteId,
        'password': password,
        'viewOnly': viewOnly,
        'rememberPassword': rememberPassword,
        if (savedDeviceId.isNotEmpty) 'savedDeviceId': savedDeviceId,
      })) ??
      (throw StateError('No video texture'));

  static Future<bool> setMobileSaveRemotePreviews(bool enabled) async {
    if (!isMobile) return false;
    try {
      return await _channel.invokeMethod<bool>('setSaveRemotePreviews', {
            'enabled': enabled,
          }) ==
          true;
    } on MissingPluginException {
      return false;
    } on PlatformException {
      return false;
    }
  }

  static Future<bool> setMobileRemotePreviewSource(String source) async {
    if (!isMobile) return false;
    try {
      return await _channel.invokeMethod<bool>('setRemotePreviewSource', {
            'source': source,
          }) ==
          true;
    } on MissingPluginException {
      return false;
    } on PlatformException {
      return false;
    }
  }

  static Future<bool> setMobileSkipCloseSessionConfirm(bool enabled) async {
    if (!isMobile) return false;
    try {
      return await _channel.invokeMethod<bool>(
            'setSkipCloseSessionConfirm',
            {'enabled': enabled},
          ) ==
          true;
    } on MissingPluginException {
      return false;
    } on PlatformException {
      return false;
    }
  }

  static Future<String> getMobileDeviceName() async {
    if (!isMobile) return '';
    try {
      return (await _channel.invokeMethod<String>('getDeviceName'))?.trim() ??
          '';
    } on MissingPluginException {
      return '';
    } on PlatformException {
      return '';
    }
  }

  static Future<Uint8List?> takeMobileUpdateFrame(int attempt) =>
      _channel.invokeMethod<Uint8List>('mobileUpdateFrame', {'attempt': attempt});

  static Future<void> disconnectMobile(int attempt) =>
      _channel.invokeMethod<void>('mobileDisconnect', {'attempt': attempt});

  static Future<bool> connectMobileProbe({
    required String connectionMode,
    required int attempt,
    required String host,
    required int port,
    required String remoteId,
    required String password,
    required bool rememberPassword,
  }) async {
    if (!isMobile) return false;
    try {
      return await _channel.invokeMethod<bool>('mobileProbeConnect', {
            'connectionMode': connectionMode,
            'attempt': attempt,
            'host': host,
            'port': port,
            'remoteId': remoteId,
            'password': password,
            'rememberPassword': rememberPassword,
          }) ==
          true;
    } on MissingPluginException {
      return false;
    } on PlatformException {
      return false;
    }
  }

  static Future<void> disconnectMobileProbe(int attempt) async {
    if (!isMobile) return;
    try {
      await _channel.invokeMethod<void>('mobileProbeDisconnect', {
        'attempt': attempt,
      });
    } on MissingPluginException {
      return;
    } on PlatformException {
      return;
    }
  }

  static Future<bool> mobileProbeCommand(
    int attempt,
    String action, [
    Map<String, dynamic> args = const {},
  ]) async {
    if (!isMobile) return false;
    try {
      return await _channel.invokeMethod<bool>('mobileProbeCommand', {
            'attempt': attempt,
            'action': action,
            ...args,
          }) ==
          true;
    } on MissingPluginException {
      return false;
    } on PlatformException {
      return false;
    }
  }

  static Future<void> stopMobile() => _channel.invokeMethod<void>('mobileStop');

  static Future<String?> loadMobileAccountSession() async {
    if (!isMobile) return null;
    try {
      return await _channel.invokeMethod<String>('mobileLoadAccountSession');
    } on MissingPluginException {
      return null;
    }
  }

  static Future<bool> saveMobileAccountSession(String json) async {
    if (!isMobile) return false;
    try {
      return await _channel.invokeMethod<bool>('mobileSaveAccountSession', {
            'json': json,
          }) ??
          false;
    } on MissingPluginException {
      return false;
    }
  }

  static Future<bool> clearMobileAccountSession() async {
    if (!isMobile) return false;
    try {
      return await _channel.invokeMethod<bool>('mobileClearAccountSession') ??
          false;
    } on MissingPluginException {
      return false;
    }
  }

  static Future<bool> mobileCommand(
    int attempt,
    String action, [
    Map<String, dynamic> args = const {},
  ]) async =>
      await _channel.invokeMethod<bool>('mobileCommand', {
        'attempt': attempt,
        'action': action,
        ...args,
      }) ==
      true;

  static Future<bool> requestMicrophonePermission() async =>
      !Platform.isMacOS ||
      await _channel.invokeMethod<bool>('requestMicrophonePermission') == true;

  static Future<int> macSurfaceStatus(int texture, int viewId) =>
      _hdrViewport({'texture': texture, 'viewId': viewId});

  static Future<int> hdrViewport(
    int texture, int x, int y, int width, int height, bool visible, {
    Int32List? panels, int highlights = 100,
  }) => _hdrViewport({
    'texture': texture, 'x': x, 'y': y, 'width': width, 'height': height,
    'visible': visible, 'highlights': highlights, if (panels != null) 'panels': panels,
  });

  static Future<({int? center, int? peak, int? full})?> hdrLevels(int texture) async {
    try {
      final data = await _channel.invokeMethod<Float64List>('hdrLevels', {'texture': texture});
      if (data == null || data.length != 3 || !data.every((n) => n.isFinite)) return null;
      return (
        center: data[0] < 0 ? null : data[0].round(),
        peak: data[1] <= 0 ? null : data[1].round(),
        full: data[2] <= 0 ? null : data[2].round(),
      );
    } on MissingPluginException {
      return null;
    } on PlatformException {
      return null;
    }
  }

  static Future<int> _hdrViewport(Map<String, Object> args) async {
    try {
      return await _channel.invokeMethod<int>('hdrViewport', args) ?? -1;
    } on MissingPluginException {
      return -1;
    } on PlatformException {
      return -1;
    }
  }

  static Future<AgentFrame?> captureRemoteFrame(
    AgentBinding binding, int maxWidth, int maxHeight,
  ) => captureSessionFrame(binding.remote, binding.texture, maxWidth, maxHeight);

  static Future<AgentFrame?> captureSessionFrame(
    String remoteId, int textureId, int maxWidth, int maxHeight,
  ) async {
    if (!(Platform.isMacOS || Platform.isWindows)) return null;
    final data = await _channel.invokeMapMethod<String, dynamic>(
      'captureRemoteFrame',
      {
        'remoteId': remoteId,
        'textureId': textureId,
        'maxWidth': maxWidth,
        'maxHeight': maxHeight,
      },
    );
    if (data case {'bytes': Uint8List jpeg, 'width': int w, 'height': int h}) {
      return (width: w, height: h, bytes: jpeg);
    }
    return null;
  }

  static Future<int?> registerVideoTexture({
    required String remoteId,
    required int coreHandleAddress,
    required int videoCallbackSetterAddress,
  }) async {
    if (!Platform.isMacOS && !Platform.isWindows && !Platform.isLinux) {
      return null;
    }
    return _channel.invokeMethod<int>('registerVideoTexture', {
      'remoteId': remoteId,
      'coreHandleAddress': coreHandleAddress,
      'videoCallbackSetterAddress': videoCallbackSetterAddress,
    });
  }

  static Future<void> unregisterVideoTexture(String remoteId) async {
    if (!Platform.isMacOS && !Platform.isWindows && !Platform.isLinux) return;
    await _channel.invokeMethod<void>('unregisterVideoTexture', {
      'remoteId': remoteId,
    });
  }

  static Future<bool> shellDragView({
    required int coreHandleAddress,
    required int commandAddress,
    required Map<String, Object> request,
    bool forSessionWindow = false,
  }) async {
    try {
      return await _channel.invokeMethod<bool>('shellDragView', {
        'coreHandleAddress': coreHandleAddress,
        'commandAddress': commandAddress,
        'request': jsonEncode(request),
        'forSessionWindow': forSessionWindow,
      }) == true;
    } on MissingPluginException {
      return false;
    } on PlatformException {
      return false;
    }
  }

  static Future<({int width, int height})?> windowDisplayPixels() async {
    final metrics = await windowDisplayMetrics();
    if (metrics == null) return null;
    return (width: metrics.width, height: metrics.height);
  }

  static Future<({int width, int height, int? refreshHz})?>
  windowDisplayMetrics() async {
    try {
      final size = await _channel.invokeMapMethod<String, int>(
        'windowDisplayPixels',
      );
      final width = size?['width'];
      final height = size?['height'];
      if (width == null || height == null || width <= 0 || height <= 0) {
        return null;
      }
      return (width: width, height: height, refreshHz: size?['refreshHz']);
    } on MissingPluginException {
      return null;
    } on PlatformException {
      return null;
    }
  }

  static Future<bool> setPointerLock(bool enabled) async {
    if (isMobile) return false;
    try {
      return await _channel.invokeMethod<bool>('setPointerLock', {
            'enabled': enabled,
          }) ==
          true;
    } on MissingPluginException {
      return false;
    } on PlatformException {
      return false;
    }
  }

  /// Result of the most recent attempt to enable system key capture; null
  /// until the first attempt. False on macOS means Accessibility is not granted.
  static bool? lastSystemKeyCaptureGranted;

  static Future<bool> setSystemKeyCapture(bool enabled) async {
    if (!Platform.isMacOS && !Platform.isWindows) {
      if (enabled) lastSystemKeyCaptureGranted = false;
      return false;
    }
    var ok = false;
    try {
      ok =
          await _channel.invokeMethod<bool>('setSystemKeyCapture', {
            'enabled': enabled,
            'captureFunctionKeys': true,
          }) ==
          true;
    } on MissingPluginException {
      ok = false;
    } on PlatformException {
      ok = false;
    }
    if (enabled) lastSystemKeyCaptureGranted = ok;
    return ok;
  }

  static Future<void> quitApplication() async {
    if (!Platform.isMacOS && !Platform.isWindows) return;
    try {
      await _channel.invokeMethod<void>('quitApplication');
    } on MissingPluginException {
      // Ignore in widget tests / non-host environments.
    } on PlatformException {
      // Ignore in widget tests / non-host environments.
    }
  }

  // The preview can supply a desktop platform and a mock window channel
  // even when its widget tests run on a Linux CI host.
  static bool get _supportsSecondaryViews =>
      defaultTargetPlatform == TargetPlatform.macOS ||
      defaultTargetPlatform == TargetPlatform.windows;

  static Future<int?> openFileTransferWindow({
    required String title,
    double width = 1040,
    double height = 680,
  }) async {
    if (!_supportsSecondaryViews) return null;
    final engineId = PlatformDispatcher.instance.engineId;
    if (defaultTargetPlatform == TargetPlatform.windows && engineId == null) {
      return null;
    }
    try {
      return await _channel.invokeMethod<int>('openFileTransferWindow', {
        if (engineId != null) 'engineId': engineId,
        'title': title,
        'width': width,
        'height': height,
      });
    } on MissingPluginException {
      return null;
    } on PlatformException {
      return null;
    }
  }

  static Future<void> fileTransferTitleGesture({bool zoom = false}) async {
    if (!Platform.isMacOS) return;
    try {
      await _channel.invokeMethod<void>(
        zoom ? 'zoomFileTransferWindow' : 'startFileTransferWindowDrag',
      );
    } on MissingPluginException {
      // Older runners still show their own title bar.
    }
  }

  static Future<bool?> fileTransferWindowAction(int viewId, String action) async {
    if (defaultTargetPlatform != TargetPlatform.windows) return null;
    try {
      return await _channel.invokeMethod<bool>('fileTransferWindowAction', {
        'viewId': viewId,
        'action': action,
      });
    } on MissingPluginException {
      return null;
    } on PlatformException {
      // The view may have closed while a window gesture was in progress.
      return null;
    }
  }

  static Future<void> closeFileTransferWindow() async {
    if (!(Platform.isMacOS || Platform.isWindows)) return;
    try {
      await _channel.invokeMethod<void>('closeFileTransferWindow');
    } on MissingPluginException {
      // Ignore in widget tests / non-host environments.
    } on PlatformException {
      // Ignore in widget tests / non-host environments.
    }
  }

  static Future<void> focusFileTransferWindow() async {
    if (!(Platform.isMacOS || Platform.isWindows)) return;
    try {
      await _channel.invokeMethod<void>('focusFileTransferWindow');
    } on MissingPluginException {
      // Ignore in widget tests / non-host environments.
    } on PlatformException {
      // Ignore in widget tests / non-host environments.
    }
  }

  static Future<Map<String, dynamic>> mobileCheckUpdate() async {
    if (!isMobile) return const {'status': 'failed'};
    try {
      return await _channel.invokeMapMethod<String, dynamic>('mobileCheckUpdate') ??
          const {'status': 'failed'};
    } on MissingPluginException {
      return const {'status': 'failed'};
    } on PlatformException {
      return const {'status': 'failed'};
    }
  }

  static Future<bool> mobileOpenUpdateRelease() async {
    if (!Platform.isIOS) return false;
    try {
      return await _channel.invokeMethod<bool>('mobileOpenUpdateRelease') == true;
    } on MissingPluginException {
      return false;
    } on PlatformException {
      return false;
    }
  }

  static Future<bool> mobileDownloadAndInstallUpdate({
    required String downloadUrl,
    String? checksumUrl,
    required String fileName,
    String? expectedSha256,
  }) async {
    if (!Platform.isAndroid) return false;
    try {
      return await _channel.invokeMethod<bool>(
            'mobileDownloadAndInstallUpdate',
            {
              'downloadUrl': downloadUrl,
              if (checksumUrl != null && checksumUrl.isNotEmpty)
                'checksumUrl': checksumUrl,
              'fileName': fileName,
              if (expectedSha256 != null && expectedSha256.isNotEmpty)
                'expectedSha256': expectedSha256,
            },
          ) ==
          true;
    } on MissingPluginException {
      return false;
    } on PlatformException {
      return false;
    }
  }

  static Future<bool> mobileCancelUpdateDownload() async {
    if (!Platform.isAndroid) return false;
    try {
      return await _channel.invokeMethod<bool>('mobileCancelUpdateDownload') ==
          true;
    } on MissingPluginException {
      return false;
    } on PlatformException {
      return false;
    }
  }

  static Future<bool> mobileInstallPendingUpdate() async {
    if (!Platform.isAndroid) return false;
    try {
      return await _channel.invokeMethod<bool>('mobileInstallPendingUpdate') ==
          true;
    } on MissingPluginException {
      return false;
    } on PlatformException {
      return false;
    }
  }

  static Future<void> setRemoteCursor({
    required bool active,
    required String shape,
    required bool visible,
    String? imageBase64,
    int imageWidth = 0,
    int imageHeight = 0,
    double imageScale = 1.0,
    int hotspotX = 0,
    int hotspotY = 0,
    int imageSeq = 0,
  }) async {
    if (!Platform.isMacOS && !Platform.isWindows) return;
    try {
      await _channel.invokeMethod<void>('setRemoteCursor', {
        'active': active,
        'shape': shape,
        'visible': visible,
        if (active && visible && imageBase64 != null && imageBase64.isNotEmpty)
          'imageBase64': imageBase64,
        'imageWidth': imageWidth,
        'imageHeight': imageHeight,
        'imageScale': imageScale,
        'hotspotX': hotspotX,
        'hotspotY': hotspotY,
        'imageSeq': imageSeq,
      });
    } on MissingPluginException {
      // Older desktop runners use Flutter's MouseRegion cursor.
    } on PlatformException {
      // Ignore if runner or test harness rejects cursor channel calls.
    }
  }

  static Future<double?> trafficLightCenter({
    bool forSessionWindow = false,
  }) async {
    if (!Platform.isMacOS) return null;
    try {
      return await _channel.invokeMethod<double>('trafficLightCenter', {
        'forSessionWindow': forSessionWindow,
      });
    } on MissingPluginException {
      return null;
    }
  }

  static Future<int?> openSessionWindow({
    required String title,
    bool independentIcon = false,
    double width = 1120,
    double height = 700,
    double? x,
    double? y,
  }) async {
    if (!_supportsSecondaryViews && defaultTargetPlatform != TargetPlatform.linux) return null;
    final engineId = PlatformDispatcher.instance.engineId;
    if (defaultTargetPlatform == TargetPlatform.windows && engineId == null) {
      return null;
    }
    try {
      return await _channel.invokeMethod<int>('openSessionWindow', {
        if (engineId != null) 'engineId': engineId,
        'title': title,
        'independentIcon': independentIcon,
        'width': width,
        'height': height,
        if (x != null) 'x': x,
        if (y != null) 'y': y,
      });
    } on MissingPluginException {
      return null;
    }
  }

  static Future<void> setSessionIcon(int viewId, Uint8List png) async {
    try {
      await _channel.invokeMethod<void>('setSessionIcon', {
        'viewId': viewId, 'png': png,
      });
    } on MissingPluginException {
      // Older desktop hosts keep the original app icon.
    }
  }

  static Future<void> setVideoSource({
    required String remoteId, required int textureId,
    required bool android, required int fps,
  }) async {
    if (!Platform.isMacOS) return;
    try {
      await _channel.invokeMethod<void>('setVideoSource', {
        'remoteId': remoteId, 'textureId': textureId,
        'android': android, 'fps': fps,
      });
    } on MissingPluginException {
      // Older hosts keep the desktop pacing policy.
    } on PlatformException {
      // Never interrupt a running session for an optional scheduling hint.
    }
  }

  static Future<void> setSessionWindowTitle(String title) async {
    if (!(Platform.isMacOS || Platform.isWindows || Platform.isLinux)) return;
    try {
      await _channel.invokeMethod<void>('setSessionWindowTitle', {
        'title': title,
      });
    } on MissingPluginException {
      // Ignore in widget tests / older hosts.
    }
  }

  static Future<Map<String, dynamic>?> mobileLocalState() async {
    if (!(Platform.isAndroid || Platform.isIOS)) return null;
    try {
      final raw = await _channel.invokeMethod<Map<Object?, Object?>>(
        'mobileLocalState',
      );
      if (raw == null) return null;
      return raw.map((k, v) => MapEntry(k.toString(), v));
    } on MissingPluginException {
      return null;
    } on PlatformException {
      return null;
    }
  }


  static Future<void> closeSessionWindow() async {
    if (!(Platform.isMacOS || Platform.isWindows || Platform.isLinux)) return;
    try {
      await _channel.invokeMethod<void>('closeSessionWindow');
    } on MissingPluginException {
      // Ignore in widget tests / non-host environments.
    }
  }

  static Future<void> focusSessionWindow() async {
    if (!(Platform.isMacOS || Platform.isWindows || Platform.isLinux)) return;
    try {
      await _channel.invokeMethod<void>('focusSessionWindow');
    } on MissingPluginException {
      // Ignore in widget tests / non-host environments.
    }
  }

  static Future<void> setSessionFullscreen(bool enabled) async {
    if (!(Platform.isMacOS || Platform.isWindows || Platform.isLinux)) return;
    try {
      await _channel.invokeMethod<void>('setSessionFullscreen', {
        'enabled': enabled,
      });
    } on MissingPluginException {
      // Ignore in widget tests / non-host environments.
    }
  }

  static Future<void> updateFullscreenNotchBar(
    Map<String, dynamic> payload,
  ) async {
    if (!Platform.isMacOS) return;
    try {
      await _channel.invokeMethod<void>('updateFullscreenNotchBar', payload);
    } on MissingPluginException {
      // Ignore in widget tests / non-host environments.
    }
  }

  static Future<void> startSessionWindowDrag() async {
    if (!(Platform.isMacOS || Platform.isWindows)) return;
    try {
      await _channel.invokeMethod<void>('startSessionWindowDrag');
    } on MissingPluginException {
      // Ignore in widget tests / non-host environments.
    }
  }

  static Future<void> zoomSessionWindow() async {
    if (!(Platform.isMacOS || Platform.isWindows)) return;
    try {
      await _channel.invokeMethod<void>('zoomSessionWindow');
    } on MissingPluginException {
      // Ignore in widget tests / non-host environments.
    }
  }

  static Future<void> minimizeSessionWindow() async {
    if (!Platform.isWindows) return;
    try {
      await _channel.invokeMethod<void>('minimizeSessionWindow');
    } on MissingPluginException {
      // Ignore in widget tests / non-host environments.
    }
  }

  static Future<void> toggleMaximizeSessionWindow() async {
    if (!(Platform.isMacOS || Platform.isWindows)) return;
    try {
      await _channel.invokeMethod<void>('toggleMaximizeSessionWindow');
    } on MissingPluginException {
      // Ignore in widget tests / non-host environments.
    }
  }

  static Future<bool> isSessionWindowMaximized() async {
    if (!Platform.isWindows) return false;
    try {
      return await _channel.invokeMethod<bool>('isSessionWindowMaximized') ??
          false;
    } on MissingPluginException {
      return false;
    }
  }

  static Future<void> startMainWindowDrag() async {
    if (!Platform.isMacOS) return;
    try {
      await _channel.invokeMethod<void>('startMainWindowDrag');
    } on MissingPluginException {
      // Ignore in widget tests / non-host environments.
    }
  }

  static Future<void> zoomMainWindow() async {
    if (!Platform.isMacOS) return;
    try {
      await _channel.invokeMethod<void>('zoomMainWindow');
    } on MissingPluginException {
      // Ignore in widget tests / non-host environments.
    }
  }

  static Future<void> setCloseToTray(bool enabled) async {
    if (!Platform.isMacOS) return;
    try {
      await _channel.invokeMethod<void>('setCloseToTray', {'enabled': enabled});
    } on MissingPluginException {
      // Ignore in tests or older hosts.
    }
  }

  static Future<({double x, double y, double width, double height})?>
      getSessionWindowFrame() async {
    if (!(Platform.isMacOS || Platform.isWindows)) return null;
    try {
      final raw = await _channel.invokeMethod<Map<Object?, Object?>>(
        'getSessionWindowFrame',
      );
      if (raw == null) return null;
      final x = (raw['x'] as num?)?.toDouble();
      final y = (raw['y'] as num?)?.toDouble();
      final w = (raw['width'] as num?)?.toDouble();
      final h = (raw['height'] as num?)?.toDouble();
      if (x == null || y == null || w == null || h == null || w < 200 || h < 150) {
        return null;
      }
      return (x: x, y: y, width: w, height: h);
    } on MissingPluginException {
      return null;
    } on PlatformException {
      return null;
    }
  }

  static Future<bool> setSessionWindowFrame({
    required double x,
    required double y,
    required double width,
    required double height,
  }) async {
    if (!(Platform.isMacOS || Platform.isWindows)) return false;
    try {
      return await _channel.invokeMethod<bool>('setSessionWindowFrame', {
            'x': x,
            'y': y,
            'width': width,
            'height': height,
          }) ??
          false;
    } on MissingPluginException {
      return false;
    } on PlatformException {
      return false;
    }
  }

  static Future<void> setMainFullscreen(bool enabled) async {
    if (!Platform.isMacOS) return;
    try {
      await _channel.invokeMethod<void>('setMainFullscreen', {
        'enabled': enabled,
      });
    } on MissingPluginException {
      // Ignore in widget tests / non-host environments.
    }
  }

  static Future<void> setSmallWindowMode({
    required bool enabled,
    required double opacity,
  }) async {
    try {
      await _channel.invokeMethod<void>('setSmallWindowMode', {
        'enabled': enabled,
        'opacity': opacity.clamp(0.3, 1.0),
      });
    } on MissingPluginException {
      // Ignore in widget tests / non-host environments.
    }
  }

  static Future<void> setSessionAspect({
    required double aspect, required double chrome, required bool locked,
  }) async {
    if (!Platform.isMacOS && !Platform.isWindows) return;
    try {
      await _channel.invokeMethod<void>('setSessionAspect', {
        'aspect': aspect, 'chrome': chrome, 'locked': locked,
      });
    } on MissingPluginException {
      // Older desktop runners do not constrain interactive resizing.
    }
  }

  static Future<void> fitWindowToRemoteAspect({
    required int videoWidth,
    required int videoHeight,
    required double topChromeHeight,
    bool saveRestoreFrame = true,
    bool nativeSize = false,
  }) async {
    if (!(Platform.isMacOS || Platform.isWindows)) return;
    try {
      await _channel.invokeMethod<void>('fitWindowToRemoteAspect', {
        'videoWidth': videoWidth,
        'videoHeight': videoHeight,
        'topChromeHeight': topChromeHeight,
        'saveRestoreFrame': saveRestoreFrame,
        'nativeSize': nativeSize,
      });
    } on MissingPluginException {
      // Ignore in widget tests / non-host environments.
    }
  }

  static Future<void> restorePreSessionWindowFrame() async {
    if (!(Platform.isMacOS || Platform.isWindows)) return;
    try {
      await _channel.invokeMethod<void>('restorePreSessionWindowFrame');
    } on MissingPluginException {
      // Ignore in widget tests / non-host environments.
    }
  }
}

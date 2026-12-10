import 'dart:convert';
import 'dart:io';

import 'package:flutter/services.dart';

class FarlinkNativeBridge {
  static const _channel = MethodChannel('cn.farlink.app/native');
  static int _nextShellToken = 0;
  static int allocateShellToken() => ++_nextShellToken;

  static bool get isMobile => Platform.isAndroid || Platform.isIOS;

  static void setMobileEventHandler(
    void Function(String method, Map<String, dynamic> args)? handler,
  ) {
    _channel.setMethodCallHandler(
      handler == null
          ? null
          : (call) async {
              if (call.arguments case final Map args) {
                handler(call.method, Map<String, dynamic>.from(args));
              }
            },
    );
  }

  static Future<Map<String, dynamic>> startMobile() async =>
      await _channel.invokeMapMethod<String, dynamic>('mobileStart') ??
      const {};

  static Future<bool> configureMobile(String host, int port) async =>
      await _channel.invokeMethod<bool>('mobileConfigure', {
        'host': host,
        'port': port,
      }) ==
      true;

  static Future<int> connectMobile({
    required int attempt,
    required String host,
    required int port,
    required String remoteId,
    required String password,
    required bool viewOnly,
    required bool rememberPassword,
  }) async =>
      (await _channel.invokeMethod<int>('mobileConnect', {
        'attempt': attempt,
        'host': host,
        'port': port,
        'remoteId': remoteId,
        'password': password,
        'viewOnly': viewOnly,
        'rememberPassword': rememberPassword,
      })) ??
      (throw StateError('No video texture'));

  static Future<void> disconnectMobile(int attempt) =>
      _channel.invokeMethod<void>('mobileDisconnect', {'attempt': attempt});

  static Future<void> stopMobile() => _channel.invokeMethod<void>('mobileStop');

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

  static Future<int?> registerVideoTexture({
    required String remoteId,
    required int coreHandleAddress,
    required int videoCallbackSetterAddress,
  }) async {
    if (!Platform.isMacOS && !Platform.isWindows) return null;
    return _channel.invokeMethod<int>('registerVideoTexture', {
      'remoteId': remoteId,
      'coreHandleAddress': coreHandleAddress,
      'videoCallbackSetterAddress': videoCallbackSetterAddress,
    });
  }

  static Future<void> unregisterVideoTexture(String remoteId) async {
    if (!Platform.isMacOS && !Platform.isWindows) return;
    await _channel.invokeMethod<void>('unregisterVideoTexture', {
      'remoteId': remoteId,
    });
  }

  static Future<bool> shellDragView({
    required int coreHandleAddress,
    required int commandAddress,
    required Map<String, Object> request,
  }) async {
    try {
      return await _channel.invokeMethod<bool>('shellDragView', {
        'coreHandleAddress': coreHandleAddress,
        'commandAddress': commandAddress,
        'request': jsonEncode(request),
      }) == true;
    } on MissingPluginException {
      return false;
    } on PlatformException {
      return false;
    }
  }

  static Future<({int width, int height})?> windowDisplayPixels() async {
    try {
      final size = await _channel.invokeMapMethod<String, int>('windowDisplayPixels');
      final width = size?['width'];
      final height = size?['height'];
      if (width == null || height == null || width <= 0 || height <= 0) return null;
      return (width: width, height: height);
    } on MissingPluginException {
      return null;
    } on PlatformException {
      return null;
    }
  }

  static Future<double?> trafficLightCenter() async {
    if (!Platform.isMacOS) return null;
    try {
      return await _channel.invokeMethod<double>('trafficLightCenter');
    } on MissingPluginException {
      return null;
    }
  }

  static Future<void> setSmallWindowMode({
    required bool enabled,
    required double opacity,
  }) => _channel.invokeMethod<void>('setSmallWindowMode', {
    'enabled': enabled,
    'opacity': opacity.clamp(0.3, 1.0),
  });
}

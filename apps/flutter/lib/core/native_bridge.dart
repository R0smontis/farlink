import 'dart:io';

import 'package:flutter/services.dart';

class FarlinkNativeBridge {
  static const _channel = MethodChannel('cn.farlink.app/native');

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

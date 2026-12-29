import 'dart:async';

import 'package:flutter/services.dart';

/// One public status stream for the home cards and the connection recorder.
/// Only direct requests to the native credential method can reveal a password.
abstract final class AndroidHostEvents {
  static const channel = MethodChannel('cn.farlink.app/host');
  static Stream<Map<String, dynamic>> get changes => _events.stream;
  static final StreamController<Map<String, dynamic>> _events =
      StreamController.broadcast(
        sync: true,
        onListen: () {
          channel.setMethodCallHandler((call) async {
            if (call.method != 'changed') throw MissingPluginException();
            final data = call.arguments;
            if (data is Map) {
              _events.add(Map<String, dynamic>.unmodifiable(data));
            }
          });
        },
        onCancel: () => channel.setMethodCallHandler(null),
      );
}

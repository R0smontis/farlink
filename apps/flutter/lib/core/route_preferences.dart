import 'dart:convert';

import 'farlink_models.dart';

const routeNames = {'lan': '局域网', 'direct': 'P2P', 'relay': '中继'};
const routeFrameRates = [30, 60, 90, 120, 144];
const presetBitrates = [60000000, 30000000, 16000000, 6000000, 3000000];

typedef ConnectionPreference = ({String mode, String address, int port});

class RouteQuality {
  const RouteQuality(this.preset, this.fps, {this.customBps});
  final int preset;
  final int fps;
  final int? customBps;
  int get bitrate => customBps ?? presetBitrates[preset];

  Map<String, int> toJson() => {
    'preset': preset, 'fps': fps, if (customBps != null) 'bps': customBps!,
  };

  static RouteQuality? parse(Object? raw) {
    if (raw case {'preset': final int preset, 'fps': final int fps}) {
      if (preset < 0 || preset >= presetBitrates.length || !routeFrameRates.contains(fps)) return null;
      final bps = (raw as Map)['bps'];
      return RouteQuality(preset, fps, customBps: bps is int && bps > 0 && bps <= 500000000 ? bps : null);
    }
    return null;
  }
}

// Device IDs are scoped to the signaling service. LAN-only records use a
// stable LAN identity or endpoint, never the ephemeral lan/<attempt> key.
class RoutePreferences {
  final _devices = <String, Map<String, dynamic>>{};

  static String key(LocalDeviceState local, String id) =>
      jsonEncode([local.serverHost.toLowerCase(), local.serverPort, id]);

  Map<String, dynamic> toJson() => _devices;

  void load(Object? raw) {
    if (raw is! Map) return;
    for (final entry in raw.entries) {
      if (entry.key is String && entry.value is Map<String, dynamic>) {
        _devices[entry.key] = entry.value;
      }
    }
  }

  ConnectionPreference? connection(String key) {
    if (_devices[key] case {'mode': final String mode, 'address': final String address, 'port': final int port}) {
      if (const {'auto', 'direct', 'p2p', 'relay'}.contains(mode) && port > 0 && port <= 65535) {
        return (mode: mode, address: address, port: port);
      }
    }
    return null;
  }

  void setConnection(String key, ConnectionPreference value) {
    (_devices[key] ??= {}).addAll({'mode': value.mode, 'address': value.address, 'port': value.port});
  }

  RouteQuality quality(String key, String route, RouteQuality fallback) =>
      RouteQuality.parse(_devices[key]?[route]) ??
      (route == 'relay' ? const RouteQuality(4, 30) : fallback);

  void save(String key, String route, RouteQuality value) {
    (_devices[key] ??= {})[route] = value.toJson();
  }
}

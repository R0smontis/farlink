import 'dart:convert';

import 'farlink_models.dart';

const routeNames = {'lan': '局域网', 'direct': 'P2P', 'relay': '中继'};
const routeFrameRates = [30, 60, 90, 120, 144];
const presetBitrates = [60000000, 30000000, 14000000, 8000000, 1000000];
const presetNames = ['原画+', '原画', '超清', '高清', '标清'];
const presetSizes = ['原生', '原生', '2560 × 1440', '1920 × 1080', '1280 × 720'];
String presetLabel(int preset) => preset >= 0 && preset < presetNames.length ? presetNames[preset] : '自动';
const ipFamilyLabels = {0: '自动', 4: 'IPv4', 6: 'IPv6'};
bool matchesIpFamily(String endpoint, int family) {
  if (family == 0) return true;
  // Direct endpoints are numeric IPs, optionally bracketed or with IPv4:port.
  final ip = endpoint.trim();
  final ipv6 = ip.startsWith('[') || ip.indexOf(':') != ip.lastIndexOf(':');
  return family == (ipv6 ? 6 : 4);
}
typedef VideoSize = (int, int);
const nativeVideoSize = (0, 0);
const customVideoSizes = <VideoSize, String>{
  nativeVideoSize: '原生',
  (3840, 2160): '4K',
  (2560, 1440): '2K',
  (1920, 1080): '1080p',
  (1280, 720): '720p',
};
bool validVideoSize(VideoSize size) => size == nativeVideoSize ||
    (size.$1 >= 2 && size.$1 <= 16384 && size.$1.isEven &&
     size.$2 >= 2 && size.$2 <= 16384 && size.$2.isEven);
String videoSizeLabel(VideoSize size) => size == nativeVideoSize
    ? '原生分辨率' : '${size.$1} × ${size.$2}';

typedef ConnectionPreference = ({String mode, String address, int port});

class RouteQuality {
  const RouteQuality(this.preset, this.fps, {this.customBps, this.hdr,
      this.trueColor, this.size = nativeVideoSize});
  final int preset;
  final int fps;
  final int? customBps;
  final VideoSize size;
  // Missing in legacy profiles. Don't overwrite negotiated session defaults.
  final bool? hdr;
  final bool? trueColor;
  RouteQuality withHdr(bool? value) => RouteQuality(preset, fps, customBps: customBps,
      hdr: value, trueColor: value == true ? true : trueColor, size: size);
  RouteQuality withColor(bool value) => RouteQuality(preset, fps, customBps: customBps,
      hdr: value ? hdr : false, trueColor: value, size: size);
  RouteQuality withFps(int value) => RouteQuality(preset, value, customBps: customBps,
      hdr: hdr, trueColor: trueColor, size: size);
  RouteQuality withPreset(int value) => RouteQuality(value, fps, hdr: hdr, trueColor: trueColor);
  RouteQuality custom(int bps, VideoSize resolution) => RouteQuality(preset, fps,
      customBps: bps, hdr: hdr, trueColor: trueColor, size: resolution);
  int get bitrate => customBps ?? presetBitrates[preset];

  Map<String, Object> toJson() => {
    'preset': preset, 'fps': fps, if (customBps != null) 'bps': customBps!,
    if (hdr != null) 'hdr': hdr!,
    if (trueColor != null) 'true_color': trueColor!,
    if (customBps != null && size != nativeVideoSize) ...{'width': size.$1, 'height': size.$2},
  };

  static RouteQuality? parse(Object? raw) {
    if (raw case {'preset': final int preset, 'fps': final int fps}) {
      if (preset < 0 || preset >= presetBitrates.length || fps < 15 || fps > 240) return null;
      final bps = (raw as Map)['bps'];
      final hdr = raw['hdr'];
      final color = raw['true_color'];
      final size = switch (raw) {
        {'width': final int w, 'height': final int h} => (w, h),
        _ => nativeVideoSize,
      };
      final custom = bps is int && bps >= 1000000 && bps <= 500000000 && bps % 1000000 == 0;
      return RouteQuality(preset, fps,
          hdr: hdr is bool ? hdr : null,
          trueColor: hdr == true ? true : color is bool ? color : null,
          size: custom && validVideoSize(size) ? size : nativeVideoSize,
          customBps: custom ? bps : null);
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

  int ipFamily(String key) => switch (_devices[key]?['ip_family']) {
    4 => 4, 6 => 6, _ => 0,
  };

  void setIpFamily(String key, int family) {
    if (ipFamilyLabels.containsKey(family)) (_devices[key] ??= {})['ip_family'] = family;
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

  RouteQuality? savedQuality(String key, String route) =>
      RouteQuality.parse(_devices[key]?[route]);

  void setColor(String key, String route, bool enabled) {
    (_devices[key] ??= {})['color_$route'] = enabled;
  }

  RouteQuality quality(String key, String route, RouteQuality fallback) {
    final quality = savedQuality(key, route);
    if (quality != null) return quality;
    final base = route == 'relay' ? const RouteQuality(4, 30) : fallback;
    final color = _devices[key]?['color_$route'];
    if (color is! bool) return base;
    return RouteQuality(base.preset, base.fps, customBps: base.customBps,
        size: base.size, hdr: base.hdr == true && !color ? false : base.hdr, trueColor: color);
  }

  void save(String key, String route, RouteQuality value) {
    (_devices[key] ??= {})[route] = value.toJson();
    _devices[key]!.remove('color_$route');
  }
}

import 'dart:convert';
import 'dart:io';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/farlink_models.dart';
import 'package:farlink_app/core/route_preferences.dart';
import 'package:flutter_test/flutter_test.dart';

void main() {
  const fallback = RouteQuality(1, 60);

  test(
    'all five presets reset custom bounds without changing cadence or color',
    () {
      expect(presetNames.reversed, ['标清', '高清', '超清', '原画', '原画+']);
      expect(presetSizes.reversed, [
        '1280 × 720',
        '1920 × 1080',
        '2560 × 1440',
        '原生',
        '原生',
      ]);
      for (final (i, mbps) in [60, 30, 14, 8, 1].indexed) {
        final tier = fallback
            .withColor(false)
            .withFps(73)
            .custom(77000000, (3440, 1440))
            .withPreset(i);
        expect(
          (tier.bitrate, tier.fps, tier.size, tier.trueColor),
          (mbps * 1000000, 73, nativeVideoSize, false),
        );
        expect(tier.customBps, isNull);
      }
    },
  );

  test('IPv4/IPv6 apply to an individual peer under the selected service', () {
    const a = LocalDeviceState(serverHost: 'EXAMPLE.org', serverPort: 8443);
    const same = LocalDeviceState(serverHost: 'example.org', serverPort: 8443);
    const b = LocalDeviceState(serverHost: 'example.org', serverPort: 8444);
    final key = RoutePreferences.key(a, 'a');
    final prefs = RoutePreferences();
    prefs.setIpFamily(key, 6);
    prefs.setIpFamily(key, 5);
    expect(prefs.ipFamily(RoutePreferences.key(same, 'a')), 6);
    expect(prefs.ipFamily(RoutePreferences.key(a, 'b')), 0);
    expect(prefs.ipFamily(RoutePreferences.key(b, 'a')), 0);
    for (final host in ['fe80::1%en0', '[2001:db8::1]:52888', '::1']) {
      expect(matchesIpFamily(host, 6), isTrue);
      expect(matchesIpFamily(host, 4), isFalse);
    }
    expect(matchesIpFamily('192.0.2.24:52888', 4), isTrue);
    expect(matchesIpFamily('192.0.2.24', 6), isFalse);
    expect(matchesIpFamily('192.0.2.24', 0), isTrue);
  });

  test(
    'reload preserves per-route caps, orientation and IP preference',
    () async {
      final directory = await Directory.systemTemp.createTemp(
        'farlink-route-test',
      );
      addTearDown(() => directory.delete(recursive: true));
      final file = File('${directory.path}/prefs.json');
      FarlinkController create() =>
          FarlinkController(autoStartCore: false, localUiPrefsForTesting: file);
      const peer = DeviceEntry(id: 'peer', displayName: 'Device');
      const other = DeviceEntry(id: 'other', displayName: 'Device');
      final controller = create();
      controller.setDeviceIpFamily(peer, 4);
      controller.saveRouteProfiles(peer, {
        'lan': fallback
            .custom(78000000, (2560, 1440))
            .withFps(165)
            .withColor(true),
        'direct': fallback.withColor(false).withFps(24),
        'relay': const RouteQuality(4, 30),
      });
      controller.dispose();
      expect(
        jsonDecode(await file.readAsString())['route_preferences'],
        isNotEmpty,
      );
      final restored = create();
      addTearDown(restored.dispose);
      final lan = restored.deviceQuality(peer, 'lan');
      final direct = restored.deviceQuality(peer, 'direct');
      expect(
        (lan.fps, lan.size, lan.customBps, lan.trueColor),
        (165, (2560, 1440), 78000000, true),
      );
      expect(
        (
          direct.fps,
          direct.size,
          direct.customBps,
          direct.trueColor,
          direct.hdr,
        ),
        (24, nativeVideoSize, null, false, false),
      );
      expect(restored.deviceQuality(peer, 'relay').bitrate, 1000000);
      expect(restored.deviceIpFamily(peer), 4);
      expect(restored.deviceIpFamily(other), 0);
    },
  );

  test('old or corrupt profiles preserve valid fields and safe limits', () {
    final old = RouteQuality.parse({'preset': 3, 'fps': 60})!;
    expect(
      (old.bitrate, old.size, old.trueColor),
      (8000000, nativeVideoSize, null),
    );
    for (final bad in [0, 14, 241, 999]) {
      expect(RouteQuality.parse({'preset': 0, 'fps': bad}), isNull);
    }
    for (final size in [
      (0, 1080),
      (1, 1),
      (1921, 1080),
      (32768, 2160),
      (-1, 540),
    ]) {
      final value = RouteQuality.parse({
        'preset': 2,
        'fps': 240,
        'bps': 500000000,
        'width': size.$1,
        'height': size.$2,
        'hdr': true,
        'true_color': false,
      })!;
      expect(
        (value.size, value.bitrate, value.trueColor),
        (nativeVideoSize, 500000000, true),
      );
    }
    expect(
      RouteQuality.parse({'preset': 1, 'fps': 15, 'bps': 501000000})!.customBps,
      isNull,
    );
    expect(fallback.withHdr(true).withColor(false).hdr, isFalse);
  });
}

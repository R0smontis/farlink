import 'dart:io';
import 'dart:ui' as ui;

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/native_bridge.dart';
import 'package:farlink_app/core/session_icon.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

void main() {
  testWidgets(
    'independent icon keeps the Farlink logo and uses the matching badge',
    (tester) async {
      expect(sessionBadge('Windows'), 'win');
      expect(sessionBadge('darwin'), 'macos');
      expect(sessionBadge('unknown'), isNull);
      expect(await sessionIconPng('../../bad'), isEmpty);
      await tester.runAsync(() async {
        final distinct = <String>{};
        final base = <String>{};
        final badges = <String>{};
        for (final name in [
          'android',
          'win',
          'macos',
          'ios',
          'linux',
          'harmony',
          'tv',
        ]) {
          final bytes = await sessionIconPng(name);
          expect(bytes.length, lessThan(256 * 1024));
          final codec = await ui.instantiateImageCodec(bytes);
          final image = (await codec.getNextFrame()).image;
          expect(image.width, 256);
          expect(image.height, 256);
          final rgba = (await image.toByteData())!.buffer.asUint8List();
          distinct.add(bytes.toString());
          base.add(rgba.sublist(0, 256 * 135 * 4).toString());
          badges.add(rgba.sublist(256 * 165 * 4).toString());
          image.dispose();
          codec.dispose();
        }
        expect(distinct, hasLength(7));
        expect(base, hasLength(1));
        expect(badges, hasLength(7));
      });
    },
  );
  test(
    'session icon defaults to shared and survives restarts independently of tray',
    () {
      final dir = Directory.systemTemp.createTempSync('farlink-session-icon');
      addTearDown(() => dir.deleteSync(recursive: true));
      final path = File('${dir.path}/ui.json');
      final provider = farlinkControllerProvider;
      ProviderContainer create() => ProviderContainer(
        overrides: [
          provider.overrideWith(
            (_) => FarlinkController(
              autoStartCore: false,
              localUiPrefsForTesting: path,
            ),
          ),
        ],
      );
      final first = create();
      expect(first.read(provider).independentSessionIcon, isFalse);
      first.read(provider.notifier).setIndependentSessionIcon(true);
      first.dispose();
      final next = create();
      expect(next.read(provider).independentSessionIcon, isTrue);
      expect(next.read(provider).closeToTray, isTrue);
      next.read(provider.notifier).setIndependentSessionIcon(false);
      next.dispose();
      final restored = create();
      expect(restored.read(provider).independentSessionIcon, isFalse);
      restored.dispose();
    },
  );
  testWidgets(
    'each session explicitly supplies the selected grouping to native code',
    (tester) async {
      const channel = MethodChannel('cn.farlink.app/native');
      final binding = tester.binding.defaultBinaryMessenger;
      final calls = <Object?>[];
      binding.setMockMethodCallHandler(channel, (call) async {
        if (call.method != 'openSessionWindow') return null;
        calls.add(call.arguments['independentIcon']);
        return 23;
      });
      addTearDown(() => binding.setMockMethodCallHandler(channel, null));
      expect(await FarlinkNativeBridge.openSessionWindow(title: 'shared'), 23);
      expect(
        await FarlinkNativeBridge.openSessionWindow(
          title: 'separate',
          independentIcon: true,
        ),
        23,
      );
      expect(calls, [false, true]);
    },
    variant: TargetPlatformVariant({
      TargetPlatform.macOS,
      TargetPlatform.linux,
    }),
  );
}

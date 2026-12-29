import 'dart:io';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/core/native_bridge.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

void main() {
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

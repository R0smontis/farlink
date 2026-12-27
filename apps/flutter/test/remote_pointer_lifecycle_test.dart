import 'dart:async';

import 'package:farlink_app/core/farlink_controller.dart';
import 'package:farlink_app/main.dart';
import 'package:flutter/gestures.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';

const _channel = MethodChannel('cn.farlink.app/native');
const _reusedTexture = 51;

class _Mobile {
  _Mobile(this.tester) {
    tester.binding.defaultBinaryMessenger.setMockMethodCallHandler(_channel, (
      call,
    ) async {
      switch (call.method) {
        case 'mobileStart':
          return {'host': 'signal.example.test', 'port': 443};
        case 'mobileConnect':
          attempt = call.arguments['attempt'] as int;
          return _reusedTexture;
        case 'mobileCommand':
          final args = call.arguments as Map;
          commands.add((
            args['attempt'] as int,
            args['action'] as String,
            args['flag'] as int?,
          ));
          return true;
        case 'mobileDisconnect':
          disconnected.add(call.arguments['attempt'] as int);
          return null;
        case 'mobileStop':
          return null;
        default:
          throw StateError('Unexpected native call: ${call.method}');
      }
    });
    addTearDown(
      () => tester.binding.defaultBinaryMessenger.setMockMethodCallHandler(
        _channel,
        null,
      ),
    );
    controller = FarlinkController(mobilePlatformForTesting: 'android');
  }

  final WidgetTester tester;
  late final FarlinkController controller;
  final commands = <(int, String, int?)>[];
  final disconnected = <int>[];
  var attempt = 0;

  Future<void> mount() async {
    tester.view.physicalSize = const Size(900, 700);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.reset);
    await tester.pumpWidget(
      ProviderScope(
        overrides: [farlinkControllerProvider.overrideWith((_) => controller)],
        child: const FarlinkApp(),
      ),
    );
    await tester.pumpAndSettle();
  }

  Future<void> connect(String id, {bool viewOnly = false}) async {
    await controller.connectById(
      remoteId: id,
      password: 'demo',
      viewOnly: viewOnly,
    );
    await notice({'status': 'connected', 'width': 1280, 'height': 720});
  }

  Future<void> notice(Map<String, Object?> fields) async {
    final codec = _channel.codec;
    final reply = await tester.binding.defaultBinaryMessenger
        .handlePlatformMessage(
          _channel.name,
          codec.encodeMethodCall(
            MethodCall('mobileSession', {'attempt': attempt, ...fields}),
          ),
          null,
        );
    if (reply != null) codec.decodeEnvelope(reply);
  }

  Future<void> watchOnly(bool enabled) async {
    final completed = Completer<void>();
    final remove = controller.addListener((state) {
      if (state.activeSession?.watchOnly == enabled && !completed.isCompleted) {
        completed.complete();
      }
    }, fireImmediately: false);
    controller.setWatchOnly(enabled);
    await completed.future;
    remove();
  }

  Offset get center => tester.getCenter(find.byType(Texture));

  Future<void> send(PointerEvent event) => tester.sendEventToBinding(event);
}

void main() {
  for (final nextPeer in ['second-peer', 'first-peer']) {
    testWidgets(
      'held touch cannot reach $nextPeer when its texture ID is reused',
      (tester) async {
        final mobile = _Mobile(tester);
        await mobile.mount();
        await mobile.connect('first-peer');
        await tester.pumpAndSettle();
        // Exercise immediate remote drags once the transient rail has hidden.
        await tester.pump(const Duration(seconds: 4));
        await tester.pumpAndSettle();
        final first = mobile.attempt;
        final center = mobile.center;
        final oldTouch = TestPointer(41, PointerDeviceKind.touch);
        final newTouch = TestPointer(42, PointerDeviceKind.touch);
        final mouse = TestPointer(43, PointerDeviceKind.mouse);
        await mobile.send(oldTouch.down(center));
        await tester.pump(const Duration(milliseconds: 60));
        await mobile.send(oldTouch.move(center + const Offset(3, 0)));

        // Complete both controller transitions without drawing an intermediate
        // frame. Native reuses the same Texture ID for the replacement attempt.
        await mobile.controller.disconnectActiveSession();
        await mobile.connect(nextPeer);
        final second = mobile.attempt;
        expect(second, greaterThan(first));
        await mobile.send(oldTouch.move(center + const Offset(5, 0)));
        await mobile.send(mouse.hover(center));
        final beforeReplacementPaint = List.of(mobile.commands);

        await tester.pumpAndSettle();
        expect(
          tester.widget<Texture>(find.byType(Texture)).textureId,
          _reusedTexture,
        );
        await mobile.send(oldTouch.move(mobile.center + const Offset(7, 0)));
        final afterReplacementPaint = List.of(mobile.commands);
        // Hover re-hit-tests the new surface; it isn't an old captured drag.
        await mobile.send(mouse.hover(mobile.center));
        await mobile.send(newTouch.down(mobile.center));
        await mobile.send(oldTouch.up());
        await mobile.send(newTouch.move(mobile.center + const Offset(8, 0)));
        await mobile.send(newTouch.up());

        final old = [
          (first, 'mouse', 1),
          (first, 'mouse', 0),
          (first, 'releaseInput', null),
        ];
        expect(mobile.disconnected, [first]);
        expect(beforeReplacementPaint, old);
        expect(afterReplacementPaint, old);
        expect(mobile.commands, [
          ...old,
          (second, 'mouse', 0),
          (second, 'mouse', 1),
          (second, 'mouse', 0),
          (second, 'mouse', 2),
        ]);
      },
    );
  }

  testWidgets('watch-only releases held side buttons and drops late ups', (
    tester,
  ) async {
    final mobile = _Mobile(tester);
    await mobile.mount();
    await mobile.connect('peer');
    await tester.pumpAndSettle();
    final attempt = mobile.attempt;
    final mouse = TestPointer(55, PointerDeviceKind.mouse);
    await mobile.send(mouse.down(mobile.center, buttons: kBackMouseButton));
    await mobile.watchOnly(true);
    await mobile.watchOnly(false);
    await tester.pumpAndSettle();
    await mobile.send(mouse.up());
    await mobile.send(mouse.down(mobile.center, buttons: kForwardMouseButton));
    await mobile.send(mouse.up());
    expect(mobile.commands, [
      (attempt, 'mouse', 10),
      (attempt, 'releaseInput', null),
      (attempt, 'watchOnly', null),
      (attempt, 'watchOnly', null),
      (attempt, 'mouse', 12),
      (attempt, 'mouse', 13),
    ]);
  });

  testWidgets('watch-only round-trip retires the old captured contact', (
    tester,
  ) async {
    final mobile = _Mobile(tester);
    await mobile.mount();
    await mobile.connect('peer');
    await tester.pumpAndSettle();
    final attempt = mobile.attempt;
    final oldTouch = TestPointer(51, PointerDeviceKind.touch);
    final fresh = TestPointer(52, PointerDeviceKind.touch);
    await mobile.send(oldTouch.down(mobile.center));
    // With the rail covering the right edge, press and hold for a remote drag.
    await tester.pump(const Duration(milliseconds: 320));

    await mobile.watchOnly(true);
    await mobile.send(oldTouch.move(mobile.center + const Offset(3, 0)));
    await mobile.watchOnly(false);
    await mobile.send(oldTouch.move(mobile.center + const Offset(6, 0)));
    await tester.pumpAndSettle();
    await mobile.send(oldTouch.move(mobile.center + const Offset(8, 0)));
    await mobile.send(fresh.down(mobile.center));
    await mobile.send(oldTouch.cancel());
    await tester.pump(const Duration(milliseconds: 320));
    await mobile.send(fresh.move(mobile.center + const Offset(9, 0)));
    await mobile.send(fresh.up());

    expect(mobile.commands, [
      (attempt, 'mouse', 1),
      (attempt, 'releaseInput', null),
      (attempt, 'watchOnly', null),
      (attempt, 'watchOnly', null),
      (attempt, 'mouse', 1),
      (attempt, 'mouse', 0),
      (attempt, 'mouse', 2),
    ]);
    expect(mobile.disconnected, isEmpty);
  });

  testWidgets('watch-only can return to control unless locked and rejected credentials block input', (
    tester,
  ) async {
    final mobile = _Mobile(tester);
    await mobile.mount();
    await mobile.connect('read-only', viewOnly: true);
    await tester.pumpAndSettle();
    final center = mobile.center;
    // Direct entry into watch-only mode starts read-only (05-07): input is blocked
    // until the user explicitly returns to control.
    final touch = TestPointer(61, PointerDeviceKind.touch);
    final mouse = TestPointer(62, PointerDeviceKind.mouse);
    await mobile.send(mouse.hover(center));
    await mobile.send(touch.down(center));
    await mobile.send(touch.up());
    expect(mobile.commands, isEmpty);

    // Exiting watch-only mode via setWatchOnly(false) transitions back to control.
    await mobile.watchOnly(false);
    await tester.pumpAndSettle();
    expect(mobile.controller.state.activeSession?.watchOnly, isFalse);
    mobile.commands.clear();

    await mobile.notice({'status': 'failed', 'credentialRejected': true});
    await tester.pumpAndSettle();
    expect(find.text('身份验证失败'), findsOneWidget);
    await mobile.send(mouse.hover(center));
    expect(mobile.commands, isEmpty);
  });
}
